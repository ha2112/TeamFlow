#include "log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "cJSON.h"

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

// Returns a malloc'd copy of body with data.password replaced, or NULL if nothing to hide.
static char *redact(const char *body, size_t len)
{
    if (strstr(body, "\"password\"") == NULL)
        return NULL;
    cJSON *msg = cJSON_ParseWithLength(body, len);
    cJSON *data = cJSON_GetObjectItemCaseSensitive(msg, "data");
    char *copy = NULL;
    if (cJSON_GetObjectItemCaseSensitive(data, "password"))
    {
        cJSON_ReplaceItemInObjectCaseSensitive(data, "password", cJSON_CreateString("***"));
        copy = cJSON_PrintUnformatted(msg);
    }
    cJSON_Delete(msg);
    return copy;
}

void log_frame(const char *direction, unsigned long conn_id, const char *body, size_t len)
{
    if (log_file == NULL)
        return;
    size_t wire_len = len; // len= always shows the real frame length
    char *hidden = redact(body, len);
    if (hidden)
    {
        body = hidden;
        len = strlen(hidden);
    }
    pthread_mutex_lock(&log_mutex);
    stamp();
    fprintf(log_file, "%s conn#%lu len=%zu ", direction, conn_id, wire_len);
    fwrite(body, 1, len, log_file);
    fputc('\n', log_file);
    fflush(log_file);
    pthread_mutex_unlock(&log_mutex);
    cJSON_free(hidden);
}
