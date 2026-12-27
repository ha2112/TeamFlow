// Client main-socket transport, pending-request table, and idle PING liveness.
#include "conn.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "frame.h"
#include "protocol.h"
#include "render.h"

#define MAX_PENDING 64

static int server_fd = -1;
static pthread_mutex_t send_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_long last_send;
static atomic_long last_recv;
static atomic_int quitting;
static pthread_t receiver_tid;
static pthread_t pinger_tid;

static struct
{
    long long id;
    char type[32];
} pending[MAX_PENDING];
static long long next_id = 1;
static pthread_mutex_t pending_mutex = PTHREAD_MUTEX_INITIALIZER;

int client_pending_take(long long id, char *type_out, size_t size)
{
    int found = 0;
    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
    {
        if (pending[i].id == id)
        {
            snprintf(type_out, size, "%s", pending[i].type);
            pending[i].id = 0;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&pending_mutex);
    return found;
}

long long client_send(const char *type, cJSON *data)
{
    pthread_mutex_lock(&pending_mutex);
    int slot = -1;
    for (int i = 0; i < MAX_PENDING && slot < 0; i++)
        if (pending[i].id == 0)
            slot = i;
    long long id = slot >= 0 ? next_id++ : -1;
    if (slot >= 0)
    {
        pending[slot].id = id;
        snprintf(pending[slot].type, sizeof(pending[slot].type), "%s", type);
    }
    pthread_mutex_unlock(&pending_mutex);
    if (id < 0)
    {
        fprintf(stderr, "Too many requests waiting for a reply\n");
        cJSON_Delete(data);
        return -1;
    }

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, TF_F_KIND, TF_KIND_REQ);
    cJSON_AddNumberToObject(req, TF_F_ID, (double)id);
    cJSON_AddStringToObject(req, TF_F_TYPE, type);
    cJSON_AddItemToObject(req, TF_F_DATA, data ? data : cJSON_CreateObject());
    char *text = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);

    pthread_mutex_lock(&send_mutex);
    int result = frame_send(server_fd, text, strlen(text)); // prints [SEND] first
    pthread_mutex_unlock(&send_mutex);
    cJSON_free(text);
    atomic_store(&last_send, (long)time(NULL));

    if (result < 0)
    {
        perror("send");
        exit(EXIT_FAILURE);
    }
    return id;
}

// Random UUID v4 for operation_id (design slide 19).
static void new_uuid(char out[37])
{
    unsigned char b[16];
    FILE *f = fopen("/dev/urandom", "rb");
    if (f == NULL || fread(b, 1, sizeof(b), f) != sizeof(b))
    {
        for (int i = 0; i < 16; i++)
            b[i] = (unsigned char)rand();
    }
    if (f)
        fclose(f);
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40); // version 4
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80); // variant
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2],
             b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

long long client_send_mutation(const char *type, cJSON *data)
{
    char op[37];
    new_uuid(op);
    cJSON_AddStringToObject(data, TF_F_OPERATION_ID, op);
    return client_send(type, data);
}

static void *receive_thread(void *unused)
{
    (void)unused;
    FrameBuf buf;
    frame_buf_init(&buf);
    char chunk[65536];
    for (;;)
    {
        ssize_t n = recv(server_fd, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            if (atomic_load(&quitting))
                return NULL;
            printf("Server disconnected\n");
            exit(EXIT_SUCCESS); // reconnect comes in M4
        }
        if (frame_buf_append(&buf, chunk, (size_t)n) < 0)
            exit(EXIT_FAILURE);

        char *body;
        uint32_t len;
        int r;
        while ((r = frame_next(&buf, server_fd, &body, &len)) == 1) // prints [RECV]
        {
            atomic_store(&last_recv, (long)time(NULL));
            render_message(body, len);
            free(body);
        }
        if (r < 0)
        {
            printf("Bad frame from server, closing\n");
            exit(EXIT_FAILURE);
        }
    }
}

// PING after 30 s without sending; give up after 90 s without hearing back (design slide 30).
static void *ping_thread(void *unused)
{
    (void)unused;
    for (;;)
    {
        sleep(1);
        if (atomic_load(&quitting))
            return NULL;
        long now = (long)time(NULL);
        if (now - atomic_load(&last_send) >= TF_PING_IDLE_SEC)
            client_send(TF_REQ_PING, NULL);
        if (now - atomic_load(&last_recv) >= TF_PING_TIMEOUT_SEC)
        {
            printf("No reply from server for %d s, closing (reconnect comes in M4)\n", TF_PING_TIMEOUT_SEC);
            exit(EXIT_FAILURE);
        }
    }
}

int client_conn_start(const char *host, int port)
{
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0)
        return -1;
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &server.sin_addr) != 1)
    {
        close(server_fd);
        server_fd = -1;
        return -2;
    }
    if (connect(server_fd, (struct sockaddr *)&server, sizeof(server)) < 0)
    {
        close(server_fd);
        server_fd = -1;
        return -1;
    }
    atomic_store(&last_send, (long)time(NULL));
    atomic_store(&last_recv, (long)time(NULL));
    pthread_create(&receiver_tid, NULL, receive_thread, NULL);
    pthread_create(&pinger_tid, NULL, ping_thread, NULL);
    return 0;
}

void client_conn_stop(void)
{
    // Give replies already on the way a moment to print, then leave.
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    atomic_store(&quitting, 1);
    shutdown(server_fd, SHUT_RDWR);
    pthread_join(receiver_tid, NULL);
    close(server_fd);
    server_fd = -1;
}
