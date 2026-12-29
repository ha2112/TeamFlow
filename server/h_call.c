// Call lifecycle and WebRTC signaling (design slides 28, 29, 32, 42, 43).
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"
#include "session.h"
#include "sfu.h"
#include "util.h"

#define MAX_CALLS 64
#define MAX_CALL_PARTS 32

typedef struct
{
    long long project_id;
    long long created_by;
    long long owner_id;
    char sfu_room_id[64];
} CallMeta;

typedef struct
{
    int active;
    long long user_id;
    unsigned long conn_id;
    Conn *conn; // holds a conn_ref while participant is in the call
    char username[4 * TF_USERNAME_MAX + 1];
    char pc_id[48];
    char state[16]; // "CONNECTING" -> "JOINED"
} CallPart;

typedef struct
{
    int active;
    long long call_id;
    long long project_id;
    long long created_by;
    char sfu_room_id[64];
    CallPart parts[MAX_CALL_PARTS];
} ActiveCall;

static ActiveCall calls[MAX_CALLS];
static long long next_pc_seq = 1;
// Lock order: db_lock -> call_mutex. Never hold call_mutex while sending or touching DB.
static pthread_mutex_t call_mutex = PTHREAD_MUTEX_INITIALIZER;

// Loads a call, verifies project membership and ACTIVE status (caller holds DB tx).
// When owner_only != 0, also enforces project owner permission before checking ACTIVE.
static int load_active_call(Req *r, long long call_id, int owner_only, CallMeta *out)
{
    sqlite3_stmt *st = db_prepare(
        "SELECT c.project_id, c.created_by, c.sfu_room_id, c.status, p.owner_id "
        "FROM call_sessions c JOIN projects p ON p.id = c.project_id WHERE c.id = ?",
        "i", call_id);
    memset(out, 0, sizeof(*out));
    char status[16] = "";
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        out->project_id = sqlite3_column_int64(st, 0);
        out->created_by = sqlite3_column_int64(st, 1);
        if (sqlite3_column_type(st, 2) != SQLITE_NULL)
            snprintf(out->sfu_room_id, sizeof(out->sfu_room_id), "%s", COL_TEXT(st, 2));
        snprintf(status, sizeof(status), "%s", COL_TEXT(st, 3));
        out->owner_id = sqlite3_column_int64(st, 4);
    }
    sqlite3_finalize(st);

    if (out->project_id == 0)
        return req_error(r, TF_ERR_NOT_FOUND, "call %lld does not exist", call_id);
    if (require_member(r, out->project_id) < 0)
        return -1;
    if (owner_only && out->owner_id != req_user(r))
        return req_error(r, TF_ERR_PERMISSION_DENIED, "only the project owner can end a call");
    if (strcmp(status, "ACTIVE") != 0)
        return req_error(r, TF_ERR_CALL_NOT_ACTIVE, "call %lld is not active", call_id);
    return 0;
}

static cJSON *build_ice_servers(void)
{
    cJSON *arr = cJSON_CreateArray();
    cJSON *stun = cJSON_CreateObject();
    cJSON_AddStringToObject(stun, "urls", "stun:stun.l.google.com:19302");
    cJSON_AddItemToArray(arr, stun);
    return arr;
}

static ActiveCall *find_call_by_id(long long call_id)
{
    for (int i = 0; i < MAX_CALLS; i++)
        if (calls[i].active && calls[i].call_id == call_id)
            return &calls[i];
    return NULL;
}

static ActiveCall *alloc_call_slot(void)
{
    for (int i = 0; i < MAX_CALLS; i++)
        if (!calls[i].active)
            return &calls[i];
    return NULL;
}

static cJSON *participants_json(const ActiveCall *ac)
{
    cJSON *arr = cJSON_CreateArray();
    if (ac == NULL)
        return arr;
    for (int i = 0; i < MAX_CALL_PARTS; i++)
    {
        if (!ac->parts[i].active)
            continue;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "participant_id", (double)ac->parts[i].user_id);
        cJSON_AddNumberToObject(p, "user_id", (double)ac->parts[i].user_id);
        cJSON_AddStringToObject(p, "username", ac->parts[i].username);
        cJSON_AddStringToObject(p, "pc_id", ac->parts[i].pc_id);
        cJSON_AddStringToObject(p, "state", ac->parts[i].state);
        cJSON_AddItemToArray(arr, p);
    }
    return arr;
}

