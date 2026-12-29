// File upload and download over a separate file socket (design slides 17, 20, 26, 27, 32, 40, 41).
#include <errno.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "protocol.h"
#include "util.h"

#define MAX_UPLOADS 128
#define MAX_DOWNLOADS 128
#define FILE_NAME_MAX 255
#define TOKEN_BYTES 16
#define TOKEN_HEX_LEN (TOKEN_BYTES * 2)

enum UploadState
{
    UP_FREE = 0,
    UP_PENDING,
    UP_BOUND,
    UP_COMPLETED,
    UP_CANCELLED,
    UP_FAILED,
    UP_EXPIRED,
};

typedef struct
{
    enum UploadState state;
    int in_use;
    int revoked;
    int conn_closed;
    long long upload_id;
    long long task_id;
    long long project_id;
    long long user_id;
    unsigned long owner_conn_id;
    unsigned long bound_conn_id;
    char token[TOKEN_HEX_LEN + 1];
    char file_name[4 * FILE_NAME_MAX + 1]; // display name only; never used as a server path
    long long declared_size;
    long long bytes_received;
    long long next_index;
    time_t expires_at;
    time_t last_active;
    char temp_path[640];
    FILE *fp;
    EVP_MD_CTX *sha_ctx;
    long long file_id;
    char sha256[TF_SHA256_HEX_LEN + 1];
    char err_code[32];
} UploadSlot;

typedef struct
{
    int active;
    int in_use;
    int revoked;
    int conn_closed;
    int bound;
    int streaming;
    int done;
    long long download_id;
    long long file_id;
    long long task_id;
    long long project_id;
    long long user_id;
    unsigned long owner_conn_id;
    unsigned long bound_conn_id;
    char token[TOKEN_HEX_LEN + 1];
    char name[4 * FILE_NAME_MAX + 1];
    long long size_bytes;
    char sha256[TF_SHA256_HEX_LEN + 1];
    char storage_path[640];
    time_t expires_at;
} DownloadSlot;

static char storage_root[512] = "storage";
static long transfer_ttl = TF_TRANSFER_TOKEN_TTL_SEC;

static UploadSlot uploads[MAX_UPLOADS];
static DownloadSlot downloads[MAX_DOWNLOADS];
static long long next_upload_id = 1;
static long long next_download_id = 1;
// Lock order: db_lock -> transfer_mutex. Never hold transfer_mutex during disk I/O or conn_send().
static pthread_mutex_t transfer_mutex = PTHREAD_MUTEX_INITIALIZER;

static void format_utc(time_t t, char out[TF_TIMESTAMP_LEN + 1])
{
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, TF_TIMESTAMP_LEN + 1, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static int file_name_ok(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s == 0x7F)
            return 0;
    return 1;
}

static const char *upload_state_name(enum UploadState s)
{
    switch (s)
    {
    case UP_PENDING: return "PENDING";
    case UP_BOUND: return "UPLOADING";
    case UP_COMPLETED: return "COMPLETED";
    case UP_CANCELLED: return "CANCELLED";
    case UP_FAILED: return "FAILED";
    case UP_EXPIRED: return "EXPIRED";
    default: return "UNKNOWN";
    }
}

// Caller holds transfer_mutex and u->in_use == 0 (or owns the sole in_use lock).
static void upload_discard_temp(UploadSlot *u)
{
    if (u->fp)
    {
        fclose(u->fp);
        u->fp = NULL;
    }
    if (u->sha_ctx)
    {
        EVP_MD_CTX_free(u->sha_ctx);
        u->sha_ctx = NULL;
    }
    if (u->temp_path[0])
    {
        unlink(u->temp_path);
        u->temp_path[0] = '\0';
    }
}

int file_init(const char *storage_dir, long token_ttl_sec)
{
    if (storage_dir == NULL || storage_dir[0] == '\0' || strlen(storage_dir) >= sizeof(storage_root) - 64)
    {
        fprintf(stderr, "invalid storage directory\n");
        return -1;
    }
    snprintf(storage_root, sizeof(storage_root), "%s", storage_dir);
    size_t len = strlen(storage_root);
    while (len > 1 && storage_root[len - 1] == '/')
        storage_root[--len] = '\0';

    if (mkdir(storage_root, 0755) < 0 && errno != EEXIST)
    {
        perror(storage_root);
        return -1;
    }
    struct stat st;
    if (stat(storage_root, &st) < 0 || !S_ISDIR(st.st_mode))
    {
        fprintf(stderr, "%s is not a directory\n", storage_root);
        return -1;
    }
    transfer_ttl = token_ttl_sec > 0 ? token_ttl_sec : TF_TRANSFER_TOKEN_TTL_SEC;
    return 0;
}

