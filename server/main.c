// TeamFlow server: select() I/O thread + bounded worker pool (PLAN.md §4).
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "db.h"
#include "dispatch.h"
#include "handlers.h"
#include "log.h"
#include "net.h"
#include "pool.h"
#include "protocol.h"
#include "sfu.h"
#include "tls.h"

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-p port] [-w workers] [-q queue] [-l logfile] [-D database] [-s schema] [-f storage] [-T ttl_sec] [-S sfu_url] [-C cert.pem -K key.pem] [-d delay_ms]\n"
            "  -p  listen port (default %d)\n"
            "  -w  worker threads (default 8)\n"
            "  -q  job queue capacity (default 256)\n"
            "  -l  log file (default server.log)\n"
            "  -D  SQLite database file (default teamflow.db)\n"
            "  -s  schema file run at start (default schema.sql)\n"
            "  -f  uploaded-file storage directory (default storage)\n"
            "  -T  transfer token TTL in seconds (default %d)\n"
            "  -S  optional Janus SFU HTTP URL (e.g. http://127.0.0.1:8088/janus)\n"
            "  -C  TLS certificate PEM file (enables TLS with -K)\n"
            "  -K  TLS private key PEM file (enables TLS with -C)\n"
            "  -d  test hook: each worker sleeps delay_ms before a job (default 0)\n",
            prog, TF_DEFAULT_PORT, TF_TRANSFER_TOKEN_TTL_SEC);
}

int main(int argc, char **argv)
{
    int port = TF_DEFAULT_PORT, workers = 8, queue = 256, delay_ms = 0;
    long token_ttl = TF_TRANSFER_TOKEN_TTL_SEC;
    const char *log_path = "server.log";
    const char *db_path = "teamflow.db";
    const char *schema_path = "schema.sql";
    const char *storage_dir = "storage";
    const char *sfu_url = NULL;
    const char *cert_path = NULL;
    const char *key_path = NULL;

    int opt;
    while ((opt = getopt(argc, argv, "p:w:q:l:D:s:f:T:S:C:K:d:h")) != -1)
    {
        switch (opt)
        {
        case 'p': port = atoi(optarg); break;
        case 'w': workers = atoi(optarg); break;
        case 'q': queue = atoi(optarg); break;
        case 'l': log_path = optarg; break;
        case 'D': db_path = optarg; break;
        case 's': schema_path = optarg; break;
        case 'f': storage_dir = optarg; break;
        case 'T': token_ttl = atol(optarg); break;
        case 'S': sfu_url = optarg; break;
        case 'C': cert_path = optarg; break;
        case 'K': key_path = optarg; break;
        case 'd': delay_ms = atoi(optarg); break;
        default: usage(argv[0]); return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (port <= 0 || port > 65535 || workers < 1 || queue < 1 || delay_ms < 0 || token_ttl < 1 ||
        ((cert_path != NULL) != (key_path != NULL)))
    {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    // Line-buffered so [INFO] lines and printed frames keep their order in a file too.
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN); // a vanished peer must not kill the server

    SSL_CTX *ssl_ctx = NULL;
    if (cert_path && key_path)
    {
        ssl_ctx = tls_server_ctx(cert_path, key_path);
        if (ssl_ctx == NULL)
            return EXIT_FAILURE;
    }

    if (log_open(log_path) < 0)
    {
        perror(log_path);
        return EXIT_FAILURE;
    }
    if (db_open(db_path, schema_path) < 0)
        return EXIT_FAILURE;
    if (file_init(storage_dir, token_ttl) < 0)
        return EXIT_FAILURE;
    if (sfu_init(sfu_url) < 0)
        return EXIT_FAILURE;
    log_line("server start: workers=%d queue=%d delay_ms=%d db=%s storage=%s ttl=%ld sfu=%s tls=%s",
             workers, queue, delay_ms, db_path, storage_dir, token_ttl, sfu_url ? sfu_url : "relay",
             ssl_ctx ? "on" : "off");

    if (pool_start(workers, queue, delay_ms, dispatch_job) < 0)
    {
        fprintf(stderr, "cannot start worker pool\n");
        return EXIT_FAILURE;
    }
    return net_run(port, ssl_ctx) < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
