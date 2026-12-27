#include "conn.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "frame.h"
#include "render.h"
#include "transfer.h"
#include "util.h"

#define MAX_PENDING 64
#define MAX_TRACKED 64

static char server_host[64] = "127.0.0.1";
static int server_port = TF_DEFAULT_PORT;
static SSL_CTX *client_ssl_ctx;
static int ping_idle_sec = TF_PING_IDLE_SEC;
static int ping_timeout_sec = TF_PING_TIMEOUT_SEC;

static int server_fd = -1;
static SSL *server_ssl;
static pthread_mutex_t conn_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_int connected;
static atomic_long last_send;
static atomic_long last_recv;
static atomic_int quitting;
static pthread_t receiver_tid, pinger_tid;

// Saved login + catch-up cursors for automatic reconnect (design slide 30).
static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static int logged_in;
static char saved_user[4 * TF_USERNAME_MAX + 1];
static char saved_pass[4 * TF_PASSWORD_MAX + 1];

typedef struct
{
    long long id;
    long long last_msg_id;
} Cursor;

static Cursor tracked_projects[MAX_TRACKED], tracked_dms[MAX_TRACKED];
static int ntracked_projects, ntracked_dms;

static PendingReq pending[MAX_PENDING];
static long long next_id = 1;
static pthread_mutex_t pending_mutex = PTHREAD_MUTEX_INITIALIZER;

static void track_cursor(Cursor *list, int *count, long long id, long long msg_id)
{
    if (id <= 0)
        return;
    pthread_mutex_lock(&state_mutex);
    int idx = -1;
    for (int i = 0; i < *count; i++)
        if (list[i].id == id)
            idx = i;
    if (idx < 0 && *count < MAX_TRACKED)
    {
        idx = (*count)++;
        list[idx].id = id;
        list[idx].last_msg_id = 0;
    }
    if (idx >= 0 && msg_id > list[idx].last_msg_id)
        list[idx].last_msg_id = msg_id;
    pthread_mutex_unlock(&state_mutex);
}

void client_track_project(long long project_id, long long msg_id)
{
    track_cursor(tracked_projects, &ntracked_projects, project_id, msg_id);
}

void client_track_dm_peer(long long peer_id, long long msg_id)
{
    track_cursor(tracked_dms, &ntracked_dms, peer_id, msg_id);
}

void client_session_set_login(const char *user, const char *pass)
{
    pthread_mutex_lock(&state_mutex);
    logged_in = 1;
    snprintf(saved_user, sizeof(saved_user), "%s", user);
    snprintf(saved_pass, sizeof(saved_pass), "%s", pass);
    pthread_mutex_unlock(&state_mutex);
}

void client_session_clear_login(void)
{
    pthread_mutex_lock(&state_mutex);
    logged_in = 0;
    saved_user[0] = '\0';
    saved_pass[0] = '\0';
    ntracked_projects = 0;
    ntracked_dms = 0;
    pthread_mutex_unlock(&state_mutex);
}