// Detaches connection c from any active call (called on LOGOUT and socket disconnect).
void call_on_conn_leave(Conn *c)
{
    typedef struct
    {
        long long call_id;
        long long project_id;
        long long user_id;
        char pc_id[48];
        Conn *peers[MAX_CALL_PARTS];
        int npeers;
    } LeftNotice;

    LeftNotice notices[4];
    int nnotices = 0;
    Conn *dropped_refs[4];
    int ndropped = 0;

    pthread_mutex_lock(&call_mutex);
    for (int i = 0; i < MAX_CALLS && nnotices < 4; i++)
    {
        ActiveCall *ac = &calls[i];
        if (!ac->active)
            continue;
        for (int j = 0; j < MAX_CALL_PARTS; j++)
        {
            if (ac->parts[j].active && ac->parts[j].conn_id == c->id)
            {
                LeftNotice *ln = &notices[nnotices++];
                ln->call_id = ac->call_id;
                ln->project_id = ac->project_id;
                ln->user_id = ac->parts[j].user_id;
                snprintf(ln->pc_id, sizeof(ln->pc_id), "%s", ac->parts[j].pc_id);
                ln->npeers = 0;

                dropped_refs[ndropped++] = ac->parts[j].conn;
                memset(&ac->parts[j], 0, sizeof(ac->parts[j]));

                for (int k = 0; k < MAX_CALL_PARTS; k++)
                {
                    if (ac->parts[k].active && ac->parts[k].conn)
                    {
                        conn_ref(ac->parts[k].conn);
                        ln->peers[ln->npeers++] = ac->parts[k].conn;
                    }
                }
                break;
            }
        }
    }
    pthread_mutex_unlock(&call_mutex);

    for (int i = 0; i < ndropped; i++)
        conn_unref(dropped_refs[i]);

    for (int i = 0; i < nnotices; i++)
    {
        LeftNotice *ln = &notices[i];
        log_line("conn#%lu user %lld left call#%lld on disconnect (%s)", c->id, ln->user_id, ln->call_id, ln->pc_id);
        cJSON *ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
        cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_PARTICIPANT_LEFT);
        cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
        cJSON_AddNumberToObject(data, "project_id", (double)ln->project_id);
        cJSON_AddNumberToObject(data, "call_id", (double)ln->call_id);
        cJSON_AddNumberToObject(data, "participant_id", (double)ln->user_id);
        cJSON_AddNumberToObject(data, "user_id", (double)ln->user_id);
        cJSON_AddStringToObject(data, "pc_id", ln->pc_id);
        for (int k = 0; k < ln->npeers; k++)
        {
            conn_send_json(ln->peers[k], ev);
            conn_unref(ln->peers[k]);
        }
        cJSON_Delete(ev);
    }
}

// Detaches user_id from any active call in project_id (called when a member is removed from a project).
void call_remove_user_from_project(long long project_id, long long user_id)
{
    long long call_id = 0;
    char removed_pcs[MAX_CALL_PARTS][48];
    int nremoved = 0;
    Conn *dropped_refs[MAX_CALL_PARTS];
    int ndropped = 0;
    Conn *peers[MAX_CALL_PARTS];
    int npeers = 0;

    pthread_mutex_lock(&call_mutex);
    for (int i = 0; i < MAX_CALLS; i++)
    {
        ActiveCall *ac = &calls[i];
        if (!ac->active || ac->project_id != project_id)
            continue;
        call_id = ac->call_id;
        for (int j = 0; j < MAX_CALL_PARTS; j++)
        {
            if (ac->parts[j].active && ac->parts[j].user_id == user_id)
            {
                snprintf(removed_pcs[nremoved++], sizeof(removed_pcs[0]), "%s", ac->parts[j].pc_id);
                if (ac->parts[j].conn)
                    dropped_refs[ndropped++] = ac->parts[j].conn;
                memset(&ac->parts[j], 0, sizeof(ac->parts[j]));
            }
        }
        if (nremoved > 0)
        {
            for (int k = 0; k < MAX_CALL_PARTS; k++)
            {
                if (ac->parts[k].active && ac->parts[k].conn)
                {
                    conn_ref(ac->parts[k].conn);
                    peers[npeers++] = ac->parts[k].conn;
                }
            }
        }
        break;
    }
    pthread_mutex_unlock(&call_mutex);

    for (int i = 0; i < ndropped; i++)
        conn_unref(dropped_refs[i]);

    for (int i = 0; i < nremoved; i++)
    {
        log_line("user %lld detached from call#%lld on project removal (%s)", user_id, call_id, removed_pcs[i]);
        cJSON *ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
        cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_PARTICIPANT_LEFT);
        cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
        cJSON_AddNumberToObject(data, "project_id", (double)project_id);
        cJSON_AddNumberToObject(data, "call_id", (double)call_id);
        cJSON_AddNumberToObject(data, "participant_id", (double)user_id);
        cJSON_AddNumberToObject(data, "user_id", (double)user_id);
        cJSON_AddStringToObject(data, "pc_id", removed_pcs[i]);
        for (int k = 0; k < npeers; k++)
            conn_send_json(peers[k], ev);
        cJSON_Delete(ev);
    }

    for (int k = 0; k < npeers; k++)
        conn_unref(peers[k]);
}

