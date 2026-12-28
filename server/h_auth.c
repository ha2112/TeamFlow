#include <stdio.h>
#include <string.h>
#include <time.h>

#include "db.h"
#include "handlers.h"
#include "log.h"
#include "password.h"
#include "protocol.h"

// PING -> RES OK {server_time} (design slide 30).
void h_ping(Req *r)
{
    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "server_time", now);
    req_ok(r, out);
}

// ASSUMPTION: the design gives only the length; usernames also may not contain spaces or control characters.
static int username_ok(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s <= 0x20 || (unsigned char)*s == 0x7F)
            return 0;
    return 1;
}

void h_register(Req *r)
{
    const char *username, *password;
    if (req_string(r, "username", TF_USERNAME_MIN, TF_USERNAME_MAX, 1, &username) < 0 ||
        req_string(r, "password", TF_PASSWORD_MIN, TF_PASSWORD_MAX, 1, &password) < 0)
        return;
    if (!username_ok(username))
    {
        req_error(r, TF_ERR_INVALID_REQUEST, "username may not contain spaces or control characters");
        return;
    }

    // Hash before taking the db lock: PBKDF2 is slow on purpose.
    char hash[PASSWORD_HASH_MAX];
    if (password_hash(password, hash) < 0)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "cannot hash password");
        return;
    }

    if (req_begin(r))
        return;
    char now[TF_TIMESTAMP_LEN + 1];
    db_time(now, 0);
    int rc = db_run("INSERT INTO users(username, password_hash, created_at) VALUES (?, ?, ?)", "sss", username,
                    hash, now);
    if (rc == SQLITE_CONSTRAINT)
    {
        req_error(r, TF_ERR_USERNAME_TAKEN, "username already exists");
        return;
    }
    if (rc != 0)
    {
        req_error(r, TF_ERR_INTERNAL_ERROR, "storage error");
        return;
    }
    long long user_id = db_last_id();
    log_line("conn#%lu registered user %lld (%s)", r->c->id, user_id, username);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "user_id", (double)user_id);
    req_ok(r, out);
}

void h_login(Req *r)
{
    const char *username, *password;
    if (req_string(r, "username", 1, TF_USERNAME_MAX, 1, &username) < 0 ||
        req_string(r, "password", 1, TF_PASSWORD_MAX, 1, &password) < 0)
        return;

    // Read the stored hash, then verify outside the lock.
    long long user_id = 0;
    char stored[PASSWORD_HASH_MAX] = "";
    db_lock();
    sqlite3_stmt *st = db_prepare("SELECT id, password_hash FROM users WHERE username = ?", "s", username);
    if (st && sqlite3_step(st) == SQLITE_ROW)
    {
        user_id = sqlite3_column_int64(st, 0);
        snprintf(stored, sizeof(stored), "%s", (const char *)sqlite3_column_text(st, 1));
    }
    sqlite3_finalize(st);
    db_unlock();

    // Same answer for unknown user and wrong password.
    if (user_id == 0 || !password_verify(password, stored))
    {
        req_error(r, TF_ERR_INVALID_CREDENTIALS, "invalid username or password");
        return;
    }
    atomic_store(&r->c->user_id, user_id); // GUEST -> AUTHENTICATED (design slide 33)
    log_line("conn#%lu logged in as user %lld", r->c->id, user_id);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "user_id", (double)user_id);
    cJSON_AddStringToObject(out, "username", username);
    req_ok(r, out);
}

void h_logout(Req *r)
{
    log_line("conn#%lu logged out user %lld", r->c->id, req_user(r));
    atomic_store(&r->c->user_id, 0); // back to GUEST
    file_revoke_session(r->c->id);   // revoke owned transfer grants (design slide 21)
    call_on_conn_leave(r->c);        // detach from any active call
    req_ok(r, NULL);
}