void file_revoke_session(unsigned long main_conn_id)
{
    pthread_mutex_lock(&transfer_mutex);
    for (int i = 0; i < MAX_UPLOADS; i++)
    {
        UploadSlot *u = &uploads[i];
        if (u->state == UP_FREE || u->owner_conn_id != main_conn_id)
            continue;
        if (u->state == UP_PENDING || u->state == UP_BOUND)
        {
            u->revoked = 1;
            if (!u->in_use)
            {
                upload_discard_temp(u);
                u->state = UP_EXPIRED;
                snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
            }
        }
    }
    for (int i = 0; i < MAX_DOWNLOADS; i++)
    {
        DownloadSlot *d = &downloads[i];
        if (d->active && d->owner_conn_id == main_conn_id && !d->done)
            d->revoked = 1;
    }
    pthread_mutex_unlock(&transfer_mutex);
}

void file_revoke_project_user(long long project_id, long long user_id)
{
    pthread_mutex_lock(&transfer_mutex);
    for (int i = 0; i < MAX_UPLOADS; i++)
    {
        UploadSlot *u = &uploads[i];
        if (u->state == UP_FREE || u->project_id != project_id || u->user_id != user_id)
            continue;
        if (u->state == UP_PENDING || u->state == UP_BOUND)
        {
            u->revoked = 1;
            if (!u->in_use)
            {
                upload_discard_temp(u);
                u->state = UP_EXPIRED;
                snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
            }
        }
    }
    for (int i = 0; i < MAX_DOWNLOADS; i++)
    {
        DownloadSlot *d = &downloads[i];
        if (d->active && d->project_id == project_id && d->user_id == user_id && !d->done)
            d->revoked = 1;
    }
    pthread_mutex_unlock(&transfer_mutex);
}

void file_on_conn_close(Conn *c)
{
    // Main connection close revokes all transfer grants it created (design slide 33).
    file_revoke_session(c->id);

    int role = atomic_load(&c->role);
    long long tid = atomic_load(&c->transfer_id);
    if (role == CONN_MAIN || tid == 0)
        return;

    pthread_mutex_lock(&transfer_mutex);
    if (role == CONN_UPLOAD)
    {
        for (int i = 0; i < MAX_UPLOADS; i++)
        {
            UploadSlot *u = &uploads[i];
            if (u->state != UP_FREE && u->upload_id == tid && u->bound_conn_id == c->id)
            {
                u->conn_closed = 1;
                if (!u->in_use && u->state == UP_BOUND)
                {
                    upload_discard_temp(u);
                    u->state = UP_FAILED;
                    snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_UPLOAD_INCOMPLETE);
                }
                break;
            }
        }
    }
    else if (role == CONN_DOWNLOAD)
    {
        for (int i = 0; i < MAX_DOWNLOADS; i++)
        {
            DownloadSlot *d = &downloads[i];
            if (d->active && d->download_id == tid && d->bound_conn_id == c->id)
            {
                d->conn_closed = 1;
                if (!d->in_use)
                    d->done = 1;
                break;
            }
        }
    }
    pthread_mutex_unlock(&transfer_mutex);
}

// Caller holds transfer_mutex. Finds a free or evictable upload slot.
static UploadSlot *alloc_upload_slot(time_t now)
{
    UploadSlot *evict = NULL;
    for (int i = 0; i < MAX_UPLOADS; i++)
    {
        UploadSlot *u = &uploads[i];
        if (u->state == UP_FREE)
            return u;
        if (u->in_use)
            continue;
        if (u->state == UP_PENDING && now > u->expires_at)
        {
            u->state = UP_EXPIRED;
            snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
        }
        if (u->state == UP_COMPLETED || u->state == UP_CANCELLED || u->state == UP_FAILED || u->state == UP_EXPIRED)
        {
            if (evict == NULL || u->upload_id < evict->upload_id)
                evict = u;
        }
    }
    if (evict)
        upload_discard_temp(evict);
    return evict;
}

static UploadSlot *find_upload(long long upload_id)
{
    for (int i = 0; i < MAX_UPLOADS; i++)
        if (uploads[i].state != UP_FREE && uploads[i].upload_id == upload_id)
            return &uploads[i];
    return NULL;
}

static DownloadSlot *alloc_download_slot(time_t now)
{
    DownloadSlot *evict = NULL;
    for (int i = 0; i < MAX_DOWNLOADS; i++)
    {
        DownloadSlot *d = &downloads[i];
        if (!d->active)
            return d;
        if (d->in_use)
            continue;
        if (d->done || d->revoked || (!d->streaming && now > d->expires_at))
        {
            if (evict == NULL || d->download_id < evict->download_id)
                evict = d;
        }
    }
    return evict;
}

static DownloadSlot *find_download(long long download_id)
{
    for (int i = 0; i < MAX_DOWNLOADS; i++)
        if (downloads[i].active && downloads[i].download_id == download_id)
            return &downloads[i];
    return NULL;
}

static void upload_fail(UploadSlot *u, const char *code)
{
    pthread_mutex_lock(&transfer_mutex);
    u->in_use = 0;
    u->state = UP_FAILED;
    if (code)
        snprintf(u->err_code, sizeof(u->err_code), "%s", code);
    pthread_mutex_unlock(&transfer_mutex);
}

static void download_finish(DownloadSlot *d)
{
    pthread_mutex_lock(&transfer_mutex);
    d->in_use = 0;
    d->done = 1;
    pthread_mutex_unlock(&transfer_mutex);
}

