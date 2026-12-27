// Accept loop + select() I/O thread (design slide 11).
#ifndef TF_NET_H
#define TF_NET_H

#include "tls.h"

// Runs forever; returns only if the listener cannot be set up. ssl_ctx == NULL -> plaintext.
int net_run(int port, SSL_CTX *ssl_ctx);
// Wakes select() from another thread (job finished, connection must close).
void net_wake(void);

#endif