void h_create_call(Req *r)
{
    long long project_id;
    if (req_long(r, "project_id", 1, &project_id) < 0)
        return;

    // Pre-check replay, membership and existing active call before contacting external SFU.
    if (req_begin(r))
        return;
    if (require_member(r, project_id) < 0)
        return;

    sqlite3_stmt *st = db_prepare("SELECT id FROM call_sessions WHERE project_id = ? AND status = 'ACTIVE' LIMIT 1",
                                  "i", project_id);
    int has_active = (st && sqlite3_step(st) == SQLITE_ROW);
    sqlite3_finalize(st);
    if (has_active)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "project %lld already has an active call", project_id);
        return;
    }

    char room_id[64] = "";
    if (sfu_is_enabled())
    {
        // Release DB lock before external SFU network I/O (slide 28).
        req_abort(r);
        if (sfu_create_room(project_id * 1000 + (long long)(time(NULL) % 1000), room_id) < 0)
        {
            req_error(r, TF_ERR_SFU_UNAVAILABLE, "cannot create room on WebRTC SFU");
            return;
        }
        if (req_begin(r))
        {
            sfu_destroy_room(room_id);
            return;
        }
        if (require_member(r, project_id) < 0)
        {
            sfu_destroy_room(room_id);
            return;
        }
        st = db_prepare("SELECT id FROM call_sessions WHERE project_id = ? AND status = 'ACTIVE' LIMIT 1",
                        "i", project_id);
        has_active = (st && sqlite3_step(st) == SQLITE_ROW);
        sqlite3_finalize(st);
        if (has_active)
        {
            sfu_destroy_room(room_id);
            req_error(r, TF_ERR_INVALID_REQUEST, "project %lld already has an active call", project_id);
            return;
        }
    }
    else
    {
        sfu_create_room(project_id, room_id);
    }

    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    if (db_run("INSERT INTO call_sessions(project_id, created_by, sfu_room_id, status, created_at) "
               "VALUES (?, ?, ?, 'ACTIVE', ?)",
               "iiss", project_id, req_user(r), room_id, now))
    {
        sfu_destroy_room(room_id);
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long call_id = db_last_id();
    char username[4 * TF_USERNAME_MAX + 1];
    lookup_username(req_user(r), username);

    char pc_id[48];
    int stored = 0;
    pthread_mutex_lock(&call_mutex);
    ActiveCall *ac = alloc_call_slot();
    if (ac)
    {
        memset(ac, 0, sizeof(*ac));
        ac->active = 1;
        ac->call_id = call_id;
        ac->project_id = project_id;
        ac->created_by = req_user(r);
        snprintf(ac->sfu_room_id, sizeof(ac->sfu_room_id), "%s", room_id);
        snprintf(pc_id, sizeof(pc_id), "pc-%lld-%lld", call_id, next_pc_seq++);
        ac->parts[0].active = 1;
        ac->parts[0].user_id = req_user(r);
        ac->parts[0].conn_id = r->c->id;
        ac->parts[0].conn = r->c;
        conn_ref(r->c);
        snprintf(ac->parts[0].username, sizeof(ac->parts[0].username), "%s", username);
        snprintf(ac->parts[0].pc_id, sizeof(ac->parts[0].pc_id), "%s", pc_id);
        snprintf(ac->parts[0].state, sizeof(ac->parts[0].state), "CONNECTING");
        stored = 1;
    }
    pthread_mutex_unlock(&call_mutex);

    if (!stored)
    {
        sfu_destroy_room(room_id);
        req_error(r, TF_ERR_BUSY, "too many active calls");
        return;
    }

    log_line("conn#%lu user %lld created call#%lld in project#%lld (room=%s, pc=%s)",
             r->c->id, req_user(r), call_id, project_id, room_id, pc_id);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "call_id", (double)call_id);
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    cJSON_AddStringToObject(out, "sfu_room_id", room_id);
    cJSON_AddStringToObject(out, "pc_id", pc_id);
    cJSON_AddItemToObject(out, "ice_servers", build_ice_servers());
    cJSON_AddStringToObject(out, "negotiation_role", "offerer");
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "call_id", (double)call_id);
    cJSON_AddNumberToObject(ev, "created_by", (double)req_user(r));
    cJSON_AddStringToObject(ev, "sfu_room_id", room_id);
    push_to_project(r, TF_EV_CALL_STARTED, project_id, ev);
}