// ---- Upload handlers (design slides 26, 40) ---------------------------------

void h_upload_file(Req *r)
{
    long long task_id, size;
    const char *file_name;
    if (req_long(r, "task_id", 1, &task_id) < 0 ||
        req_string(r, "file_name", 1, FILE_NAME_MAX, 1, &file_name) < 0 ||
        req_nonneg(r, "size", 1, &size) < 0)
        return;
    if (!file_name_ok(file_name))
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "file_name may not contain control characters");
        return;
    }
    if (size > TF_FILE_MAX)
    {
        req_error(r, TF_ERR_FILE_TOO_LARGE, "file size %lld exceeds 10 MiB limit", size);
        return;
    }
    if (req_begin(r))
        return;

    long long project_id = task_project_id(r, task_id);
    if (project_id == 0 || require_member(r, project_id) < 0)
        return;

    char token[TOKEN_HEX_LEN + 1];
    if (tf_random_hex(TOKEN_BYTES, token) < 0)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "cannot generate transfer token");
        return;
    }

    time_t now = time(NULL);
    time_t exp = now + transfer_ttl;
    long long upload_id = 0;

    pthread_mutex_lock(&transfer_mutex);
    UploadSlot *u = alloc_upload_slot(now);
    if (u)
    {
        memset(u, 0, sizeof(*u));
        u->state = UP_PENDING;
        u->upload_id = next_upload_id++;
        u->task_id = task_id;
        u->project_id = project_id;
        u->user_id = req_user(r);
        u->owner_conn_id = r->c->id;
        snprintf(u->token, sizeof(u->token), "%s", token);
        snprintf(u->file_name, sizeof(u->file_name), "%s", file_name);
        u->declared_size = size;
        u->expires_at = exp;
        u->last_active = now;
        upload_id = u->upload_id;
    }
    pthread_mutex_unlock(&transfer_mutex);

    if (upload_id == 0)
    {
        req_error(r, TF_ERR_BUSY, "too many active uploads, retry later");
        return;
    }

    log_line("conn#%lu user %lld requested upload#%lld for task#%lld (%lld bytes)",
             r->c->id, req_user(r), upload_id, task_id, size);
    char exp_str[TF_TIMESTAMP_LEN + 1];
    format_utc(exp, exp_str);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "upload_id", (double)upload_id);
    cJSON_AddStringToObject(out, "transfer_token", token);
    cJSON_AddNumberToObject(out, "chunk_size", (double)TF_CHUNK_RAW_MAX);
    cJSON_AddStringToObject(out, "expires_at", exp_str);
    req_ok(r, out);
}

void h_get_transfer_status(Req *r)
{
    long long upload_id;
    if (req_long(r, "upload_id", 1, &upload_id) < 0)
        return;

    time_t now = time(NULL);
    enum UploadState state = UP_FREE;
    long long next_index = 0, received = 0, file_id = 0;
    char err_code[32] = "";
    int found = 0;

    pthread_mutex_lock(&transfer_mutex);
    UploadSlot *u = find_upload(upload_id);
    if (u && u->user_id == req_user(r))
    {
        if (u->state == UP_PENDING && (u->revoked || now > u->expires_at))
        {
            u->state = UP_EXPIRED;
            snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
        }
        found = 1;
        state = u->state;
        next_index = u->next_index;
        received = u->bytes_received;
        file_id = u->file_id;
        snprintf(err_code, sizeof(err_code), "%s", u->err_code);
    }
    pthread_mutex_unlock(&transfer_mutex);

    if (!found)
    {
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld does not exist", upload_id);
        return;
    }

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "upload_id", (double)upload_id);
    cJSON_AddStringToObject(out, "state", upload_state_name(state));
    cJSON_AddNumberToObject(out, "next_index", (double)next_index);
    cJSON_AddNumberToObject(out, "bytes_received", (double)received);
    if (state == UP_COMPLETED && file_id > 0)
        cJSON_AddNumberToObject(out, "file_id", (double)file_id);
    if (err_code[0])
        cJSON_AddStringToObject(out, "error", err_code);
    req_ok(r, out);
}

