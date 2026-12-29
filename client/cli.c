#include "cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "conn.h"
#include "gantt.h"
#include "protocol.h"

void cli_help(void)
{
    printf("Commands:\n"
           "  register <username> <password>     login <username> <password>     logout\n"
           "  projects                           project <project_id>            members <project_id>\n"
           "  newproject <name>                  invite <project_id> <user_id>   kick <project_id> <user_id>\n"
           "  invites [PENDING|ACCEPTED|DECLINED]  accept <invitation_id>        decline <invitation_id>\n"
           "  tasks <project_id>                 task <task_id>                  gantt <project_id|off>\n"
           "  newtask <project_id> <start|-> <due|-> <assignee_id|-> <title>   (dates YYYY-MM-DD, - = none)\n"
           "  status <task_id> <NOT_STARTED|IN_PROGRESS|COMPLETED> [expected_version]\n"
           "  edit <task_id> <title|description|assignee|start|due> <value|->\n"
           "  chat <project_id> <text>           history <project_id> [after_message_id]\n"
           "  dm <user_id> <text>                dmhistory <user_id> [after_message_id]\n"
           "  comment <task_id> <text>           comments <task_id>\n"
           "  upload <task_id> <local_path>      download <file_id> <save_path>   tstatus <upload_id>\n"
           "  call <project_id>                  join <call_id>                  leave <call_id>\n"
           "  endcall <call_id>                  activecall <project_id>\n"
           "  sdp <call_id> <pc_id> <neg_id> <offer|answer> <sdp>\n"
           "  ice <call_id> <pc_id> <neg_id> <candidate|null>\n"
           "  ping   help   quit\n");
}

static int split_words(char *line, char **words, int max)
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

static int parse_nonneg(const char *s, const char *what, long long *out)
{
    char *end;
    long long v = strtoll(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < 0)
    {
        printf("%s must be a non-negative number\n", what);
        return -1;
    }
    *out = v;
    return 0;
}

static cJSON *with_id(const char *key, long long id)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, key, (double)id);
    return data;
}

static void add_optional_text(cJSON *o, const char *key, const char *value)
{
    if (strcmp(value, "-") == 0)
        cJSON_AddNullToObject(o, key);
    else
        cJSON_AddStringToObject(o, key, value);
}

static int word_limit(const char *line)
{
    static const struct
    {
        const char *cmd;
        int words;
    } counts[] = {
        {"register", 3}, {"login", 3}, {"newproject", 2}, {"newtask", 6},
        {"edit", 4}, {"chat", 3}, {"dm", 3}, {"comment", 3},
        {"upload", 3}, {"download", 3}, {"sdp", 6}, {"ice", 5},
    };
    while (*line == ' ')
        line++;
    size_t len = strcspn(line, " ");
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
        if (strlen(counts[i].cmd) == len && strncmp(line, counts[i].cmd, len) == 0)
            return counts[i].words;
    return 6;
}

