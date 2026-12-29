#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"

int require_member(Req *r, long long project_id)
{
    sqlite3_stmt *st = db_prepare("SELECT (SELECT COUNT(*) FROM projects WHERE id = ?), "
                                  "(SELECT COUNT(*) FROM memberships WHERE project_id = ? AND user_id = ?)",
                                  "iii", project_id, project_id, req_user(r));
    if (st == NULL || sqlite3_step(st) != SQLITE_ROW)
    {
        sqlite3_finalize(st);
        return req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
    }
    int exists = sqlite3_column_int(st, 0), member = sqlite3_column_int(st, 1);
    sqlite3_finalize(st);
    if (!exists)
        return req_error(r, TF_ERR_NOT_FOUND, "project %lld does not exist", project_id);
    if (!member)
        return req_error(r, TF_ERR_PERMISSION_DENIED, "not a member of project %lld", project_id);
    return 0;
}

int project_member_ids(long long project_id, long long **ids)
{
    sqlite3_stmt *st = db_prepare("SELECT user_id FROM memberships WHERE project_id = ?", "i", project_id);
    int n = 0, cap = 8;
    *ids = malloc((size_t)cap * sizeof(long long));
    while (st && sqlite3_step(st) == SQLITE_ROW)
    {
        if (n == cap)
            *ids = realloc(*ids, (size_t)(cap *= 2) * sizeof(long long));
        (*ids)[n++] = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);
    return n;
}

void push_to_project(Req *r, const char *type, long long project_id, cJSON *data)
{
    long long *members;
    int n = project_member_ids(project_id, &members);
    req_push(r, type, data, members, n);
    free(members);
}
void lookup_username(long long user_id, char out[4 * TF_USERNAME_MAX + 1])
{
    out[0] = '\0';
    sqlite3_stmt *st = db_prepare("SELECT username FROM users WHERE id = ?", "i", user_id);
    if (st && sqlite3_step(st) == SQLITE_ROW)
        snprintf(out, 4 * TF_USERNAME_MAX + 1, "%s", COL_TEXT(st, 0));
    sqlite3_finalize(st);
}

long long task_project_id(Req *r, long long task_id)
{
    sqlite3_stmt *st = db_prepare("SELECT project_id FROM tasks WHERE id = ?", "i", task_id);
    long long project_id = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
        project_id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (project_id == 0)
        req_error(r, TF_ERR_NOT_FOUND, "task %lld does not exist", task_id);
    return project_id;
}

void h_list_projects(Req *r)
{
    if (req_begin(r))
        return;
    sqlite3_stmt *st = db_prepare("SELECT p.id, p.name, p.owner_id, m.member_role, p.created_at FROM projects p "
                                  "JOIN memberships m ON m.project_id = p.id WHERE m.user_id = ? ORDER BY p.id",
                                  "i", req_user(r));
    cJSON *list = cJSON_CreateArray();
    while (st && sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "project_id", (double)sqlite3_column_int64(st, 0));
        cJSON_AddStringToObject(p, "name", COL_TEXT(st, 1));
        cJSON_AddNumberToObject(p, "owner_id", (double)sqlite3_column_int64(st, 2));
        cJSON_AddStringToObject(p, "member_role", COL_TEXT(st, 3));
        cJSON_AddStringToObject(p, "created_at", COL_TEXT(st, 4));
        cJSON_AddItemToArray(list, p);
    }
    sqlite3_finalize(st);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddItemToObject(out, "projects", list);
    req_ok(r, out);
}

void h_get_project(Req *r)
{
    long long project_id;
    if (req_long(r, "project_id", 1, &project_id) < 0 || req_begin(r) || require_member(r, project_id) < 0)
        return;
    sqlite3_stmt *st = db_prepare("SELECT name, owner_id, created_at FROM projects WHERE id = ?", "i", project_id);
    if (st == NULL || sqlite3_step(st) != SQLITE_ROW)
    {
        sqlite3_finalize(st);
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    cJSON *p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "project_id", (double)project_id);
    cJSON_AddStringToObject(p, "name", COL_TEXT(st, 0));
    cJSON_AddNumberToObject(p, "owner_id", (double)sqlite3_column_int64(st, 1));
    cJSON_AddStringToObject(p, "created_at", COL_TEXT(st, 2));
    sqlite3_finalize(st);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddItemToObject(out, "project", p);
    req_ok(r, out);
}

