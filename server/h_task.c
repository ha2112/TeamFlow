#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"

#define TASK_COLUMNS \
    "id, project_id, title, description, assignee_id, status, start_date, due_date, version, created_at, sprint_num"

// Adds a text column, or JSON null for SQL NULL.
static void add_text_or_null(cJSON *o, const char *key, sqlite3_stmt *st, int col)
{
    if (sqlite3_column_type(st, col) == SQLITE_NULL)
        cJSON_AddNullToObject(o, key);
    else
        cJSON_AddStringToObject(o, key, (const char *)sqlite3_column_text(st, col));
}

static cJSON *task_from_row(sqlite3_stmt *st)
{
    cJSON *t = cJSON_CreateObject();
    cJSON_AddNumberToObject(t, "task_id", (double)sqlite3_column_int64(st, 0));
    cJSON_AddNumberToObject(t, "project_id", (double)sqlite3_column_int64(st, 1));
    cJSON_AddStringToObject(t, "title", (const char *)sqlite3_column_text(st, 2));
    cJSON_AddStringToObject(t, "description", (const char *)sqlite3_column_text(st, 3));
    if (sqlite3_column_type(st, 4) == SQLITE_NULL)
        cJSON_AddNullToObject(t, "assignee_id");
    else
        cJSON_AddNumberToObject(t, "assignee_id", (double)sqlite3_column_int64(st, 4));
    cJSON_AddStringToObject(t, "status", (const char *)sqlite3_column_text(st, 5));
    add_text_or_null(t, "start_date", st, 6);
    add_text_or_null(t, "due_date", st, 7);
    cJSON_AddNumberToObject(t, "version", (double)sqlite3_column_int64(st, 8));
    cJSON_AddStringToObject(t, "created_at", (const char *)sqlite3_column_text(st, 9));
    cJSON_AddNumberToObject(t, "sprint_num", (double)sqlite3_column_int64(st, 10));
    return t;
}

// Ensures the project has an ACTIVE sprint row and returns its sprint_num.
static long long ensure_active_sprint(long long project_id)
{
    sqlite3_stmt *st = db_prepare(
        "SELECT sprint_num FROM sprints WHERE project_id = ? AND status = 'ACTIVE' ORDER BY sprint_num DESC LIMIT 1",
        "i", project_id);
    long long active = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
        active = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (active > 0)
        return active;

    st = db_prepare("SELECT COALESCE(MAX(sprint_num), 0) FROM sprints WHERE project_id = ?", "i", project_id);
    long long max_num = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
        max_num = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);

    active = max_num + 1;
    char name[32], now[TF_TIMESTAMP_LEN + 1];
    snprintf(name, sizeof(name), "Sprint %lld", active);
    db_time(now, 0);
    db_run("INSERT OR IGNORE INTO sprints(project_id, sprint_num, name, status, created_at) VALUES (?, ?, ?, 'ACTIVE', ?)",
           "iiss", project_id, active, name, now);
    return active;
}

static cJSON *load_sprints_json(long long project_id)
{
    sqlite3_stmt *st = db_prepare(
        "SELECT sprint_num, name, status, created_at, completed_at "
        "FROM sprints WHERE project_id = ? ORDER BY sprint_num DESC",
        "i", project_id);
    cJSON *list = cJSON_CreateArray();
    while (st && sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON *s = cJSON_CreateObject();
        cJSON_AddNumberToObject(s, "sprint_num", (double)sqlite3_column_int64(st, 0));
        cJSON_AddStringToObject(s, "name", COL_TEXT(st, 1));
        cJSON_AddStringToObject(s, "status", COL_TEXT(st, 2));
        cJSON_AddStringToObject(s, "created_at", COL_TEXT(st, 3));
        add_text_or_null(s, "completed_at", st, 4);
        cJSON_AddItemToArray(list, s);
    }
    sqlite3_finalize(st);
    return list;
}

