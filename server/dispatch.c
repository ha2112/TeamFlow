#include "dispatch.h"

#include <math.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "handlers.h"
#include "log.h"
#include "protocol.h"
#include "session.h"
#include "util.h"

// ---- Responses ------------------------------------------------------------

static void send_ok(Conn *c, double id, cJSON *data)
{
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, TF_F_KIND, TF_KIND_RES);
    cJSON_AddNumberToObject(res, TF_F_ID, id);
    cJSON_AddStringToObject(res, TF_F_STATUS, TF_STATUS_OK);
    cJSON_AddItemToObject(res, TF_F_DATA, data ? data : cJSON_CreateObject());
    conn_send_json(c, res);
    cJSON_Delete(res);
}

void req_send_ok_now(Req *r, cJSON *data)
{
    send_ok(r->c, r->id, data);
    r->res_sent = 1;
}

static void send_error(Conn *c, double id, const char *code, const char *message)
{
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, TF_F_KIND, TF_KIND_RES);
    cJSON_AddNumberToObject(res, TF_F_ID, id);
    cJSON_AddStringToObject(res, TF_F_STATUS, TF_STATUS_ERROR);
    cJSON *error = cJSON_AddObjectToObject(res, TF_F_ERROR);
    cJSON_AddStringToObject(error, TF_F_CODE, code);
    cJSON_AddStringToObject(error, TF_F_MESSAGE, message);
    conn_send_json(c, res);
    cJSON_Delete(res);
}

void dispatch_protocol_error(Conn *c, const char *code, const char *message)
{
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
    cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_PROTOCOL_ERROR);
    cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
    cJSON_AddStringToObject(data, TF_F_CODE, code);
    cJSON_AddStringToObject(data, TF_F_MESSAGE, message);
    conn_send_json(c, ev);
    cJSON_Delete(ev);
    log_line("conn#%lu protocol error %s: %s", c->id, code, message);
}

// ---- Validation helpers -----------------------------------------------------

