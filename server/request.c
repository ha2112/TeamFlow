#include "request.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "log.h"
#include "protocol.h"

long long req_user(const Req *r)
{
    return r->user_override ? r->user_override : atomic_load(&r->c->user_id);
}

void req_ok(Req *r, cJSON *data)
{
    cJSON_Delete(r->res);
    r->res = data ? data : cJSON_CreateObject();
}

int req_error(Req *r, const char *code, const char *fmt, ...)
{
    r->err_code = code;
    va_list args;
    va_start(args, fmt);
    vsnprintf(r->err_msg, sizeof(r->err_msg), fmt, args);
    va_end(args);
    return -1;
}

void req_push(Req *r, const char *type, cJSON *data, const long long *users, int n)
{
    if (r->npush == REQ_MAX_PUSH || n == 0)
    {
        cJSON_Delete(data);
        return;
    }
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
    cJSON_AddStringToObject(ev, TF_F_TYPE, type);
    cJSON_AddItemToObject(ev, TF_F_DATA, data);
    Push *p = &r->push[r->npush++];
    p->event = ev;
    p->users = malloc((size_t)n * sizeof(long long));
    memcpy(p->users, users, (size_t)n * sizeof(long long));
    p->n = n;
}

// ---- Transaction + idempotency ----------------------------------------------

int req_begin(Req *r)
{
    db_lock();
    r->in_tx = 1;
    if (db_exec("BEGIN IMMEDIATE") < 0)
    {
        db_unlock();
        r->in_tx = 0;
        return req_error(r, TF_ERR_INTERNAL_ERROR, "storage error"), 1;
    }
    if (r->op_id == NULL)
        return 0;

    // Results are kept 24 h (design slide 30).
    char cutoff[TF_TIMESTAMP_LEN + 1];
    db_time(cutoff, TF_OPERATION_TTL_SEC);
    db_run("DELETE FROM operations WHERE created_at < ?", "s", cutoff);

    sqlite3_stmt *st = db_prepare("SELECT user_id, type, payload_hash, result_json FROM operations "
                                  "WHERE operation_id = ?", "s", r->op_id);
    if (st == NULL)
        return req_error(r, TF_ERR_INTERNAL_ERROR, "storage error"), 1;
    int stop = 0;
    if (sqlite3_step(st) == SQLITE_ROW)
    {
        stop = 1;
        // Same id with another user, type or payload is not a retry (design slide 31).
        if (sqlite3_column_int64(st, 0) != req_user(r) ||
            strcmp((const char *)sqlite3_column_text(st, 1), r->type) != 0 ||
            strcmp((const char *)sqlite3_column_text(st, 2), r->payload_hash) != 0)
            req_error(r, TF_ERR_IDEMPOTENCY_CONFLICT, "operation_id was already used for another request");
        else
        {
            req_ok(r, cJSON_Parse((const char *)sqlite3_column_text(st, 3)));
            r->replayed = 1;
            log_line("conn#%lu replayed operation %s", r->c->id, r->op_id);
        }
    }
    sqlite3_finalize(st);
    return stop;
}

void req_end(Req *r)
{
    if (!r->in_tx)
        return;
    if (r->err_code || r->replayed)
        db_exec("ROLLBACK");
    else
    {
        int ok = 1;
        if (r->op_id)
        {
            // Stored in the same transaction as the change it describes.
            char now[TF_TIMESTAMP_LEN + 1];
            db_time(now, 0);
            char *result = cJSON_PrintUnformatted(r->res);
            ok = db_run("INSERT INTO operations VALUES (?, ?, ?, ?, ?, ?)", "sissss", r->op_id, req_user(r),
                        r->type, r->payload_hash, result, now) == 0;
            cJSON_free(result);
        }
        if (!ok || db_exec("COMMIT") < 0)
        {
            db_exec("ROLLBACK");
            req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        }
    }
    r->in_tx = 0;
    db_unlock();
}

void req_abort(Req *r)
{
    if (!r->in_tx)
        return;
    db_exec("ROLLBACK");
    r->in_tx = 0;
    db_unlock();
}

// ---- Field validation ---------------------------------------------------------

size_t utf8_chars(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80) // count lead bytes only
            n++;
    return n;
}

int req_string(Req *r, const char *key, int min, int max, int required, const char **out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(r->data, key);
    if (v == NULL)
        return required ? req_error(r, TF_ERR_INVALID_REQUEST, "%s is required", key) : 0;
    if (!cJSON_IsString(v))
        return req_error(r, TF_ERR_INVALID_REQUEST, "%s must be a string", key);
    size_t n = utf8_chars(v->valuestring);
    if (n < (size_t)min || n > (size_t)max)
        return req_error(r, TF_ERR_INVALID_REQUEST, "%s must be %d to %d characters", key, min, max);
    *out = v->valuestring;
    return 1;
}

int req_long(Req *r, const char *key, int required, long long *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(r->data, key);
    if (v == NULL)
        return required ? req_error(r, TF_ERR_INVALID_REQUEST, "%s is required", key) : 0;
    double d = cJSON_IsNumber(v) ? v->valuedouble : 0;
    if (d < 1 || d > (double)TF_ID_MAX || floor(d) != d)
        return req_error(r, TF_ERR_INVALID_REQUEST, "%s must be a positive integer", key);
    *out = (long long)d;
    return 1;
}

int req_nonneg(Req *r, const char *key, int required, long long *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(r->data, key);
    if (v == NULL || (!required && cJSON_IsNull(v)))
        return required ? req_error(r, TF_ERR_INVALID_REQUEST, "%s is required", key) : 0;
    if (!cJSON_IsNumber(v))
        return req_error(r, TF_ERR_INVALID_REQUEST, "%s must be a non-negative integer", key);
    double d = v->valuedouble;
    if (d < 0 || d > (double)TF_ID_MAX || floor(d) != d)
        return req_error(r, TF_ERR_INVALID_REQUEST, "%s must be a non-negative integer", key);
    *out = (long long)d;
    return 1;
}

int valid_date(const char *s)
{
    int y, m, d;
    char extra;
    if (strlen(s) != TF_DATE_LEN || s[4] != '-' || s[7] != '-' || sscanf(s, "%4d-%2d-%2d%c", &y, &m, &d, &extra) != 3)
        return 0;
    for (int i = 0; i < TF_DATE_LEN; i++)
        if (i != 4 && i != 7 && !isdigit((unsigned char)s[i]))
            return 0;
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return m >= 1 && m <= 12 && d >= 1 && d <= days[m - 1] + (m == 2 && leap);
}

int req_date(Req *r, const char *key, const char **out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(r->data, key);
    if (v == NULL)
        return 0;
    if (cJSON_IsNull(v))
    {
        *out = NULL;
        return 1;
    }
    if (!cJSON_IsString(v) || !valid_date(v->valuestring))
        return req_error(r, TF_ERR_INVALID_REQUEST, "%s must be a date YYYY-MM-DD or null", key);
    *out = v->valuestring;
    return 1;
}

int valid_uuid(const char *s)
{
    if (strlen(s) != 36)
        return 0;
    for (int i = 0; i < 36; i++)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (s[i] != '-')
                return 0;
        }
        else if (!isxdigit((unsigned char)s[i]))
            return 0;
    }
    return 1;
}
