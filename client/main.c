// TeamFlow terminal client, M1 core: connect, receive thread, request table, idle PING.
// Every frame is printed raw by common/frame.c; a short readable line follows each RES/EVENT.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "frame.h"
#include "protocol.h"

#define MAX_PENDING 64
#define MAX_TRACKED 64

static char server_host[64] = "127.0.0.1";
static int server_port = TF_DEFAULT_PORT;
static int ping_idle_sec = TF_PING_IDLE_SEC;
static int ping_timeout_sec = TF_PING_TIMEOUT_SEC;

static int server_fd = -1;
static pthread_mutex_t send_mutex = PTHREAD_MUTEX_INITIALIZER; // serializes socket access
static atomic_int connected;
static atomic_long last_send; // time() of the last frame sent
static atomic_long last_recv; // time() of the last frame received
static atomic_int quitting;   // set on quit, so our own close is not reported

// Saved session + tracked projects for automatic reconnect & catch-up (design slide 30).
static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static int logged_in;
static char saved_user[4 * TF_USERNAME_MAX + 1];
static char saved_pass[4 * TF_PASSWORD_MAX + 1];
static long long tracked_projects[MAX_TRACKED];
static int ntracked_projects;

typedef struct
{
    int is_relogin;
    int retry;
    const char *login_user;
    const char *login_pass;
} ReqOpts;

// Requests waiting for their RES, so replies can be matched by id (design slide 16).
typedef struct
{
    long long id;
    char type[32];
    int is_relogin;
    char login_user[4 * TF_USERNAME_MAX + 1];
    char login_pass[4 * TF_PASSWORD_MAX + 1];
    char *retry_data_json; // retained for mutations across disconnect (caller frees via cJSON_free)
} PendingReq;

static PendingReq pending[MAX_PENDING];
static long long next_id = 1;
static pthread_mutex_t pending_mutex = PTHREAD_MUTEX_INITIALIZER;

static void track_project(long long project_id)
{
    if (project_id <= 0)
        return;
    pthread_mutex_lock(&state_mutex);
    for (int i = 0; i < ntracked_projects; i++)
    {
        if (tracked_projects[i] == project_id)
        {
            pthread_mutex_unlock(&state_mutex);
            return;
        }
    }
    if (ntracked_projects < MAX_TRACKED)
        tracked_projects[ntracked_projects++] = project_id;
    pthread_mutex_unlock(&state_mutex);
}

static void track_projects_from_json(const cJSON *data)
{
    if (!cJSON_IsObject(data))
        return;
    const cJSON *pid = cJSON_GetObjectItemCaseSensitive(data, "project_id");
    if (cJSON_IsNumber(pid))
        track_project((long long)pid->valuedouble);
    const cJSON *proj = cJSON_GetObjectItemCaseSensitive(data, "project");
    if (cJSON_IsObject(proj))
        track_projects_from_json(proj);
    const cJSON *task = cJSON_GetObjectItemCaseSensitive(data, "task");
    if (cJSON_IsObject(task))
        track_projects_from_json(task);
    const cJSON *projects = cJSON_GetObjectItemCaseSensitive(data, "projects");
    const cJSON *item;
    cJSON_ArrayForEach(item, projects)
        track_projects_from_json(item);
}

static void session_set_login(const char *user, const char *pass)
{
    pthread_mutex_lock(&state_mutex);
    logged_in = 1;
    snprintf(saved_user, sizeof(saved_user), "%s", user);
    snprintf(saved_pass, sizeof(saved_pass), "%s", pass);
    pthread_mutex_unlock(&state_mutex);
}

static void session_clear_login(void)
{
    pthread_mutex_lock(&state_mutex);
    logged_in = 0;
    saved_user[0] = '\0';
    saved_pass[0] = '\0';
    ntracked_projects = 0;
    pthread_mutex_unlock(&state_mutex);
}

// Copies the matched pending entry into out and clears the slot. Returns 1 if found.
static int pending_take(long long id, PendingReq *out)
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

