// Client main-socket transport, pending-request table, and idle PING liveness.
#ifndef TF_CLIENT_CONN_H
#define TF_CLIENT_CONN_H

#include <stddef.h>

#include "cJSON.h"

// Connects to host:port and launches receive + idle PING threads. Returns 0 or -1.
int client_conn_start(const char *host, int port);

// Waits briefly for replies in flight, stops the receive thread, and closes the socket.
void client_conn_stop(void);

// Sends REQ {id,type,data}; takes ownership of data. Returns request id, or -1.
long long client_send(const char *type, cJSON *data);

// Adds a fresh UUID v4 operation_id to data and sends the mutation REQ.
long long client_send_mutation(const char *type, cJSON *data);

// Matches and removes a pending request by id (copies its type into out). Returns 1 if found.
int client_pending_take(long long id, char *type_out, size_t size);

#endif