void h_join_call(Req *r)
{
    long long call_id;
    CallMeta meta;
    if (req_long(r, "call_id", 1, &call_id) < 0 || req_begin(r) ||
        load_active_call(r, call_id, 0, &meta) < 0)
        return;

    char username[4 * TF_USERNAME_MAX + 1];
    lookup_username(req_user(r), username);

    char pc_id[48] = "";
    int already_in = 0, full = 0, existing_count = 0;
    cJSON *part_list = NULL;

    pthread_mutex_lock(&call_mutex);
    ActiveCall *ac = find_call_by_id(call_id);
    if (ac == NULL)
    {
        ac = alloc_call_slot();
        if (ac)
        {
            memset(ac, 0, sizeof(*ac));
            ac->active = 1;
            ac->call_id = call_id;
            ac->project_id = meta.project_id;
            ac->created_by = meta.created_by;
            snprintf(ac->sfu_room_id, sizeof(ac->sfu_room_id), "%s", meta.sfu_room_id);
        }
    }
    if (ac == NULL)
    {
        full = 1;
    }
    else
    {
        int free_idx = -1;
        for (int i = 0; i < MAX_CALL_PARTS; i++)
        {
            if (ac->parts[i].active)
            {
                existing_count++;
                if (ac->parts[i].conn_id == r->c->id)
                    already_in = 1;
            }
            else if (free_idx < 0)
                free_idx = i;
        }
        if (!already_in && free_idx >= 0)
        {
            snprintf(pc_id, sizeof(pc_id), "pc-%lld-%lld", call_id, next_pc_seq++);
            ac->parts[free_idx].active = 1;
            ac->parts[free_idx].user_id = req_user(r);
            ac->parts[free_idx].conn_id = r->c->id;
            ac->parts[free_idx].conn = r->c;
            conn_ref(r->c);
            snprintf(ac->parts[free_idx].username, sizeof(ac->parts[free_idx].username), "%s", username);
            snprintf(ac->parts[free_idx].pc_id, sizeof(ac->parts[free_idx].pc_id), "%s", pc_id);
            snprintf(ac->parts[free_idx].state, sizeof(ac->parts[free_idx].state), "CONNECTING");
            part_list = participants_json(ac);
        }
        else if (!already_in)
            full = 1;
    }
    pthread_mutex_unlock(&call_mutex);

    if (already_in)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "this connection is already in call %lld", call_id);
        return;
    }
    if (full)
    {
        req_error(r, TF_ERR_BUSY, "call %lld is full", call_id);
        return;
    }

    log_line("conn#%lu user %lld joined call#%lld (%s)", r->c->id, req_user(r), call_id, pc_id);
    const char *role = sfu_is_enabled() ? "offerer" : (existing_count == 0 ? "offerer" : "answerer");
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "call_id", (double)call_id);
    cJSON_AddNumberToObject(out, "project_id", (double)meta.project_id);
    cJSON_AddStringToObject(out, "sfu_room_id", meta.sfu_room_id);
    cJSON_AddStringToObject(out, "pc_id", pc_id);
    cJSON_AddItemToObject(out, "ice_servers", build_ice_servers());
    cJSON_AddStringToObject(out, "negotiation_role", role);
    cJSON_AddItemToObject(out, "participants", part_list);
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)meta.project_id);
    cJSON_AddNumberToObject(ev, "call_id", (double)call_id);
    cJSON_AddNumberToObject(ev, "participant_id", (double)req_user(r));
    cJSON_AddNumberToObject(ev, "user_id", (double)req_user(r));
    cJSON_AddStringToObject(ev, "username", username);
    cJSON_AddStringToObject(ev, "pc_id", pc_id);
    cJSON_AddStringToObject(ev, "state", "CONNECTING");
    push_to_project(r, TF_EV_PARTICIPANT_JOINED, meta.project_id, ev);
}

