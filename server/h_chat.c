// Project group chat handlers (design slides 24, 25, 39).
#include <stdio.h>
#include <stdlib.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"

static cJSON *make_chat_object(long long id, long long project_id, long long sender_id, const char *sender,
                               const char *text, const char *created_at)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddNumberToObject(m, "message_id", (double)id);
    cJSON_AddNumberToObject(m, "project_id", (double)project_id);
    cJSON_AddNumberToObject(m, "sender_id", (double)sender_id);
    cJSON_AddStringToObject(m, "sender", sender);
    cJSON_AddStringToObject(m, "text", text);
    cJSON_AddStringToObject(m, "created_at", created_at);
    return m;
}

void h_send_chat(Req *r)
{
    long long project_id;
    const char *text;
    if (req_long(r, "project_id", 1, &project_id) < 0 ||
        req_string(r, "text", 1, TF_TEXT_MAX, 1, &text) < 0 ||
        req_begin(r) || require_member(r, project_id) < 0)
        return;

    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    if (db_run("INSERT INTO chat_messages(project_id, sender_id, text, created_at) VALUES (?, ?, ?, ?)",
               "iiss", project_id, req_user(r), text, now))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long message_id = db_last_id();
    log_line("conn#%lu user %lld sent chat#%lld in project#%lld", r->c->id, req_user(r), message_id, project_id);
    char sender[4 * TF_USERNAME_MAX + 1];
    lookup_username(req_user(r), sender);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "message_id", (double)message_id);
    cJSON_AddStringToObject(out, "created_at", now);
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddItemToObject(ev, "message",
                          make_chat_object(message_id, project_id, req_user(r), sender, text, now));
    push_to_project(r, TF_EV_CHAT_MESSAGE_CREATED, project_id, ev);
}

void h_get_chat_history(Req *r)
{
    long long project_id, after_id = 0;
    if (req_long(r, "project_id", 1, &project_id) < 0 ||
        req_nonneg(r, "after_message_id", 0, &after_id) < 0 ||
        req_begin(r) || require_member(r, project_id) < 0)
        return;

    sqlite3_stmt *st = db_prepare(
        "SELECT m.id, m.project_id, m.sender_id, u.username, m.text, m.created_at "
        "FROM chat_messages m JOIN users u ON u.id = m.sender_id "
        "WHERE m.project_id = ? AND m.id > ? ORDER BY m.id ASC",
        "ii", project_id, after_id);
    if (st == NULL)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    cJSON *list = cJSON_CreateArray();
    while (sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON_AddItemToArray(list, make_chat_object(
                                       sqlite3_column_int64(st, 0),
                                       sqlite3_column_int64(st, 1),
                                       sqlite3_column_int64(st, 2),
                                       COL_TEXT(st, 3),
                                       COL_TEXT(st, 4),
                                       COL_TEXT(st, 5)));
    }
    sqlite3_finalize(st);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddItemToObject(out, "messages", list);
    req_ok(r, out);
}