void h_bind_transfer(Req *r)
{
    long long upload_id;
    const char *token;
    if (req_long(r, "upload_id", 1, &upload_id) < 0 ||
        req_string(r, "transfer_token", 1, 128, 1, &token) < 0)
        return;

    time_t now = time(NULL);
    char rand_hex[17];
    if (tf_random_hex(8, rand_hex) < 0)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "cannot initialize upload");
        return;
    }
    char temp_path[640];
    snprintf(temp_path, sizeof(temp_path), "%s/tmp_%lld_%s.part", storage_root, upload_id, rand_hex);

    pthread_mutex_lock(&transfer_mutex);
    UploadSlot *u = find_upload(upload_id);
    if (u == NULL)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld does not exist", upload_id);
        return;
    }
    if (strlen(token) != TOKEN_HEX_LEN || CRYPTO_memcmp(token, u->token, TOKEN_HEX_LEN) != 0)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_PERMISSION_DENIED, "invalid transfer token");
        return;
    }
    if (u->revoked || u->state == UP_EXPIRED || (u->state == UP_PENDING && now > u->expires_at))
    {
        u->state = UP_EXPIRED;
        snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_TRANSFER_EXPIRED, "transfer token expired or revoked");
        return;
    }
    if (u->state != UP_PENDING || u->in_use)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INVALID_REQUEST, "upload is already bound or finished");
        return;
    }
    // Reserve slot while opening the temp file outside the lock.
    u->in_use = 1;
    pthread_mutex_unlock(&transfer_mutex);

    FILE *fp = fopen(temp_path, "wb");
    EVP_MD_CTX *sha = fp ? EVP_MD_CTX_new() : NULL;
    int sha_ok = sha && EVP_DigestInit_ex(sha, EVP_sha256(), NULL) == 1;

    pthread_mutex_lock(&transfer_mutex);
    u->in_use = 0;
    if (!fp || !sha_ok || u->revoked || u->state != UP_PENDING)
    {
        int was_revoked = u->revoked;
        pthread_mutex_unlock(&transfer_mutex);
        if (sha)
            EVP_MD_CTX_free(sha);
        if (fp)
        {
            fclose(fp);
            unlink(temp_path);
        }
        if (was_revoked)
            req_error(r, TF_ERR_TRANSFER_EXPIRED, "transfer token expired or revoked");
        else
            req_error(r, TF_ERR_INTERNAL_ERROR, "cannot open temporary upload file");
        return;
    }

    u->state = UP_BOUND;
    u->bound_conn_id = r->c->id;
    u->last_active = now;
    u->fp = fp;
    u->sha_ctx = sha;
    snprintf(u->temp_path, sizeof(u->temp_path), "%s", temp_path);
    pthread_mutex_unlock(&transfer_mutex);

    atomic_store(&r->c->role, CONN_UPLOAD);
    atomic_store(&r->c->transfer_id, upload_id);
    log_line("conn#%lu bound upload#%lld", r->c->id, upload_id);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "upload_id", (double)upload_id);
    cJSON_AddNumberToObject(out, "next_index", 0);
    req_ok(r, out);
}

void h_file_chunk(Req *r)
{
    long long upload_id, index;
    const char *b64;
    if (req_long(r, "upload_id", 1, &upload_id) < 0 ||
        req_nonneg(r, "index", 1, &index) < 0 ||
        req_string(r, "content_b64", 0, TF_FRAME_NORMAL_MAX, 1, &b64) < 0)
        return;

    if (atomic_load(&r->c->transfer_id) != upload_id)
    {
        req_error(r, TF_ERR_PERMISSION_DENIED, "upload_id does not match this bound socket");
        return;
    }

    unsigned char raw[TF_CHUNK_RAW_MAX];
    size_t raw_len = 0;
    if (tf_b64_decode(b64, raw, sizeof(raw), &raw_len) < 0 || raw_len == 0)
    {
        req_error(r, TF_ERR_INVALID_CHUNK, "invalid base64 chunk payload");
        return;
    }

    time_t now = time(NULL);
    FILE *fp = NULL;
    EVP_MD_CTX *sha = NULL;
    long long expected_index = 0;

    pthread_mutex_lock(&transfer_mutex);
    UploadSlot *u = find_upload(upload_id);
    if (u == NULL || u->bound_conn_id != r->c->id)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld not found", upload_id);
        return;
    }
    if (u->revoked || u->state == UP_EXPIRED || (now - u->last_active > transfer_ttl))
    {
        if (!u->in_use)
            upload_discard_temp(u);
        u->state = UP_EXPIRED;
        snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_TRANSFER_EXPIRED, "upload transfer expired or revoked");
        return;
    }
    if (u->state != UP_BOUND || u->in_use)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INVALID_REQUEST, "upload is not accepting chunks");
        return;
    }
    if (index != u->next_index)
    {
        expected_index = u->next_index;
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INVALID_CHUNK, "expected chunk index %lld, got %lld", expected_index, index);
        return;
    }
    if (u->bytes_received + (long long)raw_len > u->declared_size ||
        u->bytes_received + (long long)raw_len > TF_FILE_MAX)
    {
        // Slide 32: reject chunk and clean incomplete upload when size exceeded.
        upload_discard_temp(u);
        u->state = UP_FAILED;
        snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_FILE_TOO_LARGE);
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_FILE_TOO_LARGE, "received bytes exceed declared file size");
        return;
    }
    u->in_use = 1;
    fp = u->fp;
    sha = u->sha_ctx;
    pthread_mutex_unlock(&transfer_mutex);

    // Disk write + SHA-256 update happen without holding any mutex.
    int write_ok = (fwrite(raw, 1, raw_len, fp) == raw_len) &&
                   (EVP_DigestUpdate(sha, raw, raw_len) == 1);

    long long new_next = 0;
    pthread_mutex_lock(&transfer_mutex);
    u->in_use = 0;
    if (!write_ok)
    {
        upload_discard_temp(u);
        u->state = UP_FAILED;
        snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_INTERNAL_ERROR);
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INTERNAL_ERROR, "cannot write upload chunk");
        return;
    }
    u->next_index++;
    u->bytes_received += (long long)raw_len;
    u->last_active = time(NULL);
    new_next = u->next_index;
    if (u->revoked || u->conn_closed)
    {
        upload_discard_temp(u);
        u->state = u->revoked ? UP_EXPIRED : UP_FAILED;
        snprintf(u->err_code, sizeof(u->err_code), "%s",
                 u->revoked ? TF_ERR_TRANSFER_EXPIRED : TF_ERR_UPLOAD_INCOMPLETE);
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_TRANSFER_EXPIRED, "upload transfer was revoked");
        return;
    }
    pthread_mutex_unlock(&transfer_mutex);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "upload_id", (double)upload_id);
    cJSON_AddNumberToObject(out, "next_index", (double)new_next);
    req_ok(r, out);
}

