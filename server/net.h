// Accept loop + select() I/O thread (design slide 11).
#ifndef TF_NET_H
#define TF_NET_H

// Runs forever; returns only if the listener cannot be set up.
int net_run(int port);
// Wakes select() from another thread (job finished, connection must close).
void net_wake(void);

#endif
