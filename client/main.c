// TeamFlow terminal client, M1 core: connect, receive thread, request table, idle PING.
// Every frame is printed raw by common/frame.c; a short readable line follows each RES/EVENT.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "frame.h"
#include "gantt.h"
#include "protocol.h"
#include "transfer.h"
#include "util.h"

#define MAX_PENDING 64

static int server_fd;
static pthread_mutex_t send_mutex = PTHREAD_MUTEX_INITIALIZER; // main + ping thread both send
static atomic_long last_send; // time() of the last frame sent
static atomic_long last_recv; // time() of the last frame received
static atomic_int quitting;   // set on quit, so our own close is not reported

// Requests waiting for their RES, so replies can be matched by id (design slide 16).
typedef struct
{
    long long id;
    char type[32];
    int want_gantt;     // 1 when GET_TASKS was triggered by the 'gantt' command
    long long ref_id;   // file_id for DOWNLOAD_FILE
    long long ref_size; // local file size for UPLOAD_FILE
    char path[512];     // local_path for UPLOAD_FILE or save_path for DOWNLOAD_FILE
} PendingReq;

static PendingReq pending[MAX_PENDING];
static long long next_id = 1;
static pthread_mutex_t pending_mutex = PTHREAD_MUTEX_INITIALIZER;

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

// Sends REQ {id,type,data}; takes ownership of data. Returns the id, or -1.
static long long send_request_meta(const char *type, cJSON *data, int want_gantt,
                                   long long ref_id, long long ref_size, const char *path)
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
        pending[slot].want_gantt = want_gantt;
        pending[slot].ref_id = ref_id;
        pending[slot].ref_size = ref_size;
        if (path)
            snprintf(pending[slot].path, sizeof(pending[slot].path), "%s", path);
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
    int result = frame_send(server_fd, text, strlen(text)); // prints [SEND] first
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

static long long send_request_ex(const char *type, cJSON *data, int want_gantt)
{
    return send_request_meta(type, data, want_gantt, 0, 0, NULL);
}

static long long send_request(const char *type, cJSON *data)
{
    return send_request_meta(type, data, 0, 0, 0, NULL);
}

// ---- Chat & comment display dedup (design slide 25) -------------------------
#define MAX_SEEN_IDS 1024
typedef struct
{
    long long ids[MAX_SEEN_IDS];
    int count;
    int next;
} SeenSet;

static SeenSet seen_messages;
static SeenSet seen_dms;
static SeenSet seen_comments;
static pthread_mutex_t seen_mutex = PTHREAD_MUTEX_INITIALIZER;

// Returns 1 if id is new (and records it), 0 if already seen.
static int seen_mark(SeenSet *s, long long id)
{
    if (id <= 0)
        return 1;
    int is_new = 1;
    pthread_mutex_lock(&seen_mutex);
    for (int i = 0; i < s->count; i++)
    {
        if (s->ids[i] == id)
        {
            is_new = 0;
            break;
        }
    }
    if (is_new)
    {
        s->ids[s->next] = id;
        s->next = (s->next + 1) % MAX_SEEN_IDS;
        if (s->count < MAX_SEEN_IDS)
            s->count++;
    }
    pthread_mutex_unlock(&seen_mutex);
    return is_new;
}

static void record_chat_messages(const cJSON *messages)
{
    const cJSON *m;
    cJSON_ArrayForEach(m, messages)
    {
        const cJSON *mid = cJSON_GetObjectItemCaseSensitive(m, "message_id");
        if (cJSON_IsNumber(mid))
            seen_mark(&seen_messages, (long long)mid->valuedouble);
    }
}

static void record_dm_messages(const cJSON *messages)
{
    const cJSON *m;
    cJSON_ArrayForEach(m, messages)
    {
        const cJSON *mid = cJSON_GetObjectItemCaseSensitive(m, "message_id");
        if (cJSON_IsNumber(mid))
            seen_mark(&seen_dms, (long long)mid->valuedouble);
    }
}