int client_pending_take(long long id, PendingReq *out)
{
    int found = 0;
    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
    {
        if (pending[i].id == id)
        {
            *out = pending[i];
            memset(&pending[i], 0, sizeof(pending[i]));
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&pending_mutex);
    return found;
}

static void pending_clear_non_retryable(void)
{
    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
        if (pending[i].id != 0 && pending[i].retry_data_json == NULL)
            memset(&pending[i], 0, sizeof(pending[i]));
    pthread_mutex_unlock(&pending_mutex);
}

long long client_send_opts(const char *type, cJSON *data, ReqOpts opts)
{
    char *saved_json = (opts.retry && data) ? cJSON_PrintUnformatted(data) : NULL;

    pthread_mutex_lock(&pending_mutex);
    int slot = -1;
    for (int i = 0; i < MAX_PENDING && slot < 0; i++)
        if (pending[i].id == 0)
            slot = i;
    long long id = slot >= 0 ? next_id++ : -1;
    if (slot >= 0)
    {
        memset(&pending[slot], 0, sizeof(pending[slot]));
        pending[slot].id = id;
        snprintf(pending[slot].type, sizeof(pending[slot].type), "%s", type);
        pending[slot].want_gantt = opts.want_gantt;
        pending[slot].is_relogin = opts.is_relogin;
        pending[slot].ref_id = opts.ref_id;
        pending[slot].ref_size = opts.ref_size;
        if (opts.path)
            snprintf(pending[slot].path, sizeof(pending[slot].path), "%s", opts.path);
        if (opts.login_user)
            snprintf(pending[slot].login_user, sizeof(pending[slot].login_user), "%s", opts.login_user);
        if (opts.login_pass)
            snprintf(pending[slot].login_pass, sizeof(pending[slot].login_pass), "%s", opts.login_pass);
        pending[slot].retry_data_json = saved_json;
        saved_json = NULL;
    }
    pthread_mutex_unlock(&pending_mutex);
    cJSON_free(saved_json);

    if (id < 0)
    {
        fprintf(stderr, "Too many requests waiting for a reply\n");
        cJSON_Delete(data);
        return -1;
    }

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, TF_F_KIND, TF_KIND_REQ);
    cJSON_AddNumberToObject(req, TF_F_ID, (double)id);
    cJSON_AddStringToObject(req, TF_F_TYPE, type);
    cJSON_AddItemToObject(req, TF_F_DATA, data ? data : cJSON_CreateObject());
    char *text = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);

    int result = -1;
    pthread_mutex_lock(&conn_mutex);
    if (server_fd >= 0 && atomic_load(&connected))
        result = tls_send_frame(server_fd, server_ssl, text, strlen(text));
    if (result < 0 && server_fd >= 0)
        shutdown(server_fd, SHUT_RDWR);
    pthread_mutex_unlock(&conn_mutex);
    cJSON_free(text);
    atomic_store(&last_send, (long)time(NULL));

    if (result < 0)
    {
        if (!opts.retry)
        {
            PendingReq dropped;
            if (client_pending_take(id, &dropped))
                cJSON_free(dropped.retry_data_json);
            if (!atomic_load(&quitting) && strcmp(type, TF_REQ_PING) != 0)
                printf("   (not connected; %s not sent)\n", type);
        }
        else if (!atomic_load(&quitting))
            printf("   (queued %s for retry on reconnect with same operation_id)\n", type);
        return -1;
    }
    return id;
}

long long client_send(const char *type, cJSON *data)
{
    return client_send_opts(type, data, (ReqOpts){0});
}

long long client_send_mutation(const char *type, cJSON *data, long long ref_id)
{
    char op[37];
    if (tf_uuid_v4(op) < 0)
        snprintf(op, sizeof(op), "00000000-0000-4000-8000-000000000000");
    cJSON_AddStringToObject(data, TF_F_OPERATION_ID, op);
    return client_send_opts(type, data, (ReqOpts){.ref_id = ref_id, .retry = 1});
}

void client_resync_after_relogin(void)
{
    struct
    {
        char type[32];
        char *data_json;
    } retries[MAX_PENDING];
    int nretries = 0;

    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
    {
        if (pending[i].id != 0 && pending[i].retry_data_json != NULL)
        {
            snprintf(retries[nretries].type, sizeof(retries[nretries].type), "%s", pending[i].type);
            retries[nretries].data_json = pending[i].retry_data_json;
            nretries++;
            memset(&pending[i], 0, sizeof(pending[i]));
        }
    }
    pthread_mutex_unlock(&pending_mutex);

    for (int i = 0; i < nretries; i++)
    {
        cJSON *parsed = cJSON_Parse(retries[i].data_json);
        cJSON_free(retries[i].data_json);
        if (parsed)
            client_send_opts(retries[i].type, parsed, (ReqOpts){.retry = 1});
    }

    client_send(TF_REQ_LIST_PROJECTS, NULL);
    client_send(TF_REQ_LIST_INVITATIONS, NULL);

    long long pids[MAX_TRACKED], p_after[MAX_TRACKED];
    long long peers[MAX_TRACKED], d_after[MAX_TRACKED];
    int np = 0, nd = 0;

    pthread_mutex_lock(&state_mutex);
    for (int i = 0; i < ntracked_projects; i++)
    {
        pids[np] = tracked_projects[i].id;
        p_after[np++] = tracked_projects[i].last_msg_id;
    }
    for (int i = 0; i < ntracked_dms; i++)
    {
        peers[nd] = tracked_dms[i].id;
        d_after[nd++] = tracked_dms[i].last_msg_id;
    }
    pthread_mutex_unlock(&state_mutex);

    for (int i = 0; i < np; i++)
    {
        cJSON *td = cJSON_CreateObject();
        cJSON_AddNumberToObject(td, "project_id", (double)pids[i]);
        client_send(TF_REQ_GET_TASKS, td);

        cJSON *cd = cJSON_CreateObject();
        cJSON_AddNumberToObject(cd, "project_id", (double)pids[i]);
        if (p_after[i] > 0)
            cJSON_AddNumberToObject(cd, "after_message_id", (double)p_after[i]);
        client_send(TF_REQ_GET_CHAT_HISTORY, cd);
    }
    for (int i = 0; i < nd; i++)
    {
        cJSON *dd = cJSON_CreateObject();
        cJSON_AddNumberToObject(dd, "peer_id", (double)peers[i]);
        if (d_after[i] > 0)
            cJSON_AddNumberToObject(dd, "after_message_id", (double)d_after[i]);
        client_send(TF_REQ_GET_DM_HISTORY, dd);
    }
    printf("   RECONNECT RESYNC sent (retries=%d projects=%d dms=%d)\n", nretries, np, nd);
}