void h_leave_call(Req *r)
{
    long long call_id;
    CallMeta meta;
    if (req_long(r, "call_id", 1, &call_id) < 0 || req_begin(r) ||
        load_active_call(r, call_id, 0, &meta) < 0)
        return;

    int found = 0;
    char pc_id[48] = "";
    Conn *old_ref = NULL;

    pthread_mutex_lock(&call_mutex);
    ActiveCall *ac = find_call_by_id(call_id);
    if (ac)
    {
        for (int i = 0; i < MAX_CALL_PARTS; i++)
        {
            if (ac->parts[i].active && ac->parts[i].conn_id == r->c->id)
            {
                snprintf(pc_id, sizeof(pc_id), "%s", ac->parts[i].pc_id);
                old_ref = ac->parts[i].conn;
                memset(&ac->parts[i], 0, sizeof(ac->parts[i]));
                found = 1;
                break;
            }
        }
    }
    pthread_mutex_unlock(&call_mutex);

    if (old_ref)
        conn_unref(old_ref);
    if (!found)
    {
        req_error(r, TF_ERR_PERMISSION_DENIED, "not a participant in call %lld", call_id);
        return;
    }

    log_line("conn#%lu user %lld left call#%lld (%s)", r->c->id, req_user(r), call_id, pc_id);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "call_id", (double)call_id);
    cJSON_AddStringToObject(out, "status", "LEFT");
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)meta.project_id);
    cJSON_AddNumberToObject(ev, "call_id", (double)call_id);
    cJSON_AddNumberToObject(ev, "participant_id", (double)req_user(r));
    cJSON_AddNumberToObject(ev, "user_id", (double)req_user(r));
    cJSON_AddStringToObject(ev, "pc_id", pc_id);
    push_to_project(r, TF_EV_PARTICIPANT_LEFT, meta.project_id, ev);
}

void h_end_call(Req *r)
{
    long long call_id;
    CallMeta meta;
    if (req_long(r, "call_id", 1, &call_id) < 0 || req_begin(r) ||
        load_active_call(r, call_id, 1, &meta) < 0)
        return;

    if (db_run("UPDATE call_sessions SET status = 'ENDED' WHERE id = ?", "i", call_id))
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }

    Conn *dropped[MAX_CALL_PARTS];
    int ndropped = 0;
    pthread_mutex_lock(&call_mutex);
    ActiveCall *ac = find_call_by_id(call_id);
    if (ac)
    {
        for (int i = 0; i < MAX_CALL_PARTS; i++)
            if (ac->parts[i].active && ac->parts[i].conn)
                dropped[ndropped++] = ac->parts[i].conn;
        memset(ac, 0, sizeof(*ac));
    }
    pthread_mutex_unlock(&call_mutex);

    for (int i = 0; i < ndropped; i++)
        conn_unref(dropped[i]);

    log_line("conn#%lu user %lld ended call#%lld", r->c->id, req_user(r), call_id);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "call_id", (double)call_id);
    cJSON_AddStringToObject(out, "status", "ENDED");
    req_ok(r, out);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)meta.project_id);
    cJSON_AddNumberToObject(ev, "call_id", (double)call_id);
    cJSON_AddNumberToObject(ev, "ended_by", (double)req_user(r));
    push_to_project(r, TF_EV_CALL_ENDED, meta.project_id, ev);

    if (sfu_is_enabled())
    {
        req_end(r); // release DB lock before external SFU HTTP destroy
        sfu_destroy_room(meta.sfu_room_id);
    }
}

