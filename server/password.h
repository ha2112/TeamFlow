// Password storage: PBKDF2-HMAC-SHA256 with a random salt (design slide 21: store hash only).
#ifndef TF_PASSWORD_H
#define TF_PASSWORD_H

// "pbkdf2_sha256$<iterations>$<salt hex>$<hash hex>"
#define PASSWORD_HASH_MAX 128

int password_hash(const char *password, char out[PASSWORD_HASH_MAX]);
// 1 = matches, 0 = does not match or stored value is malformed.
int password_verify(const char *password, const char *stored);

#endif