void h_get_project_members(Req *r)
{
    long long project_id;
    if (req_long(r, "project_id", 1, &project_id) < 0 || req_begin(r) || require_member(r, project_id) < 0)
        return;
    sqlite3_stmt *st = db_prepare("SELECT u.id, u.username, m.member_role FROM memberships m "
                                  "JOIN users u ON u.id = m.user_id WHERE m.project_id = ? ORDER BY u.id",
                                  "i", project_id);
    cJSON *list = cJSON_CreateArray();
    while (st && sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddNumberToObject(m, "user_id", (double)sqlite3_column_int64(st, 0));
        cJSON_AddStringToObject(m, "username", COL_TEXT(st, 1));
        cJSON_AddStringToObject(m, "member_role", COL_TEXT(st, 2));
        cJSON_AddItemToArray(list, m);
    }
    sqlite3_finalize(st);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddItemToObject(out, "members", list);
    req_ok(r, out);
}

// Saves the project and the owner's membership together (design slide 37).
void h_create_project(Req *r)
{
    const char *name;
    if (req_string(r, "name", 1, TF_PROJECT_NAME_MAX, 1, &name) < 0 || req_begin(r))
        return;
    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    if (db_run("INSERT INTO projects(name, owner_id, created_at) VALUES (?, ?, ?)", "sis", name, req_user(r), now))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long project_id = db_last_id();
    if (db_run("INSERT INTO memberships VALUES (?, ?, 'OWNER')", "ii", req_user(r), project_id) ||
        db_run("INSERT INTO sprints(project_id, sprint_num, name, status, created_at) VALUES (?, 1, 'Sprint 1', 'ACTIVE', ?)",
               "is", project_id, now))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    log_line("conn#%lu user %lld created project#%lld", r->c->id, req_user(r), project_id);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    req_ok(r, out);
}

void h_invite_member(Req *r)
{
    long long project_id, invitee = 0;
    const char *invitee_username = NULL;
    if (req_long(r, "project_id", 1, &project_id) < 0)
        return;
    int has_uid = req_long(r, "user_id", 0, &invitee);
    if (has_uid < 0)
        return;
    int has_uname = req_string(r, "username", 1, TF_USERNAME_MAX, 0, &invitee_username);
    if (has_uname < 0)
        return;
    if (!has_uid && !has_uname)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "username or user_id is required");
        return;
    }
    if (req_begin(r))
        return;

    // Only the owner invites (design slide 22).
    sqlite3_stmt *st = db_prepare("SELECT owner_id, name FROM projects WHERE id = ?", "i", project_id);
    if (st == NULL || sqlite3_step(st) != SQLITE_ROW)
    {
        sqlite3_finalize(st);
        req_error(r, TF_ERR_NOT_FOUND, "project %lld does not exist", project_id);
        return;
    }
    long long owner = sqlite3_column_int64(st, 0);
    char project_name[4 * TF_PROJECT_NAME_MAX + 1];
    strncpy(project_name, COL_TEXT(st, 1), sizeof(project_name) - 1);
    project_name[sizeof(project_name) - 1] = '\0';
    sqlite3_finalize(st);
    if (owner != req_user(r))
    {
        req_error(r, TF_ERR_PERMISSION_DENIED, "only the project owner can invite");
        return;
    }

    if (!has_uid)
    {
        st = db_prepare("SELECT id FROM users WHERE username = ?", "s", invitee_username);
        if (st && sqlite3_step(st) == SQLITE_ROW)
            invitee = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
        if (invitee == 0)
        {
            req_error(r, TF_ERR_NOT_FOUND, "user '%s' does not exist", invitee_username);
            return;
        }
    }

    // ASSUMPTION: members and users with a pending invitation cannot be invited again.
    st = db_prepare("SELECT (SELECT COUNT(*) FROM users WHERE id = ?), "
                    "(SELECT COUNT(*) FROM memberships WHERE project_id = ? AND user_id = ?), "
                    "(SELECT COUNT(*) FROM invitations WHERE project_id = ? AND invitee_id = ? AND status = 'PENDING')",
                    "iiiii", invitee, project_id, invitee, project_id, invitee);
    int exists = 0, member = 0, pending = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        exists = sqlite3_column_int(st, 0);
        member = sqlite3_column_int(st, 1);
        pending = sqlite3_column_int(st, 2);
    }
    sqlite3_finalize(st);
    if (!exists)
    {
        req_error(r, TF_ERR_NOT_FOUND, "user %lld does not exist", invitee);
        return;
    }
    if (member || pending)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, member ? "user is already a member" : "user already has a pending invitation");
        return;
    }

    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    if (db_run("INSERT INTO invitations(project_id, inviter_id, invitee_id, status, created_at) "
               "VALUES (?, ?, ?, 'PENDING', ?)", "iiis", project_id, req_user(r), invitee, now))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long invitation_id = db_last_id();
    log_line("conn#%lu user %lld invited user %lld to project#%lld (invite#%lld)",
             r->c->id, req_user(r), invitee, project_id, invitation_id);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "invitation_id", (double)invitation_id);
    cJSON_AddStringToObject(out, "status", TF_INVITE_PENDING);
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "invitation_id", (double)invitation_id);
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddStringToObject(ev, "project_name", project_name);
    cJSON_AddNumberToObject(ev, "inviter_id", (double)req_user(r));
    cJSON_AddStringToObject(ev, "status", TF_INVITE_PENDING);
    req_push(r, TF_EV_INVITATION_CREATED, ev, &invitee, 1);
}

