// Unit tests for common/frame.c decoding and printing (PLAN.md M1).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame.h"
#include "protocol.h"

static int failures;

#define CHECK(cond, name)                                    \
    do                                                       \
    {                                                        \
        if (cond)                                            \
            printf("PASS %s\n", name);                       \
        else                                                 \
        {                                                    \
            printf("FAIL %s (line %d)\n", name, __LINE__);   \
            failures++;                                      \
        }                                                    \
    } while (0)

// Appends header N + body bytes, as a peer would put them on the wire.
static void put_frame(FrameBuf *buf, uint32_t n, const char *body, size_t body_len)
{
    unsigned char h[4] = {(unsigned char)(n >> 24), (unsigned char)(n >> 16), (unsigned char)(n >> 8),
                          (unsigned char)n};
    frame_buf_append(buf, h, 4);
    if (body_len)
        frame_buf_append(buf, body, body_len);
}

static void encode(unsigned char *out, const char *body, size_t len)
{
    out[0] = (unsigned char)(len >> 24);
    out[1] = (unsigned char)(len >> 16);
    out[2] = (unsigned char)(len >> 8);
    out[3] = (unsigned char)len;
    memcpy(out + 4, body, len);
}

int main(void)
{
    // Capture [RECV] lines so the printed text can be compared to the body.
    FILE *printed = tmpfile();
    frame_set_print_stream(printed);

    const char *a = "{\"kind\":\"REQ\",\"id\":1,\"type\":\"PING\",\"data\":{}}";
    const char *b = "{\"kind\":\"REQ\",\"id\":2,\"type\":\"PING\",\"data\":{}}";
    size_t alen = strlen(a), blen = strlen(b);
    char *body;
    uint32_t len;

    // 1. One whole frame
    FrameBuf buf;
    frame_buf_init(&buf);
    put_frame(&buf, (uint32_t)alen, a, alen);
    int r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && len == alen && memcmp(body, a, alen) == 0 && buf.len == 0, "whole frame");
    free(body);

    // 2. Header split across two recv() calls
    unsigned char wire[256];
    encode(wire, a, alen);
    frame_buf_append(&buf, wire, 2);
    CHECK(frame_next(&buf, 7, &body, &len) == 0, "partial header waits");
    frame_buf_append(&buf, wire + 2, 4 + alen - 2);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && memcmp(body, a, alen) == 0, "split header completes");
    free(body);

    // 3. Body split across calls
    frame_buf_append(&buf, wire, 4 + 10);
    CHECK(frame_next(&buf, 7, &body, &len) == 0, "partial body waits");
    frame_buf_append(&buf, wire + 14, alen - 10);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && memcmp(body, a, alen) == 0, "split body completes");
    free(body);

    // 4. Two frames arriving in one recv()
    put_frame(&buf, (uint32_t)alen, a, alen);
    put_frame(&buf, (uint32_t)blen, b, blen);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && memcmp(body, a, alen) == 0, "combined: first frame");
    free(body);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && memcmp(body, b, blen) == 0 && buf.len == 0, "combined: second frame");
    free(body);

    // 5. One byte at a time
    int got = 0, early = 0;
    for (size_t i = 0; i < 4 + alen; i++)
    {
        frame_buf_append(&buf, wire + i, 1);
        r = frame_next(&buf, 7, &body, &len);
        if (r == 1)
        {
            got = memcmp(body, a, alen) == 0;
            early = i != 4 + alen - 1;
            free(body);
        }
    }
    CHECK(got && !early, "byte-at-a-time yields exactly at the last byte");

    // 6. Frame + start of next frame: the remainder is kept
    put_frame(&buf, (uint32_t)alen, a, alen);
    frame_buf_append(&buf, wire, 5);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && buf.len == 5, "leftover bytes kept");
    free(body);
    frame_buf_append(&buf, wire + 5, 4 + alen - 5);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && memcmp(body, a, alen) == 0, "leftover completes next frame");
    free(body);
    frame_buf_free(&buf);

    // 7. N = 0 is rejected
    frame_buf_init(&buf);
    put_frame(&buf, 0, NULL, 0);
    CHECK(frame_next(&buf, 7, &body, &len) == -1 && len == 0, "N=0 rejected");
    frame_buf_free(&buf);

    // 8. N above the hard cap is rejected from the header alone
    frame_buf_init(&buf);
    put_frame(&buf, TF_FRAME_HARD_MAX + 1, NULL, 0);
    CHECK(frame_next(&buf, 7, &body, &len) == -1 && len == TF_FRAME_HARD_MAX + 1, "N=256KiB+1 rejected");
    frame_buf_free(&buf);

    // 9. N exactly at the hard cap is accepted
    frame_buf_init(&buf);
    char *big = malloc(TF_FRAME_HARD_MAX);
    memset(big, 'x', TF_FRAME_HARD_MAX);
    put_frame(&buf, TF_FRAME_HARD_MAX, big, TF_FRAME_HARD_MAX);
    r = frame_next(&buf, 7, &body, &len);
    CHECK(r == 1 && len == TF_FRAME_HARD_MAX && memcmp(body, big, TF_FRAME_HARD_MAX) == 0, "N=256KiB accepted");
    free(body);
    free(big);
    frame_buf_free(&buf);

    // 10. Printed text: "[RECV fd=7 len=N] <body>" with the body byte-identical
    fflush(printed);
    rewind(printed);
    char line[1024];
    char expect[1024];
    snprintf(expect, sizeof(expect), "[RECV fd=7 len=%zu] %s\n", alen, a);
    CHECK(fgets(line, sizeof(line), printed) && strcmp(line, expect) == 0, "printed RECV is byte-identical");

    // Rejected frames print a REJECTED marker instead of a body.
    int saw_rejected = 0;
    while (fgets(line, sizeof(line), printed))
        if (strcmp(line, "[RECV fd=7 len=0 REJECTED]\n") == 0)
            saw_rejected = 1;
    CHECK(saw_rejected, "printed REJECTED for N=0");

    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures ? 1 : 0;
}