static void pending_free_all(void)
{
    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
    {
        cJSON_free(pending[i].retry_data_json);
        memset(&pending[i], 0, sizeof(pending[i]));
    }
    pthread_mutex_unlock(&pending_mutex);
}

// Sends REQ {id,type,data}; takes ownership of data. Returns the id, or -1.
static long long send_request_opts(const char *type, cJSON *data, ReqOpts opts)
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
        pending[slot].is_relogin = opts.is_relogin;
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
    pthread_mutex_lock(&send_mutex);
    if (server_fd >= 0 && atomic_load(&connected))
        result = frame_send(server_fd, text, strlen(text)); // prints [SEND] first
    if (result < 0 && server_fd >= 0)
        shutdown(server_fd, SHUT_RDWR);
    pthread_mutex_unlock(&send_mutex);
    cJSON_free(text);
    atomic_store(&last_send, (long)time(NULL));

    if (result < 0)
    {
        if (!opts.retry)
        {
            PendingReq dropped;
            if (pending_take(id, &dropped))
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

static long long send_request(const char *type, cJSON *data)
{
    return send_request_opts(type, data, (ReqOpts){0});
}

static void resync_after_relogin(void)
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
            send_request_opts(retries[i].type, parsed, (ReqOpts){.retry = 1});
    }

    send_request(TF_REQ_LIST_PROJECTS, NULL);
    send_request(TF_REQ_LIST_INVITATIONS, NULL);

    long long pids[MAX_TRACKED];
    int np = 0;
    pthread_mutex_lock(&state_mutex);
    for (int i = 0; i < ntracked_projects; i++)
        pids[np++] = tracked_projects[i];
    pthread_mutex_unlock(&state_mutex);

    for (int i = 0; i < np; i++)
    {
        cJSON *td = cJSON_CreateObject();
        cJSON_AddNumberToObject(td, "project_id", (double)pids[i]);
        send_request(TF_REQ_GET_TASKS, td);
    }
    printf("   RECONNECT RESYNC sent (retries=%d projects=%d)\n", nretries, np);
}

// ---- Task version cache ------------------------------------------------------
// SET_TASK_STATUS / UPDATE_TASK need expected_version; keep the newest version seen
// in any RES or EVENT, merging only newer ones (design slide 25).
#define MAX_TASKS 256
static struct
{
    long long task_id, version;
} versions[MAX_TASKS];
static int nversions;
static pthread_mutex_t versions_mutex = PTHREAD_MUTEX_INITIALIZER;

static void remember_version(long long task_id, long long version)
{
    pthread_mutex_lock(&versions_mutex);
    int i;
    for (i = 0; i < nversions && versions[i].task_id != task_id; i++)
        ;
    if (i == nversions && nversions < MAX_TASKS)
    {
        versions[nversions].task_id = task_id;
        versions[nversions++].version = 0;
    }
    if (i < MAX_TASKS && version > versions[i].version)
        versions[i].version = version;
    pthread_mutex_unlock(&versions_mutex);
}

static long long known_version(long long task_id)
{
    long long v = 0;
    pthread_mutex_lock(&versions_mutex);
    for (int i = 0; i < nversions; i++)
        if (versions[i].task_id == task_id)
            v = versions[i].version;
    pthread_mutex_unlock(&versions_mutex);
    return v;
}

// Looks for {task_id, version} pairs in data, data.task and data.tasks[].
static void cache_versions(const cJSON *data)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "task_id");
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(data, "version");
    if (cJSON_IsNumber(id) && cJSON_IsNumber(v))
        remember_version((long long)id->valuedouble, (long long)v->valuedouble);
    const cJSON *task = cJSON_GetObjectItemCaseSensitive(data, "task");
    if (cJSON_IsObject(task))
        cache_versions(task);
    const cJSON *tasks = cJSON_GetObjectItemCaseSensitive(data, "tasks");
    const cJSON *t;
    cJSON_ArrayForEach(t, tasks)
        cache_versions(t);
}

