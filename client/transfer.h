// Client file-socket upload and download workers (design slides 17, 26, 27, 40, 41).
#ifndef TF_CLIENT_TRANSFER_H
#define TF_CLIENT_TRANSFER_H

#include "tls.h"

// Must be called once with the server address (and optional TLS context) before starting transfers.
void transfer_init(const char *host, int port, SSL_CTX *ssl_ctx);

// Starts a detached background upload over a separate TCP file socket.
int transfer_start_upload(long long upload_id, const char *token, long long chunk_size,
                          const char *local_path, long long expected_size);

// Starts a detached background download over a separate TCP file socket.
int transfer_start_download(long long file_id, long long download_id, const char *token,
                            long long expected_size, const char *expected_hash,
                            const char *save_path);

// Blocks until all background file transfers have finished (used on client quit).
void transfer_wait_all(void);

#endif