// Loads a task, or sets NOT_FOUND.
static cJSON *load_task(Req *r, long long task_id)
{
    sqlite3_stmt *st = db_prepare("SELECT " TASK_COLUMNS " FROM tasks WHERE id = ?", "i", task_id);
    cJSON *t = NULL;
    if (st && sqlite3_step(st) == SQLITE_ROW)
        t = task_from_row(st);
    sqlite3_finalize(st);
    if (t == NULL)
        req_error(r, TF_ERR_NOT_FOUND, "task %lld does not exist", task_id);
    return t;
}

static long long json_long(const cJSON *o, const char *key)
{
    return (long long)cJSON_GetObjectItemCaseSensitive(o, key)->valuedouble;
}

static const char *json_text(const cJSON *o, const char *key) // NULL for JSON null
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

// Assignee belongs to the project; start_date <= due_date (design slide 12).
static int check_task_rules(Req *r, long long project_id, long long assignee, const char *start, const char *due)
{
    if (start && due && strcmp(start, due) > 0)
        return req_error(r, TF_ERR_INVALID_REQUEST, "start_date must not be after due_date");
    if (assignee == 0)
        return 0;
    sqlite3_stmt *st = db_prepare("SELECT COUNT(*) FROM memberships WHERE project_id = ? AND user_id = ?", "ii",
                                  project_id, assignee);
    int member = st && sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) > 0;
    sqlite3_finalize(st);
    return member ? 0 : req_error(r, TF_ERR_INVALID_REQUEST, "assignee %lld is not a project member", assignee);
}

static int valid_task_status(const char *status)
{
    return strcmp(status, TF_TASK_NOT_STARTED) == 0 ||
           strcmp(status, TF_TASK_IN_PROGRESS) == 0 ||
           strcmp(status, TF_TASK_IN_REVIEW) == 0 ||
           strcmp(status, TF_TASK_PASSED) == 0 ||
           strcmp(status, TF_TASK_COMPLETED) == 0;
}

void h_create_task(Req *r)
{
    long long project_id, assignee = 0, sprint_num = 0;
    const char *title, *description = "", *start = NULL, *due = NULL;
    if (req_long(r, "project_id", 1, &project_id) < 0 || req_string(r, "title", 1, TF_TITLE_MAX, 1, &title) < 0 ||
        req_string(r, "description", 0, TF_DESCRIPTION_MAX, 0, &description) < 0 ||
        req_date(r, "start_date", &start) < 0 || req_date(r, "due_date", &due) < 0 ||
        req_long(r, "sprint_num", 0, &sprint_num) < 0)
        return;
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(r->data, "assignee_id");
    if (a && !cJSON_IsNull(a) && req_long(r, "assignee_id", 1, &assignee) < 0)
        return;
    if (req_begin(r) || require_member(r, project_id) < 0 || check_task_rules(r, project_id, assignee, start, due) < 0)
        return;

    long long active_sprint = ensure_active_sprint(project_id);
    if (sprint_num == 0)
        sprint_num = active_sprint;

    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    // An absent assignee binds 'i' 0, so pass it through NULLIF to store SQL NULL.
    if (db_run("INSERT INTO tasks(project_id, title, description, assignee_id, start_date, due_date, created_at, sprint_num) "
               "VALUES (?, ?, ?, NULLIF(?, 0), ?, ?, ?, ?)",
               "ississsi", project_id, title, description, assignee, start, due, now, sprint_num))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long task_id = db_last_id();
    cJSON *task = load_task(r, task_id);
    if (task == NULL)
        return;

    log_line("conn#%lu user %lld created task#%lld in project#%lld (sprint#%lld)",
             r->c->id, req_user(r), task_id, project_id, sprint_num);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "task_id", (double)task_id);
    cJSON_AddNumberToObject(out, "version", 1);
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddItemToObject(ev, "task", task);
    push_to_project(r, TF_EV_TASK_CREATED, project_id, ev);
}

