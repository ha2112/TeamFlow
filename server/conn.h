// One client TCP connection, shared by the I/O thread and workers.
#ifndef TF_CONN_H
#define TF_CONN_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

#include "cJSON.h"
#include "frame.h"
#include "tls.h"

typedef struct Conn
{
    int fd;
    SSL *ssl;           // NULL for plaintext, non-NULL when TLS is enabled
    unsigned long id;   // conn#N in logs
    char label[64];     // ip:port
    atomic_int refs;    // I/O table + each queued/running job; fd closed at 0
    atomic_int busy;    // a job for this connection is queued or running
    atomic_int closing; // a worker or failed send asked the I/O thread to drop it
    atomic_llong user_id; // 0 = GUEST, else the logged-in user (design slide 33)
    pthread_mutex_t send_mutex; // one writer at a time: header + body never interleave
    FrameBuf rbuf;      // I/O thread only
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
