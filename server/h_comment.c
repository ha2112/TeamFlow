// Task comment handlers (design slides 24, 25, 39).
#include <stdio.h>
#include <stdlib.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"

static cJSON *make_comment_object(long long id, long long task_id, long long author_id, const char *author,
                                  const char *text, const char *created_at)
{
    cJSON *c = cJSON_CreateObject();
    cJSON_AddNumberToObject(c, "comment_id", (double)id);
    cJSON_AddNumberToObject(c, "task_id", (double)task_id);
    cJSON_AddNumberToObject(c, "author_id", (double)author_id);
    cJSON_AddStringToObject(c, "author", author);
    cJSON_AddStringToObject(c, "text", text);
    cJSON_AddStringToObject(c, "created_at", created_at);
    return c;
}

void h_add_comment(Req *r)
{
    long long task_id;
    const char *text;
    if (req_long(r, "task_id", 1, &task_id) < 0 ||
        req_string(r, "text", 1, TF_TEXT_MAX, 1, &text) < 0 ||
        req_begin(r))
        return;

    long long project_id = task_project_id(r, task_id);
    if (project_id == 0 || require_member(r, project_id) < 0)
        return;

    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    if (db_run("INSERT INTO comments(task_id, author_id, text, created_at) VALUES (?, ?, ?, ?)",
               "iiss", task_id, req_user(r), text, now))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long comment_id = db_last_id();
    log_line("conn#%lu user %lld added comment#%lld on task#%lld", r->c->id, req_user(r), comment_id, task_id);
    char author[4 * TF_USERNAME_MAX + 1];
    lookup_username(req_user(r), author);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "comment_id", (double)comment_id);
    cJSON_AddStringToObject(out, "created_at", now);
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "task_id", (double)task_id);
    cJSON_AddItemToObject(ev, "comment",
                          make_comment_object(comment_id, task_id, req_user(r), author, text, now));
    push_to_project(r, TF_EV_COMMENT_ADDED, project_id, ev);
}

void h_get_comments(Req *r)
{
    long long task_id;
    if (req_long(r, "task_id", 1, &task_id) < 0 || req_begin(r))
        return;

    long long project_id = task_project_id(r, task_id);
    if (project_id == 0 || require_member(r, project_id) < 0)
        return;

    sqlite3_stmt *st = db_prepare(
        "SELECT c.id, c.task_id, c.author_id, u.username, c.text, c.created_at "
        "FROM comments c JOIN users u ON u.id = c.author_id "
        "WHERE c.task_id = ? ORDER BY c.id ASC",
        "i", task_id);
    if (st == NULL)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    cJSON *list = cJSON_CreateArray();
    while (sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON_AddItemToArray(list, make_comment_object(
                                       sqlite3_column_int64(st, 0),
                                       sqlite3_column_int64(st, 1),
                                       sqlite3_column_int64(st, 2),
                                       COL_TEXT(st, 3),
                                       COL_TEXT(st, 4),
                                       COL_TEXT(st, 5)));
    }
    sqlite3_finalize(st);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "task_id", (double)task_id);
    cJSON_AddItemToObject(out, "comments", list);
    req_ok(r, out);
}