// Loads the task, checks membership and the expected version (design slide 34).
static cJSON *task_for_update(Req *r, long long task_id, long long expected)
{
    cJSON *task = load_task(r, task_id);
    if (task == NULL)
        return NULL;
    if (require_member(r, json_long(task, "project_id")) < 0)
    {
        cJSON_Delete(task);
        return NULL;
    }
    long long version = json_long(task, "version");
    if (version != expected)
    {
        req_error(r, TF_ERR_VERSION_CONFLICT, "task is at version %lld, not %lld; reload it", version, expected);
        cJSON_Delete(task);
        return NULL;
    }
    return task;
}

void h_update_task(Req *r)
{
    long long task_id, expected;
    const cJSON *patch = cJSON_GetObjectItemCaseSensitive(r->data, "patch");
    if (req_long(r, "task_id", 1, &task_id) < 0 || req_long(r, "expected_version", 1, &expected) < 0)
        return;
    if (!cJSON_IsObject(patch) || patch->child == NULL)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "patch must be a non-empty object");
        return;
    }
    // ASSUMPTION: status changes go through SET_TASK_STATUS only.
    static const char *fields[] = {"title", "description", "assignee_id", "start_date", "due_date", "sprint_num"};
    for (const cJSON *f = patch->child; f; f = f->next)
    {
        int known = 0;
        for (int i = 0; i < 6; i++)
            known |= strcmp(f->string, fields[i]) == 0;
        if (!known)
        {
            req_error(r, TF_ERR_INVALID_REQUEST, "patch cannot change %s", f->string);
            return;
        }
    }

    // Validate the patch fields with the same readers, pointed at the patch object.
    const cJSON *saved = r->data;
    r->data = patch;
    const char *title = NULL, *description = NULL, *start = NULL, *due = NULL;
    long long assignee = 0, sprint_num = 0;
    int has_title = req_string(r, "title", 1, TF_TITLE_MAX, 0, &title);
    int has_desc = has_title < 0 ? -1 : req_string(r, "description", 0, TF_DESCRIPTION_MAX, 0, &description);
    int has_start = has_desc < 0 ? -1 : req_date(r, "start_date", &start);
    int has_due = has_start < 0 ? -1 : req_date(r, "due_date", &due);
    int has_sprint = has_due < 0 ? -1 : req_long(r, "sprint_num", 0, &sprint_num);
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(patch, "assignee_id");
    int has_assignee = a != NULL;
    if (has_sprint >= 0 && a && !cJSON_IsNull(a) && req_long(r, "assignee_id", 1, &assignee) < 0)
        has_sprint = -1;
    r->data = saved;
    if (has_sprint < 0 || req_begin(r))
        return;

    cJSON *task = task_for_update(r, task_id, expected);
    if (task == NULL)
        return;
    long long project_id = json_long(task, "project_id");

    // Fields not in the patch keep their stored values.
    if (has_title == 0)
        title = json_text(task, "title");
    if (has_desc == 0)
        description = json_text(task, "description");
    if (has_start == 0)
        start = json_text(task, "start_date");
    if (has_due == 0)
        due = json_text(task, "due_date");
    if (has_sprint == 0)
        sprint_num = json_long(task, "sprint_num");
    if (!has_assignee)
    {
        const cJSON *old = cJSON_GetObjectItemCaseSensitive(task, "assignee_id");
        assignee = cJSON_IsNumber(old) ? (long long)old->valuedouble : 0;
    }
    if (check_task_rules(r, project_id, assignee, start, due) < 0)
    {
        cJSON_Delete(task);
        return;
    }

    // Compare and increment in one statement: no silent stale overwrite (design slide 30).
    // Unchanged fields still point into task, so it is freed only after the UPDATE.
    int rc = db_run("UPDATE tasks SET title = ?, description = ?, assignee_id = NULLIF(?, 0), start_date = ?, "
                    "due_date = ?, sprint_num = ?, version = version + 1 WHERE id = ? AND version = ?",
                    "ssissiii", title, description, assignee, start, due, sprint_num, task_id, expected);
    cJSON_Delete(task);
    if (rc)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    task = load_task(r, task_id);
    if (task == NULL)
        return;

    log_line("conn#%lu user %lld updated task#%lld in project#%lld -> v%lld",
             r->c->id, req_user(r), task_id, project_id, json_long(task, "version"));
    cJSON *out = cJSON_CreateObject();
    cJSON_AddItemToObject(out, "task", cJSON_Duplicate(task, 1));
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "task_id", (double)task_id);
    cJSON_AddItemToObject(ev, "task", task);
    cJSON_AddNumberToObject(ev, "version", json_long(task, "version"));
    push_to_project(r, TF_EV_TASK_UPDATED, project_id, ev);
}