// One readable line after the raw [RECV] print.
static void show(const char *body, uint32_t len)
{
    cJSON *msg = cJSON_ParseWithLength(body, len);
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(msg, TF_F_KIND);
    if (!cJSON_IsString(kind))
    {
        printf("   (not a valid message)\n");
        cJSON_Delete(msg);
        return;
    }

    if (strcmp(kind->valuestring, TF_KIND_RES) == 0)
    {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ID);
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(msg, TF_F_STATUS);
        PendingReq pr;
        long long rid = cJSON_IsNumber(id) ? (long long)id->valuedouble : 0;
        if (!pending_take(rid, &pr))
            printf("   reply to unknown request #%lld\n", rid);
        else if (cJSON_IsString(status) && strcmp(status->valuestring, TF_STATUS_OK) == 0)
        {
            const cJSON *d = cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA);
            cache_versions(d);
            track_projects_from_json(d);
            char *data = cJSON_PrintUnformatted(d);
            printf("   %s #%lld OK %s\n", pr.type, rid, data ? data : "");
            cJSON_free(data);

            if (strcmp(pr.type, TF_REQ_LOGIN) == 0)
            {
                if (pr.login_user[0])
                    session_set_login(pr.login_user, pr.login_pass);
                if (pr.is_relogin)
                    resync_after_relogin();
            }
            else if (strcmp(pr.type, TF_REQ_LOGOUT) == 0)
            {
                session_clear_login();
            }
            cJSON_free(pr.retry_data_json);
        }
        else
        {
            const cJSON *error = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ERROR);
            const cJSON *code = cJSON_GetObjectItemCaseSensitive(error, TF_F_CODE);
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(error, TF_F_MESSAGE);
            printf("   %s #%lld ERROR %s: %s\n", pr.type, rid, cJSON_IsString(code) ? code->valuestring : "?",
                   cJSON_IsString(text) ? text->valuestring : "");
            cJSON_free(pr.retry_data_json);
        }
    }
    else if (strcmp(kind->valuestring, TF_KIND_EVENT) == 0)
    {
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(msg, TF_F_TYPE);
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA);
        cache_versions(d);
        track_projects_from_json(d);
        char *data = cJSON_PrintUnformatted(d);
        printf("   EVENT %s %s\n", cJSON_IsString(type) ? type->valuestring : "?", data ? data : "");
        cJSON_free(data);
    }
    cJSON_Delete(msg);
}

