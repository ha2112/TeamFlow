// SQLite access: one connection, one lock held for a whole request transaction (PLAN.md §4).
#ifndef TF_DB_H
#define TF_DB_H

#include <sqlite3.h>

#include "protocol.h"

// Opens (or creates) the database and runs schema.sql, which is safe to rerun.
int db_open(const char *db_path, const char *schema_path);

void db_lock(void);
void db_unlock(void);
// Caller holds the lock. Returns 0 or -1.
int db_exec(const char *sql);

// Prepares sql and binds one argument per character of types:
//   'i' long long   's' const char * (NULL binds SQL NULL)
// Returns NULL on error. Caller holds the lock and finalizes the statement.
sqlite3_stmt *db_prepare(const char *sql, const char *types, ...);
// Runs a statement that returns no rows and finalizes it. Returns 0, or the SQLite error code.
int db_run(const char *sql, const char *types, ...);
long long db_last_id(void);

// Current UTC time "YYYY-MM-DDTHH:MM:SSZ"; seconds_ago shifts it back.
void db_time(char out[TF_TIMESTAMP_LEN + 1], long seconds_ago);

#endif