void h_list_invitations(Req *r)
{
    const char *status = NULL;
    if (req_string(r, "status", 1, 16, 0, &status) < 0)
        return;
    if (status && strcmp(status, TF_INVITE_PENDING) && strcmp(status, TF_INVITE_ACCEPTED) &&
        strcmp(status, TF_INVITE_DECLINED))
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "status must be PENDING, ACCEPTED or DECLINED");
        return;
    }
    if (req_begin(r))
        return;
    sqlite3_stmt *st = db_prepare("SELECT i.id, i.project_id, p.name, i.inviter_id, u.username, i.status, i.created_at "
                                  "FROM invitations i JOIN projects p ON p.id = i.project_id "
                                  "JOIN users u ON u.id = i.inviter_id "
                                  "WHERE i.invitee_id = ? AND (? IS NULL OR i.status = ?) ORDER BY i.id",
                                  "iss", req_user(r), status, status);
    cJSON *list = cJSON_CreateArray();
    while (st && sqlite3_step(st) == SQLITE_ROW)
    {
        cJSON *i = cJSON_CreateObject();
        cJSON_AddNumberToObject(i, "invitation_id", (double)sqlite3_column_int64(st, 0));
        cJSON_AddNumberToObject(i, "project_id", (double)sqlite3_column_int64(st, 1));
        cJSON_AddStringToObject(i, "project_name", COL_TEXT(st, 2));
        cJSON_AddNumberToObject(i, "inviter_id", (double)sqlite3_column_int64(st, 3));
        cJSON_AddStringToObject(i, "inviter", COL_TEXT(st, 4));
        cJSON_AddStringToObject(i, "status", COL_TEXT(st, 5));
        cJSON_AddStringToObject(i, "created_at", COL_TEXT(st, 6));
        cJSON_AddItemToArray(list, i);
    }
    sqlite3_finalize(st);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddItemToObject(out, "invitations", list);
    req_ok(r, out);
}

// Accepting and creating the membership happen in one transaction (design slide 22).
void h_respond_invite(Req *r)
{
    long long invitation_id;
    const cJSON *accept = cJSON_GetObjectItemCaseSensitive(r->data, "accept");
    if (req_long(r, "invitation_id", 1, &invitation_id) < 0)
        return;
    if (!cJSON_IsBool(accept))
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "accept must be true or false");
        return;
    }
    if (req_begin(r))
        return;

    sqlite3_stmt *st = db_prepare("SELECT project_id, invitee_id, status FROM invitations WHERE id = ?", "i",
                                  invitation_id);
    long long project_id = 0, invitee = 0;
    int pending = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        project_id = sqlite3_column_int64(st, 0);
        invitee = sqlite3_column_int64(st, 1);
        pending = strcmp(COL_TEXT(st, 2), TF_INVITE_PENDING) == 0;
    }
    sqlite3_finalize(st);
    // Someone else's invitation looks the same as a missing one: nothing is disclosed.
    if (invitee == 0 || invitee != req_user(r))
    {
        req_error(r, TF_ERR_NOT_FOUND, "invitation %lld does not exist", invitation_id);
        return;
    }
    if (!pending)
    {
        req_error(r, TF_ERR_INVITATION_NOT_PENDING, "invitation was already answered");
        return;
    }

    int accepted = cJSON_IsTrue(accept);
    const char *status = accepted ? TF_INVITE_ACCEPTED : TF_INVITE_DECLINED;
    if (db_run("UPDATE invitations SET status = ? WHERE id = ?", "si", status, invitation_id) ||
        (accepted && db_run("INSERT INTO memberships VALUES (?, ?, 'MEMBER')", "ii", invitee, project_id)))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }

    log_line("conn#%lu user %lld %s invite#%lld for project#%lld",
             r->c->id, invitee, status, invitation_id, project_id);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddStringToObject(out, "status", status);
    req_ok(r, out);

    if (accepted)
    {
        long long *members;
        int n = project_member_ids(project_id, &members);
        cJSON *ev = cJSON_CreateObject();
        cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
        cJSON_AddNumberToObject(ev, "user_id", (double)invitee);
        req_push(r, TF_EV_MEMBER_JOINED, ev, members, n);
        free(members);
    }
}

