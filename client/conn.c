// Client main-socket transport (TLS/plaintext), pending-request table, and idle PING liveness.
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
#include "protocol.h"
#include "render.h"
#include "transfer.h"
#include "util.h"

#define MAX_PENDING 64

static int server_fd = -1;
static SSL *server_ssl;
static pthread_mutex_t send_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_long last_send;
static atomic_long last_recv;
static atomic_int quitting;
static pthread_t receiver_tid;
static pthread_t pinger_tid;

static PendingReq pending[MAX_PENDING];
static long long next_id = 1;
static pthread_mutex_t pending_mutex = PTHREAD_MUTEX_INITIALIZER;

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

long long client_send_opts(const char *type, cJSON *data, ReqOpts opts)
{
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
        pending[slot].ref_id = opts.ref_id;
        pending[slot].ref_size = opts.ref_size;
        if (opts.path)
            snprintf(pending[slot].path, sizeof(pending[slot].path), "%s", opts.path);
    }
    pthread_mutex_unlock(&pending_mutex);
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

    pthread_mutex_lock(&send_mutex);
    int result = tls_send_frame(server_fd, server_ssl, text, strlen(text)); // prints [SEND] first
    pthread_mutex_unlock(&send_mutex);
    cJSON_free(text);
    atomic_store(&last_send, (long)time(NULL));

    if (result < 0)
    {
        perror("send");
        exit(EXIT_FAILURE);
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
    return client_send_opts(type, data, (ReqOpts){.ref_id = ref_id});
}

static void *receive_thread(void *unused)
{
    (void)unused;
    FrameBuf buf;
    frame_buf_init(&buf);
    char chunk[65536];
    for (;;)
    {
        if (atomic_load(&quitting))
            return NULL;

        ssize_t n;
        if (server_ssl)
        {
            pthread_mutex_lock(&send_mutex);
            int pend = tls_pending(server_ssl);
            pthread_mutex_unlock(&send_mutex);
            if (pend <= 0)
            {
                struct pollfd pfd = {.fd = server_fd, .events = POLLIN};
                int pr = poll(&pfd, 1, 200);
                if (pr < 0 && errno == EINTR)
                    continue;
                if (pr == 0)
                    continue;
            }
            int would_block = 0;
            pthread_mutex_lock(&send_mutex);
            n = tls_read_nb(server_fd, server_ssl, chunk, sizeof(chunk), &would_block);
            pthread_mutex_unlock(&send_mutex);
            if (n < 0 && would_block)
                continue;
        }
        else
        {
            n = recv(server_fd, chunk, sizeof(chunk), 0);
            if (n < 0 && errno == EINTR)
                continue;
        }
        if (n <= 0)
        {
            if (atomic_load(&quitting))
                return NULL;
            printf("Server disconnected\n");
            exit(EXIT_SUCCESS);
        }
        if (frame_buf_append(&buf, chunk, (size_t)n) < 0)
            exit(EXIT_FAILURE);

        char *body;
        uint32_t len;
        int r;
        while ((r = frame_next(&buf, server_fd, &body, &len)) == 1) // prints [RECV]
        {
            atomic_store(&last_recv, (long)time(NULL));
            render_message(body, len);
            free(body);
        }
        if (r < 0)
        {
            printf("Bad frame from server, closing\n");
            exit(EXIT_FAILURE);
        }
    }
}

static void *ping_thread(void *unused)
{
    (void)unused;
    for (;;)
    {
        sleep(1);
        if (atomic_load(&quitting))
            return NULL;
        long now = (long)time(NULL);
        if (now - atomic_load(&last_send) >= TF_PING_IDLE_SEC)
            client_send(TF_REQ_PING, NULL);
        if (now - atomic_load(&last_recv) >= TF_PING_TIMEOUT_SEC)
        {
            printf("No reply from server for %d s, closing\n", TF_PING_TIMEOUT_SEC);
            exit(EXIT_FAILURE);
        }
    }
}

int client_conn_start(const char *host, int port, SSL_CTX *ssl_ctx)
{
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0)
        return -1;
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &server.sin_addr) != 1 ||
        connect(server_fd, (struct sockaddr *)&server, sizeof(server)) < 0)
    {
        close(server_fd);
        server_fd = -1;
        return -1;
    }
    if (ssl_ctx)
    {
        server_ssl = tls_connect(ssl_ctx, server_fd, host);
        if (server_ssl == NULL)
        {
            close(server_fd);
            server_fd = -1;
            return -1;
        }
    }
    transfer_init(host, port, ssl_ctx);
    atomic_store(&last_send, (long)time(NULL));
    atomic_store(&last_recv, (long)time(NULL));
    pthread_create(&receiver_tid, NULL, receive_thread, NULL);
    pthread_create(&pinger_tid, NULL, ping_thread, NULL);
    return 0;
}

void client_conn_stop(void)
{
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    transfer_wait_all();
    atomic_store(&quitting, 1);
    shutdown(server_fd, SHUT_RDWR);
    pthread_join(receiver_tid, NULL);
    tls_close(server_ssl);
    server_ssl = NULL;
    close(server_fd);
    server_fd = -1;
}
