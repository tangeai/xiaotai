#ifndef XIAOTAI_COMPAT_PBKDF2_SHA256_H
#define XIAOTAI_COMPAT_PBKDF2_SHA256_H

/* Minimal HMAC-SHA256 streaming API used by the platform client.
 * Implemented with the Byle SDK mbedTLS provider in xiaotai_crypto.c. */

#include <stddef.h>
#include <stdint.h>

#define XIAOTAI_HMAC_MAX_KEY 128U
#define XIAOTAI_HMAC_MAX_DATA 1024U

typedef struct {
    uint8_t key[XIAOTAI_HMAC_MAX_KEY];
    uint8_t data[XIAOTAI_HMAC_MAX_DATA];
    uint32_t key_length;
    uint32_t data_length;
    int overflow;
} HMAC_SHA256_CTX;

void hmac_sha256_init(HMAC_SHA256_CTX *ctx, const uint8_t *key,
                      uint32_t key_length);
void hmac_sha256_update(HMAC_SHA256_CTX *ctx, const uint8_t *data,
                        uint32_t data_length);
void hmac_sha256_final(HMAC_SHA256_CTX *ctx, uint8_t digest[32]);

#endif
