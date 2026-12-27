// Client RES/EVENT renderer and task version cache (design slide 25).
#include "render.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "conn.h"
#include "protocol.h"

#define MAX_TASKS 256

static struct
{
    long long task_id, version;
} versions[MAX_TASKS];
static int nversions;
static pthread_mutex_t versions_mutex = PTHREAD_MUTEX_INITIALIZER;

static void remember_version(long long task_id, long long version)
{
    pthread_mutex_lock(&versions_mutex);
    int i;
    for (i = 0; i < nversions && versions[i].task_id != task_id; i++)
        ;
    if (i == nversions && nversions < MAX_TASKS)
    {
        versions[nversions].task_id = task_id;
        versions[nversions++].version = 0;
    }
    if (i < MAX_TASKS && version > versions[i].version)
        versions[i].version = version;
    pthread_mutex_unlock(&versions_mutex);
}

long long render_known_version(long long task_id)
{
    long long v = 0;
    pthread_mutex_lock(&versions_mutex);
    for (int i = 0; i < nversions; i++)
        if (versions[i].task_id == task_id)
            v = versions[i].version;
    pthread_mutex_unlock(&versions_mutex);
    return v;
}

// Looks for {task_id, version} pairs in data, data.task and data.tasks[].
static void cache_versions(const cJSON *data)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "task_id");
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(data, "version");
    if (cJSON_IsNumber(id) && cJSON_IsNumber(v))
        remember_version((long long)id->valuedouble, (long long)v->valuedouble);
    const cJSON *task = cJSON_GetObjectItemCaseSensitive(data, "task");
    if (cJSON_IsObject(task))
        cache_versions(task);
    const cJSON *tasks = cJSON_GetObjectItemCaseSensitive(data, "tasks");
    const cJSON *t;
    cJSON_ArrayForEach(t, tasks)
        cache_versions(t);
}

void render_message(const char *body, uint32_t len)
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
        if (!client_pending_take(rid, type, sizeof(type)))
            printf("   reply to unknown request #%lld\n", rid);
        else if (cJSON_IsString(status) && strcmp(status->valuestring, TF_STATUS_OK) == 0)
        {
            const cJSON *d = cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA);
            cache_versions(d);
            char *data = cJSON_PrintUnformatted(d);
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
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(msg, TF_F_DATA);
        cache_versions(d);
        char *data = cJSON_PrintUnformatted(d);
        printf("   EVENT %s %s\n", cJSON_IsString(type) ? type->valuestring : "?", data ? data : "");
        cJSON_free(data);
    }
    cJSON_Delete(msg);
}