void h_finish_upload(Req *r)
{
    long long upload_id;
    if (req_long(r, "upload_id", 1, &upload_id) < 0)
        return;

    int role = atomic_load(&r->c->role);
    time_t now = time(NULL);

    long long task_id = 0, project_id = 0, user_id = 0, declared_size = 0;
    char file_name[4 * FILE_NAME_MAX + 1] = "";
    char temp_path[640] = "";
    FILE *fp = NULL;
    EVP_MD_CTX *sha = NULL;
    int already_done = 0;

    pthread_mutex_lock(&transfer_mutex);
    UploadSlot *u = find_upload(upload_id);
    if (u == NULL)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld does not exist", upload_id);
        return;
    }
    if (role == CONN_UPLOAD && (atomic_load(&r->c->transfer_id) != upload_id || u->bound_conn_id != r->c->id))
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_PERMISSION_DENIED, "upload_id does not match this bound socket");
        return;
    }
    if (role == CONN_MAIN && u->user_id != req_user(r))
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld does not exist", upload_id);
        return;
    }

    user_id = u->user_id;
    if (u->state == UP_COMPLETED)
        already_done = 1;
    else if (u->revoked || u->state == UP_EXPIRED ||
             (u->state == UP_PENDING && now > u->expires_at) ||
             (u->state == UP_BOUND && now - u->last_active > transfer_ttl))
    {
        if (!u->in_use)
            upload_discard_temp(u);
        u->state = UP_EXPIRED;
        snprintf(u->err_code, sizeof(u->err_code), "%s", TF_ERR_TRANSFER_EXPIRED);
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_TRANSFER_EXPIRED, "upload transfer expired or revoked");
        return;
    }
    else if (u->state == UP_PENDING)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_UPLOAD_INCOMPLETE, "upload was never bound on a file socket");
        return;
    }
    else if (u->state != UP_BOUND || u->in_use)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INVALID_REQUEST, "upload cannot be finished in state %s", upload_state_name(u->state));
        return;
    }
    else if (u->bytes_received != u->declared_size)
    {
        long long got = u->bytes_received, want = u->declared_size;
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_UPLOAD_INCOMPLETE, "received %lld of %lld bytes", got, want);
        return;
    }
    else
    {
        // Take ownership of fp/sha_ctx/temp_path so we finalize outside transfer_mutex.
        u->in_use = 1;
        task_id = u->task_id;
        project_id = u->project_id;
        declared_size = u->declared_size;
        snprintf(file_name, sizeof(file_name), "%s", u->file_name);
        snprintf(temp_path, sizeof(temp_path), "%s", u->temp_path);
        fp = u->fp;
        sha = u->sha_ctx;
        u->fp = NULL;
        u->sha_ctx = NULL;
        u->temp_path[0] = '\0';
    }
    pthread_mutex_unlock(&transfer_mutex);

    // Effective user_id for require_member() when FINISH_UPLOAD runs on the file socket.
    r->user_override = user_id;

    if (already_done)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "upload %lld was already finished", upload_id);
        return;
    }

    int flush_ok = (fp != NULL && fflush(fp) == 0 && fclose(fp) == 0);
    unsigned char digest[32];
    unsigned int dlen = 0;
    int sha_ok = (sha != NULL && EVP_DigestFinal_ex(sha, digest, &dlen) == 1 && dlen == 32);
    if (sha)
        EVP_MD_CTX_free(sha);

    char sha_hex[TF_SHA256_HEX_LEN + 1];
    char rand_hex[33];
    char final_path[640];
    if (!flush_ok || !sha_ok || tf_random_hex(16, rand_hex) < 0)
    {
        unlink(temp_path);
        upload_fail(u, TF_ERR_INTERNAL_ERROR);
        req_error(r, TF_ERR_INTERNAL_ERROR, "failed to finalize uploaded file");
        return;
    }
    tf_bytes_to_hex(digest, 32, sha_hex);

    // Server-generated storage path only; client file_name is never used on disk (slide 20).
    snprintf(final_path, sizeof(final_path), "%s/file_%lld_%s.bin", storage_root, upload_id, rand_hex);
    if (rename(temp_path, final_path) < 0)
    {
        unlink(temp_path);
        upload_fail(u, TF_ERR_INTERNAL_ERROR);
        req_error(r, TF_ERR_INTERNAL_ERROR, "cannot move uploaded file to storage");
        return;
    }

    if (req_begin(r))
    {
        unlink(final_path);
        upload_fail(u, NULL);
        return;
    }

    if (require_member(r, project_id) < 0)
    {
        unlink(final_path);
        upload_fail(u, TF_ERR_PERMISSION_DENIED);
        return;
    }

    char now_str[TF_TIMESTAMP_LEN + 1];
    db_time(now_str, 0);
    if (db_run("INSERT INTO files(task_id, name, size_bytes, sha256, uploader_id, storage_path, created_at) "
               "VALUES (?, ?, ?, ?, ?, ?, ?)",
               "isisiss", task_id, file_name, declared_size, sha_hex, user_id, final_path, now_str))
    {
        unlink(final_path);
        upload_fail(u, TF_ERR_INTERNAL_ERROR);
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long file_id = db_last_id();
    log_line("conn#%lu upload#%lld completed -> file#%lld on task#%lld (%lld bytes, sha256=%.12s...)",
             r->c->id, upload_id, file_id, task_id, declared_size, sha_hex);

    pthread_mutex_lock(&transfer_mutex);
    u->in_use = 0;
    u->state = UP_COMPLETED;
    u->file_id = file_id;
    snprintf(u->sha256, sizeof(u->sha256), "%s", sha_hex);
    pthread_mutex_unlock(&transfer_mutex);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "file_id", (double)file_id);
    cJSON_AddStringToObject(out, "hash", sha_hex);
    req_ok(r, out);

    // Notify project members after commit (design slides 25, 26, 40).
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddNumberToObject(ev, "project_id", (double)project_id);
    cJSON_AddNumberToObject(ev, "task_id", (double)task_id);
    cJSON_AddNumberToObject(ev, "file_id", (double)file_id);
    cJSON_AddStringToObject(ev, "name", file_name);
    cJSON_AddNumberToObject(ev, "size_bytes", (double)declared_size);
    cJSON_AddStringToObject(ev, "hash", sha_hex);
    cJSON_AddNumberToObject(ev, "uploader_id", (double)user_id);
    push_to_project(r, TF_EV_FILE_ATTACHED, project_id, ev);
}

