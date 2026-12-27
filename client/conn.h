// Client main-socket transport (TLS/plaintext), pending-request table, and idle PING liveness.
#ifndef TF_CLIENT_CONN_H
#define TF_CLIENT_CONN_H

#include "cJSON.h"
#include "tls.h"

typedef struct
{
    int want_gantt;     // 1 when GET_TASKS was triggered by 'gantt'
    long long ref_id;   // file_id for DOWNLOAD_FILE, task_id for UPLOAD_FILE
    long long ref_size; // local file size for UPLOAD_FILE
    const char *path;   // local_path for UPLOAD_FILE or save_path for DOWNLOAD_FILE
} ReqOpts;

typedef struct
{
    long long id;
    char type[32];
    int want_gantt;
    long long ref_id;
    long long ref_size;
    char path[512];
} PendingReq;

// Connects to host:port (with optional TLS) and launches receive + idle PING threads. Returns 0 or -1.
int client_conn_start(const char *host, int port, SSL_CTX *ssl_ctx);

// Waits briefly for replies/transfers in flight, stops threads, and closes the socket.
void client_conn_stop(void);

// Request senders (each takes ownership of data).
long long client_send(const char *type, cJSON *data);
long long client_send_opts(const char *type, cJSON *data, ReqOpts opts);
// Adds a fresh UUID v4 operation_id to data and sends the mutation REQ.
long long client_send_mutation(const char *type, cJSON *data, long long ref_id);

// Matches and removes a pending request by id. Returns 1 if found.
int client_pending_take(long long id, PendingReq *out);

#endif
