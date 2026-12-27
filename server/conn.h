// One client TCP connection, shared by the I/O thread and workers.
#ifndef TF_CONN_H
#define TF_CONN_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

#include "cJSON.h"
#include "frame.h"
#include "tls.h"

enum
{
    CONN_MAIN = 0,     // guest or logged-in main session
    CONN_UPLOAD = 1,   // bound upload file socket (design slide 17)
    CONN_DOWNLOAD = 2, // bound download file socket
};

typedef struct Conn
{
    int fd;
    SSL *ssl;                 // NULL for plaintext, non-NULL when TLS is enabled
    unsigned long id;         // conn#N in logs
    char label[64];           // ip:port
    atomic_int refs;          // I/O table + each queued/running job; fd closed at 0
    atomic_int busy;          // a job for this connection is queued or running
    atomic_int closing;       // a worker or failed send asked the I/O thread to drop it
    atomic_llong user_id;     // 0 = GUEST (or file socket), else the logged-in user (slide 33)
    atomic_int role;          // CONN_MAIN / CONN_UPLOAD / CONN_DOWNLOAD
    atomic_llong transfer_id; // bound upload_id or download_id
    pthread_mutex_t send_mutex; // serializes writes (and all SSL_read/SSL_write when ssl != NULL)
    FrameBuf rbuf;            // I/O thread only
} Conn;

Conn *conn_new(int fd, SSL *ssl, unsigned long id, const char *label);
void conn_ref(Conn *c);
void conn_unref(Conn *c);

// Prints, logs and sends one frame. On failure marks the connection closing.
int conn_send(Conn *c, const char *body, size_t len);
// Serializes and sends; does not free json.
int conn_send_json(Conn *c, const cJSON *json);
// Ask the I/O thread to drop the connection after the current job.
void conn_close_later(Conn *c);

#endif