void h_cancel_upload(Req *r)
{
    long long upload_id;
    if (req_long(r, "upload_id", 1, &upload_id) < 0)
        return;

    int role = atomic_load(&r->c->role);
    pthread_mutex_lock(&transfer_mutex);
    UploadSlot *u = find_upload(upload_id);
    if (u == NULL)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld does not exist", upload_id);
        return;
    }
    if (role == CONN_UPLOAD && (atomic_load(&r->c->transfer_id) != upload_id || u->bound_conn_id != r->c->id))
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_PERMISSION_DENIED, "upload_id does not match this bound socket");
        return;
    }
    if (role == CONN_MAIN && u->user_id != req_user(r))
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "upload %lld does not exist", upload_id);
        return;
    }
    if (u->state == UP_COMPLETED)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INVALID_REQUEST, "upload already completed");
        return;
    }
    u->revoked = 1;
    if (!u->in_use)
    {
        upload_discard_temp(u);
        u->state = UP_CANCELLED;
    }
    pthread_mutex_unlock(&transfer_mutex);

    log_line("conn#%lu upload#%lld cancelled", r->c->id, upload_id);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "upload_id", (double)upload_id);
    cJSON_AddStringToObject(out, "status", "CANCELLED");
    req_ok(r, out);
}

// ---- Download handlers (design slides 27, 41) -------------------------------

