// Server log file: connection events and every frame in both directions (design slide 7).
#ifndef TF_LOG_H
#define TF_LOG_H

#include <stddef.h>

int log_open(const char *path);
void log_line(const char *fmt, ...);
// Passwords are replaced by "***" in the log file (design slide 21); the console copy stays raw.
void log_frame(const char *direction, unsigned long conn_id, const char *body, size_t len);

#endif
