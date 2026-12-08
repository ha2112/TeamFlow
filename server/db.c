#include "db.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "log.h"

static sqlite3 *db;
static pthread_mutex_t db_mutex = PTHREAD_MUTEX_INITIALIZER;

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = malloc((size_t)size + 1);
    if (text && fread(text, 1, (size_t)size, f) != (size_t)size)
    {
        free(text);
        text = NULL;
    }
    if (text)
        text[size] = '\0';
    fclose(f);
    return text;
}

int db_open(const char *db_path, const char *schema_path)
{
    if (sqlite3_open(db_path, &db) != SQLITE_OK)
    {
        fprintf(stderr, "sqlite open %s: %s\n", db_path, sqlite3_errmsg(db));
        return -1;
    }
    char *schema = read_file(schema_path);
    if (schema == NULL)
    {
        perror(schema_path);
        return -1;
    }
    char *error = NULL;
    int rc = sqlite3_exec(db, schema, NULL, NULL, &error); // also turns foreign keys on
    free(schema);
    if (rc != SQLITE_OK)
    {
        fprintf(stderr, "schema: %s\n", error);
        sqlite3_free(error);
        return -1;
    }
    return 0;
}

void db_lock(void)
{
    pthread_mutex_lock(&db_mutex);
}

void db_unlock(void)
{
    pthread_mutex_unlock(&db_mutex);
}

int db_exec(const char *sql)
{
    char *error = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &error) != SQLITE_OK)
    {
        log_line("sqlite: %s: %s", sql, error);
        sqlite3_free(error);
        return -1;
    }
    return 0;
}

static sqlite3_stmt *prepare_va(const char *sql, const char *types, va_list args)
{
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
    {
        log_line("sqlite prepare: %s: %s", sql, sqlite3_errmsg(db));
        return NULL;
    }
    for (int k = 0; types[k]; k++)
    {
        if (types[k] == 'i')
            sqlite3_bind_int64(st, k + 1, va_arg(args, long long));
        else
        {
            const char *s = va_arg(args, const char *);
            if (s)
                sqlite3_bind_text(st, k + 1, s, -1, SQLITE_TRANSIENT);
            else
                sqlite3_bind_null(st, k + 1);
        }
    }
    return st;
}

sqlite3_stmt *db_prepare(const char *sql, const char *types, ...)
{
    va_list args;
    va_start(args, types);
    sqlite3_stmt *st = prepare_va(sql, types, args);
    va_end(args);
    return st;
}

int db_run(const char *sql, const char *types, ...)
{
    va_list args;
    va_start(args, types);
    sqlite3_stmt *st = prepare_va(sql, types, args);
    va_end(args);
    if (st == NULL)
        return SQLITE_ERROR;
    int rc = sqlite3_step(st);
    if (rc != SQLITE_DONE)
        log_line("sqlite step: %s: %s", sql, sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : rc;
}

long long db_last_id(void)
{
    return (long long)sqlite3_last_insert_rowid(db);
}

void db_time(char out[TF_TIMESTAMP_LEN + 1], long seconds_ago)
{
    time_t t = time(NULL) - seconds_ago;
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, TF_TIMESTAMP_LEN + 1, "%Y-%m-%dT%H:%M:%SZ", &tm);
}
