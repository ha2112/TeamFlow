// Terminal CLI command parser and help printer.
#include "cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "conn.h"
#include "protocol.h"
#include "render.h"

void cli_help(void)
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

void cli_run_line(char *line)
{
    char *w[6];
    int n = split(line, w, word_count(line));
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
    else if (strcmp(cmd, "register") == 0 || strcmp(cmd, "login") == 0)
    {
        NEED(3, "register|login <username> <password>");
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "username", w[1]);
        cJSON_AddStringToObject(data, "password", w[2]);
        client_send(strcmp(cmd, "login") == 0 ? TF_REQ_LOGIN : TF_REQ_REGISTER, data);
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
        client_send_mutation(TF_REQ_CREATE_PROJECT, data);
    }
    else if (strcmp(cmd, "invite") == 0)
    {
        NEED(3, "invite <project_id> <user_id>");
        long long user;
        if ((id = parse_id(w[1], "project_id")) == 0 || (user = parse_id(w[2], "user_id")) == 0)
            return;
        cJSON *data = with_id("project_id", id);
        cJSON_AddNumberToObject(data, "user_id", (double)user);
        client_send_mutation(TF_REQ_INVITE_MEMBER, data);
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
        client_send_mutation(TF_REQ_RESPOND_INVITE, data);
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
        client_send_mutation(TF_REQ_CREATE_TASK, data);
    }
    else if (strcmp(cmd, "status") == 0 || strcmp(cmd, "edit") == 0)
    {
        int is_status = strcmp(cmd, "status") == 0;
        NEED(3 + !is_status, is_status ? "status <task_id> <NOT_STARTED|IN_PROGRESS|COMPLETED> [expected_version]"
                                       : "edit <task_id> <title|description|assignee|start|due> <value|->");
        if ((id = parse_id(w[1], "task_id")) == 0)
            return;
        long long version = is_status && n > 3 ? parse_id(w[3], "expected_version") : render_known_version(id);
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
            client_send_mutation(TF_REQ_SET_TASK_STATUS, data);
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
        client_send_mutation(TF_REQ_UPDATE_TASK, data);
    }
    else
        printf("Unknown command '%s' (type help)\n", cmd);
#undef NEED
}