static int connect_socket(SSL **ssl_out)
{
    *ssl_out = NULL;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)server_port);
    if (inet_pton(AF_INET, server_host, &server.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&server, sizeof(server)) < 0)
    {
        close(fd);
        return -1;
    }
    if (client_ssl_ctx)
    {
        SSL *ssl = tls_connect(client_ssl_ctx, fd, server_host);
        if (ssl == NULL)
        {
            close(fd);
            return -1;
        }
        *ssl_out = ssl;
    }
    return fd;
}

static void sleep_ms_interruptible(int ms)
{
    while (ms > 0 && !atomic_load(&quitting))
    {
        int step = ms > 100 ? 100 : ms;
        struct timespec ts = {step / 1000, (long)(step % 1000) * 1000000L};
        nanosleep(&ts, NULL);
        ms -= step;
    }
}

static int reconnect_loop(void)
{
    pthread_mutex_lock(&conn_mutex);
    atomic_store(&connected, 0);
    tls_close(server_ssl);
    server_ssl = NULL;
    if (server_fd >= 0)
    {
        close(server_fd);
        server_fd = -1;
    }
    pthread_mutex_unlock(&conn_mutex);
    pending_clear_non_retryable();

    int backoff_ms = 200;
    while (!atomic_load(&quitting))
    {
        sleep_ms_interruptible(backoff_ms);
        if (atomic_load(&quitting))
            return -1;

        SSL *new_ssl = NULL;
        int new_fd = connect_socket(&new_ssl);
        if (new_fd >= 0)
        {
            pthread_mutex_lock(&conn_mutex);
            server_fd = new_fd;
            server_ssl = new_ssl;
            atomic_store(&connected, 1);
            atomic_store(&last_send, (long)time(NULL));
            atomic_store(&last_recv, (long)time(NULL));
            pthread_mutex_unlock(&conn_mutex);

            printf("Reconnected to %s:%d%s\n", server_host, server_port, new_ssl ? " (TLS)" : "");

            char u[4 * TF_USERNAME_MAX + 1] = "", p[4 * TF_PASSWORD_MAX + 1] = "";
            int was_logged_in = 0;
            pthread_mutex_lock(&state_mutex);
            was_logged_in = logged_in;
            if (was_logged_in)
            {
                snprintf(u, sizeof(u), "%s", saved_user);
                snprintf(p, sizeof(p), "%s", saved_pass);
            }
            pthread_mutex_unlock(&state_mutex);

            if (was_logged_in)
            {
                cJSON *data = cJSON_CreateObject();
                cJSON_AddStringToObject(data, "username", u);
                cJSON_AddStringToObject(data, "password", p);
                client_send_opts(TF_REQ_LOGIN, data,
                                 (ReqOpts){.is_relogin = 1, .login_user = u, .login_pass = p});
            }
            return 0;
        }
        backoff_ms = backoff_ms < 2500 ? backoff_ms * 2 : 5000;
    }
    return -1;
}

