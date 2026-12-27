// TeamFlow terminal client entrypoint: argument parsing, startup, stdin loop, shutdown.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "conn.h"
#include "protocol.h"

int main(int argc, char **argv)
{
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    int port = argc > 2 ? atoi(argv[2]) : TF_DEFAULT_PORT;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    int rc = client_conn_start(host, port);
    if (rc == -2)
    {
        fprintf(stderr, "Usage: %s [server IPv4] [port]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (rc < 0)
    {
        perror("connect");
        return EXIT_FAILURE;
    }
    printf("Connected to %s:%d\n", host, port);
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
    return EXIT_SUCCESS;
}
