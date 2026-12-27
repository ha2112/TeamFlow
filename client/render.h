// Client RES/EVENT handler: dedup display, state tracking, Gantt refresh, file transfers.
#ifndef TF_CLIENT_RENDER_H
#define TF_CLIENT_RENDER_H

#include <stdint.h>

// Parses one received frame body, prints a readable summary, and triggers side effects.
void render_message(const char *body, uint32_t len);

#endif