void h_set_task_status(Req *r)
{
    long long task_id, expected;
    const char *status;
    if (req_long(r, "task_id", 1, &task_id) < 0 || req_long(r, "expected_version", 1, &expected) < 0 ||
        req_string(r, "status", 1, 32, 1, &status) < 0)
        return;
    if (!valid_task_status(status))
    {
        req_error(r, TF_ERR_INVALID_STATUS,
                  "status must be NOT_STARTED, IN_PROGRESS, IN_REVIEW, PASSED or COMPLETED");
        return;
    }
    if (req_begin(r))
        return;
    cJSON *task = task_for_update(r, task_id, expected);
    if (task == NULL)
        return;
    long long project_id = json_long(task, "project_id");
    cJSON_Delete(task);

    if (db_run("UPDATE tasks SET status = ?, version = version + 1 WHERE id = ? AND version = ?", "sii", status,
               task_id, expected))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }

    log_line("conn#%lu user %lld set task#%lld status=%s -> v%lld",
             r->c->id, req_user(r), task_id, status, expected + 1);
    // Same payload for RES and EVENT, as on design slide 18 (EVENT adds project_id).
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "task_id", (double)task_id);
    cJSON_AddStringToObject(out, "status", status);
    cJSON_AddNumberToObject(out, "version", (double)(expected + 1));
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "task_id", (double)task_id);
    cJSON_AddStringToObject(ev, "status", status);
    cJSON_AddNumberToObject(ev, "version", (double)(expected + 1));
    push_to_project(r, TF_EV_TASK_UPDATED, project_id, ev);
}

void h_get_tasks(Req *r)
{
    long long project_id;
    if (req_long(r, "project_id", 1, &project_id) < 0 || req_begin(r) || require_member(r, project_id) < 0)
        return;
    long long active_sprint = ensure_active_sprint(project_id);
    cJSON *sprints = load_sprints_json(project_id);

    sqlite3_stmt *st = db_prepare("SELECT " TASK_COLUMNS " FROM tasks WHERE project_id = ? ORDER BY id", "i",
                                  project_id);
    cJSON *list = cJSON_CreateArray();
    while (st && sqlite3_step(st) == SQLITE_ROW)
        cJSON_AddItemToArray(list, task_from_row(st));
    sqlite3_finalize(st);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddNumberToObject(out, "active_sprint", (double)active_sprint);
    cJSON_AddItemToObject(out, "sprints", sprints);
    cJSON_AddItemToObject(out, "tasks", list);
    req_ok(r, out);
}