void h_get_active_call(Req *r)
{
    long long project_id;
    if (req_long(r, "project_id", 1, &project_id) < 0 || req_begin(r) || require_member(r, project_id) < 0)
        return;

    sqlite3_stmt *st = db_prepare(
        "SELECT id, created_by, sfu_room_id, status, created_at "
        "FROM call_sessions WHERE project_id = ? AND status = 'ACTIVE' ORDER BY id DESC LIMIT 1",
        "i", project_id);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "project_id", (double)project_id);
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        long long call_id = sqlite3_column_int64(st, 0);
        cJSON *call = cJSON_CreateObject();
        cJSON_AddNumberToObject(call, "call_id", (double)call_id);
        cJSON_AddNumberToObject(call, "project_id", (double)project_id);
        cJSON_AddNumberToObject(call, "created_by", (double)sqlite3_column_int64(st, 1));
        if (sqlite3_column_type(st, 2) == SQLITE_NULL)
            cJSON_AddNullToObject(call, "sfu_room_id");
        else
            cJSON_AddStringToObject(call, "sfu_room_id", COL_TEXT(st, 2));
        cJSON_AddStringToObject(call, "status", COL_TEXT(st, 3));
        cJSON_AddStringToObject(call, "created_at", COL_TEXT(st, 4));

        pthread_mutex_lock(&call_mutex);
        cJSON_AddItemToObject(call, "participants", participants_json(find_call_by_id(call_id)));
        pthread_mutex_unlock(&call_mutex);

        cJSON_AddItemToObject(out, "call", call);
    }
    else
    {
        cJSON_AddNullToObject(out, "call");
    }
    sqlite3_finalize(st);
    req_ok(r, out);
}

// ---- WebRTC signaling (design slides 29, 32, 43) ----------------------------

// Validates call/pc_id ownership and collects target participant connections (with conn_ref).
// Returns 0 on success, -1 after setting CALL_NOT_ACTIVE / INVALID_SIGNAL.
static int collect_signal_targets(Req *r, long long call_id, const char *pc_id, const char *target_pc_id,
                                  Conn *targets[MAX_CALL_PARTS], int *ntargets)
{
    *ntargets = 0;
    CallMeta meta;
    if (req_begin(r))
        return -1;
    int ok = (load_active_call(r, call_id, 0, &meta) == 0);
    req_end(r); // release db_lock before signaling
    if (!ok)
        return -1;

    int sender_valid = 0;
    int target_found = (target_pc_id == NULL);
    pthread_mutex_lock(&call_mutex);
    ActiveCall *ac = find_call_by_id(call_id);
    if (ac)
    {
        for (int i = 0; i < MAX_CALL_PARTS; i++)
        {
            if (ac->parts[i].active && ac->parts[i].conn_id == r->c->id &&
                strcmp(ac->parts[i].pc_id, pc_id) == 0)
            {
                sender_valid = 1;
                snprintf(ac->parts[i].state, sizeof(ac->parts[i].state), "JOINED");
                break;
            }
        }
        if (sender_valid)
        {
            for (int i = 0; i < MAX_CALL_PARTS; i++)
            {
                if (!ac->parts[i].active || ac->parts[i].conn_id == r->c->id || ac->parts[i].conn == NULL)
                    continue;
                if (target_pc_id && strcmp(ac->parts[i].pc_id, target_pc_id) != 0)
                    continue;
                if (target_pc_id)
                    target_found = 1;
                conn_ref(ac->parts[i].conn);
                targets[(*ntargets)++] = ac->parts[i].conn;
            }
        }
    }
    pthread_mutex_unlock(&call_mutex);

    if (!sender_valid)
    {
        req_error(r, TF_ERR_INVALID_SIGNAL, "pc_id %s is not bound to this call participant", pc_id);
        return -1;
    }
    if (!target_found)
    {
        for (int i = 0; i < *ntargets; i++)
            conn_unref(targets[i]);
        *ntargets = 0;
        req_error(r, TF_ERR_INVALID_SIGNAL, "target_pc_id %s is not in call %lld", target_pc_id, call_id);
        return -1;
    }
    return 0;
}

