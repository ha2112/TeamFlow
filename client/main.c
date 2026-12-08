// TeamFlow terminal client, M1 core: connect, receive thread, request table, idle PING.
// Every frame is printed raw by common/frame.c; a short readable line follows each RES/EVENT.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "frame.h"
#include "protocol.h"

#define MAX_PENDING 64

static int server_fd;
static pthread_mutex_t send_mutex = PTHREAD_MUTEX_INITIALIZER; // main + ping thread both send
static atomic_long last_send; // time() of the last frame sent
static atomic_long last_recv; // time() of the last frame received
static atomic_int quitting;   // set on quit, so our own close is not reported

// Requests waiting for their RES, so replies can be matched by id (design slide 16).
static struct
{
    long long id;
    char type[32];
} pending[MAX_PENDING];
static long long next_id = 1;
static pthread_mutex_t pending_mutex = PTHREAD_MUTEX_INITIALIZER;

// Returns the type of the matched request (copied into type), or 0 if the id is unknown.
static int pending_take(long long id, char *type, size_t size)
{
    int found = 0;
    pthread_mutex_lock(&pending_mutex);
    for (int i = 0; i < MAX_PENDING; i++)
    {
        if (pending[i].id == id)
        {
            snprintf(type, size, "%s", pending[i].type);
            pending[i].id = 0;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&pending_mutex);
    return found;
}

// Sends REQ {id,type,data}; takes ownership of data. Returns the id, or -1.
static long long send_request(const char *type, cJSON *data)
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

// One readable line after the raw [RECV] print.
static void show(const char *body, uint32_t len)
{
    cJSON *msg = cJSON_ParseWithLength(body, len);
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(msg, TF_F_KIND);
    if (!cJSON_IsString(kind))
    {
        printf("   (not a valid message)\n");
        cJSON_Delete(msg);
        return;
    }

    if (strcmp(kind->valuestring, TF_KIND_RES) == 0)
    {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ID);
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(msg, TF_F_STATUS);
        char type[32] = "?";
        long long rid = cJSON_IsNumber(id) ? (long long)id->valuedouble : 0;
        if (!pending_take(rid, type, sizeof(type)))
            printf("   reply to unknown request #%lld\n", rid);
        else if (cJSON_IsString(status) && strcmp(status->valuestring, TF_STATUS_OK) == 0)
        {
            char *data = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA));
            printf("   %s #%lld OK %s\n", type, rid, data ? data : "");
            cJSON_free(data);
        }
        else
        {
            const cJSON *error = cJSON_GetObjectItemCaseSensitive(msg, TF_F_ERROR);
            const cJSON *code = cJSON_GetObjectItemCaseSensitive(error, TF_F_CODE);
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(error, TF_F_MESSAGE);
            printf("   %s #%lld ERROR %s: %s\n", type, rid, cJSON_IsString(code) ? code->valuestring : "?",
                   cJSON_IsString(text) ? text->valuestring : "");
        }
    }
    else if (strcmp(kind->valuestring, TF_KIND_EVENT) == 0)
    {
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(msg, TF_F_TYPE);
        printf("   EVENT %s\n", cJSON_IsString(type) ? type->valuestring : "?");
    }
    cJSON_Delete(msg);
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
            show(body, len);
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
        long now = (long)time(NULL);
        if (now - atomic_load(&last_send) >= TF_PING_IDLE_SEC)
            send_request(TF_REQ_PING, NULL);
        if (now - atomic_load(&last_recv) >= TF_PING_TIMEOUT_SEC)
        {
            printf("No reply from server for %d s, closing (reconnect comes in M4)\n", TF_PING_TIMEOUT_SEC);
            exit(EXIT_FAILURE);
        }
    }
    return NULL;
}

static void help(void)
{
    printf("Commands:\n"
           "  ping   send PING\n"
           "  help   show this list\n"
           "  quit   exit\n");
}

int main(int argc, char **argv)
{
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    int port = argc > 2 ? atoi(argv[2]) : TF_DEFAULT_PORT;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &server.sin_addr) != 1)
    {
        fprintf(stderr, "Usage: %s [server IPv4] [port]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (connect(server_fd, (struct sockaddr *)&server, sizeof(server)) < 0)
    {
        perror("connect");
        return EXIT_FAILURE;
    }
    printf("Connected to %s:%d\n", host, port);
    atomic_store(&last_send, (long)time(NULL));
    atomic_store(&last_recv, (long)time(NULL));
    help();

    pthread_t receiver, pinger;
    pthread_create(&receiver, NULL, receive_thread, NULL);
    pthread_create(&pinger, NULL, ping_thread, NULL);

    char line[1024];
    while (fgets(line, sizeof(line), stdin) != NULL)
    {
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, "ping") == 0)
            send_request(TF_REQ_PING, NULL);
        else if (strcmp(line, "help") == 0)
            help();
        else if (strcmp(line, "quit") == 0)
            break;
        else if (line[0] != '\0')
            printf("Unknown command '%s' (type help)\n", line);
    }

    // Give replies already on the way a moment to print, then leave.
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    atomic_store(&quitting, 1);
    shutdown(server_fd, SHUT_RDWR);
    pthread_join(receiver, NULL);
    close(server_fd);
    return EXIT_SUCCESS;
}
