// TeamFlow terminal client entrypoint: argument parsing, startup, stdin loop, shutdown.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "conn.h"
#include "protocol.h"
#include "tls.h"

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [--tls] [--ca <cert.pem>] [--insecure] [-i idle_sec] [-t timeout_sec] [host] [port]\n",
            prog);
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    int port = TF_DEFAULT_PORT;
    int idle_sec = TF_PING_IDLE_SEC, timeout_sec = TF_PING_TIMEOUT_SEC;
    int use_tls = 0, insecure = 0, pos = 0;
    const char *ca_path = NULL;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--tls") == 0)
            use_tls = 1;
        else if (strcmp(argv[i], "--insecure") == 0)
            use_tls = insecure = 1;
        else if (strcmp(argv[i], "--ca") == 0 && i + 1 < argc)
        {
            use_tls = 1;
            ca_path = argv[++i];
        }
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            idle_sec = atoi(argv[++i]);
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            timeout_sec = atoi(argv[++i]);
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
        {
            usage(argv[0]);
            return EXIT_SUCCESS;
        }
        else if (argv[i][0] == '-')
        {
            usage(argv[0]);
            return EXIT_FAILURE;
        }
        else if (pos == 0)
            host = argv[i], pos++;
        else if (pos == 1)
            port = atoi(argv[i]), pos++;
        else
        {
            usage(argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (port <= 0 || port > 65535 || idle_sec < 1 || timeout_sec <= idle_sec)
    {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    SSL_CTX *ssl_ctx = NULL;
    if (use_tls)
    {
        ssl_ctx = tls_client_ctx(ca_path, insecure);
        if (ssl_ctx == NULL)
            return EXIT_FAILURE;
    }

    if (client_conn_start(host, port, ssl_ctx, idle_sec, timeout_sec) < 0)
    {
        fprintf(stderr, "connect %s:%d%s failed\n", host, port, use_tls ? " (TLS)" : "");
        SSL_CTX_free(ssl_ctx);
        return EXIT_FAILURE;
    }
    printf("Connected to %s:%d%s\n", host, port, use_tls ? " (TLS)" : "");
    cli_help();

    char line[1024];
    while (fgets(line, sizeof(line), stdin) != NULL)
    {
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, "quit") == 0)
            break;
        cli_run_line(line);
    }

    client_conn_stop();
    SSL_CTX_free(ssl_ctx);
    return EXIT_SUCCESS;
}
