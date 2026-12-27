#include "transfer.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cJSON.h"
#include "frame.h"
#include "protocol.h"
#include "tls.h"
#include "util.h"

static char srv_host[64] = "127.0.0.1";
static int srv_port = TF_DEFAULT_PORT;
static SSL_CTX *srv_ssl_ctx;

static int active_transfers;
static pthread_mutex_t active_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t active_done = PTHREAD_COND_INITIALIZER;

void transfer_init(const char *host, int port, SSL_CTX *ssl_ctx)
{
    snprintf(srv_host, sizeof(srv_host), "%s", host);
    srv_port = port;
    srv_ssl_ctx = ssl_ctx;
}

static void transfer_enter(void)
{
    pthread_mutex_lock(&active_mutex);
    active_transfers++;
    pthread_mutex_unlock(&active_mutex);
}

static void transfer_leave(void)
{
    pthread_mutex_lock(&active_mutex);
    active_transfers--;
    if (active_transfers == 0)
        pthread_cond_broadcast(&active_done);
    pthread_mutex_unlock(&active_mutex);
}

void transfer_wait_all(void)
{
    pthread_mutex_lock(&active_mutex);
    while (active_transfers > 0)
        pthread_cond_wait(&active_done, &active_mutex);
    pthread_mutex_unlock(&active_mutex);
}

static int connect_file_socket(SSL **ssl_out)
{
    *ssl_out = NULL;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)srv_port);
    if (inet_pton(AF_INET, srv_host, &addr.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        close(fd);
        return -1;
    }
    if (srv_ssl_ctx)
    {
        SSL *ssl = tls_connect(srv_ssl_ctx, fd, srv_host);
        if (ssl == NULL)
        {
            close(fd);
            return -1;
        }
        *ssl_out = ssl;
    }
    return fd;
}

// Reads the next JSON frame from fd (TLS or plaintext). Returns parsed cJSON, or NULL on EOF/error.
static cJSON *recv_json(int fd, SSL *ssl, FrameBuf *buf)
{
    char chunk[65536];
    for (;;)
    {
        char *body = NULL;
        uint32_t len = 0;
        int r = frame_next(buf, fd, &body, &len);
        if (r == 1)
        {
            cJSON *msg = cJSON_ParseWithLength(body, len);
            free(body);
            return msg;
        }
        if (r < 0)
            return NULL;

        if (ssl && tls_pending(ssl) == 0)
        {
            struct pollfd pfd = {.fd = fd, .events = POLLIN};
            int pr;
            do
            {
                pr = poll(&pfd, 1, 30000);
            } while (pr < 0 && errno == EINTR);
            if (pr <= 0)
                return NULL;
        }
        int would_block = 0;
        ssize_t n = tls_read_nb(fd, ssl, chunk, sizeof(chunk), &would_block);
        if (n < 0 && would_block)
            continue;
        if (n <= 0)
            return NULL;
        if (frame_buf_append(buf, chunk, (size_t)n) < 0)
            return NULL;
    }
}

// Sends a REQ on a dedicated file socket and waits for its matching RES.
// Takes ownership of data. Returns the parsed RES JSON (caller deletes), or NULL on I/O error.
static cJSON *rpc_file(int fd, SSL *ssl, FrameBuf *buf, long long *next_id, const char *type, cJSON *data)
{
    long long id = (*next_id)++;
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, TF_F_KIND, TF_KIND_REQ);
    cJSON_AddNumberToObject(req, TF_F_ID, (double)id);
    cJSON_AddStringToObject(req, TF_F_TYPE, type);
    cJSON_AddItemToObject(req, TF_F_DATA, data ? data : cJSON_CreateObject());
    char *text = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (text == NULL)
        return NULL;

    int rc = tls_send_frame(fd, ssl, text, strlen(text));
    cJSON_free(text);
    if (rc < 0)
        return NULL;

    for (;;)
    {
        cJSON *msg = recv_json(fd, ssl, buf);
        if (msg == NULL)
            return NULL;
        const cJSON *kind = cJSON_GetObjectItemCaseSensitive(msg, TF_F_KIND);
        const cJSON *rid = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ID);
        if (cJSON_IsString(kind) && strcmp(kind->valuestring, TF_KIND_RES) == 0 &&
            cJSON_IsNumber(rid) && (long long)rid->valuedouble == id)
            return msg;
        cJSON_Delete(msg);
    }
}

