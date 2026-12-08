// M0 stub: proves the client builds and links against cJSON.
#include <stdio.h>

#include "cJSON.h"
#include "protocol.h"

int main(void)
{
    // Build one REQ envelope to check the protocol names compile into JSON.
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, TF_F_KIND, TF_KIND_REQ);
    cJSON_AddNumberToObject(req, TF_F_ID, 1);
    cJSON_AddStringToObject(req, TF_F_TYPE, TF_REQ_PING);
    cJSON_AddObjectToObject(req, TF_F_DATA);

    char *text = cJSON_PrintUnformatted(req);
    printf("TeamFlow client (stub) sample frame body: %s\n", text);

    cJSON_free(text);
    cJSON_Delete(req);
    return 0;
}
