#include "dispatch.h"

#include <math.h>
#include <string.h>
#include <time.h>

#include "log.h"
#include "protocol.h"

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

// ---- Handlers -----------------------------------------------------------------

typedef void (*Handler)(Conn *c, double id, const cJSON *data);

// PING -> RES OK {server_time} (design slide 30).
static void handle_ping(Conn *c, double id, const cJSON *data)
{
    (void)data;
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char when[TF_TIMESTAMP_LEN + 1];
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "server_time", when);
    send_ok(c, id, out);
}

static const struct
{
    const char *type;
    Handler fn;
} handlers[] = {
    {TF_REQ_PING, handle_ping},
};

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

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++)
    {
        if (strcmp(type->valuestring, handlers[i].type) == 0)
        {
            handlers[i].fn(c, rid, data);
            cJSON_Delete(req);
            return;
        }
    }
    send_error(c, rid, TF_ERR_UNKNOWN_TYPE, "unsupported type");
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
