#include "render.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "conn.h"
#include "gantt.h"
#include "protocol.h"
#include "transfer.h"

#define MAX_SEEN_IDS 1024

typedef struct
{
    long long ids[MAX_SEEN_IDS];
    int count;
    int next;
} SeenSet;

static SeenSet seen_messages, seen_dms, seen_comments;
static pthread_mutex_t seen_mutex = PTHREAD_MUTEX_INITIALIZER;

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

static void record_ids(SeenSet *set, const cJSON *arr, const char *id_key,
                       void (*track_fn)(long long, long long), long long scope_id)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, arr)
    {
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(item, id_key);
        if (cJSON_IsNumber(jid))
        {
            long long id = (long long)jid->valuedouble;
            seen_mark(set, id);
            if (track_fn)
                track_fn(scope_id, id);
        }
    }
}

static void handle_res_ok(const PendingReq *pr, long long rid, const cJSON *d)
{
    int is_snapshot = (strcmp(pr->type, TF_REQ_GET_TASKS) == 0);
    int gantt_affected = gantt_update_from_json(d, is_snapshot);

    if (strcmp(pr->type, TF_REQ_LOGIN) == 0 && pr->login_user[0])
        client_session_set_login(pr->login_user, pr->login_pass);
    else if (strcmp(pr->type, TF_REQ_LOGOUT) == 0)
        client_session_clear_login();
    else if (strcmp(pr->type, TF_REQ_LIST_PROJECTS) == 0)
    {
        const cJSON *p;
        cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(d, "projects"))
        {
            const cJSON *jp = cJSON_GetObjectItemCaseSensitive(p, "project_id");
            if (cJSON_IsNumber(jp))
                client_track_project((long long)jp->valuedouble, 0);
        }
    }
    else if (strcmp(pr->type, TF_REQ_CREATE_PROJECT) == 0 ||
             strcmp(pr->type, TF_REQ_RESPOND_INVITE) == 0 ||
             strcmp(pr->type, TF_REQ_GET_TASKS) == 0)
    {
        const cJSON *jp = cJSON_GetObjectItemCaseSensitive(d, "project_id");
        if (cJSON_IsNumber(jp))
            client_track_project((long long)jp->valuedouble, 0);
    }
    else if (strcmp(pr->type, TF_REQ_SEND_CHAT) == 0)
    {
        const cJSON *mid = cJSON_GetObjectItemCaseSensitive(d, "message_id");
        if (cJSON_IsNumber(mid) && pr->ref_id > 0)
            client_track_project(pr->ref_id, (long long)mid->valuedouble);
    }
    else if (strcmp(pr->type, TF_REQ_GET_CHAT_HISTORY) == 0)
    {
        const cJSON *jp = cJSON_GetObjectItemCaseSensitive(d, "project_id");
        long long pid = cJSON_IsNumber(jp) ? (long long)jp->valuedouble : pr->ref_id;
        record_ids(&seen_messages, cJSON_GetObjectItemCaseSensitive(d, "messages"),
                   "message_id", client_track_project, pid);
    }
    else if (strcmp(pr->type, TF_REQ_SEND_DM) == 0)
    {
        const cJSON *mid = cJSON_GetObjectItemCaseSensitive(d, "message_id");
        if (cJSON_IsNumber(mid) && pr->ref_id > 0)
            client_track_dm_peer(pr->ref_id, (long long)mid->valuedouble);
    }
    else if (strcmp(pr->type, TF_REQ_GET_DM_HISTORY) == 0)
    {
        const cJSON *jp = cJSON_GetObjectItemCaseSensitive(d, "peer_id");
        long long peer = cJSON_IsNumber(jp) ? (long long)jp->valuedouble : pr->ref_id;
        record_ids(&seen_dms, cJSON_GetObjectItemCaseSensitive(d, "messages"),
                   "message_id", client_track_dm_peer, peer);
    }
    else if (strcmp(pr->type, TF_REQ_GET_COMMENTS) == 0)
        record_ids(&seen_comments, cJSON_GetObjectItemCaseSensitive(d, "comments"), "comment_id", NULL, 0);

    char *data = cJSON_PrintUnformatted(d);
    printf("   %s #%lld OK %s\n", pr->type, rid, data ? data : "");
    cJSON_free(data);

    if (pr->is_relogin)
        client_resync_after_relogin();
    else if (strcmp(pr->type, TF_REQ_UPLOAD_FILE) == 0 && pr->path[0])
    {
        const cJSON *juid = cJSON_GetObjectItemCaseSensitive(d, "upload_id");
        const cJSON *jtok = cJSON_GetObjectItemCaseSensitive(d, "transfer_token");
        const cJSON *jcs = cJSON_GetObjectItemCaseSensitive(d, "chunk_size");
        if (cJSON_IsNumber(juid) && cJSON_IsString(jtok))
            transfer_start_upload((long long)juid->valuedouble, jtok->valuestring,
                                  cJSON_IsNumber(jcs) ? (long long)jcs->valuedouble : TF_CHUNK_RAW_MAX,
                                  pr->path, pr->ref_size);
    }
    else if (strcmp(pr->type, TF_REQ_DOWNLOAD_FILE) == 0 && pr->path[0])
    {
        const cJSON *jdid = cJSON_GetObjectItemCaseSensitive(d, "download_id");
        const cJSON *jtok = cJSON_GetObjectItemCaseSensitive(d, "token");
        const cJSON *jsz = cJSON_GetObjectItemCaseSensitive(d, "size");
        const cJSON *jhash = cJSON_GetObjectItemCaseSensitive(d, "hash");
        if (cJSON_IsNumber(jdid) && cJSON_IsString(jtok) && cJSON_IsNumber(jsz) && cJSON_IsString(jhash))
            transfer_start_download(pr->ref_id, (long long)jdid->valuedouble, jtok->valuestring,
                                    (long long)jsz->valuedouble, jhash->valuestring, pr->path);
    }
    else if (pr->want_gantt)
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