static void *receive_thread(void *unused)
{
    (void)unused;
    FrameBuf buf;
    frame_buf_init(&buf);
    char chunk[65536];

    while (!atomic_load(&quitting))
    {
        int fd = -1, pend = 0;
        pthread_mutex_lock(&conn_mutex);
        fd = server_fd;
        if (server_ssl)
            pend = tls_pending(server_ssl);
        pthread_mutex_unlock(&conn_mutex);

        if (fd < 0)
        {
            if (reconnect_loop() < 0)
                break;
            continue;
        }

        if (!pend)
        {
            struct pollfd pfd = {.fd = fd, .events = POLLIN};
            int pr = poll(&pfd, 1, 200);
            if (atomic_load(&quitting))
                break;
            if (pr < 0 && errno == EINTR)
                continue;
            if (pr == 0)
            {
                if (atomic_load(&connected) && (long)time(NULL) - atomic_load(&last_recv) >= ping_timeout_sec)
                {
                    printf("No reply from server for %d s, reconnecting...\n", ping_timeout_sec);
                    frame_buf_free(&buf);
                    if (reconnect_loop() < 0)
                        break;
                }
                continue;
            }
        }

        int would_block = 0;
        ssize_t n = -1;
        pthread_mutex_lock(&conn_mutex);
        if (server_fd == fd)
            n = tls_read_nb(server_fd, server_ssl, chunk, sizeof(chunk), &would_block);
        else
            would_block = 1;
        pthread_mutex_unlock(&conn_mutex);

        if (n < 0 && would_block)
            continue;
        if (n <= 0)
        {
            if (atomic_load(&quitting))
                break;
            printf("Server disconnected, reconnecting...\n");
            frame_buf_free(&buf);
            if (reconnect_loop() < 0)
                break;
            continue;
        }
        if (frame_buf_append(&buf, chunk, (size_t)n) < 0)
            exit(EXIT_FAILURE);

        char *body;
        uint32_t len;
        int r;
        while ((r = frame_next(&buf, fd, &body, &len)) == 1)
        {
            atomic_store(&last_recv, (long)time(NULL));
            render_message(body, len);
            free(body);
        }
        if (r < 0)
        {
            printf("Bad frame from server, reconnecting...\n");
            frame_buf_free(&buf);
            if (reconnect_loop() < 0)
                break;
        }
    }

    frame_buf_free(&buf);
    return NULL;
}

static void *ping_thread(void *unused)
{
    (void)unused;
    while (!atomic_load(&quitting))
    {
        sleep_ms_interruptible(500);
        if (atomic_load(&quitting) || !atomic_load(&connected))
            continue;
        if ((long)time(NULL) - atomic_load(&last_send) >= ping_idle_sec)
            client_send(TF_REQ_PING, NULL);
    }
    return NULL;
}

int client_conn_start(const char *host, int port, SSL_CTX *ssl_ctx, int idle_sec, int timeout_sec)
{
    snprintf(server_host, sizeof(server_host), "%s", host);
    server_port = port;
    client_ssl_ctx = ssl_ctx;
    ping_idle_sec = idle_sec;
    ping_timeout_sec = timeout_sec;

    server_fd = connect_socket(&server_ssl);
    if (server_fd < 0)
        return -1;

    atomic_store(&connected, 1);
    atomic_store(&quitting, 0);
    atomic_store(&last_send, (long)time(NULL));
    atomic_store(&last_recv, (long)time(NULL));
    transfer_init(server_host, server_port, client_ssl_ctx);

    pthread_create(&receiver_tid, NULL, receive_thread, NULL);
    pthread_create(&pinger_tid, NULL, ping_thread, NULL);
    return 0;
}

void client_conn_stop(void)
{
    // Give replies and background file transfers a moment to finish before shutting down.
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    transfer_wait_all();

    atomic_store(&quitting, 1);
    pthread_mutex_lock(&conn_mutex);
    if (server_fd >= 0)
        shutdown(server_fd, SHUT_RDWR);
    pthread_mutex_unlock(&conn_mutex);

    pthread_join(receiver_tid, NULL);
    pthread_join(pinger_tid, NULL);

    pthread_mutex_lock(&conn_mutex);
    tls_close(server_ssl);
    server_ssl = NULL;
    if (server_fd >= 0)
    {
        close(server_fd);
        server_fd = -1;
    }
    pthread_mutex_unlock(&conn_mutex);

    // Free any retained retry payloads on clean exit.
    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
    {
        cJSON_free(pending[i].retry_data_json);
        pending[i].retry_data_json = NULL;
    }
    pthread_mutex_unlock(&pending_mutex);
}