static void record_comments(const cJSON *comments)
{
    const cJSON *c;
    cJSON_ArrayForEach(c, comments)
    {
        const cJSON *cid = cJSON_GetObjectItemCaseSensitive(c, "comment_id");
        if (cJSON_IsNumber(cid))
            seen_mark(&seen_comments, (long long)cid->valuedouble);
    }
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
            int is_snapshot = (strcmp(pr.type, TF_REQ_GET_TASKS) == 0);
            int gantt_affected = gantt_update_from_json(d, is_snapshot);
            if (strcmp(pr.type, TF_REQ_GET_CHAT_HISTORY) == 0)
                record_chat_messages(cJSON_GetObjectItemCaseSensitive(d, "messages"));
            else if (strcmp(pr.type, TF_REQ_GET_DM_HISTORY) == 0)
                record_dm_messages(cJSON_GetObjectItemCaseSensitive(d, "messages"));
            else if (strcmp(pr.type, TF_REQ_GET_COMMENTS) == 0)
                record_comments(cJSON_GetObjectItemCaseSensitive(d, "comments"));
            char *data = cJSON_PrintUnformatted(d);
            printf("   %s #%lld OK %s\n", pr.type, rid, data ? data : "");
            cJSON_free(data);

            if (strcmp(pr.type, TF_REQ_UPLOAD_FILE) == 0 && pr.path[0])
            {
                const cJSON *juid = cJSON_GetObjectItemCaseSensitive(d, "upload_id");
                const cJSON *jtok = cJSON_GetObjectItemCaseSensitive(d, "transfer_token");
                const cJSON *jcs = cJSON_GetObjectItemCaseSensitive(d, "chunk_size");
                if (cJSON_IsNumber(juid) && cJSON_IsString(jtok))
                    transfer_start_upload((long long)juid->valuedouble, jtok->valuestring,
                                          cJSON_IsNumber(jcs) ? (long long)jcs->valuedouble : TF_CHUNK_RAW_MAX,
                                          pr.path, pr.ref_size);
            }
            else if (strcmp(pr.type, TF_REQ_DOWNLOAD_FILE) == 0 && pr.path[0])
            {
                const cJSON *jdid = cJSON_GetObjectItemCaseSensitive(d, "download_id");
                const cJSON *jtok = cJSON_GetObjectItemCaseSensitive(d, "token");
                const cJSON *jsz = cJSON_GetObjectItemCaseSensitive(d, "size");
                const cJSON *jhash = cJSON_GetObjectItemCaseSensitive(d, "hash");
                if (cJSON_IsNumber(jdid) && cJSON_IsString(jtok) && cJSON_IsNumber(jsz) && cJSON_IsString(jhash))
                    transfer_start_download(pr.ref_id, (long long)jdid->valuedouble, jtok->valuestring,
                                            (long long)jsz->valuedouble, jhash->valuestring, pr.path);
            }
            else if (pr.want_gantt)
            {
                const cJSON *jp = cJSON_GetObjectItemCaseSensitive(d, "project_id");
                if (cJSON_IsNumber(jp))
                    gantt_render((long long)jp->valuedouble);
            }
            else if (gantt_affected && !is_snapshot)
            {
                long long active = gantt_active_project();
                if (active > 0)
                    gantt_render(active);
            }
        }
        else
        {
            const cJSON *error = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ERROR);
            const cJSON *code = cJSON_GetObjectItemCaseSensitive(error, TF_F_CODE);
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(error, TF_F_MESSAGE);
            printf("   %s #%lld ERROR %s: %s\n", pr.type, rid, cJSON_IsString(code) ? code->valuestring : "?",
                   cJSON_IsString(text) ? text->valuestring : "");
        }
    }
    else if (strcmp(kind->valuestring, TF_KIND_EVENT) == 0)
    {
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(msg, TF_F_TYPE);
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA);
        const char *ev_type = cJSON_IsString(type) ? type->valuestring : "?";
        int gantt_affected = gantt_update_from_json(d, 0);

        int dup = 0;
        if (strcmp(ev_type, TF_EV_CHAT_MESSAGE_CREATED) == 0)
        {
            const cJSON *m = cJSON_GetObjectItemCaseSensitive(d, "message");
            const cJSON *mid = cJSON_GetObjectItemCaseSensitive(m, "message_id");
            if (cJSON_IsNumber(mid) && !seen_mark(&seen_messages, (long long)mid->valuedouble))
                dup = 1;
        }
        else if (strcmp(ev_type, TF_EV_DM_RECEIVED) == 0)
        {
            const cJSON *m = cJSON_GetObjectItemCaseSensitive(d, "message");
            const cJSON *mid = cJSON_GetObjectItemCaseSensitive(m, "message_id");
            if (cJSON_IsNumber(mid) && !seen_mark(&seen_dms, (long long)mid->valuedouble))
                dup = 1;
        }
        else if (strcmp(ev_type, TF_EV_COMMENT_ADDED) == 0)
        {
            const cJSON *c = cJSON_GetObjectItemCaseSensitive(d, "comment");
            const cJSON *cid = cJSON_GetObjectItemCaseSensitive(c, "comment_id");
            if (cJSON_IsNumber(cid) && !seen_mark(&seen_comments, (long long)cid->valuedouble))
                dup = 1;
        }

        if (!dup)
        {
            char *data = cJSON_PrintUnformatted(d);
            printf("   EVENT %s %s\n", ev_type, data ? data : "");
            cJSON_free(data);
        }
        if (gantt_affected)
        {
            long long active = gantt_active_project();
            if (active > 0)
                gantt_render(active);
        }
    }
    cJSON_Delete(msg);
}