void h_rtc_description(Req *r)
{
    long long call_id;
    const char *pc_id, *negotiation_id, *target_pc_id = NULL;
    if (req_long(r, "call_id", 1, &call_id) < 0 ||
        req_string(r, "pc_id", 1, 64, 1, &pc_id) < 0 ||
        req_string(r, "negotiation_id", 1, 64, 1, &negotiation_id) < 0 ||
        req_string(r, "target_pc_id", 1, 64, 0, &target_pc_id) < 0)
        return;

    const cJSON *desc = cJSON_GetObjectItemCaseSensitive(r->data, "description");
    const cJSON *dtype = cJSON_GetObjectItemCaseSensitive(desc, "type");
    const cJSON *dsdp = cJSON_GetObjectItemCaseSensitive(desc, "sdp");
    if (!cJSON_IsObject(desc) || !cJSON_IsString(dtype) || !cJSON_IsString(dsdp) || dsdp->valuestring[0] == '\0' ||
        (strcmp(dtype->valuestring, "offer") != 0 && strcmp(dtype->valuestring, "answer") != 0))
    {
        req_error(r, TF_ERR_INVALID_SIGNAL, "description must have type offer|answer and non-empty sdp");
        return;
    }

    Conn *targets[MAX_CALL_PARTS];
    int ntargets = 0;
    if (collect_signal_targets(r, call_id, pc_id, target_pc_id, targets, &ntargets) < 0)
        return;

    // Slide 29: RES OK first (accepted for processing), then remote description arrives as EVENT.
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddBoolToObject(ack, "accepted", 1);
    req_send_ok_now(r, ack);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
    cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_RTC_DESCRIPTION);
    cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
    cJSON_AddNumberToObject(data, "call_id", (double)call_id);
    cJSON_AddNumberToObject(data, "from_user_id", (double)req_user(r));
    cJSON_AddStringToObject(data, "pc_id", pc_id);
    cJSON_AddStringToObject(data, "negotiation_id", negotiation_id);
    cJSON_AddItemToObject(data, "description", cJSON_Duplicate(desc, 1));

    for (int i = 0; i < ntargets; i++)
    {
        conn_send_json(targets[i], ev);
        conn_unref(targets[i]);
    }
    cJSON_Delete(ev);
}

void h_ice_candidate(Req *r)
{
    long long call_id;
    const char *pc_id, *negotiation_id, *target_pc_id = NULL;
    if (req_long(r, "call_id", 1, &call_id) < 0 ||
        req_string(r, "pc_id", 1, 64, 1, &pc_id) < 0 ||
        req_string(r, "negotiation_id", 1, 64, 1, &negotiation_id) < 0 ||
        req_string(r, "target_pc_id", 1, 64, 0, &target_pc_id) < 0)
        return;

    const cJSON *cand = cJSON_GetObjectItemCaseSensitive(r->data, "candidate");
    if (cand == NULL || (!cJSON_IsNull(cand) && !cJSON_IsObject(cand)))
    {
        req_error(r, TF_ERR_INVALID_SIGNAL, "candidate must be an object or null");
        return;
    }
    if (cJSON_IsObject(cand))
    {
        const cJSON *cs = cJSON_GetObjectItemCaseSensitive(cand, "candidate");
        if (!cJSON_IsString(cs))
        {
            req_error(r, TF_ERR_INVALID_SIGNAL, "candidate.candidate must be a string");
            return;
        }
    }

    Conn *targets[MAX_CALL_PARTS];
    int ntargets = 0;
    if (collect_signal_targets(r, call_id, pc_id, target_pc_id, targets, &ntargets) < 0)
        return;

    cJSON *ack = cJSON_CreateObject();
    cJSON_AddBoolToObject(ack, "accepted", 1);
    req_send_ok_now(r, ack);

    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
    cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_ICE_CANDIDATE);
    cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
    cJSON_AddNumberToObject(data, "call_id", (double)call_id);
    cJSON_AddNumberToObject(data, "from_user_id", (double)req_user(r));
    cJSON_AddStringToObject(data, "pc_id", pc_id);
    cJSON_AddStringToObject(data, "negotiation_id", negotiation_id);
    cJSON_AddItemToObject(data, "candidate", cJSON_Duplicate(cand, 1));

    for (int i = 0; i < ntargets; i++)
    {
        conn_send_json(targets[i], ev);
        conn_unref(targets[i]);
    }
    cJSON_Delete(ev);
}