static int res_is_ok(const cJSON *res, const char **err_code, const char **err_msg)
{
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(res, TF_F_STATUS);
    if (cJSON_IsString(status) && strcmp(status->valuestring, TF_STATUS_OK) == 0)
        return 1;
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(res, TF_F_ERROR);
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(err, TF_F_CODE);
    const cJSON *msg = cJSON_GetObjectItemCaseSensitive(err, TF_F_MESSAGE);
    if (err_code)
        *err_code = cJSON_IsString(code) ? code->valuestring : "?";
    if (err_msg)
        *err_msg = cJSON_IsString(msg) ? msg->valuestring : "";
    return 0;
}

// ---- Upload worker ----------------------------------------------------------

typedef struct
{
    long long upload_id;
    long long chunk_size;
    long long expected_size;
    char token[129];
    char local_path[512];
} UploadJob;

static void *upload_worker(void *arg)
{
    UploadJob *job = arg;
    int fd = -1;
    SSL *ssl = NULL;
    FILE *fp = NULL;
    EVP_MD_CTX *sha = NULL;
    FrameBuf buf;
    frame_buf_init(&buf);
    long long next_id = 1;

    fp = fopen(job->local_path, "rb");
    if (fp == NULL)
    {
        printf("   UPLOAD FAILED upload_id=%lld: cannot open %s\n", job->upload_id, job->local_path);
        goto done;
    }
    sha = EVP_MD_CTX_new();
    if (sha == NULL || EVP_DigestInit_ex(sha, EVP_sha256(), NULL) != 1)
    {
        printf("   UPLOAD FAILED upload_id=%lld: sha256 init error\n", job->upload_id);
        goto done;
    }

    fd = connect_file_socket(&ssl);
    if (fd < 0)
    {
        printf("   UPLOAD FAILED upload_id=%lld: cannot connect file socket\n", job->upload_id);
        goto done;
    }

    // 1. BIND_TRANSFER
    cJSON *bind_data = cJSON_CreateObject();
    cJSON_AddNumberToObject(bind_data, "upload_id", (double)job->upload_id);
    cJSON_AddStringToObject(bind_data, "transfer_token", job->token);
    cJSON *res = rpc_file(fd, ssl, &buf, &next_id, TF_REQ_BIND_TRANSFER, bind_data);
    const char *ec = NULL, *em = NULL;
    if (res == NULL || !res_is_ok(res, &ec, &em))
    {
        printf("   UPLOAD FAILED upload_id=%lld: BIND_TRANSFER %s %s\n", job->upload_id,
               ec ? ec : "IO_ERROR", em ? em : "");
        cJSON_Delete(res);
        goto done;
    }
    cJSON_Delete(res);

    // 2. FILE_CHUNK loop
    size_t step = (job->chunk_size > 0 && job->chunk_size <= TF_CHUNK_RAW_MAX)
                      ? (size_t)job->chunk_size
                      : (size_t)TF_CHUNK_RAW_MAX;
    unsigned char raw[TF_CHUNK_RAW_MAX];
    char b64[TF_B64_ENC_SIZE(TF_CHUNK_RAW_MAX)];
    long long index = 0;
    long long sent = 0;

    for (;;)
    {
        size_t n = fread(raw, 1, step, fp);
        if (n > 0)
        {
            EVP_DigestUpdate(sha, raw, n);
            tf_b64_encode(raw, n, b64);

            cJSON *cd = cJSON_CreateObject();
            cJSON_AddNumberToObject(cd, "upload_id", (double)job->upload_id);
            cJSON_AddNumberToObject(cd, "index", (double)index);
            cJSON_AddStringToObject(cd, "content_b64", b64);
            res = rpc_file(fd, ssl, &buf, &next_id, TF_REQ_FILE_CHUNK, cd);
            if (res == NULL || !res_is_ok(res, &ec, &em))
            {
                printf("   UPLOAD FAILED upload_id=%lld: FILE_CHUNK #%lld %s %s\n", job->upload_id, index,
                       ec ? ec : "IO_ERROR", em ? em : "");
                cJSON_Delete(res);
                goto done;
            }
            cJSON_Delete(res);
            index++;
            sent += (long long)n;
        }
        if (n < step)
        {
            if (ferror(fp))
            {
                printf("   UPLOAD FAILED upload_id=%lld: read error\n", job->upload_id);
                goto done;
            }
            break;
        }
    }

    unsigned char digest[32];
    unsigned int dlen = 0;
    char local_hash[TF_SHA256_HEX_LEN + 1];
    if (EVP_DigestFinal_ex(sha, digest, &dlen) != 1 || dlen != 32)
    {
        printf("   UPLOAD FAILED upload_id=%lld: sha256 final error\n", job->upload_id);
        goto done;
    }
    tf_bytes_to_hex(digest, 32, local_hash);

    // 3. FINISH_UPLOAD
    char op[37];
    if (tf_uuid_v4(op) < 0)
        snprintf(op, sizeof(op), "00000000-0000-4000-8000-000000000000");
    cJSON *fin = cJSON_CreateObject();
    cJSON_AddNumberToObject(fin, "upload_id", (double)job->upload_id);
    cJSON_AddStringToObject(fin, TF_F_OPERATION_ID, op);
    res = rpc_file(fd, ssl, &buf, &next_id, TF_REQ_FINISH_UPLOAD, fin);
    if (res == NULL || !res_is_ok(res, &ec, &em))
    {
        printf("   UPLOAD FAILED upload_id=%lld: FINISH_UPLOAD %s %s\n", job->upload_id,
               ec ? ec : "IO_ERROR", em ? em : "");
        cJSON_Delete(res);
        goto done;
    }

    const cJSON *d = cJSON_GetObjectItemCaseSensitive(res, TF_F_DATA);
    const cJSON *jfid = cJSON_GetObjectItemCaseSensitive(d, "file_id");
    const cJSON *jhash = cJSON_GetObjectItemCaseSensitive(d, "hash");
    long long file_id = cJSON_IsNumber(jfid) ? (long long)jfid->valuedouble : 0;
    const char *srv_hash = cJSON_IsString(jhash) ? jhash->valuestring : "";

    if (strcmp(srv_hash, local_hash) != 0 || sent != job->expected_size)
        printf("   UPLOAD WARNING upload_id=%lld file_id=%lld hash/size mismatch (local=%s server=%s)\n",
               job->upload_id, file_id, local_hash, srv_hash);
    else
        printf("   UPLOAD COMPLETE upload_id=%lld file_id=%lld size=%lld sha256=%s\n",
               job->upload_id, file_id, sent, local_hash);
    cJSON_Delete(res);

done:
    if (sha)
        EVP_MD_CTX_free(sha);
    if (fp)
        fclose(fp);
    tls_close(ssl);
    if (fd >= 0)
        close(fd);
    frame_buf_free(&buf);
    free(job);
    transfer_leave();
    return NULL;
}

