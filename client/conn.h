// Client main-socket transport, pending-request table, PING liveness, reconnect & catch-up.
#ifndef TF_CLIENT_CONN_H
#define TF_CLIENT_CONN_H

#include "cJSON.h"
#include "protocol.h"
#include "tls.h"

typedef struct
{
    int want_gantt;     // 1 when GET_TASKS was triggered by 'gantt'
    int is_relogin;     // 1 when LOGIN was triggered automatically after reconnect
    int retry;          // 1 to retain data JSON (with operation_id) across disconnects
    long long ref_id;   // file_id for DOWNLOAD_FILE, project_id/peer_id for tracking
    long long ref_size; // local file size for UPLOAD_FILE
    const char *path;   // local_path for UPLOAD_FILE or save_path for DOWNLOAD_FILE
    const char *login_user;
    const char *login_pass;
} ReqOpts;

typedef struct
{
    long long id;
    char type[32];
    int want_gantt;
    int is_relogin;
    long long ref_id;
    long long ref_size;
    char path[512];
    char login_user[4 * TF_USERNAME_MAX + 1];
    char login_pass[4 * TF_PASSWORD_MAX + 1];
    char *retry_data_json; // caller frees via cJSON_free()
} PendingReq;

// Connects to host:port (with optional TLS) and launches receive + ping threads. Returns 0 or -1.
int client_conn_start(const char *host, int port, SSL_CTX *ssl_ctx, int idle_sec, int timeout_sec);
// Waits briefly for pending replies/transfers, stops threads, and closes the socket.
void client_conn_stop(void);

// Request senders (each takes ownership of data).
long long client_send(const char *type, cJSON *data);
long long client_send_opts(const char *type, cJSON *data, ReqOpts opts);
// Adds a fresh UUID v4 operation_id and retains the mutation for retry if disconnected.
long long client_send_mutation(const char *type, cJSON *data, long long ref_id);

// Pending-request lookup called by render.c when a RES arrives.
int client_pending_take(long long id, PendingReq *out);

// Session & catch-up state updated by render.c.
void client_session_set_login(const char *user, const char *pass);
void client_session_clear_login(void);
void client_track_project(long long project_id, long long msg_id);
void client_track_dm_peer(long long peer_id, long long msg_id);
void client_resync_after_relogin(void);

#endif