void h_get_task(Req *r)
{
    long long task_id;
    if (req_long(r, "task_id", 1, &task_id) < 0 || req_begin(r))
        return;
    cJSON *task = load_task(r, task_id);
    if (task == NULL)
        return;
    if (require_member(r, json_long(task, "project_id")) < 0)
    {
        cJSON_Delete(task);
        return;
    }

    sqlite3_stmt *fst = db_prepare(
        "SELECT f.id, f.task_id, f.name, f.size_bytes, f.sha256, f.uploader_id, u.username, f.created_at "
        "FROM files f JOIN users u ON u.id = f.uploader_id WHERE f.task_id = ? ORDER BY f.id ASC",
        "i", task_id);
    cJSON *files = cJSON_CreateArray();
    while (fst && sqlite3_step(fst) == SQLITE_ROW)
    {
        cJSON *f = cJSON_CreateObject();
        cJSON_AddNumberToObject(f, "file_id", (double)sqlite3_column_int64(fst, 0));
        cJSON_AddNumberToObject(f, "task_id", (double)sqlite3_column_int64(fst, 1));
        cJSON_AddStringToObject(f, "name", COL_TEXT(fst, 2));
        cJSON_AddNumberToObject(f, "size_bytes", (double)sqlite3_column_int64(fst, 3));
        cJSON_AddStringToObject(f, "hash", COL_TEXT(fst, 4));
        cJSON_AddNumberToObject(f, "uploader_id", (double)sqlite3_column_int64(fst, 5));
        cJSON_AddStringToObject(f, "uploader", COL_TEXT(fst, 6));
        cJSON_AddStringToObject(f, "created_at", COL_TEXT(fst, 7));
        cJSON_AddItemToArray(files, f);
    }
    sqlite3_finalize(fst);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddItemToObject(out, "task", task);
    cJSON_AddItemToObject(out, "files", files);
    req_ok(r, out);
}

// Completes the current active sprint, starts sprint N+1, keeps COMPLETED (Done) issues
// archived in sprint N, and carries all unfinished issues forward to sprint N+1.
void h_complete_sprint(Req *r)
{
    long long project_id;
    if (req_long(r, "project_id", 1, &project_id) < 0 || req_begin(r) || require_member(r, project_id) < 0)
        return;

    long long cur = ensure_active_sprint(project_id);
    long long next = cur + 1;
    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);

    sqlite3_stmt *st = db_prepare(
        "SELECT "
        "  COALESCE(SUM(CASE WHEN status = 'COMPLETED' THEN 1 ELSE 0 END), 0), "
        "  COALESCE(SUM(CASE WHEN status != 'COMPLETED' THEN 1 ELSE 0 END), 0) "
        "FROM tasks WHERE project_id = ? AND sprint_num = ?",
        "ii", project_id, cur);
    long long done_count = 0, carried_count = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        done_count = sqlite3_column_int64(st, 0);
        carried_count = sqlite3_column_int64(st, 1);
    }
    sqlite3_finalize(st);

    char next_name[32];
    snprintf(next_name, sizeof(next_name), "Sprint %lld", next);

    if (db_run("UPDATE sprints SET status = 'COMPLETED', completed_at = ? WHERE project_id = ? AND sprint_num = ?",
               "sii", now, project_id, cur) ||
        db_run("INSERT INTO sprints(project_id, sprint_num, name, status, created_at) VALUES (?, ?, ?, 'ACTIVE', ?)",
               "iiss", project_id, next, next_name, now) ||
        db_run("UPDATE tasks SET sprint_num = ?, version = version + 1 "
               "WHERE project_id = ? AND sprint_num = ? AND status != 'COMPLETED'",
               "iii", next, project_id, cur))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }

    cJSON *sprints = load_sprints_json(project_id);
    log_line("conn#%lu user %lld completed sprint#%lld in project#%lld -> sprint#%lld (done=%lld, carried=%lld)",
             r->c->id, req_user(r), cur, project_id, next, done_count, carried_count);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddNumberToObject(out, "completed_sprint", (double)cur);
    cJSON_AddNumberToObject(out, "active_sprint", (double)next);
    cJSON_AddNumberToObject(out, "completed_count", (double)done_count);
    cJSON_AddNumberToObject(out, "carried_over_count", (double)carried_count);
    cJSON_AddItemToObject(out, "sprints", cJSON_Duplicate(sprints, 1));
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "completed_sprint", (double)cur);
    cJSON_AddNumberToObject(ev, "active_sprint", (double)next);
    cJSON_AddNumberToObject(ev, "completed_count", (double)done_count);
    cJSON_AddNumberToObject(ev, "carried_over_count", (double)carried_count);
    cJSON_AddItemToObject(ev, "sprints", sprints);
    push_to_project(r, TF_EV_SPRINT_COMPLETED, project_id, ev);
}