// Strict UTF-8 (no overlongs, surrogates or code points above U+10FFFF).
static int utf8_valid(const unsigned char *s, size_t n)
{
    size_t i = 0;
    while (i < n)
    {
        unsigned char b = s[i];
        size_t extra;
        unsigned int cp;
        if (b < 0x80)
        {
            i++;
            continue;
        }
        else if ((b & 0xE0) == 0xC0)
            extra = 1, cp = b & 0x1F;
        else if ((b & 0xF0) == 0xE0)
            extra = 2, cp = b & 0x0F;
        else if ((b & 0xF8) == 0xF0)
            extra = 3, cp = b & 0x07;
        else
            return 0;
        if (i + extra >= n) // truncated sequence at the end
            return 0;
        for (size_t k = 1; k <= extra; k++)
        {
            if ((s[i + k] & 0xC0) != 0x80)
                return 0;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        static const unsigned int min_cp[] = {0, 0x80, 0x800, 0x10000};
        if (cp < min_cp[extra] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += extra + 1;
    }
    return 1;
}

// id must be an integer in 1..2^53-1 (design slide 19).
static int valid_id(const cJSON *id)
{
    if (!cJSON_IsNumber(id))
        return 0;
    double v = id->valuedouble;
    return v >= 1 && v <= (double)TF_ID_MAX && floor(v) == v;
}

// ---- Request table ---------------------------------------------------------------

#define NEED_LOGIN 1      // main socket, authenticated (design slide 33)
#define GUEST_ONLY 2      // main socket, logged out (ASSUMPTION)
#define NEED_OP 4         // mutation: operation_id required, deduplicated (slides 19, 30)
#define FILE_BIND 8       // fresh unbound TCP socket for BIND_TRANSFER / BIND_DOWNLOAD (slide 17)
#define FILE_UPLOAD 16    // bound upload file socket (slide 26)
#define FILE_DOWNLOAD 32  // bound download file socket (slide 27)
#define UPLOAD_OR_MAIN 64 // bound upload socket, or logged-in main socket for retry (slide 26)

static const struct
{
    const char *type;
    void (*fn)(Req *r);
    int flags;
} handlers[] = {
    {TF_REQ_PING, h_ping, 0},
    {TF_REQ_REGISTER, h_register, GUEST_ONLY},
    {TF_REQ_LOGIN, h_login, GUEST_ONLY},
    {TF_REQ_LOGOUT, h_logout, NEED_LOGIN},
    {TF_REQ_LIST_PROJECTS, h_list_projects, NEED_LOGIN},
    {TF_REQ_GET_PROJECT, h_get_project, NEED_LOGIN},
    {TF_REQ_GET_PROJECT_MEMBERS, h_get_project_members, NEED_LOGIN},
    {TF_REQ_CREATE_PROJECT, h_create_project, NEED_LOGIN | NEED_OP},
    {TF_REQ_INVITE_MEMBER, h_invite_member, NEED_LOGIN | NEED_OP},
    {TF_REQ_LIST_INVITATIONS, h_list_invitations, NEED_LOGIN},
    {TF_REQ_RESPOND_INVITE, h_respond_invite, NEED_LOGIN | NEED_OP},
    {TF_REQ_CREATE_TASK, h_create_task, NEED_LOGIN | NEED_OP},
    {TF_REQ_UPDATE_TASK, h_update_task, NEED_LOGIN | NEED_OP},
    {TF_REQ_SET_TASK_STATUS, h_set_task_status, NEED_LOGIN | NEED_OP},
    {TF_REQ_GET_TASKS, h_get_tasks, NEED_LOGIN},
    {TF_REQ_GET_TASK, h_get_task, NEED_LOGIN},
    {TF_REQ_COMPLETE_SPRINT, h_complete_sprint, NEED_LOGIN | NEED_OP},
    {TF_REQ_SEND_CHAT, h_send_chat, NEED_LOGIN | NEED_OP},
    {TF_REQ_GET_CHAT_HISTORY, h_get_chat_history, NEED_LOGIN},
    {TF_REQ_ADD_COMMENT, h_add_comment, NEED_LOGIN | NEED_OP},
    {TF_REQ_GET_COMMENTS, h_get_comments, NEED_LOGIN},
    {TF_REQ_SEND_DM, h_send_dm, NEED_LOGIN | NEED_OP},
    {TF_REQ_GET_DM_HISTORY, h_get_dm_history, NEED_LOGIN},
    {TF_REQ_UPLOAD_FILE, h_upload_file, NEED_LOGIN | NEED_OP},
    {TF_REQ_GET_TRANSFER_STATUS, h_get_transfer_status, NEED_LOGIN},
    {TF_REQ_BIND_TRANSFER, h_bind_transfer, FILE_BIND},
    {TF_REQ_FILE_CHUNK, h_file_chunk, FILE_UPLOAD},
    {TF_REQ_FINISH_UPLOAD, h_finish_upload, UPLOAD_OR_MAIN | NEED_OP},
    {TF_REQ_CANCEL_UPLOAD, h_cancel_upload, UPLOAD_OR_MAIN},
    {TF_REQ_DOWNLOAD_FILE, h_download_file, NEED_LOGIN},
    {TF_REQ_BIND_DOWNLOAD, h_bind_download, FILE_BIND},
    {TF_REQ_READ_FILE, h_read_file, FILE_DOWNLOAD},
    {TF_REQ_CREATE_CALL, h_create_call, NEED_LOGIN | NEED_OP},
    {TF_REQ_JOIN_CALL, h_join_call, NEED_LOGIN},
    {TF_REQ_LEAVE_CALL, h_leave_call, NEED_LOGIN},
    {TF_REQ_END_CALL, h_end_call, NEED_LOGIN},
    {TF_REQ_GET_ACTIVE_CALL, h_get_active_call, NEED_LOGIN},
    {TF_REQ_RTC_DESCRIPTION, h_rtc_description, NEED_LOGIN},
    {TF_REQ_ICE_CANDIDATE, h_ice_candidate, NEED_LOGIN},
};

// SHA-256 hex of type + data, to tell a retry from a different request with the same operation_id.
static void payload_hash(const char *type, const cJSON *data, char out[65])
{
    char *text = cJSON_PrintUnformatted(data);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    unsigned char digest[32];
    unsigned int n = 0;
    EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    EVP_DigestUpdate(ctx, type, strlen(type));
    EVP_DigestUpdate(ctx, "\n", 1);
    EVP_DigestUpdate(ctx, text, strlen(text));
    EVP_DigestFinal_ex(ctx, digest, &n);
    EVP_MD_CTX_free(ctx);
    cJSON_free(text);
    tf_bytes_to_hex(digest, 32, out);
}

// Validates access and operation_id, runs the handler, then: commit -> RES -> EVENTs.
static void run_request(Conn *c, double id, const char *type, const cJSON *data)
{
    int k;
    int count = (int)(sizeof(handlers) / sizeof(handlers[0]));
    for (k = 0; k < count && strcmp(type, handlers[k].type) != 0; k++)
        ;
    if (k == count)
    {
        send_error(c, id, TF_ERR_UNKNOWN_TYPE, "unsupported type");
        return;
    }

    Req r = {0};
    r.c = c;
    r.id = id;
    r.type = type;
    r.data = data;

    int flags = handlers[k].flags;
    long long user = atomic_load(&c->user_id);
    int role = atomic_load(&c->role);
    if ((flags & (NEED_LOGIN | GUEST_ONLY)) && role != CONN_MAIN)
        req_error(&r, TF_ERR_INVALID_REQUEST, "not allowed on a file transfer socket");
    else if ((flags & NEED_LOGIN) && user == 0)
        req_error(&r, TF_ERR_NOT_LOGGED_IN, "log in first");
    else if ((flags & GUEST_ONLY) && user != 0)
        req_error(&r, TF_ERR_INVALID_REQUEST, "already logged in; log out first");
    else if ((flags & FILE_BIND) && (role != CONN_MAIN || user != 0))
        req_error(&r, TF_ERR_INVALID_REQUEST, "file transfer must bind on a fresh separate socket");
    else if ((flags & FILE_UPLOAD) && role != CONN_UPLOAD)
        req_error(&r, TF_ERR_INVALID_REQUEST, "bind an upload transfer on a file socket first");
    else if ((flags & FILE_DOWNLOAD) && role != CONN_DOWNLOAD)
        req_error(&r, TF_ERR_INVALID_REQUEST, "bind a download transfer on a file socket first");
    else if ((flags & UPLOAD_OR_MAIN) && role == CONN_DOWNLOAD)
        req_error(&r, TF_ERR_INVALID_REQUEST, "not allowed on a download socket");
    else if ((flags & UPLOAD_OR_MAIN) && role == CONN_MAIN && user == 0)
        req_error(&r, TF_ERR_NOT_LOGGED_IN, "log in first");
    else if (flags & NEED_OP)
    {
        const cJSON *op = cJSON_GetObjectItemCaseSensitive(data, TF_F_OPERATION_ID);
        if (!cJSON_IsString(op) || !valid_uuid(op->valuestring))
            req_error(&r, TF_ERR_INVALID_REQUEST, "operation_id must be a UUID string");
        else
        {
            r.op_id = op->valuestring;
            payload_hash(type, data, r.payload_hash);
        }
    }

    if (r.err_code == NULL)
        handlers[k].fn(&r);
    req_end(&r); // commit or rollback, release the db lock

    if (r.err_code)
    {
        if (!r.res_sent)
            send_error(c, id, r.err_code, r.err_msg);
    }
    else
    {
        if (!r.res_sent)
        {
            send_ok(c, id, r.res);
            r.res = NULL; // now owned by the sent RES
        }
        // A replayed result already notified everyone the first time.
        for (int i = 0; i < r.npush && !r.replayed; i++)
            session_push(r.push[i].users, r.push[i].n, r.push[i].event, c);
    }

    cJSON_Delete(r.res);
    for (int i = 0; i < r.npush; i++)
    {
        cJSON_Delete(r.push[i].event);
        free(r.push[i].users);
    }
}

// ---- Entry points ---------------------------------------------------------------

void dispatch_job(Job *job)
{
    Conn *c = job->conn;

    // Invalid UTF-8 or JSON: the envelope cannot be trusted, so close (slide 31).
    if (!utf8_valid((const unsigned char *)job->body, job->len))
    {
        dispatch_protocol_error(c, TF_ERR_PROTOCOL_ERROR, "invalid UTF-8");
        conn_close_later(c);
        return;
    }
    cJSON *req = cJSON_ParseWithLength(job->body, job->len);
    if (!cJSON_IsObject(req))
    {
        dispatch_protocol_error(c, TF_ERR_PROTOCOL_ERROR, "frame is not a JSON object");
        conn_close_later(c);
        cJSON_Delete(req);
        return;
    }

    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(req, TF_F_KIND);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(req, TF_F_ID);
    if (!cJSON_IsString(kind) || strcmp(kind->valuestring, TF_KIND_REQ) != 0 || !valid_id(id))
    {
        dispatch_protocol_error(c, TF_ERR_PROTOCOL_ERROR, "expected kind REQ with a valid id");
        conn_close_later(c);
        cJSON_Delete(req);
        return;
    }

    // From here the id is trustworthy: errors are RES ERROR and the connection stays.
    double rid = id->valuedouble;
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(req, TF_F_TYPE);
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(req, TF_F_DATA);
    if (!cJSON_IsString(type) || !cJSON_IsObject(data))
    {
        send_error(c, rid, TF_ERR_INVALID_REQUEST, "type must be a string and data an object");
        cJSON_Delete(req);
        return;
    }

    // Only SDP may use frames above the normal limit (slide 20).
    if (job->len > TF_FRAME_NORMAL_MAX && strcmp(type->valuestring, TF_REQ_RTC_DESCRIPTION) != 0)
    {
        dispatch_protocol_error(c, TF_ERR_MESSAGE_TOO_LARGE, "frame above 64 KiB");
        conn_close_later(c);
        cJSON_Delete(req);
        return;
    }

    run_request(c, rid, type->valuestring, data);
    cJSON_Delete(req);
}

void dispatch_busy(Conn *c, const char *body, uint32_t len)
{
    cJSON *req = cJSON_ParseWithLength(body, len);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(req, TF_F_ID);
    if (valid_id(id))
        send_error(c, id->valuedouble, TF_ERR_BUSY, "server busy, retry later");
    else
    {
        dispatch_protocol_error(c, TF_ERR_PROTOCOL_ERROR, "expected kind REQ with a valid id");
        conn_close_later(c);
    }
    cJSON_Delete(req);
}