void h_download_file(Req *r)
{
    long long file_id;
    if (req_long(r, "file_id", 1, &file_id) < 0 || req_begin(r))
        return;

    sqlite3_stmt *st = db_prepare(
        "SELECT f.task_id, t.project_id, f.name, f.size_bytes, f.sha256, f.storage_path "
        "FROM files f JOIN tasks t ON t.id = f.task_id WHERE f.id = ?",
        "i", file_id);
    long long task_id = 0, project_id = 0, size_bytes = 0;
    char name[4 * FILE_NAME_MAX + 1] = "";
    char sha256[TF_SHA256_HEX_LEN + 1] = "";
    char storage_path[640] = "";
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        task_id = sqlite3_column_int64(st, 0);
        project_id = sqlite3_column_int64(st, 1);
        snprintf(name, sizeof(name), "%s", COL_TEXT(st, 2));
        size_bytes = sqlite3_column_int64(st, 3);
        snprintf(sha256, sizeof(sha256), "%s", COL_TEXT(st, 4));
        snprintf(storage_path, sizeof(storage_path), "%s", COL_TEXT(st, 5));
    }
    sqlite3_finalize(st);
    if (task_id == 0)
    {
        req_error(r, TF_ERR_NOT_FOUND, "file %lld does not exist", file_id);
        return;
    }
    if (require_member(r, project_id) < 0)
        return;

    char token[TOKEN_HEX_LEN + 1];
    if (tf_random_hex(TOKEN_BYTES, token) < 0)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "cannot generate download token");
        return;
    }

    time_t now = time(NULL);
    time_t exp = now + transfer_ttl;
    long long download_id = 0;

    pthread_mutex_lock(&transfer_mutex);
    DownloadSlot *d = alloc_download_slot(now);
    if (d)
    {
        memset(d, 0, sizeof(*d));
        d->active = 1;
        d->download_id = next_download_id++;
        d->file_id = file_id;
        d->task_id = task_id;
        d->project_id = project_id;
        d->user_id = req_user(r);
        d->owner_conn_id = r->c->id;
        snprintf(d->token, sizeof(d->token), "%s", token);
        snprintf(d->name, sizeof(d->name), "%s", name);
        d->size_bytes = size_bytes;
        snprintf(d->sha256, sizeof(d->sha256), "%s", sha256);
        snprintf(d->storage_path, sizeof(d->storage_path), "%s", storage_path);
        d->expires_at = exp;
        download_id = d->download_id;
    }
    pthread_mutex_unlock(&transfer_mutex);

    if (download_id == 0)
    {
        req_error(r, TF_ERR_BUSY, "too many active downloads, retry later");
        return;
    }

    log_line("conn#%lu user %lld requested download#%lld for file#%lld (%lld bytes)",
             r->c->id, req_user(r), download_id, file_id, size_bytes);
    char exp_str[TF_TIMESTAMP_LEN + 1];
    format_utc(exp, exp_str);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "download_id", (double)download_id);
    cJSON_AddStringToObject(out, "token", token);
    cJSON_AddStringToObject(out, "name", name);
    cJSON_AddNumberToObject(out, "size", (double)size_bytes);
    cJSON_AddStringToObject(out, "hash", sha256);
    cJSON_AddStringToObject(out, "expires_at", exp_str);
    req_ok(r, out);
}

void h_bind_download(Req *r)
{
    const char *token;
    long long want_id = 0;
    if (req_string(r, "token", 1, 128, 1, &token) < 0 ||
        req_long(r, "download_id", 0, &want_id) < 0)
        return;

    time_t now = time(NULL);
    long long download_id = 0;
    const char *err_code = TF_ERR_TRANSFER_EXPIRED;
    const char *err_msg = "download token invalid or expired";

    pthread_mutex_lock(&transfer_mutex);
    if (strlen(token) == TOKEN_HEX_LEN)
    {
        for (int i = 0; i < MAX_DOWNLOADS; i++)
        {
            DownloadSlot *d = &downloads[i];
            if (!d->active)
                continue;
            if (CRYPTO_memcmp(token, d->token, TOKEN_HEX_LEN) == 0)
            {
                if (want_id > 0 && d->download_id != want_id)
                {
                    err_code = TF_ERR_INVALID_REQUEST;
                    err_msg = "download_id does not match token";
                }
                else if (d->revoked || d->done || d->bound || now > d->expires_at)
                {
                    err_code = TF_ERR_TRANSFER_EXPIRED;
                    err_msg = "download token expired, revoked or already used";
                }
                else
                {
                    d->bound = 1;
                    d->bound_conn_id = r->c->id;
                    download_id = d->download_id;
                }
                break;
            }
        }
    }
    pthread_mutex_unlock(&transfer_mutex);

    if (download_id == 0)
    {
        req_error(r, err_code, "%s", err_msg);
        return;
    }

    atomic_store(&r->c->role, CONN_DOWNLOAD);
    atomic_store(&r->c->transfer_id, download_id);
    log_line("conn#%lu bound download#%lld", r->c->id, download_id);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "download_id", (double)download_id);
    req_ok(r, out);
}

static void send_transfer_failed(Conn *c, long long download_id, const char *code, const char *msg)
{
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
    cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_TRANSFER_FAILED);
    cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
    cJSON_AddNumberToObject(data, "download_id", (double)download_id);
    cJSON *err = cJSON_AddObjectToObject(data, TF_F_ERROR);
    cJSON_AddStringToObject(err, TF_F_CODE, code);
    cJSON_AddStringToObject(err, TF_F_MESSAGE, msg);
    conn_send_json(c, ev);
    cJSON_Delete(ev);
}

