// Request handlers. Each reads r->data and fills r with a result and EVENTs.
#ifndef TF_HANDLERS_H
#define TF_HANDLERS_H

#include "protocol.h"
#include "request.h"

#define COL_TEXT(st, i) ((const char *)sqlite3_column_text((st), (i)))

// h_auth.c (design slide 21)
void h_ping(Req *r);
void h_register(Req *r);
void h_login(Req *r);
void h_logout(Req *r);

// h_project.c (design slides 21, 22)
void h_list_projects(Req *r);
void h_get_project(Req *r);
void h_get_project_members(Req *r);
void h_create_project(Req *r);
void h_invite_member(Req *r);
void h_list_invitations(Req *r);
void h_respond_invite(Req *r);

// h_task.c (design slides 23, 34)
void h_create_task(Req *r);
void h_update_task(Req *r);
void h_set_task_status(Req *r);
void h_get_tasks(Req *r);
void h_get_task(Req *r);

// h_call.c (design slides 28, 29, 32, 42, 43)
void call_on_conn_leave(Conn *c);
void h_create_call(Req *r);
void h_join_call(Req *r);
void h_leave_call(Req *r);
void h_end_call(Req *r);
void h_get_active_call(Req *r);
void h_rtc_description(Req *r);
void h_ice_candidate(Req *r);

// Shared by project, task and call handlers; caller holds the transaction.
// 0 = r's user is a member; -1 = error set (NOT_FOUND / PERMISSION_DENIED).
int require_member(Req *r, long long project_id);
// Fills ids with the members of a project; returns count (or -1). Caller frees *ids.
int project_member_ids(long long project_id, long long **ids);
// Queues an EVENT for every member of project_id (takes ownership of data).
void push_to_project(Req *r, const char *type, long long project_id, cJSON *data);
// Looks up a user's username into out (empty string if missing).
void lookup_username(long long user_id, char out[4 * TF_USERNAME_MAX + 1]);
// Returns task's project_id, or 0 after setting NOT_FOUND.
long long task_project_id(Req *r, long long task_id);

#endif
