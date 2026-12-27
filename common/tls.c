#include "tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/err.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "frame.h"
#include "protocol.h"

static void set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void set_timeouts(int fd, int sec)
{
    struct timeval tv = {.tv_sec = sec, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

SSL_CTX *tls_server_ctx(const char *cert_path, const char *key_path)
{
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    if (ctx == NULL)
    {
        ERR_print_errors_fp(stderr);
        return NULL;
    }
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

    if (SSL_CTX_use_certificate_chain_file(ctx, cert_path) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(ctx) != 1)
    {
        ERR_print_errors_fp(stderr);
        SSL_CTX_free(ctx);
        return NULL;
    }
    return ctx;
}

SSL_CTX *tls_client_ctx(const char *ca_path, int insecure)
{
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (ctx == NULL)
    {
        ERR_print_errors_fp(stderr);
        return NULL;
    }
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

    if (insecure)
    {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
    }
    else
    {
        int ok = ca_path ? SSL_CTX_load_verify_locations(ctx, ca_path, NULL)
                         : SSL_CTX_set_default_verify_paths(ctx);
        if (ok != 1)
        {
            ERR_print_errors_fp(stderr);
            SSL_CTX_free(ctx);
            return NULL;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    }
    return ctx;
}

SSL *tls_accept(SSL_CTX *ctx, int fd)
{
    set_timeouts(fd, 2);
    SSL *ssl = SSL_new(ctx);
    if (ssl == NULL)
        return NULL;
    SSL_set_fd(ssl, fd);
    if (SSL_accept(ssl) != 1)
    {
        SSL_free(ssl);
        return NULL;
    }
    struct timeval zero = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &zero, sizeof(zero));
    set_nonblock(fd);
    return ssl;
}

SSL *tls_connect(SSL_CTX *ctx, int fd, const char *host)
{
    set_timeouts(fd, 5);
    SSL *ssl = SSL_new(ctx);
    if (ssl == NULL)
        return NULL;
    SSL_set_fd(ssl, fd);
    if (host && host[0])
    {
        struct in_addr v4;
        if (inet_pton(AF_INET, host, &v4) != 1)
            SSL_set_tlsext_host_name(ssl, host);
    }
    if (SSL_connect(ssl) != 1)
    {
        SSL_free(ssl);
        return NULL;
    }
    struct timeval zero = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &zero, sizeof(zero));
    set_nonblock(fd);
    return ssl;
}

int tls_pending(SSL *ssl)
{
    return ssl ? SSL_pending(ssl) : 0;
}

ssize_t tls_read_nb(int fd, SSL *ssl, void *buf, size_t cap, int *would_block)
{
    if (would_block)
        *would_block = 0;
    if (ssl == NULL)
    {
        for (;;)
        {
            ssize_t n = recv(fd, buf, cap, 0);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            {
                if (would_block)
                    *would_block = 1;
                return -1;
            }
            return n;
        }
    }

    int n = SSL_read(ssl, buf, (int)cap);
    if (n > 0)
        return n;
    int err = SSL_get_error(ssl, n);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
    {
        if (would_block)
            *would_block = 1;
        return -1;
    }
    if (err == SSL_ERROR_ZERO_RETURN)
        return 0;
    return -1;
}

int tls_write_all(int fd, SSL *ssl, const void *data, size_t len, int timeout_ms)
{
    if (ssl == NULL)
        return send_all(fd, data, len);

    const char *p = data;
    size_t sent = 0;
    while (sent < len)
    {
        int n = SSL_write(ssl, p + sent, (int)(len - sent));
        if (n > 0)
        {
            sent += (size_t)n;
            continue;
        }
        int err = SSL_get_error(ssl, n);
        if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ)
        {
            struct pollfd pfd = {
                .fd = fd,
                .events = (short)(err == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN),
            };
            int pr;
            do
            {
                pr = poll(&pfd, 1, timeout_ms);
            } while (pr < 0 && errno == EINTR);
            if (pr <= 0)
                return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

int tls_send_frame(int fd, SSL *ssl, const char *body, size_t len)
{
    if (ssl == NULL)
        return frame_send(fd, body, len);
    if (len == 0 || len > TF_FRAME_HARD_MAX)
        return -1;

    unsigned char *wire = malloc(TF_FRAME_HEADER_SIZE + len);
    if (wire == NULL)
        return -1;
    wire[0] = (unsigned char)(len >> 24);
    wire[1] = (unsigned char)(len >> 16);
    wire[2] = (unsigned char)(len >> 8);
    wire[3] = (unsigned char)len;
    memcpy(wire + TF_FRAME_HEADER_SIZE, body, len);

    frame_print("SEND", fd, body, (uint32_t)len); // before the bytes leave (rule 8)
    int result = tls_write_all(fd, ssl, wire, TF_FRAME_HEADER_SIZE + len, 2000);
    free(wire);
    return result;
}

void tls_close(SSL *ssl)
{
    if (ssl == NULL)
        return;
    SSL_shutdown(ssl);
    SSL_free(ssl);
}
