#include "password.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ITERATIONS 100000
#define SALT_LEN 16
#define KEY_LEN 32

static void to_hex(const unsigned char *in, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++)
        sprintf(out + 2 * i, "%02x", in[i]);
}

static int from_hex(const char *in, unsigned char *out, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        unsigned int byte;
        if (sscanf(in + 2 * i, "%2x", &byte) != 1)
            return -1;
        out[i] = (unsigned char)byte;
    }
    return 0;
}

static int derive(const char *password, const unsigned char *salt, int iterations, unsigned char key[KEY_LEN])
{
    return PKCS5_PBKDF2_HMAC(password, (int)strlen(password), salt, SALT_LEN, iterations, EVP_sha256(),
                             KEY_LEN, key) == 1
               ? 0
               : -1;
}

int password_hash(const char *password, char out[PASSWORD_HASH_MAX])
{
    unsigned char salt[SALT_LEN], key[KEY_LEN];
    if (RAND_bytes(salt, SALT_LEN) != 1 || derive(password, salt, ITERATIONS, key) < 0)
        return -1;
    char salt_hex[2 * SALT_LEN + 1], key_hex[2 * KEY_LEN + 1];
    to_hex(salt, SALT_LEN, salt_hex);
    to_hex(key, KEY_LEN, key_hex);
    snprintf(out, PASSWORD_HASH_MAX, "pbkdf2_sha256$%d$%s$%s", ITERATIONS, salt_hex, key_hex);
    return 0;
}

int password_verify(const char *password, const char *stored)
{
    int iterations;
    char salt_hex[2 * SALT_LEN + 1], key_hex[2 * KEY_LEN + 1];
    if (sscanf(stored, "pbkdf2_sha256$%d$%32[0-9a-f]$%64[0-9a-f]", &iterations, salt_hex, key_hex) != 3 ||
        strlen(salt_hex) != 2 * SALT_LEN || strlen(key_hex) != 2 * KEY_LEN || iterations < 1)
        return 0;

    unsigned char salt[SALT_LEN], expected[KEY_LEN], key[KEY_LEN];
    if (from_hex(salt_hex, salt, SALT_LEN) < 0 || from_hex(key_hex, expected, KEY_LEN) < 0 ||
        derive(password, salt, iterations, key) < 0)
        return 0;
    return CRYPTO_memcmp(key, expected, KEY_LEN) == 0; // constant time
}
