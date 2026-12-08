// M0 stub: proves the server links against cJSON, SQLite and OpenSSL.
#include <openssl/crypto.h>
#include <sqlite3.h>
#include <stdio.h>

#include "cJSON.h"
#include "protocol.h"

int main(void)
{
    printf("TeamFlow server (stub) port=%d\n", TF_DEFAULT_PORT);
    printf("cJSON %s, SQLite %s, %s\n", cJSON_Version(), sqlite3_libversion(),
           OpenSSL_version(OPENSSL_VERSION));
    return 0;
}
