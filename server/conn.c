#include "conn.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "net.h"

Conn *conn_new(int fd, SSL *ssl, unsigned long id, const char *label)
{
    Conn *c = calloc(1, sizeof(*c));
    if (c == NULL)
        return NULL;
    c->fd = fd;
    c->ssl = ssl;
    c->id = id;
    snprintf(c->label, sizeof(c->label), "%s", label);
    atomic_init(&c->refs, 1); // the I/O thread's table entry
    atomic_init(&c->busy, 0);
    atomic_init(&c->closing, 0);
    atomic_init(&c->user_id, 0);
    atomic_init(&c->role, CONN_MAIN);
    atomic_init(&c->transfer_id, 0);
    pthread_mutex_init(&c->send_mutex, NULL);
    frame_buf_init(&c->rbuf);
    return c;
}

void conn_ref(Conn *c)
{
    atomic_fetch_add(&c->refs, 1);
}

void conn_unref(Conn *c)
{
    if (atomic_fetch_sub(&c->refs, 1) != 1)
        return;
    // Last holder: nobody can send on this fd any more, so it is safe to close.
    log_line("conn#%lu freed", c->id);
    tls_close(c->ssl);
    c->ssl = NULL;
    close(c->fd);
    frame_buf_free(&c->rbuf);
    pthread_mutex_destroy(&c->send_mutex);
    free(c);
}

void conn_close_later(Conn *c)
{
    atomic_store(&c->closing, 1);
    net_wake();
}

int conn_send(Conn *c, const char *body, size_t len)
{
    if (atomic_load(&c->closing))
        return -1;
    pthread_mutex_lock(&c->send_mutex);
    log_frame("SEND", c->id, body, len);
    int result = tls_send_frame(c->fd, c->ssl, body, len);
    pthread_mutex_unlock(&c->send_mutex);
    if (result < 0)
    {
        log_line("conn#%lu send failed, closing", c->id);
        conn_close_later(c);
    }
    return result;
}

int conn_send_json(Conn *c, const cJSON *json)
{
    char *text = cJSON_PrintUnformatted(json);
    if (text == NULL)
        return -1;
    int result = conn_send(c, text, strlen(text));
    cJSON_free(text);
    return result;
}