int transfer_start_upload(long long upload_id, const char *token, long long chunk_size,
                          const char *local_path, long long expected_size)
{
    UploadJob *job = calloc(1, sizeof(*job));
    if (job == NULL)
        return -1;
    job->upload_id = upload_id;
    job->chunk_size = chunk_size;
    job->expected_size = expected_size;
    snprintf(job->token, sizeof(job->token), "%s", token);
    snprintf(job->local_path, sizeof(job->local_path), "%s", local_path);

    transfer_enter();
    pthread_t t;
    if (pthread_create(&t, NULL, upload_worker, job) != 0)
    {
        free(job);
        transfer_leave();
        return -1;
    }
    pthread_detach(t);
    return 0;
}

// ---- Download worker --------------------------------------------------------

typedef struct
{
    long long file_id;
    long long download_id;
    long long expected_size;
    char token[129];
    char expected_hash[TF_SHA256_HEX_LEN + 1];
    char save_path[512];
} DownloadJob;

static void *download_worker(void *arg)
{
    DownloadJob *job = arg;
    int fd = -1;
    SSL *ssl = NULL;
    FILE *fp = NULL;
    EVP_MD_CTX *sha = NULL;
    FrameBuf buf;
    frame_buf_init(&buf);
    long long next_id = 1;
    char part_path[528];
    snprintf(part_path, sizeof(part_path), "%s.part", job->save_path);
    int keep_file = 0;

    sha = EVP_MD_CTX_new();
    if (sha == NULL || EVP_DigestInit_ex(sha, EVP_sha256(), NULL) != 1)
    {
        printf("   DOWNLOAD FAILED file_id=%lld: sha256 init error\n", job->file_id);
        goto done;
    }

    fd = connect_file_socket(&ssl);
    if (fd < 0)
    {
        printf("   DOWNLOAD FAILED file_id=%lld: cannot connect file socket\n", job->file_id);
        goto done;
    }

    // 1. BIND_DOWNLOAD
    cJSON *bind_data = cJSON_CreateObject();
    cJSON_AddStringToObject(bind_data, "token", job->token);
    cJSON *res = rpc_file(fd, ssl, &buf, &next_id, TF_REQ_BIND_DOWNLOAD, bind_data);
    const char *ec = NULL, *em = NULL;
    if (res == NULL || !res_is_ok(res, &ec, &em))
    {
        printf("   DOWNLOAD FAILED file_id=%lld: BIND_DOWNLOAD %s %s\n", job->file_id,
               ec ? ec : "IO_ERROR", em ? em : "");
        cJSON_Delete(res);
        goto done;
    }
    cJSON_Delete(res);

    // 2. READ_FILE -> one RES OK, then EVENT FILE_CHUNK* + EVENT DOWNLOAD_COMPLETE
    cJSON *read_data = cJSON_CreateObject();
    cJSON_AddNumberToObject(read_data, "download_id", (double)job->download_id);
    cJSON_AddNumberToObject(read_data, "offset", 0);
    res = rpc_file(fd, ssl, &buf, &next_id, TF_REQ_READ_FILE, read_data);
    if (res == NULL || !res_is_ok(res, &ec, &em))
    {
        printf("   DOWNLOAD FAILED file_id=%lld: READ_FILE %s %s\n", job->file_id,
               ec ? ec : "IO_ERROR", em ? em : "");
        cJSON_Delete(res);
        goto done;
    }
    cJSON_Delete(res);

    fp = fopen(part_path, "wb");
    if (fp == NULL)
    {
        printf("   DOWNLOAD FAILED file_id=%lld: cannot create %s\n", job->file_id, part_path);
        goto done;
    }

    unsigned char raw[TF_CHUNK_RAW_MAX];
    long long expected_index = 0;
    long long received = 0;

    for (;;)
    {
        cJSON *ev = recv_json(fd, ssl, &buf);
        if (ev == NULL)
        {
            printf("   DOWNLOAD FAILED file_id=%lld: connection closed before completion\n", job->file_id);
            goto done;
        }
        const cJSON *kind = cJSON_GetObjectItemCaseSensitive(ev, TF_F_KIND);
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(ev, TF_F_TYPE);
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(ev, TF_F_DATA);
        if (!cJSON_IsString(kind) || strcmp(kind->valuestring, TF_KIND_EVENT) != 0 ||
            !cJSON_IsString(type) || !cJSON_IsObject(data))
        {
            cJSON_Delete(ev);
            printf("   DOWNLOAD FAILED file_id=%lld: unexpected message on file socket\n", job->file_id);
            goto done;
        }

        if (strcmp(type->valuestring, TF_EV_FILE_CHUNK) == 0)
        {
            const cJSON *jdid = cJSON_GetObjectItemCaseSensitive(data, "download_id");
            const cJSON *jidx = cJSON_GetObjectItemCaseSensitive(data, "index");
            const cJSON *jb64 = cJSON_GetObjectItemCaseSensitive(data, "content_b64");
            size_t raw_len = 0;
            if (!cJSON_IsNumber(jdid) || (long long)jdid->valuedouble != job->download_id ||
                !cJSON_IsNumber(jidx) || (long long)jidx->valuedouble != expected_index ||
                !cJSON_IsString(jb64) ||
                tf_b64_decode(jb64->valuestring, raw, sizeof(raw), &raw_len) < 0)
            {
                cJSON_Delete(ev);
                printf("   DOWNLOAD FAILED file_id=%lld: invalid chunk #%lld\n", job->file_id, expected_index);
                goto done;
            }
            if (raw_len > 0 && (fwrite(raw, 1, raw_len, fp) != raw_len ||
                                EVP_DigestUpdate(sha, raw, raw_len) != 1))
            {
                cJSON_Delete(ev);
                printf("   DOWNLOAD FAILED file_id=%lld: disk write error\n", job->file_id);
                goto done;
            }
            expected_index++;
            received += (long long)raw_len;
            cJSON_Delete(ev);
        }
        else if (strcmp(type->valuestring, TF_EV_DOWNLOAD_COMPLETE) == 0)
        {
            const cJSON *jsize = cJSON_GetObjectItemCaseSensitive(data, "size");
            const cJSON *jhash = cJSON_GetObjectItemCaseSensitive(data, "hash");
            long long ev_size = cJSON_IsNumber(jsize) ? (long long)jsize->valuedouble : -1;
            const char *ev_hash = cJSON_IsString(jhash) ? jhash->valuestring : "";

            unsigned char digest[32];
            unsigned int dlen = 0;
            char actual_hash[TF_SHA256_HEX_LEN + 1] = "";
            int ok = (fflush(fp) == 0 && fclose(fp) == 0);
            fp = NULL;
            if (ok && EVP_DigestFinal_ex(sha, digest, &dlen) == 1 && dlen == 32)
                tf_bytes_to_hex(digest, 32, actual_hash);
            else
                ok = 0;

            if (!ok || received != job->expected_size || received != ev_size ||
                strcmp(actual_hash, job->expected_hash) != 0 ||
                strcmp(actual_hash, ev_hash) != 0)
            {
                printf("   DOWNLOAD FAILED file_id=%lld: integrity check failed (got %lld/%lld sha=%s want=%s)\n",
                       job->file_id, received, job->expected_size, actual_hash, job->expected_hash);
                cJSON_Delete(ev);
                goto done;
            }
            if (rename(part_path, job->save_path) < 0)
            {
                printf("   DOWNLOAD FAILED file_id=%lld: cannot save to %s\n", job->file_id, job->save_path);
                cJSON_Delete(ev);
                goto done;
            }
            keep_file = 1;
            printf("   DOWNLOAD COMPLETE file_id=%lld download_id=%lld size=%lld sha256=%s path=%s\n",
                   job->file_id, job->download_id, received, actual_hash, job->save_path);
            cJSON_Delete(ev);
            break;
        }
        else if (strcmp(type->valuestring, TF_EV_TRANSFER_FAILED) == 0)
        {
            const cJSON *err = cJSON_GetObjectItemCaseSensitive(data, TF_F_ERROR);
            const cJSON *code = cJSON_GetObjectItemCaseSensitive(err, TF_F_CODE);
            const cJSON *msg = cJSON_GetObjectItemCaseSensitive(err, TF_F_MESSAGE);
            printf("   DOWNLOAD FAILED file_id=%lld: %s %s\n", job->file_id,
                   cJSON_IsString(code) ? code->valuestring : "TRANSFER_FAILED",
                   cJSON_IsString(msg) ? msg->valuestring : "");
            cJSON_Delete(ev);
            goto done;
        }
        else
        {
            cJSON_Delete(ev);
        }
    }

done:
    if (sha)
        EVP_MD_CTX_free(sha);
    if (fp)
        fclose(fp);
    if (!keep_file)
        unlink(part_path);
    tls_close(ssl);
    if (fd >= 0)
        close(fd);
    frame_buf_free(&buf);
    free(job);
    transfer_leave();
    return NULL;
}

int transfer_start_download(long long file_id, long long download_id, const char *token,
                            long long expected_size, const char *expected_hash,
                            const char *save_path)
{
    DownloadJob *job = calloc(1, sizeof(*job));
    if (job == NULL)
        return -1;
    job->file_id = file_id;
    job->download_id = download_id;
    job->expected_size = expected_size;
    snprintf(job->token, sizeof(job->token), "%s", token);
    snprintf(job->expected_hash, sizeof(job->expected_hash), "%s", expected_hash);
    snprintf(job->save_path, sizeof(job->save_path), "%s", save_path);

    transfer_enter();
    pthread_t t;
    if (pthread_create(&t, NULL, download_worker, job) != 0)
    {
        free(job);
        transfer_leave();
        return -1;
    }
    pthread_detach(t);
    return 0;
}
