#include "log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>

static FILE *log_file;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

int log_open(const char *path)
{
    log_file = fopen(path, "a");
    return log_file ? 0 : -1;
}

// Caller holds log_mutex. UTC with milliseconds so timings can be read from the log.
static void stamp(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    gmtime_r(&tv.tv_sec, &tm);
    char when[32];
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", &tm);
    fprintf(log_file, "%s.%03dZ ", when, (int)(tv.tv_usec / 1000));
}

void log_line(const char *fmt, ...)
{
    if (log_file == NULL)
        return;
    pthread_mutex_lock(&log_mutex);
    stamp();
    va_list args;
    va_start(args, fmt);
    vfprintf(log_file, fmt, args);
    va_end(args);
    fputc('\n', log_file);
    fflush(log_file);
    pthread_mutex_unlock(&log_mutex);
}

void log_frame(const char *direction, unsigned long conn_id, const char *body, size_t len)
{
    if (log_file == NULL)
        return;
    pthread_mutex_lock(&log_mutex);
    stamp();
    fprintf(log_file, "%s conn#%lu len=%zu ", direction, conn_id, len);
    fwrite(body, 1, len, log_file);
    fputc('\n', log_file);
    fflush(log_file);
    pthread_mutex_unlock(&log_mutex);
}
