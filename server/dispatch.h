// Envelope validation and request routing (design slides 16, 31).
#ifndef TF_DISPATCH_H
#define TF_DISPATCH_H

#include "conn.h"
#include "pool.h"

// Worker entry point: validate the REQ envelope, run its handler, send RES.
void dispatch_job(Job *job);
// Queue full: answer BUSY if the request id can be trusted, else treat as broken.
void dispatch_busy(Conn *c, const char *body, uint32_t len);
// Broken framing / envelope: best-effort PROTOCOL_ERROR EVENT, then the caller closes.
void dispatch_protocol_error(Conn *c, const char *code, const char *message);

#endif