static void *receive_thread(void *unused)
{
    (void)unused;
    FrameBuf buf;
    frame_buf_init(&buf);
    char chunk[65536];
    for (;;)
    {
        ssize_t n = recv(server_fd, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            if (atomic_load(&quitting))
                return NULL;
            printf("Server disconnected\n");
            exit(EXIT_SUCCESS); // reconnect comes in M4
        }
        if (frame_buf_append(&buf, chunk, (size_t)n) < 0)
            exit(EXIT_FAILURE);

        char *body;
        uint32_t len;
        int r;
        while ((r = frame_next(&buf, server_fd, &body, &len)) == 1) // prints [RECV]
        {
            atomic_store(&last_recv, (long)time(NULL));
            show(body, len);
            free(body);
        }
        if (r < 0)
        {
            printf("Bad frame from server, closing\n");
            exit(EXIT_FAILURE);
        }
    }
}

// PING after 30 s without sending; give up after 90 s without hearing back (design slide 30).
static void *ping_thread(void *unused)
{
    (void)unused;
    for (;;)
    {
        sleep(1);
        long now = (long)time(NULL);
        if (now - atomic_load(&last_send) >= TF_PING_IDLE_SEC)
            send_request(TF_REQ_PING, NULL);
        if (now - atomic_load(&last_recv) >= TF_PING_TIMEOUT_SEC)
        {
            printf("No reply from server for %d s, closing (reconnect comes in M4)\n", TF_PING_TIMEOUT_SEC);
            exit(EXIT_FAILURE);
        }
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
           "  tasks <project_id>                 task <task_id>                  gantt <project_id|off>\n"
           "  newtask <project_id> <start|-> <due|-> <assignee_id|-> <title>   (dates YYYY-MM-DD, - = none)\n"
           "  status <task_id> <NOT_STARTED|IN_PROGRESS|COMPLETED> [expected_version]\n"
           "  edit <task_id> <title|description|assignee|start|due> <value|->\n"
           "  chat <project_id> <text>           history <project_id> [after_message_id]\n"
           "  dm <user_id> <text>                dmhistory <user_id> [after_message_id]\n"
           "  comment <task_id> <text>           comments <task_id>\n"
           "  upload <task_id> <local_path>      download <file_id> <save_path>   tstatus <upload_id>\n"
           "  ping   help   quit\n");
}

