#include "gantt.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "protocol.h"

#define MAX_CACHED_TASKS 512
#define GANTT_MAX_WIDTH 40

typedef struct
{
    long long task_id;
    long long project_id;
    long long assignee_id;
    long long version;
    char title[4 * TF_TITLE_MAX + 1];
    char status[32];
    char start_date[TF_DATE_LEN + 1];
    char due_date[TF_DATE_LEN + 1];
} CachedTask;

static CachedTask tasks[MAX_CACHED_TASKS];
static int ntasks;
static long long active_project;
static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;

// Howard Hinnant's civil-to-days algorithm: days since 1970-01-01, timezone-free.
static int parse_day(const char *s, long long *out)
{
    int y, m, d;
    if (s == NULL || strlen(s) != TF_DATE_LEN || sscanf(s, "%4d-%2d-%2d", &y, &m, &d) != 3)
        return 0;
    y -= (m <= 2);
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    *out = era * 146097 + doe - 719468;
    return 1;
}

static void copy_str(char *dst, size_t size, const cJSON *v)
{
    if (cJSON_IsString(v))
        snprintf(dst, size, "%s", v->valuestring);
    else if (cJSON_IsNull(v))
        dst[0] = '\0';
}

// Caller holds cache_mutex. Returns 1 if active_project was modified.
static int merge_task_obj(const cJSON *o, long long fallback_project_id)
{
    if (!cJSON_IsObject(o))
        return 0;
    const cJSON *jid = cJSON_GetObjectItemCaseSensitive(o, "task_id");
    const cJSON *jver = cJSON_GetObjectItemCaseSensitive(o, "version");
    if (!cJSON_IsNumber(jid) || !cJSON_IsNumber(jver))
        return 0;

    long long task_id = (long long)jid->valuedouble;
    long long version = (long long)jver->valuedouble;

    int idx = -1;
    for (int i = 0; i < ntasks; i++)
    {
        if (tasks[i].task_id == task_id)
        {
            idx = i;
            break;
        }
    }
    if (idx < 0)
    {
        if (ntasks >= MAX_CACHED_TASKS)
            return 0;
        idx = ntasks++;
        memset(&tasks[idx], 0, sizeof(tasks[idx]));
        tasks[idx].task_id = task_id;
    }

    // Merge only a newer task version, or fill missing metadata at the same version (slide 25).
    CachedTask *t = &tasks[idx];
    if (version < t->version)
        return 0;
    int newer = (version > t->version);
    int filling = (version == t->version && t->title[0] == '\0');
    if (!newer && !filling)
        return 0;

    t->version = version;
    const cJSON *jp = cJSON_GetObjectItemCaseSensitive(o, "project_id");
    if (cJSON_IsNumber(jp))
        t->project_id = (long long)jp->valuedouble;
    else if (fallback_project_id > 0 && t->project_id == 0)
        t->project_id = fallback_project_id;

    const cJSON *jtitle = cJSON_GetObjectItemCaseSensitive(o, "title");
    if (jtitle)
        copy_str(t->title, sizeof(t->title), jtitle);

    const cJSON *jstatus = cJSON_GetObjectItemCaseSensitive(o, "status");
    if (jstatus)
        copy_str(t->status, sizeof(t->status), jstatus);

    const cJSON *jstart = cJSON_GetObjectItemCaseSensitive(o, "start_date");
    if (jstart)
        copy_str(t->start_date, sizeof(t->start_date), jstart);

    const cJSON *jdue = cJSON_GetObjectItemCaseSensitive(o, "due_date");
    if (jdue)
        copy_str(t->due_date, sizeof(t->due_date), jdue);

    const cJSON *jass = cJSON_GetObjectItemCaseSensitive(o, "assignee_id");
    if (cJSON_IsNumber(jass))
        t->assignee_id = (long long)jass->valuedouble;
    else if (cJSON_IsNull(jass))
        t->assignee_id = 0;

    return (active_project > 0 && t->project_id == active_project);
}

int gantt_update_from_json(const cJSON *data, int is_snapshot)
{
    if (!cJSON_IsObject(data))
        return 0;
    int affected = 0;
    pthread_mutex_lock(&cache_mutex);

    const cJSON *jp = cJSON_GetObjectItemCaseSensitive(data, "project_id");
    long long proj_id = cJSON_IsNumber(jp) ? (long long)jp->valuedouble : 0;

    const cJSON *list = cJSON_GetObjectItemCaseSensitive(data, "tasks");
    if (cJSON_IsArray(list))
    {
        if (is_snapshot && proj_id > 0)
        {
            // Replace cached tasks for this project with the authoritative GET_TASKS snapshot.
            int dst = 0;
            for (int i = 0; i < ntasks; i++)
            {
                if (tasks[i].project_id != proj_id)
                    tasks[dst++] = tasks[i];
            }
            ntasks = dst;
        }
        const cJSON *item;
        cJSON_ArrayForEach(item, list)
            affected |= merge_task_obj(item, proj_id);
    }

    const cJSON *single = cJSON_GetObjectItemCaseSensitive(data, "task");
    if (cJSON_IsObject(single))
        affected |= merge_task_obj(single, proj_id);
    else
        affected |= merge_task_obj(data, proj_id);

    pthread_mutex_unlock(&cache_mutex);
    return affected;
}

