// Shared helpers: strict Base64, SHA-256, random hex tokens, UUID v4.
#ifndef TF_UTIL_H
#define TF_UTIL_H

#include <stddef.h>

// Output buffer size (including NUL) for tf_b64_encode(in, len, out).
#define TF_B64_ENC_SIZE(len) ((((len) + 2) / 3) * 4 + 1)

// Encodes len bytes as standard RFC 4648 Base64 (NUL-terminated). Returns encoded length.
size_t tf_b64_encode(const unsigned char *in, size_t len, char *out);

// Strictly decodes RFC 4648 Base64 (no whitespace, canonical padding).
// Returns 0 on success (*out_len set), or -1 on invalid input or max_out overflow.
int tf_b64_decode(const char *in, unsigned char *out, size_t max_out, size_t *out_len);

// Formats n bytes as 2*n lowercase hex characters + NUL.
void tf_bytes_to_hex(const unsigned char *in, size_t n, char *out);

// Writes nbytes cryptographically random bytes as 2*nbytes hex chars + NUL. Returns 0 or -1.
int tf_random_hex(size_t nbytes, char *out);

// Generates a random UUID v4 string (36 chars + NUL). Returns 0 or -1.
int tf_uuid_v4(char out[37]);

#endif
