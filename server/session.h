// Registry of open connections, used to push EVENTs to logged-in users (design slide 25).
#ifndef TF_SESSION_H
#define TF_SESSION_H

#include "conn.h"

void session_add(Conn *c);
void session_remove(Conn *c);

// Sends event to every connection logged in as one of user_ids, except `except`
// (the requester, which gets the RES instead). Never holds the registry lock while sending.
void session_push(const long long *user_ids, int n, const cJSON *event, const Conn *except);

#endif
