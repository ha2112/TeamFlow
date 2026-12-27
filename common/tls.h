// OpenSSL TLS transport helpers for main and file sockets (design slides 10, 17, 33; PLAN.md D2).
#ifndef TF_TLS_H
#define TF_TLS_H

#include <openssl/ssl.h>
#include <stddef.h>
#include <sys/types.h>

// Creates a TLS 1.2+ server SSL_CTX from PEM certificate chain and private key files.
SSL_CTX *tls_server_ctx(const char *cert_path, const char *key_path);

// Creates a TLS 1.2+ client SSL_CTX. When insecure == 0, verifies peer certificate using ca_path
// (or system default CA paths if ca_path is NULL).
SSL_CTX *tls_client_ctx(const char *ca_path, int insecure);

// Performs a bounded server TLS handshake on fd, then switches fd to O_NONBLOCK.
// Returns SSL* on success, or NULL on handshake failure.
SSL *tls_accept(SSL_CTX *ctx, int fd);

// Performs a bounded client TLS handshake on fd (setting SNI for hostnames), then sets O_NONBLOCK.
// Returns SSL* on success, or NULL on handshake/verification failure.
SSL *tls_connect(SSL_CTX *ctx, int fd, const char *host);

// Returns buffered decrypted byte count inside OpenSSL (must check before select()/poll()).
int tls_pending(SSL *ssl);

// Non-blocking read on a TLS (or plaintext when ssl == NULL) socket.
// Caller must serialize access to ssl with any concurrent tls_write_all/tls_send_frame.
// Returns >0 bytes read, 0 on clean peer EOF, or -1 (sets *would_block = 1 on WANT_READ/WANT_WRITE/EAGAIN).
ssize_t tls_read_nb(int fd, SSL *ssl, void *buf, size_t cap, int *would_block);

// Writes all len bytes over TLS (or plaintext when ssl == NULL), polling up to timeout_ms per wait.
// Returns 0 on success, -1 on error or timeout.
int tls_write_all(int fd, SSL *ssl, const void *data, size_t len, int timeout_ms);

// Prints [SEND] unaltered (PLAN.md §4 rule 8) and sends a framed message over TLS or plaintext.
int tls_send_frame(int fd, SSL *ssl, const char *body, size_t len);

// Best-effort TLS shutdown and SSL_free (safe to call with NULL). Does not close fd.
void tls_close(SSL *ssl);

#endif
