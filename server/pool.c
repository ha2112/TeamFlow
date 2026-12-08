#include "pool.h"

#include <pthread.h>
#include <stdlib.h>
#include <time.h>

#include "net.h"

static Job *queue;
static int queue_cap, queue_head, queue_count;
static int job_delay_ms;
static JobHandler job_handler;
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queue_ready = PTHREAD_COND_INITIALIZER;

static void *worker(void *unused)
{
    (void)unused;
    for (;;)
    {
        pthread_mutex_lock(&queue_mutex);
        while (queue_count == 0)
            pthread_cond_wait(&queue_ready, &queue_mutex);
        Job job = queue[queue_head];
        queue_head = (queue_head + 1) % queue_cap;
        queue_count--;
        pthread_mutex_unlock(&queue_mutex);

        if (job_delay_ms > 0)
        {
            struct timespec ts = {job_delay_ms / 1000, (long)(job_delay_ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }

        job_handler(&job);
        free(job.body);

        // Let the I/O thread hand this connection its next buffered frame.
        Conn *c = job.conn;
        atomic_store(&c->busy, 0);
        net_wake();
        conn_unref(c);
    }
    return NULL;
}

int pool_start(int workers, int capacity, int delay_ms, JobHandler handler)
{
    queue = calloc((size_t)capacity, sizeof(Job));
    if (queue == NULL)
        return -1;
    queue_cap = capacity;
    job_delay_ms = delay_ms;
    job_handler = handler;
    for (int i = 0; i < workers; i++)
    {
        pthread_t t;
        if (pthread_create(&t, NULL, worker, NULL) != 0)
            return -1;
        pthread_detach(t);
    }
    return 0;
}

int pool_submit(Job job)
{
    pthread_mutex_lock(&queue_mutex);
    if (queue_count == queue_cap)
    {
        pthread_mutex_unlock(&queue_mutex);
        return -1;
    }
    queue[(queue_head + queue_count) % queue_cap] = job;
    queue_count++;
    pthread_cond_signal(&queue_ready);
    pthread_mutex_unlock(&queue_mutex);
    return 0;
}
