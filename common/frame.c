#include "frame.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "protocol.h"

static FILE *print_stream;

void frame_set_print_stream(FILE *stream)
{
    print_stream = stream;
}

// One locked write per frame so lines from different threads never interleave.
static void print_frame(const char *direction, int fd, const char *body, uint32_t len, int rejected)
{
    FILE *out = print_stream ? print_stream : stdout;
    flockfile(out);
    fprintf(out, "[%s fd=%d len=%u%s]", direction, fd, (unsigned)len, rejected ? " REJECTED" : "");
    if (!rejected)
    {
        fputc(' ', out);
        fwrite(body, 1, len, out); // exact bytes, no re-formatting
    }
    fputc('\n', out);
    fflush(out);
    funlockfile(out);
}

void frame_buf_init(FrameBuf *buf)
{
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void frame_buf_free(FrameBuf *buf)
{
    free(buf->data);
    frame_buf_init(buf);
}

int frame_buf_append(FrameBuf *buf, const void *bytes, size_t n)
{
    if (buf->len + n > buf->cap)
    {
        size_t cap = buf->cap ? buf->cap : 4096;
        while (cap < buf->len + n)
            cap *= 2;
        unsigned char *grown = realloc(buf->data, cap);
        if (grown == NULL)
            return -1;
        buf->data = grown;
        buf->cap = cap;
    }
    memcpy(buf->data + buf->len, bytes, n);
    buf->len += n;
    return 0;
}

int frame_next(FrameBuf *buf, int fd, char **body, uint32_t *len)
{
    if (buf->len < TF_FRAME_HEADER_SIZE)
        return 0;

    const unsigned char *h = buf->data;
    uint32_t n = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
    *len = n;

    // Validate N before waiting for (or allocating) the body.
    if (n == 0 || n > TF_FRAME_HARD_MAX)
    {
        print_frame("RECV", fd, NULL, n, 1);
        return -1;
    }
    if (buf->len - TF_FRAME_HEADER_SIZE < n)
        return 0;

    char *copy = malloc((size_t)n + 1);
    if (copy == NULL)
        return -2;
    memcpy(copy, buf->data + TF_FRAME_HEADER_SIZE, n);
    copy[n] = '\0';
    print_frame("RECV", fd, copy, n, 0);

    // Keep any bytes of the following frame(s).
    size_t used = TF_FRAME_HEADER_SIZE + (size_t)n;
    memmove(buf->data, buf->data + used, buf->len - used);
    buf->len -= used;

    *body = copy;
    return 1;
}

void frame_print(const char *direction, int fd, const char *body, uint32_t len)
{
    print_frame(direction, fd, body, len, 0);
}

int send_all(int fd, const void *data, size_t length)
{
    const char *p = data;
    size_t sent = 0;
    while (sent < length)
    {
        ssize_t n = send(fd, p + sent, length - sent, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}

int frame_send(int fd, const char *body, size_t len)
{
    if (len == 0 || len > TF_FRAME_HARD_MAX)
        return -1;

    // Header and body go out together so a frame is one contiguous write.
    unsigned char *wire = malloc(TF_FRAME_HEADER_SIZE + len);
    if (wire == NULL)
        return -1;
    wire[0] = (unsigned char)(len >> 24);
    wire[1] = (unsigned char)(len >> 16);
    wire[2] = (unsigned char)(len >> 8);
    wire[3] = (unsigned char)len;
    memcpy(wire + TF_FRAME_HEADER_SIZE, body, len);

    print_frame("SEND", fd, body, (uint32_t)len, 0); // before the bytes leave
    int result = send_all(fd, wire, TF_FRAME_HEADER_SIZE + len);
    free(wire);
    return result;
}