void cli_run_line(char *line)
{
    char *w[6];
    int n = split_words(line, w, word_limit(line));
    if (n == 0)
        return;
    const char *cmd = w[0];
    long long id;

#define NEED(k, usage)                \
    if (n < (k))                      \
    {                                 \
        printf("Usage: %s\n", usage); \
        return;                       \
    }

    if (strcmp(cmd, "ping") == 0)
        client_send(TF_REQ_PING, NULL);
    else if (strcmp(cmd, "help") == 0)
        cli_help();
    else if (strcmp(cmd, "register") == 0)
    {
        NEED(3, "register <username> <password>");
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "username", w[1]);
        cJSON_AddStringToObject(data, "password", w[2]);
        client_send(TF_REQ_REGISTER, data);
    }
    else if (strcmp(cmd, "login") == 0)
    {
        NEED(3, "login <username> <password>");
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "username", w[1]);
        cJSON_AddStringToObject(data, "password", w[2]);
        client_send_opts(TF_REQ_LOGIN, data, (ReqOpts){.login_user = w[1], .login_pass = w[2]});
    }
    else if (strcmp(cmd, "logout") == 0)
        client_send(TF_REQ_LOGOUT, NULL);
    else if (strcmp(cmd, "projects") == 0)
        client_send(TF_REQ_LIST_PROJECTS, NULL);
    else if (strcmp(cmd, "project") == 0 || strcmp(cmd, "members") == 0 || strcmp(cmd, "tasks") == 0)
    {
        NEED(2, "project|members|tasks <project_id>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        const char *type = strcmp(cmd, "project") == 0   ? TF_REQ_GET_PROJECT
                           : strcmp(cmd, "members") == 0 ? TF_REQ_GET_PROJECT_MEMBERS
                                                         : TF_REQ_GET_TASKS;
        client_send(type, with_id("project_id", id));
    }
    else if (strcmp(cmd, "newproject") == 0)
    {
        NEED(2, "newproject <name>");
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "name", w[1]);
        client_send_mutation(TF_REQ_CREATE_PROJECT, data, 0);
    }
    else if (strcmp(cmd, "invite") == 0)
    {
        NEED(3, "invite <project_id> <user_id>");
        long long user;
        if ((id = parse_id(w[1], "project_id")) == 0 || (user = parse_id(w[2], "user_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddNumberToObject(data, "user_id", (double)user);
        client_send_mutation(TF_REQ_INVITE_MEMBER, data, 0);
    }
    else if (strcmp(cmd, "kick") == 0)
    {
        NEED(3, "kick <project_id> <user_id>");
        long long user;
        if ((id = parse_id(w[1], "project_id")) == 0 || (user = parse_id(w[2], "user_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddNumberToObject(data, "user_id", (double)user);
        client_send_mutation(TF_REQ_REMOVE_MEMBER, data, 0);
    }
    else if (strcmp(cmd, "invites") == 0)
    {
        cJSON *data = cJSON_CreateObject();
        if (n > 1)
            cJSON_AddStringToObject(data, "status", w[1]);
        client_send(TF_REQ_LIST_INVITATIONS, data);
    }
    else if (strcmp(cmd, "accept") == 0 || strcmp(cmd, "decline") == 0)
    {
        NEED(2, "accept|decline <invitation_id>");
        if ((id = parse_id(w[1], "invitation_id")) == 0)
            return;
        cJSON *data = with_id("invitation_id", id);
        cJSON_AddBoolToObject(data, "accept", strcmp(cmd, "accept") == 0);
        client_send_mutation(TF_REQ_RESPOND_INVITE, data, 0);
    }
    else if (strcmp(cmd, "task") == 0)
    {
        NEED(2, "task <task_id>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        client_send(TF_REQ_GET_TASK, with_id("task_id", id));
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
        client_send_mutation(TF_REQ_CREATE_TASK, data, 0);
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
            client_send_mutation(TF_REQ_SET_TASK_STATUS, data, 0);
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
        client_send_mutation(TF_REQ_UPDATE_TASK, data, 0);
    }
    else if (strcmp(cmd, "chat") == 0)
    {
        NEED(3, "chat <project_id> <text>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddStringToObject(data, "text", w[2]);
        client_send_mutation(TF_REQ_SEND_CHAT, data, id);
    }
    else if (strcmp(cmd, "history") == 0 || strcmp(cmd, "dmhistory") == 0)
    {
        int is_dm = strcmp(cmd, "dmhistory") == 0;
        NEED(2, is_dm ? "dmhistory <user_id> [after_message_id]" : "history <project_id> [after_message_id]");
        if ((id = parse_id(w[1], is_dm ? "user_id" : "project_id")) == 0)
            return;
        cJSON *data = with_id(is_dm ? "peer_id" : "project_id", id);
        long long after = 0;
        if (n > 2)
        {
            if (parse_nonneg(w[2], "after_message_id", &after) < 0)
            {
                cJSON_Delete(data);
                return;
            }
            cJSON_AddNumberToObject(data, "after_message_id", (double)after);
        }
        client_send_opts(is_dm ? TF_REQ_GET_DM_HISTORY : TF_REQ_GET_CHAT_HISTORY, data, (ReqOpts){.ref_id = id});
    }
    else if (strcmp(cmd, "dm") == 0)
    {
        NEED(3, "dm <user_id> <text>");
        if ((id = parse_id(w[1], "user_id")) == 0)
            return;
        cJSON *data = with_id("recipient_id", id);
        cJSON_AddStringToObject(data, "text", w[2]);
        client_send_mutation(TF_REQ_SEND_DM, data, id);
    }
    else if (strcmp(cmd, "comment") == 0)
    {
        NEED(3, "comment <task_id> <text>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        cJSON *data = with_id("task_id", id);
        cJSON_AddStringToObject(data, "text", w[2]);
        client_send_mutation(TF_REQ_ADD_COMMENT, data, 0);
    }
    else if (strcmp(cmd, "comments") == 0)
    {
        NEED(2, "comments <task_id>");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        client_send(TF_REQ_GET_COMMENTS, with_id("task_id", id));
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
        client_send_opts(TF_REQ_GET_TASKS, with_id("project_id", id), (ReqOpts){.want_gantt = 1});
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
        cJSON *data = with_id("task_id", id);
        cJSON_AddStringToObject(data, "file_name", base);
        cJSON_AddNumberToObject(data, "size", (double)st.st_size);
        client_send_opts(TF_REQ_UPLOAD_FILE, data,
                         (ReqOpts){.ref_id = id, .ref_size = (long long)st.st_size, .path = w[2]});
    }
    else if (strcmp(cmd, "download") == 0)
    {
        NEED(3, "download <file_id> <save_path>");
        if ((id = parse_id(w[1], "file_id")) == 0)
            return;
        client_send_opts(TF_REQ_DOWNLOAD_FILE, with_id("file_id", id),
                         (ReqOpts){.ref_id = id, .path = w[2]});
    }
    else if (strcmp(cmd, "tstatus") == 0)
    {
        NEED(2, "tstatus <upload_id>");
        if ((id = parse_id(w[1], "upload_id")) == 0)
            return;
        client_send(TF_REQ_GET_TRANSFER_STATUS, with_id("upload_id", id));
    }
    else if (strcmp(cmd, "call") == 0)
    {
        NEED(2, "call <project_id>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        client_send_mutation(TF_REQ_CREATE_CALL, with_id("project_id", id), 0);
    }
    else if (strcmp(cmd, "join") == 0 || strcmp(cmd, "leave") == 0 || strcmp(cmd, "endcall") == 0)
    {
        NEED(2, "join|leave|endcall <call_id>");
        if ((id = parse_id(w[1], "call_id")) == 0)
            return;
        const char *type = strcmp(cmd, "join") == 0    ? TF_REQ_JOIN_CALL
                           : strcmp(cmd, "leave") == 0 ? TF_REQ_LEAVE_CALL
                                                       : TF_REQ_END_CALL;
        client_send(type, with_id("call_id", id));
    }
    else if (strcmp(cmd, "activecall") == 0)
    {
        NEED(2, "activecall <project_id>");
        if ((id = parse_id(w[1], "project_id")) == 0)
            return;
        client_send(TF_REQ_GET_ACTIVE_CALL, with_id("project_id", id));
    }
    else if (strcmp(cmd, "sdp") == 0)
    {
        NEED(6, "sdp <call_id> <pc_id> <neg_id> <offer|answer> <sdp>");
        if ((id = parse_id(w[1], "call_id")) == 0)
            return;
        cJSON *data = with_id("call_id", id);
        cJSON_AddStringToObject(data, "pc_id", w[2]);
        cJSON_AddStringToObject(data, "negotiation_id", w[3]);
        cJSON *desc = cJSON_AddObjectToObject(data, "description");
        cJSON_AddStringToObject(desc, "type", w[4]);
        cJSON_AddStringToObject(desc, "sdp", w[5]);
        client_send(TF_REQ_RTC_DESCRIPTION, data);
    }
    else if (strcmp(cmd, "ice") == 0)
    {
        NEED(5, "ice <call_id> <pc_id> <neg_id> <candidate|null>");
        if ((id = parse_id(w[1], "call_id")) == 0)
            return;
        cJSON *data = with_id("call_id", id);
        cJSON_AddStringToObject(data, "pc_id", w[2]);
        cJSON_AddStringToObject(data, "negotiation_id", w[3]);
        if (strcmp(w[4], "null") == 0)
            cJSON_AddNullToObject(data, "candidate");
        else
        {
            cJSON *cand = cJSON_AddObjectToObject(data, "candidate");
            cJSON_AddStringToObject(cand, "candidate", w[4]);
            cJSON_AddStringToObject(cand, "sdpMid", "0");
            cJSON_AddNumberToObject(cand, "sdpMLineIndex", 0);
        }
        client_send(TF_REQ_ICE_CANDIDATE, data);
    }
    else
        printf("Unknown command '%s' (type help)\n", cmd);
#undef NEED
}
