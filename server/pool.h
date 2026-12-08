// Fixed worker threads + bounded job queue (proposal slide 4, design slide 11).
#ifndef TF_POOL_H
#define TF_POOL_H

#include <stdint.h>

#include "conn.h"

typedef struct
{
    Conn *conn;  // referenced for the job's lifetime
    char *body;  // NUL-terminated frame body, freed by the pool
    uint32_t len;
} Job;

typedef void (*JobHandler)(Job *job);

// delay_ms > 0 makes each worker sleep before a job (test hook for BUSY).
int pool_start(int workers, int capacity, int delay_ms, JobHandler handler);
// 0 = queued; -1 = queue full (caller answers BUSY and keeps ownership).
int pool_submit(Job job);

#endif
