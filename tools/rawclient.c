// Test tool: each stdin line is sent as one frame body, unchanged; every frame received is printed.
// Directives (for framing tests):
//   !split <json>     send the frame one byte per send()
//   !pair <json>      send the frame twice in a single send()
//   !flood <n> <json> send the frame n times
//   !len <n> <bytes>  send header N followed by <bytes> (bad lengths)
//   !sleep <ms>       pause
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

#include "frame.h"
#include "protocol.h"

static atomic_int closing; // set before our own close(), so EOF is not reported

static void sleep_ms(long ms)
{
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static void *receive_thread(void *arg)
{
    int fd = *(int *)arg;
    FrameBuf buf;
    frame_buf_init(&buf);
    char chunk[65536];
    for (;;)
    {
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            if (atomic_load(&closing))
                return NULL;
            printf("[INFO] server closed the connection\n");
            fflush(stdout);
            exit(EXIT_SUCCESS);
        }
        frame_buf_append(&buf, chunk, (size_t)n);
        char *body;
        uint32_t len;
        int r;
        while ((r = frame_next(&buf, fd, &body, &len)) == 1) // frame_next prints [RECV]
            free(body);
        if (r < 0)
        {
            printf("[INFO] bad frame from server\n");
            exit(EXIT_FAILURE);
        }
    }
}

static unsigned char *wire(uint32_t n, const char *bytes, size_t len)
{
    unsigned char *w = malloc(4 + len);
    w[0] = (unsigned char)(n >> 24);
    w[1] = (unsigned char)(n >> 16);
    w[2] = (unsigned char)(n >> 8);
    w[3] = (unsigned char)n;
    memcpy(w + 4, bytes, len);
    return w;
}

static void run_line(int fd, char *line)
{
    if (strncmp(line, "!sleep ", 7) == 0)
        sleep_ms(atol(line + 7));
    else if (strncmp(line, "!split ", 7) == 0)
    {
        const char *json = line + 7;
        size_t len = strlen(json);
        unsigned char *w = wire((uint32_t)len, json, len);
        frame_print("SEND", fd, json, (uint32_t)len);
        for (size_t i = 0; i < 4 + len; i++)
        {
            send_all(fd, w + i, 1);
            sleep_ms(1);
        }
        free(w);
    }
    else if (strncmp(line, "!pair ", 6) == 0)
    {
        const char *json = line + 6;
        size_t len = strlen(json);
        unsigned char *w = wire((uint32_t)len, json, len);
        unsigned char *two = malloc(2 * (4 + len));
        memcpy(two, w, 4 + len);
        memcpy(two + 4 + len, w, 4 + len);
        frame_print("SEND", fd, json, (uint32_t)len);
        frame_print("SEND", fd, json, (uint32_t)len);
        send_all(fd, two, 2 * (4 + len));
        free(two);
        free(w);
    }
    else if (strncmp(line, "!flood ", 7) == 0)
    {
        char *json;
        long count = strtol(line + 7, &json, 10);
        json++; // skip the space
        for (long i = 0; i < count; i++)
            frame_send(fd, json, strlen(json));
    }
    else if (strncmp(line, "!len ", 5) == 0)
    {
        char *bytes;
        unsigned long n = strtoul(line + 5, &bytes, 10);
        if (*bytes == ' ')
            bytes++;
        size_t len = strlen(bytes);
        unsigned char *w = wire((uint32_t)n, bytes, len);
        printf("[SEND fd=%d len=%lu RAW] %s\n", fd, n, bytes); // header N may not match the bytes
        fflush(stdout);
        send_all(fd, w, 4 + len);
        free(w);
    }
    else
        frame_send(fd, line, strlen(line));
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    int port = TF_DEFAULT_PORT;
    long wait_ms = 500;
    int opt;
    while ((opt = getopt(argc, argv, "H:p:t:")) != -1)
    {
        if (opt == 'H')
            host = optarg;
        else if (opt == 'p')
            port = atoi(optarg);
        else if (opt == 't')
            wait_ms = atol(optarg);
        else
        {
            fprintf(stderr, "Usage: %s [-H host] [-p port] [-t wait_ms_after_eof]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &server.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&server, sizeof(server)) < 0)
    {
        perror("connect");
        return EXIT_FAILURE;
    }

    pthread_t receiver;
    pthread_create(&receiver, NULL, receive_thread, &fd);

    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) > 0)
    {
        if (line[n - 1] == '\n')
            line[--n] = '\0';
        if (n > 0)
            run_line(fd, line);
    }
    free(line);

    sleep_ms(wait_ms); // let replies arrive before closing
    atomic_store(&closing, 1);
    shutdown(fd, SHUT_RDWR);
    pthread_join(receiver, NULL);
    close(fd);
    return EXIT_SUCCESS;
}