// Mutations carry a fresh operation_id (design slide 30).
static void send_mutation(const char *type, cJSON *data)
{
    char op[37];
    if (tf_uuid_v4(op) < 0)
        snprintf(op, sizeof(op), "00000000-0000-4000-8000-000000000000");
    cJSON_AddStringToObject(data, TF_F_OPERATION_ID, op);
    send_request(type, data);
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
    } counts[] = {
        {"register", 3}, {"login", 3}, {"newproject", 2}, {"newtask", 6},
        {"edit", 4}, {"chat", 3}, {"dm", 3}, {"comment", 3}, {"upload", 3}, {"download", 3},
    };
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
        send_request(strcmp(cmd, "login") == 0 ? TF_REQ_LOGIN : TF_REQ_REGISTER, data);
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
        long long version = is_status && n > 3 ? parse_id(w[3], "expected_version") : gantt_known_version(id);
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
    else if (strcmp(cmd, "chat") == 0)
    {
        NEED(3, "chat <project_id> <text>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddStringToObject(data, "text", w[2]);
        send_mutation(TF_REQ_SEND_CHAT, data);
    }
    else if (strcmp(cmd, "history") == 0)
    {
        NEED(2, "history <project_id> [after_message_id]");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        if (n > 2)
        {
            char *end;
            long long after = strtoll(w[2], &end, 10);
            if (*w[2] == '\0' || *end != '\0' || after < 0)
            {
                printf("after_message_id must be a non-negative number\n");
                cJSON_Delete(data);
                return;
            }
            cJSON_AddNumberToObject(data, "after_message_id", (double)after);
        }
        send_request(TF_REQ_GET_CHAT_HISTORY, data);
    }
    else if (strcmp(cmd, "dm") == 0)
    {
        NEED(3, "dm <user_id> <text>");
        if ((id = parse_id(w[1], "user_id")) == 0)
            return;
        cJSON *data = with_id("recipient_id", id);
        cJSON_AddStringToObject(data, "text", w[2]);
        send_mutation(TF_REQ_SEND_DM, data);
    }
    else if (strcmp(cmd, "dmhistory") == 0)
    {
        NEED(2, "dmhistory <user_id> [after_message_id]");
        if ((id = parse_id(w[1], "user_id")) == 0)
            return;
        cJSON *data = with_id("peer_id", id);
        if (n > 2)
        {
            char *end;
            long long after = strtoll(w[2], &end, 10);
            if (*w[2] == '\0' || *end != '\0' || after < 0)
            {
                printf("after_message_id must be a non-negative number\n");
                cJSON_Delete(data);
                return;
            }
            cJSON_AddNumberToObject(data, "after_message_id", (double)after);
        }
        send_request(TF_REQ_GET_DM_HISTORY, data);
    }
    else if (strcmp(cmd, "comment") == 0)
    {
        NEED(3, "comment <task_id> <text>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        cJSON *data = with_id("task_id", id);
        cJSON_AddStringToObject(data, "text", w[2]);
        send_mutation(TF_REQ_ADD_COMMENT, data);
    }
    else if (strcmp(cmd, "comments") == 0)
    {
        NEED(2, "comments <task_id>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        send_request(TF_REQ_GET_COMMENTS, with_id("task_id", id));
    }
    else if (strcmp(cmd, "gantt") == 0)
    {
        NEED(2, "gantt <project_id|off>");
        if (strcmp(w[1], "off") == 0)
        {
            gantt_set_active(0);
            printf("   GANTT auto-refresh disabled\n");
            return;
        }
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        gantt_set_active(id);
        send_request_ex(TF_REQ_GET_TASKS, with_id("project_id", id), 1);
    }
    else if (strcmp(cmd, "upload") == 0)
    {
        NEED(3, "upload <task_id> <local_path>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        struct stat st;
        if (stat(w[2], &st) < 0 || !S_ISREG(st.st_mode))
        {
            printf("Cannot read regular file '%s'\n", w[2]);
            return;
        }
        const char *base = strrchr(w[2], '/');
        base = base ? base + 1 : w[2];
        char op[37];
        if (tf_uuid_v4(op) < 0)
            snprintf(op, sizeof(op), "00000000-0000-4000-8000-000000000000");
        cJSON *data = with_id("task_id", id);
        cJSON_AddStringToObject(data, "file_name", base);
        cJSON_AddNumberToObject(data, "size", (double)st.st_size);
        cJSON_AddStringToObject(data, TF_F_OPERATION_ID, op);
        send_request_meta(TF_REQ_UPLOAD_FILE, data, 0, id, (long long)st.st_size, w[2]);
    }
    else if (strcmp(cmd, "download") == 0)
    {
        NEED(3, "download <file_id> <save_path>");
        if ((id = parse_id(w[1], "file_id")) == 0)
            return;
        send_request_meta(TF_REQ_DOWNLOAD_FILE, with_id("file_id", id), 0, id, 0, w[2]);
    }
    else if (strcmp(cmd, "tstatus") == 0)
    {
        NEED(2, "tstatus <upload_id>");
        if ((id = parse_id(w[1], "upload_id")) == 0)
            return;
        send_request(TF_REQ_GET_TRANSFER_STATUS, with_id("upload_id", id));
    }
    else
        printf("Unknown command '%s' (type help)\n", cmd);
#undef NEED
}

int main(int argc, char **argv)
{
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    int port = argc > 2 ? atoi(argv[2]) : TF_DEFAULT_PORT;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &server.sin_addr) != 1)
    {
        fprintf(stderr, "Usage: %s [server IPv4] [port]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (connect(server_fd, (struct sockaddr *)&server, sizeof(server)) < 0)
    {
        perror("connect");
        return EXIT_FAILURE;
    }
    printf("Connected to %s:%d\n", host, port);
    transfer_init(host, port);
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

    // Give replies and any background file transfers a moment to finish before leaving.
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    transfer_wait_all();
    atomic_store(&quitting, 1);
    shutdown(server_fd, SHUT_RDWR);
    pthread_join(receiver, NULL);
    close(server_fd);
    return EXIT_SUCCESS;
}