long long gantt_known_version(long long task_id)
{
    long long v = 0;
    pthread_mutex_lock(&cache_mutex);
    for (int i = 0; i < ntasks; i++)
    {
        if (tasks[i].task_id == task_id)
        {
            v = tasks[i].version;
            break;
        }
    }
    pthread_mutex_unlock(&cache_mutex);
    return v;
}

void gantt_set_active(long long project_id)
{
    pthread_mutex_lock(&cache_mutex);
    active_project = project_id;
    pthread_mutex_unlock(&cache_mutex);
}

long long gantt_active_project(void)
{
    pthread_mutex_lock(&cache_mutex);
    long long p = active_project;
    pthread_mutex_unlock(&cache_mutex);
    return p;
}

static int cmp_task_id(const void *a, const void *b)
{
    const CachedTask *ta = a, *tb = b;
    return (ta->task_id > tb->task_id) - (ta->task_id < tb->task_id);
}

static char status_symbol(const char *status)
{
    if (strcmp(status, TF_TASK_COMPLETED) == 0)
        return '#';
    if (strcmp(status, TF_TASK_PASSED) == 0)
        return '+';
    if (strcmp(status, TF_TASK_IN_REVIEW) == 0)
        return '~';
    if (strcmp(status, TF_TASK_IN_PROGRESS) == 0)
        return '=';
    return '.';
}

static const char *status_tag(const char *status)
{
    if (strcmp(status, TF_TASK_COMPLETED) == 0)
        return "DONE";
    if (strcmp(status, TF_TASK_PASSED) == 0)
        return "PASS";
    if (strcmp(status, TF_TASK_IN_REVIEW) == 0)
        return "REVW";
    if (strcmp(status, TF_TASK_IN_PROGRESS) == 0)
        return "PROG";
    return "TODO";
}

void gantt_render(long long project_id)
{
    CachedTask view[MAX_CACHED_TASKS];
    int count = 0;

    pthread_mutex_lock(&cache_mutex);
    for (int i = 0; i < ntasks; i++)
    {
        if (tasks[i].project_id == project_id)
            view[count++] = tasks[i];
    }
    pthread_mutex_unlock(&cache_mutex);

    qsort(view, (size_t)count, sizeof(view[0]), cmp_task_id);

    flockfile(stdout);
    if (count == 0)
    {
        printf("   GANTT project #%lld: (no tasks)\n", project_id);
        fflush(stdout);
        funlockfile(stdout);
        return;
    }

    int has_range = 0;
    long long min_day = 0, max_day = 0;
    char min_str[TF_DATE_LEN + 1] = "", max_str[TF_DATE_LEN + 1] = "";

    for (int i = 0; i < count; i++)
    {
        long long s, e;
        int hs = parse_day(view[i].start_date, &s);
        int he = parse_day(view[i].due_date, &e);
        if (!hs && !he)
            continue;
        if (!hs)
            s = e;
        if (!he)
            e = s;
        const char *s_str = hs ? view[i].start_date : view[i].due_date;
        const char *e_str = he ? view[i].due_date : view[i].start_date;
        if (!has_range || s < min_day)
        {
            min_day = s;
            snprintf(min_str, sizeof(min_str), "%s", s_str);
        }
        if (!has_range || e > max_day)
        {
            max_day = e;
            snprintf(max_str, sizeof(max_str), "%s", e_str);
        }
        has_range = 1;
    }

    long long span = has_range ? (max_day - min_day + 1) : 1;
    int width = span <= GANTT_MAX_WIDTH ? (int)span : GANTT_MAX_WIDTH;
    if (width < 1)
        width = 1;

    if (has_range)
        printf("   GANTT project #%lld (%s .. %s)  [. NOT_STARTED  = IN_PROGRESS  # COMPLETED]\n",
               project_id, min_str, max_str);
    else
        printf("   GANTT project #%lld (no scheduled dates)  [. NOT_STARTED  = IN_PROGRESS  # COMPLETED]\n",
               project_id);

    for (int i = 0; i < count; i++)
    {
        char short_title[23];
        snprintf(short_title, sizeof(short_title), "%.22s", view[i].title[0] ? view[i].title : "(untitled)");

        long long s, e;
        int hs = parse_day(view[i].start_date, &s);
        int he = parse_day(view[i].due_date, &e);
        if (!has_range || (!hs && !he))
        {
            printf("   #%-3lld %-22s [%s] v%-2lld | (no dates)\n",
                   view[i].task_id, short_title, status_tag(view[i].status), view[i].version);
            continue;
        }
        if (!hs)
            s = e;
        if (!he)
            e = s;

        int c0 = (int)(((s - min_day) * width) / span);
        int c1 = (int)((((e - min_day + 1) * width) - 1) / span);
        if (c0 < 0)
            c0 = 0;
        if (c0 >= width)
            c0 = width - 1;
        if (c1 < c0)
            c1 = c0;
        if (c1 >= width)
            c1 = width - 1;

        char bar[GANTT_MAX_WIDTH + 1];
        char sym = status_symbol(view[i].status);
        for (int c = 0; c < width; c++)
            bar[c] = (c >= c0 && c <= c1) ? sym : ' ';
        bar[width] = '\0';

        printf("   #%-3lld %-22s [%s] v%-2lld |%s| %s..%s\n",
               view[i].task_id, short_title, status_tag(view[i].status), view[i].version, bar,
               hs ? view[i].start_date : view[i].due_date,
               he ? view[i].due_date : view[i].start_date);
    }
    fflush(stdout);
    funlockfile(stdout);
}
