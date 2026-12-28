// 1-to-1 direct message handlers (SEND_DM, GET_DM_HISTORY, DM_RECEIVED).
#include <stdio.h>
#include <stdlib.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"

static int user_exists(long long user_id, char username_out[4 * TF_USERNAME_MAX + 1])
{
    username_out[0] = '\0';
    sqlite3_stmt *st = db_prepare("SELECT username FROM users WHERE id = ?", "i", user_id);
    int found = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        snprintf(username_out, 4 * TF_USERNAME_MAX + 1, "%s", COL_TEXT(st, 0));
        found = 1;
    }
    sqlite3_finalize(st);
    return found;
}

static cJSON *make_dm_object(long long id, long long sender_id, const char *sender,
                             long long recipient_id, const char *recipient,
                             const char *text, const char *created_at)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddNumberToObject(m, "message_id", (double)id);
    cJSON_AddNumberToObject(m, "sender_id", (double)sender_id);
    cJSON_AddStringToObject(m, "sender", sender);
    cJSON_AddNumberToObject(m, "recipient_id", (double)recipient_id);
    cJSON_AddStringToObject(m, "recipient", recipient);
    cJSON_AddStringToObject(m, "text", text);
    cJSON_AddStringToObject(m, "created_at", created_at);
    return m;
}

void h_send_dm(Req *r)
{
    long long recipient_id;
    const char *text;
    if (req_long(r, "recipient_id", 1, &recipient_id) < 0 ||
        req_string(r, "text", 1, TF_TEXT_MAX, 1, &text) < 0)
        return;

    long long me = req_user(r);
    if (recipient_id == me)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "cannot send a direct message to yourself");
        return;
    }
    if (req_begin(r))
        return;

    char recipient_name[4 * TF_USERNAME_MAX + 1];
    if (!user_exists(recipient_id, recipient_name))
    {
        req_error(r, TF_ERR_NOT_FOUND, "user %lld does not exist", recipient_id);
        return;
    }

    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    if (db_run("INSERT INTO direct_messages(sender_id, recipient_id, text, created_at) VALUES (?, ?, ?, ?)",
               "iiss", me, recipient_id, text, now))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long message_id = db_last_id();
    log_line("conn#%lu user %lld sent dm#%lld to user %lld", r->c->id, me, message_id, recipient_id);
    char sender_name[4 * TF_USERNAME_MAX + 1];
    lookup_username(me, sender_name);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "message_id", (double)message_id);
    cJSON_AddStringToObject(out, "created_at", now);
    req_ok(r, out);

    // Push only to recipient (and sender's other sessions; dispatch skips the requesting conn).
    long long targets[2] = {me, recipient_id};
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddItemToObject(ev, "message",
                          make_dm_object(message_id, me, sender_name, recipient_id, recipient_name, text, now));
    req_push(r, TF_EV_DM_RECEIVED, ev, targets, 2);
}

void h_get_dm_history(Req *r)
{
    long long peer_id, after_id = 0;
    if (req_long(r, "peer_id", 1, &peer_id) < 0 ||
        req_nonneg(r, "after_message_id", 0, &after_id) < 0)
        return;

    long long me = req_user(r);
    if (peer_id == me)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "peer_id must be another user");
        return;
    }
    if (req_begin(r))
        return;

    char peer_name[4 * TF_USERNAME_MAX + 1];
    if (!user_exists(peer_id, peer_name))
    {
        req_error(r, TF_ERR_NOT_FOUND, "user %lld does not exist", peer_id);
        return;
    }

    sqlite3_stmt *st = db_prepare(
        "SELECT d.id, d.sender_id, s.username, d.recipient_id, rc.username, d.text, d.created_at "
        "FROM direct_messages d "
        "JOIN users s ON s.id = d.sender_id "
        "JOIN users rc ON rc.id = d.recipient_id "
        "WHERE ((d.sender_id = ? AND d.recipient_id = ?) OR (d.sender_id = ? AND d.recipient_id = ?)) "
        "  AND d.id > ? ORDER BY d.id ASC",
        "iiiii", me, peer_id, peer_id, me, after_id);
    if (st == NULL)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    cJSON *list = cJSON_CreateArray();
    while (sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON_AddItemToArray(list, make_dm_object(
                                       sqlite3_column_int64(st, 0),
                                       sqlite3_column_int64(st, 1),
                                       COL_TEXT(st, 2),
                                       sqlite3_column_int64(st, 3),
                                       COL_TEXT(st, 4),
                                       COL_TEXT(st, 5),
                                       COL_TEXT(st, 6)));
    }
    sqlite3_finalize(st);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "peer_id", (double)peer_id);
    cJSON_AddItemToObject(out, "messages", list);
    req_ok(r, out);
}