static int connect_socket(void)
{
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
    pthread_mutex_lock(&send_mutex);
    atomic_store(&connected, 0);
    if (server_fd >= 0)
    {
        close(server_fd);
        server_fd = -1;
    }
    pthread_mutex_unlock(&send_mutex);
    pending_clear_non_retryable();

    int backoff_ms = 200;
    while (!atomic_load(&quitting))
    {
        sleep_ms_interruptible(backoff_ms);
        if (atomic_load(&quitting))
            return -1;

        int new_fd = connect_socket();
        if (new_fd >= 0)
        {
            pthread_mutex_lock(&send_mutex);
            server_fd = new_fd;
            atomic_store(&connected, 1);
            atomic_store(&last_send, (long)time(NULL));
            atomic_store(&last_recv, (long)time(NULL));
            pthread_mutex_unlock(&send_mutex);

            printf("Reconnected to %s:%d\n", server_host, server_port);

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
                send_request_opts(TF_REQ_LOGIN, data,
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
        int fd;
        pthread_mutex_lock(&send_mutex);
        fd = server_fd;
        pthread_mutex_unlock(&send_mutex);
        if (fd < 0)
        {
            if (reconnect_loop() < 0)
                break;
            continue;
        }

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

        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR)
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
        {
            frame_buf_free(&buf);
            if (reconnect_loop() < 0)
                break;
            continue;
        }

        char *body;
        uint32_t len;
        int r;
        while ((r = frame_next(&buf, fd, &body, &len)) == 1) // prints [RECV]
        {
            atomic_store(&last_recv, (long)time(NULL));
            show(body, len);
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

// PING after idle_sec without sending; receive_thread reconnects after timeout_sec (design slide 30).
static void *ping_thread(void *unused)
{
    (void)unused;
    while (!atomic_load(&quitting))
    {
        sleep_ms_interruptible(250);
        if (atomic_load(&quitting) || !atomic_load(&connected))
            continue;
        long now = (long)time(NULL);
        if (now - atomic_load(&last_send) >= ping_idle_sec)
            send_request(TF_REQ_PING, NULL);
    }
    return NULL;
}

static void help(void)
{
    printf("Commands:\n"
           "  register <username> <password>     login <username> <password>     logout\n"
           "  projects                           project <project_id>            members <project_id>\n"
           "  newproject <name>                  invite <project_id> <user_id>\n"
           "  invites [PENDING|ACCEPTED|DECLINED]  accept <invitation_id>        decline <invitation_id>\n"
           "  tasks <project_id>                 task <task_id>\n"
           "  newtask <project_id> <start|-> <due|-> <assignee_id|-> <title>   (dates YYYY-MM-DD, - = none)\n"
           "  status <task_id> <NOT_STARTED|IN_PROGRESS|COMPLETED> [expected_version]\n"
           "  edit <task_id> <title|description|assignee|start|due> <value|->\n"
           "  ping   help   quit\n");
}

// Random UUID v4 for operation_id (design slide 19).
static void new_uuid(char out[37])
{
    unsigned char b[16];
    FILE *f = fopen("/dev/urandom", "rb");
    if (f == NULL || fread(b, 1, sizeof(b), f) != sizeof(b))
    {
        for (int i = 0; i < 16; i++)
            b[i] = (unsigned char)rand();
    }
    if (f)
        fclose(f);
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40); // version 4
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80); // variant
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2],
             b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

// Mutations carry a fresh operation_id and are retained for retry across disconnects (slide 30).
static void send_mutation(const char *type, cJSON *data)
{
    char op[37];
    new_uuid(op);
    cJSON_AddStringToObject(data, TF_F_OPERATION_ID, op);
    send_request_opts(type, data, (ReqOpts){.retry = 1});
}

// Splits line into at most max words; the last word keeps the rest of the line.
static int split(char *line, char **words, int max)
{
    int n = 0;
    char *p = line;
    while (n < max)
    {
        while (*p == ' ')
            p++;
        if (*p == '\0')
            break;
        words[n++] = p;
        if (n == max)
            break;
        while (*p && *p != ' ')
            p++;
        if (*p)
            *p++ = '\0';
    }
    return n;
}

// Parses a positive id; prints an error and returns 0 if invalid.
static long long parse_id(const char *s, const char *what)
{
    char *end;
    long long v = strtoll(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < 1)
    {
        printf("%s must be a positive number\n", what);
        return 0;
    }
    return v;
}

static cJSON *with_id(const char *key, long long id)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, key, (double)id);
    return data;
}

// "-" means JSON null (no date / no assignee).
static void add_optional_text(cJSON *o, const char *key, const char *value)
{
    if (strcmp(value, "-") == 0)
        cJSON_AddNullToObject(o, key);
    else
        cJSON_AddStringToObject(o, key, value);
}

// Words each command takes; its last word keeps the rest of the line (names, titles, passwords).
static int word_count(const char *line)
{
    static const struct
    {
        const char *cmd;
        int words;
    } counts[] = {{"register", 3}, {"login", 3}, {"newproject", 2}, {"newtask", 6}, {"edit", 4}};
    while (*line == ' ')
        line++;
    size_t len = strcspn(line, " ");
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
        if (strlen(counts[i].cmd) == len && strncmp(line, counts[i].cmd, len) == 0)
            return counts[i].words;
    return 6;
}

