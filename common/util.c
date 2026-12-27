#include "util.h"

#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

static const char b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t tf_b64_encode(const unsigned char *in, size_t len, char *out)
{
    size_t i = 0, j = 0;
    while (i + 3 <= len)
    {
        unsigned int v = ((unsigned int)in[i] << 16) | ((unsigned int)in[i + 1] << 8) | in[i + 2];
        out[j++] = b64_table[(v >> 18) & 0x3F];
        out[j++] = b64_table[(v >> 12) & 0x3F];
        out[j++] = b64_table[(v >> 6) & 0x3F];
        out[j++] = b64_table[v & 0x3F];
        i += 3;
    }
    size_t rem = len - i;
    if (rem == 1)
    {
        unsigned int v = (unsigned int)in[i] << 16;
        out[j++] = b64_table[(v >> 18) & 0x3F];
        out[j++] = b64_table[(v >> 12) & 0x3F];
        out[j++] = '=';
        out[j++] = '=';
    }
    else if (rem == 2)
    {
        unsigned int v = ((unsigned int)in[i] << 16) | ((unsigned int)in[i + 1] << 8);
        out[j++] = b64_table[(v >> 18) & 0x3F];
        out[j++] = b64_table[(v >> 12) & 0x3F];
        out[j++] = b64_table[(v >> 6) & 0x3F];
        out[j++] = '=';
    }
    out[j] = '\0';
    return j;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

int tf_b64_decode(const char *in, unsigned char *out, size_t max_out, size_t *out_len)
{
    size_t len = strlen(in);
    if (len == 0)
    {
        *out_len = 0;
        return 0;
    }
    if (len % 4 != 0)
        return -1;

    size_t pad = 0;
    if (in[len - 1] == '=')
        pad++;
    if (in[len - 2] == '=')
        pad++;
    size_t decoded_len = (len / 4) * 3 - pad;
    if (decoded_len > max_out)
        return -1;

    size_t j = 0;
    for (size_t i = 0; i < len; i += 4)
    {
        int last = (i + 4 == len);
        int c0 = b64_val((unsigned char)in[i]);
        int c1 = b64_val((unsigned char)in[i + 1]);
        if (c0 < 0 || c1 < 0)
            return -1;

        if (last && in[i + 2] == '=' && in[i + 3] == '=')
        {
            if ((c1 & 0x0F) != 0) // non-canonical trailing bits
                return -1;
            out[j++] = (unsigned char)((c0 << 2) | (c1 >> 4));
            break;
        }
        int c2 = b64_val((unsigned char)in[i + 2]);
        if (c2 < 0)
            return -1;
        if (last && in[i + 3] == '=')
        {
            if ((c2 & 0x03) != 0) // non-canonical trailing bits
                return -1;
            out[j++] = (unsigned char)((c0 << 2) | (c1 >> 4));
            out[j++] = (unsigned char)(((c1 & 0x0F) << 4) | (c2 >> 2));
            break;
        }
        int c3 = b64_val((unsigned char)in[i + 3]);
        if (c3 < 0)
            return -1;
        out[j++] = (unsigned char)((c0 << 2) | (c1 >> 4));
        out[j++] = (unsigned char)(((c1 & 0x0F) << 4) | (c2 >> 2));
        out[j++] = (unsigned char)(((c2 & 0x03) << 6) | c3);
    }
    *out_len = j;
    return 0;
}

void tf_bytes_to_hex(const unsigned char *in, size_t n, char *out)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++)
    {
        out[2 * i] = hex[in[i] >> 4];
        out[2 * i + 1] = hex[in[i] & 0x0F];
    }
    out[2 * n] = '\0';
}

int tf_random_hex(size_t nbytes, char *out)
{
    unsigned char buf[64];
    if (nbytes == 0 || nbytes > sizeof(buf))
        return -1;
    if (RAND_bytes(buf, (int)nbytes) != 1)
        return -1;
    tf_bytes_to_hex(buf, nbytes, out);
    return 0;
}

int tf_uuid_v4(char out[37])
{
    unsigned char b[16];
    if (RAND_bytes(b, sizeof(b)) != 1)
        return -1;
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40); // version 4
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80); // variant
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return 0;
}
