// One request being handled: input, result, and EVENTs to push after commit.
// Handlers fill the result; dispatch commits, sends the RES, then the EVENTs (design slide 38).
#ifndef TF_REQUEST_H
#define TF_REQUEST_H

#include "cJSON.h"
#include "conn.h"

#define REQ_MAX_PUSH 4

typedef struct
{
    cJSON *event;
    long long *users; // malloc'd recipient user ids
    int n;
} Push;

typedef struct
{
    Conn *c;
    double id;
    const char *type;
    const cJSON *data;

    // Idempotent mutations (design slides 19, 30)
    const char *op_id;     // data.operation_id, or NULL
    char payload_hash[65]; // SHA-256 of type + data
    int replayed;          // result came from the operations table

    int in_tx; // the db lock is held and a transaction is open

    long long user_override; // effective user_id for bound file sockets (e.g. FINISH_UPLOAD)
    int res_sent;            // 1 when handler already sent RES OK before streaming EVENTs

    cJSON *res;           // RES OK data
    const char *err_code; // or RES ERROR
    char err_msg[160];

    Push push[REQ_MAX_PUSH];
    int npush;
} Req;

long long req_user(const Req *r);

void req_ok(Req *r, cJSON *data);
// Sends RES OK immediately (for READ_FILE before streaming EVENT FILE_CHUNK); takes ownership of data.
void req_send_ok_now(Req *r, cJSON *data);
// Always returns -1 so handlers can write: return req_error(...);
int req_error(Req *r, const char *code, const char *fmt, ...);
// Queues an EVENT {kind,type,data}; takes ownership of data and copies users.
void req_push(Req *r, const char *type, cJSON *data, const long long *users, int n);

// Takes the db lock and opens a transaction. For a mutation with operation_id, a stored
// result is replayed instead. Returns 1 when the handler must stop (replay or error).
int req_begin(Req *r);

// Field readers. Each returns 0 if the optional field is absent, 1 if read, -1 after setting
// INVALID_REQUEST. Lengths count characters, not bytes (design slide 20).
int req_string(Req *r, const char *key, int min, int max, int required, const char **out);
int req_long(Req *r, const char *key, int required, long long *out);   // positive safe integer
int req_nonneg(Req *r, const char *key, int required, long long *out); // non-negative safe integer
int req_date(Req *r, const char *key, const char **out);               // "YYYY-MM-DD"; JSON null -> NULL

int valid_date(const char *s);
int valid_uuid(const char *s);
size_t utf8_chars(const char *s);

// Ends the transaction (commit, or rollback on error) and releases the lock.
void req_end(Req *r);
// Rolls back an open read/pre-check transaction without recording an operation_id.
void req_abort(Req *r);

#endif