static void run_command(char *line)
{
    char *w[6];
    int n = split(line, w, word_count(line));
    if (n == 0)
        return;
    const char *cmd = w[0];
    long long id;

#define NEED(k, usage)                    \
    if (n < (k))                          \
    {                                     \
        printf("Usage: %s\n", usage);     \
        return;                           \
    }

    if (strcmp(cmd, "ping") == 0)
        send_request(TF_REQ_PING, NULL);
    else if (strcmp(cmd, "help") == 0)
        help();
    else if (strcmp(cmd, "register") == 0 || strcmp(cmd, "login") == 0)
    {
        NEED(3, "register|login <username> <password>");
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "username", w[1]);
        cJSON_AddStringToObject(data, "password", w[2]);
        if (strcmp(cmd, "login") == 0)
            send_request_opts(TF_REQ_LOGIN, data, (ReqOpts){.login_user = w[1], .login_pass = w[2]});
        else
            send_request(TF_REQ_REGISTER, data);
    }
    else if (strcmp(cmd, "logout") == 0)
        send_request(TF_REQ_LOGOUT, NULL);
    else if (strcmp(cmd, "projects") == 0)
        send_request(TF_REQ_LIST_PROJECTS, NULL);
    else if (strcmp(cmd, "project") == 0 || strcmp(cmd, "members") == 0 || strcmp(cmd, "tasks") == 0)
    {
        NEED(2, "project|members|tasks <project_id>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        const char *type = strcmp(cmd, "project") == 0   ? TF_REQ_GET_PROJECT
                           : strcmp(cmd, "members") == 0 ? TF_REQ_GET_PROJECT_MEMBERS
                                                         : TF_REQ_GET_TASKS;
        send_request(type, with_id("project_id", id));
    }
    else if (strcmp(cmd, "newproject") == 0)
    {
        NEED(2, "newproject <name>");
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "name", w[1]);
        send_mutation(TF_REQ_CREATE_PROJECT, data);
    }
    else if (strcmp(cmd, "invite") == 0)
    {
        NEED(3, "invite <project_id> <user_id>");
        long long user;
        if ((id = parse_id(w[1], "project_id")) == 0 || (user = parse_id(w[2], "user_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddNumberToObject(data, "user_id", (double)user);
        send_mutation(TF_REQ_INVITE_MEMBER, data);
    }
    else if (strcmp(cmd, "invites") == 0)
    {
        cJSON *data = cJSON_CreateObject();
        if (n > 1)
            cJSON_AddStringToObject(data, "status", w[1]);
        send_request(TF_REQ_LIST_INVITATIONS, data);
    }
    else if (strcmp(cmd, "accept") == 0 || strcmp(cmd, "decline") == 0)
    {
        NEED(2, "accept|decline <invitation_id>");
        if ((id = parse_id(w[1], "invitation_id")) == 0)
            return;
        cJSON *data = with_id("invitation_id", id);
        cJSON_AddBoolToObject(data, "accept", strcmp(cmd, "accept") == 0);
        send_mutation(TF_REQ_RESPOND_INVITE, data);
    }
    else if (strcmp(cmd, "task") == 0)
    {
        NEED(2, "task <task_id>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        send_request(TF_REQ_GET_TASK, with_id("task_id", id));
    }
    else if (strcmp(cmd, "newtask") == 0)
    {
        NEED(6, "newtask <project_id> <start|-> <due|-> <assignee_id|-> <title>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddStringToObject(data, "title", w[5]);
        add_optional_text(data, "start_date", w[2]);
        add_optional_text(data, "due_date", w[3]);
        if (strcmp(w[4], "-") != 0)
        {
            long long user = parse_id(w[4], "assignee_id");
            if (user == 0)
            {
                cJSON_Delete(data);
                return;
            }
            cJSON_AddNumberToObject(data, "assignee_id", (double)user);
        }
        send_mutation(TF_REQ_CREATE_TASK, data);
    }
    else if (strcmp(cmd, "status") == 0 || strcmp(cmd, "edit") == 0)
    {
        int is_status = strcmp(cmd, "status") == 0;
        NEED(3 + !is_status, is_status ? "status <task_id> <NOT_STARTED|IN_PROGRESS|COMPLETED> [expected_version]"
                                       : "edit <task_id> <title|description|assignee|start|due> <value|->");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        long long version = is_status && n > 3 ? parse_id(w[3], "expected_version") : known_version(id);
        if (version == 0)
        {
            printf("Version of task %lld unknown: run 'task %lld' first or give it\n", id, id);
            return;
        }
        cJSON *data = with_id("task_id", id);
        cJSON_AddNumberToObject(data, "expected_version", (double)version);
        if (is_status)
        {
            cJSON_AddStringToObject(data, "status", w[2]);
            send_mutation(TF_REQ_SET_TASK_STATUS, data);
            return;
        }
        const char *field = w[2], *value = w[3];
        cJSON *patch = cJSON_AddObjectToObject(data, "patch");
        if (strcmp(field, "title") == 0 || strcmp(field, "description") == 0)
            cJSON_AddStringToObject(patch, field, value);
        else if (strcmp(field, "start") == 0 || strcmp(field, "due") == 0)
            add_optional_text(patch, strcmp(field, "start") == 0 ? "start_date" : "due_date", value);
        else if (strcmp(field, "assignee") == 0 && strcmp(value, "-") == 0)
            cJSON_AddNullToObject(patch, "assignee_id");
        else if (strcmp(field, "assignee") == 0 && parse_id(value, "assignee_id"))
            cJSON_AddNumberToObject(patch, "assignee_id", (double)parse_id(value, "assignee_id"));
        else
        {
            if (strcmp(field, "assignee") != 0)
                printf("Field must be title, description, assignee, start or due\n");
            cJSON_Delete(data);
            return;
        }
        send_mutation(TF_REQ_UPDATE_TASK, data);
    }
    else
        printf("Unknown command '%s' (type help)\n", cmd);
#undef NEED
}

static void usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [-i idle_sec] [-t timeout_sec] [server IPv4] [port]\n", prog);
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    int port = TF_DEFAULT_PORT;
    int pos = 0;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            ping_idle_sec = atoi(argv[++i]);
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            ping_timeout_sec = atoi(argv[++i]);
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
        {
            usage(argv[0]);
            return EXIT_SUCCESS;
        }
        else if (argv[i][0] == '-')
        {
            usage(argv[0]);
            return EXIT_FAILURE;
        }
        else if (pos == 0)
            host = argv[i], pos++;
        else if (pos == 1)
            port = atoi(argv[i]), pos++;
        else
        {
            usage(argv[0]);
            return EXIT_FAILURE;
        }
    }
    struct in_addr check_addr;
    if (port <= 0 || port > 65535 || ping_idle_sec < 1 || ping_timeout_sec <= ping_idle_sec ||
        inet_pton(AF_INET, host, &check_addr) != 1)
    {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    snprintf(server_host, sizeof(server_host), "%s", host);
    server_port = port;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    server_fd = connect_socket();
    if (server_fd < 0)
    {
        perror("connect");
        return EXIT_FAILURE;
    }
    atomic_store(&connected, 1);
    printf("Connected to %s:%d\n", host, port);
    atomic_store(&last_send, (long)time(NULL));
    atomic_store(&last_recv, (long)time(NULL));
    help();

    pthread_t receiver, pinger;
    pthread_create(&receiver, NULL, receive_thread, NULL);
    pthread_create(&pinger, NULL, ping_thread, NULL);

    char line[1024];
    while (fgets(line, sizeof(line), stdin) != NULL)
    {
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, "quit") == 0)
            break;
        run_command(line);
    }

    // Give replies already on the way a moment to print, then leave.
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    atomic_store(&quitting, 1);
    pthread_mutex_lock(&send_mutex);
    if (server_fd >= 0)
        shutdown(server_fd, SHUT_RDWR);
    pthread_mutex_unlock(&send_mutex);
    pthread_join(receiver, NULL);
    pthread_join(pinger, NULL);
    pthread_mutex_lock(&send_mutex);
    if (server_fd >= 0)
    {
        close(server_fd);
        server_fd = -1;
    }
    pthread_mutex_unlock(&send_mutex);
    pending_free_all();
    return EXIT_SUCCESS;
}