static void handle_event(const char *ev_type, const cJSON *d)
{
    int gantt_affected = gantt_update_from_json(d, 0);
    int dup = 0;

    if (strcmp(ev_type, TF_EV_CHAT_MESSAGE_CREATED) == 0)
    {
        const cJSON *jp = cJSON_GetObjectItemCaseSensitive(d, "project_id");
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(d, "message");
        const cJSON *mid = cJSON_GetObjectItemCaseSensitive(m, "message_id");
        if (cJSON_IsNumber(mid))
        {
            long long id = (long long)mid->valuedouble;
            if (cJSON_IsNumber(jp))
                client_track_project((long long)jp->valuedouble, id);
            if (!seen_mark(&seen_messages, id))
                dup = 1;
        }
    }
    else if (strcmp(ev_type, TF_EV_DM_RECEIVED) == 0)
    {
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(d, "message");
        const cJSON *mid = cJSON_GetObjectItemCaseSensitive(m, "message_id");
        const cJSON *sid = cJSON_GetObjectItemCaseSensitive(m, "sender_id");
        if (cJSON_IsNumber(mid))
        {
            long long id = (long long)mid->valuedouble;
            if (cJSON_IsNumber(sid))
                client_track_dm_peer((long long)sid->valuedouble, id);
            if (!seen_mark(&seen_dms, id))
                dup = 1;
        }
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

void render_message(const char *body, uint32_t len)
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
        long long rid = cJSON_IsNumber(id) ? (long long)id->valuedouble : 0;
        PendingReq pr;
        if (!client_pending_take(rid, &pr))
            printf("   reply to unknown request #%lld\n", rid);
        else
        {
            cJSON_free(pr.retry_data_json);
            if (cJSON_IsString(status) && strcmp(status->valuestring, TF_STATUS_OK) == 0)
                handle_res_ok(&pr, rid, cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA));
            else
            {
                const cJSON *err = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ERROR);
                const cJSON *code = cJSON_GetObjectItemCaseSensitive(err, TF_F_CODE);
                const cJSON *text = cJSON_GetObjectItemCaseSensitive(err, TF_F_MESSAGE);
                printf("   %s #%lld ERROR %s: %s\n", pr.type, rid,
                       cJSON_IsString(code) ? code->valuestring : "?",
                       cJSON_IsString(text) ? text->valuestring : "");
            }
        }
    }
    else if (strcmp(kind->valuestring, TF_KIND_EVENT) == 0)
    {
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(msg, TF_F_TYPE);
        handle_event(cJSON_IsString(type) ? type->valuestring : "?",
                     cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA));
    }
    cJSON_Delete(msg);
}
