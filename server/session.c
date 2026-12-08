#include "session.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SESSIONS 128

static Conn *sessions[MAX_SESSIONS];
static pthread_mutex_t sessions_mutex = PTHREAD_MUTEX_INITIALIZER;

void session_add(Conn *c)
{
    pthread_mutex_lock(&sessions_mutex);
    for (int i = 0; i < MAX_SESSIONS; i++)
    {
        if (sessions[i] == NULL)
        {
            sessions[i] = c;
            conn_ref(c); // the registry's own reference
            break;
        }
    }
    pthread_mutex_unlock(&sessions_mutex);
}

void session_remove(Conn *c)
{
    int found = 0;
    pthread_mutex_lock(&sessions_mutex);
    for (int i = 0; i < MAX_SESSIONS; i++)
    {
        if (sessions[i] == c)
        {
            sessions[i] = NULL;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&sessions_mutex);
    if (found)
        conn_unref(c);
}

void session_push(const long long *user_ids, int n, const cJSON *event, const Conn *except)
{
    if (n == 0)
        return;
    char *text = cJSON_PrintUnformatted(event);
    if (text == NULL)
        return;

    // Copy the recipients (with a reference each) under the lock, send after unlocking.
    Conn *targets[MAX_SESSIONS];
    int count = 0;
    pthread_mutex_lock(&sessions_mutex);
    for (int i = 0; i < MAX_SESSIONS; i++)
    {
        Conn *c = sessions[i];
        if (c == NULL || c == except)
            continue;
        long long uid = atomic_load(&c->user_id);
        for (int k = 0; uid != 0 && k < n; k++)
        {
            if (user_ids[k] == uid)
            {
                conn_ref(c);
                targets[count++] = c;
                break;
            }
        }
    }
    pthread_mutex_unlock(&sessions_mutex);

    for (int i = 0; i < count; i++)
    {
        conn_send(targets[i], text, strlen(text));
        conn_unref(targets[i]);
    }
    cJSON_free(text);
}