void h_remove_member(Req *r)
{
    long long project_id, target_id = 0;
    const char *target_username = NULL;
    if (req_long(r, "project_id", 1, &project_id) < 0)
        return;
    int has_uid = req_long(r, "user_id", 0, &target_id);
    if (has_uid < 0)
        return;
    int has_uname = req_string(r, "username", 1, TF_USERNAME_MAX, 0, &target_username);
    if (has_uname < 0)
        return;
    if (!has_uid && !has_uname)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "user_id or username is required");
        return;
    }
    if (req_begin(r))
        return;

    // Only the project owner can remove members.
    sqlite3_stmt *st = db_prepare("SELECT owner_id FROM projects WHERE id = ?", "i", project_id);
    if (st == NULL || sqlite3_step(st) != SQLITE_ROW)
    {
        sqlite3_finalize(st);
        req_error(r, TF_ERR_NOT_FOUND, "project %lld does not exist", project_id);
        return;
    }
    long long owner = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (owner != req_user(r))
    {
        req_error(r, TF_ERR_PERMISSION_DENIED, "only the project owner can remove members");
        return;
    }

    if (!has_uid)
    {
        st = db_prepare("SELECT id FROM users WHERE username = ?", "s", target_username);
        if (st && sqlite3_step(st) == SQLITE_ROW)
            target_id = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
        if (target_id == 0)
        {
            req_error(r, TF_ERR_NOT_FOUND, "user '%s' does not exist", target_username);
            return;
        }
    }

    if (target_id == owner)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "cannot remove the project owner");
        return;
    }

    char removed_username[4 * TF_USERNAME_MAX + 1] = "";
    st = db_prepare("SELECT u.username FROM memberships m JOIN users u ON u.id = m.user_id "
                    "WHERE m.project_id = ? AND m.user_id = ?",
                    "ii", project_id, target_id);
    int is_member = 0;
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        is_member = 1;
        snprintf(removed_username, sizeof(removed_username), "%s", COL_TEXT(st, 0));
    }
    sqlite3_finalize(st);
    if (!is_member)
    {
        req_error(r, TF_ERR_NOT_FOUND, "user %lld is not a member of project %lld", target_id, project_id);
        return;
    }

    // Snapshot recipients before deletion so both remaining members and the removed user receive MEMBER_REMOVED.
    long long *recipients = NULL;
    int nrecipients = project_member_ids(project_id, &recipients);

    // Unassign tasks first to satisfy FOREIGN KEY (assignee_id, project_id) -> memberships.
    long long unassigned_tasks = 0;
    st = db_prepare("SELECT COUNT(*) FROM tasks WHERE project_id = ? AND assignee_id = ?",
                    "ii", project_id, target_id);
    if (st && sqlite3_step(st) == SQLITE_ROW)
        unassigned_tasks = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);

    if ((unassigned_tasks > 0 &&
         db_run("UPDATE tasks SET assignee_id = NULL, version = version + 1 "
                "WHERE project_id = ? AND assignee_id = ?",
                "ii", project_id, target_id)) ||
        db_run("DELETE FROM memberships WHERE project_id = ? AND user_id = ?", "ii", project_id, target_id))
    {
        free(recipients);
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }

    // Commit before revoking transfers, detaching calls, and pushing events.
    req_end(r);
    if (r->err_code)
    {
        free(recipients);
        return;
    }

    file_revoke_project_user(project_id, target_id);
    call_remove_user_from_project(project_id, target_id);

    log_line("conn#%lu owner %lld removed user %lld (%s) from project#%lld (unassigned_tasks=%lld)",
             r->c->id, req_user(r), target_id, removed_username, project_id, unassigned_tasks);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddNumberToObject(out, "user_id", (double)target_id);
    cJSON_AddStringToObject(out, "username", removed_username);
    cJSON_AddNumberToObject(out, "unassigned_tasks", (double)unassigned_tasks);
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "user_id", (double)target_id);
    cJSON_AddStringToObject(ev, "username", removed_username);
    cJSON_AddNumberToObject(ev, "removed_by", (double)req_user(r));
    cJSON_AddNumberToObject(ev, "unassigned_tasks", (double)unassigned_tasks);
    req_push(r, TF_EV_MEMBER_REMOVED, ev, recipients, nrecipients);
    free(recipients);
}
