// Length-prefixed frames: 4-byte big-endian N + N bytes of UTF-8 JSON (design slide 15).
// Every frame sent or received is printed unaltered (PLAN.md §4 rule 8).
#ifndef TF_FRAME_H
#define TF_FRAME_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Per-socket receive buffer; recv() bytes are appended until a whole frame is present.
typedef struct
{
    unsigned char *data;
    size_t len;
    size_t cap;
} FrameBuf;

void frame_buf_init(FrameBuf *buf);
void frame_buf_free(FrameBuf *buf);
// Returns 0, or -1 when out of memory.
int frame_buf_append(FrameBuf *buf, const void *bytes, size_t n);

// Cuts the next frame out of buf and prints it as [RECV].
//   1: *body is a malloc'd, NUL-terminated copy of the N JSON bytes, *len = N
//   0: need more bytes
//  -1: N is 0 or above TF_FRAME_HARD_MAX; *len = N; the connection must be closed
//  -2: out of memory
int frame_next(FrameBuf *buf, int fd, char **body, uint32_t *len);

// Prints the frame as [SEND], then writes header + body in one send loop.
// Callers sharing a socket between threads must serialize calls themselves.
// Returns 0, or -1 on a send error (including SO_SNDTIMEO timeouts).
int frame_send(int fd, const char *body, size_t len);

// send() may write fewer bytes than requested.
int send_all(int fd, const void *data, size_t length);

// Prints one line: "[<direction> fd=N len=L] <body bytes unaltered>".
void frame_print(const char *direction, int fd, const char *body, uint32_t len);

// Printing goes to stdout unless redirected (tests capture it).
void frame_set_print_stream(FILE *stream);

#endif
