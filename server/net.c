#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "conn.h"
#include "dispatch.h"
#include "handlers.h"
#include "log.h"
#include "pool.h"
#include "protocol.h"
#include "session.h"

#define MAX_CONNS 128
#define LISTENQ 16
#define RECV_CHUNK 65536
// Stop reading a socket once this much is buffered: TCP flow control slows a flooding peer.
#define RBUF_LIMIT (TF_FRAME_HEADER_SIZE + TF_FRAME_HARD_MAX)

static Conn *conns[MAX_CONNS]; // I/O thread only
static int active;
static int wake_pipe[2] = {-1, -1};

void net_wake(void)
{
    char b = 1;
    // Non-blocking: if the pipe is already full a wakeup is pending anyway.
    ssize_t ignored = write(wake_pipe[1], &b, 1);
    (void)ignored;
}

static void drop(int slot, const char *why)
{
    Conn *c = conns[slot];
    conns[slot] = NULL;
    active--;
    log_line("conn#%lu %s closed (%s), active=%d", c->id, c->label, why, active);
    printf("[INFO] conn#%lu %s closed (%s)\n", c->id, c->label, why);
    shutdown(c->fd, SHUT_RDWR);
    session_remove(c);     // no more pushes to it
    file_on_conn_close(c); // revoke owned transfer grants / abort bound upload (slide 33)
    call_on_conn_leave(c); // detach from any active call and release ref
    conn_unref(c);         // the fd itself closes when the last job lets go
}

// Hands buffered frames to the pool, one in flight per connection.
static void feed(int slot)
{
    Conn *c = conns[slot];
    while (!atomic_load(&c->busy) && !atomic_load(&c->closing))
    {
        char *body;
        uint32_t len;
        int r = frame_next(&c->rbuf, c->fd, &body, &len);
        if (r == 0)
            return;
        if (r < 0)
        {
            if (r == -1)
            {
                const char *code = len == 0 ? TF_ERR_PROTOCOL_ERROR : TF_ERR_MESSAGE_TOO_LARGE;
                log_line("conn#%lu RECV rejected frame len=%u", c->id, (unsigned)len);
                dispatch_protocol_error(c, code, len == 0 ? "zero-length frame" : "frame above 256 KiB");
            }
            drop(slot, "bad frame");
            return;
        }
        log_frame("RECV", c->id, body, len);

        atomic_store(&c->busy, 1);
        conn_ref(c);
        Job job = {c, body, len};
        if (pool_submit(job) < 0)
        {
            // Queue full: answer BUSY here and keep going with the next frame.
            atomic_store(&c->busy, 0);
            conn_unref(c);
            log_line("conn#%lu queue full, BUSY", c->id);
            dispatch_busy(c, body, len);
            free(body);
        }
    }
}

static void accept_one(int listenfd)
{
    static unsigned long next_id = 1;
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);
    int fd = accept(listenfd, (struct sockaddr *)&peer, &peer_len);
    if (fd < 0)
    {
        if (errno != EINTR)
            perror("accept");
        return;
    }

    char ip[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip)) == NULL)
        snprintf(ip, sizeof(ip), "unknown");
    char label[64];
    snprintf(label, sizeof(label), "%s:%u", ip, ntohs(peer.sin_port));

    int slot;
    for (slot = 0; slot < MAX_CONNS && conns[slot] != NULL; slot++)
        ;
    if (slot == MAX_CONNS || fd >= FD_SETSIZE)
    {
        log_line("refused %s: connection limit", label);
        close(fd);
        return;
    }

    // Bound how long one slow receiver can hold a worker in send().
    struct timeval send_timeout = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));

    Conn *c = conn_new(fd, next_id++, label);
    if (c == NULL)
    {
        close(fd);
        return;
    }
    conns[slot] = c;
    session_add(c);
    active++;
    log_line("conn#%lu %s accepted, active=%d", c->id, label, active);
    printf("[INFO] conn#%lu %s connected\n", c->id, label);
}

int net_run(int port)
{
    int listenfd = socket(AF_INET, SOCK_STREAM, 0);
    if (listenfd < 0)
    {
        perror("socket");
        return -1;
    }
    int reuse = 1;
    setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);
    if (bind(listenfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(listenfd, LISTENQ) < 0)
    {
        perror("bind/listen");
        close(listenfd);
        return -1;
    }

    if (pipe(wake_pipe) < 0)
    {
        perror("pipe");
        return -1;
    }
    fcntl(wake_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(wake_pipe[1], F_SETFL, O_NONBLOCK);

    printf("[INFO] TeamFlow server listening on port %d\n", port);
    fflush(stdout);
    log_line("listening on port %d", port);

    static char chunk[RECV_CHUNK];
    for (;;)
    {
        // Drop connections a worker marked, and feed frames already buffered.
        for (int i = 0; i < MAX_CONNS; i++)
        {
            if (conns[i] == NULL)
                continue;
            if (atomic_load(&conns[i]->closing) && !atomic_load(&conns[i]->busy))
                drop(i, "closed by server");
            else
                feed(i);
        }

        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listenfd, &readable);
        FD_SET(wake_pipe[0], &readable);
        int maxfd = listenfd > wake_pipe[0] ? listenfd : wake_pipe[0];
        for (int i = 0; i < MAX_CONNS; i++)
        {
            Conn *c = conns[i];
            // A busy connection is not read: its requests are handled in order.
            if (c == NULL || atomic_load(&c->busy) || c->rbuf.len >= RBUF_LIMIT)
                continue;
            FD_SET(c->fd, &readable);
            if (c->fd > maxfd)
                maxfd = c->fd;
        }

        if (select(maxfd + 1, &readable, NULL, NULL, NULL) < 0)
        {
            if (errno == EINTR)
                continue;
            perror("select");
            return -1;
        }

        if (FD_ISSET(wake_pipe[0], &readable))
        {
            char drain[256];
            while (read(wake_pipe[0], drain, sizeof(drain)) > 0)
                ;
        }
        if (FD_ISSET(listenfd, &readable))
            accept_one(listenfd);

        for (int i = 0; i < MAX_CONNS; i++)
        {
            Conn *c = conns[i];
            if (c == NULL || !FD_ISSET(c->fd, &readable))
                continue;
            ssize_t n = recv(c->fd, chunk, sizeof(chunk), 0);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
            {
                drop(i, n == 0 ? "peer closed" : "recv error");
                continue;
            }
            if (frame_buf_append(&c->rbuf, chunk, (size_t)n) < 0)
                drop(i, "out of memory");
        }
    }
}
