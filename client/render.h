// Client RES/EVENT renderer and task version cache.
#ifndef TF_CLIENT_RENDER_H
#define TF_CLIENT_RENDER_H

#include <stdint.h>

// Parses one received frame body, updates the version cache, and prints a summary line.
void render_message(const char *body, uint32_t len);

// Returns the newest version seen for task_id, or 0 if unknown.
long long render_known_version(long long task_id);

#endif