void h_read_file(Req *r)
{
    long long download_id, offset = 0;
    if (req_long(r, "download_id", 1, &download_id) < 0 ||
        req_nonneg(r, "offset", 0, &offset) < 0)
        return;
    if (offset != 0)
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "only offset 0 is supported");
        return;
    }
    if (atomic_load(&r->c->transfer_id) != download_id)
    {
        req_error(r, TF_ERR_PERMISSION_DENIED, "download_id does not match this bound socket");
        return;
    }

    time_t now = time(NULL);
    long long file_id = 0, project_id = 0, user_id = 0, size_bytes = 0;
    char sha256[TF_SHA256_HEX_LEN + 1] = "";
    char storage_path[640] = "";

    pthread_mutex_lock(&transfer_mutex);
    DownloadSlot *d = find_download(download_id);
    if (d == NULL || d->bound_conn_id != r->c->id)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_NOT_FOUND, "download %lld not found", download_id);
        return;
    }
    if (d->revoked || d->done || now > d->expires_at)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_TRANSFER_EXPIRED, "download grant expired or revoked");
        return;
    }
    if (d->streaming || d->in_use)
    {
        pthread_mutex_unlock(&transfer_mutex);
        req_error(r, TF_ERR_INVALID_REQUEST, "download already started");
        return;
    }
    d->streaming = 1;
    d->in_use = 1;
    file_id = d->file_id;
    project_id = d->project_id;
    user_id = d->user_id;
    size_bytes = d->size_bytes;
    snprintf(sha256, sizeof(sha256), "%s", d->sha256);
    snprintf(storage_path, sizeof(storage_path), "%s", d->storage_path);
    pthread_mutex_unlock(&transfer_mutex);

    // Recheck membership and file existence before streaming (design slide 27).
    r->user_override = user_id;
    if (req_begin(r))
    {
        download_finish(d);
        return;
    }
    sqlite3_stmt *st = db_prepare("SELECT COUNT(*) FROM files WHERE id = ?", "i", file_id);
    int exists = (st && sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) > 0);
    sqlite3_finalize(st);
    int access_ok = exists && (require_member(r, project_id) == 0);
    if (!exists)
        req_error(r, TF_ERR_NOT_FOUND, "file %lld does not exist", file_id);
    req_end(r); // release db_lock BEFORE opening/streaming the file!

    if (!access_ok)
    {
        download_finish(d);
        return;
    }

    FILE *fp = fopen(storage_path, "rb");
    if (fp == NULL)
    {
        download_finish(d);
        req_error(r, TF_ERR_INTERNAL_ERROR, "stored file is missing");
        return;
    }

    // READ_FILE gets one RES OK first; subsequent chunks and completion are EVENTs (slide 27).
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddNumberToObject(ack, "download_id", (double)download_id);
    cJSON_AddNumberToObject(ack, "size", (double)size_bytes);
    cJSON_AddStringToObject(ack, "hash", sha256);
    req_send_ok_now(r, ack);

    unsigned char raw[TF_CHUNK_RAW_MAX];
    char b64[TF_B64_ENC_SIZE(TF_CHUNK_RAW_MAX)];
    long long index = 0;
    long long sent_bytes = 0;
    int ok = 1;
    const char *fail_code = TF_ERR_INTERNAL_ERROR;
    const char *fail_msg = "file stream interrupted";

    for (;;)
    {
        int aborted = 0;
        pthread_mutex_lock(&transfer_mutex);
        aborted = d->revoked || d->conn_closed;
        pthread_mutex_unlock(&transfer_mutex);
        if (aborted)
        {
            ok = 0;
            fail_code = TF_ERR_TRANSFER_EXPIRED;
            fail_msg = "download transfer revoked";
            break;
        }

        size_t n = fread(raw, 1, sizeof(raw), fp);
        if (n > 0)
        {
            tf_b64_encode(raw, n, b64);
            cJSON *ev = cJSON_CreateObject();
            cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
            cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_FILE_CHUNK);
            cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
            cJSON_AddNumberToObject(data, "download_id", (double)download_id);
            cJSON_AddNumberToObject(data, "index", (double)index);
            cJSON_AddStringToObject(data, "content_b64", b64);
            int rc = conn_send_json(r->c, ev);
            cJSON_Delete(ev);
            if (rc < 0)
            {
                ok = 0;
                break;
            }
            index++;
            sent_bytes += (long long)n;
        }
        if (n < sizeof(raw))
        {
            if (ferror(fp))
            {
                ok = 0;
                fail_code = TF_ERR_INTERNAL_ERROR;
                fail_msg = "disk read error";
            }
            break;
        }
    }
    fclose(fp);

    if (ok && sent_bytes != size_bytes)
    {
        ok = 0;
        fail_code = TF_ERR_INTERNAL_ERROR;
        fail_msg = "stored file size mismatch";
    }

    if (ok)
    {
        log_line("conn#%lu download#%lld completed (%lld bytes)", r->c->id, download_id, size_bytes);
        cJSON *ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, TF_F_KIND, TF_KIND_EVENT);
        cJSON_AddStringToObject(ev, TF_F_TYPE, TF_EV_DOWNLOAD_COMPLETE);
        cJSON *data = cJSON_AddObjectToObject(ev, TF_F_DATA);
        cJSON_AddNumberToObject(data, "download_id", (double)download_id);
        cJSON_AddNumberToObject(data, "size", (double)size_bytes);
        cJSON_AddStringToObject(data, "hash", sha256);
        conn_send_json(r->c, ev);
        cJSON_Delete(ev);
    }
    else if (!atomic_load(&r->c->closing))
    {
        send_transfer_failed(r->c, download_id, fail_code, fail_msg);
    }

    download_finish(d);
}
