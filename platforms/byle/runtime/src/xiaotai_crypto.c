/* HMAC-SHA256 on the Byle mbedTLS provider. */
#include "pbkdf2_sha256.h"

#include <string.h>

#include "mbedtls/md.h"

void hmac_sha256_init(HMAC_SHA256_CTX *ctx, const uint8_t *key,
                      uint32_t key_length)
{
    if (ctx == NULL) return;
    memset(ctx, 0, sizeof(*ctx));
    if (key == NULL || key_length > XIAOTAI_HMAC_MAX_KEY) {
        ctx->overflow = 1;
        return;
    }
    memcpy(ctx->key, key, key_length);
    ctx->key_length = key_length;
}

void hmac_sha256_update(HMAC_SHA256_CTX *ctx, const uint8_t *data,
                        uint32_t data_length)
{
    if (ctx == NULL || ctx->overflow) return;
    if (data == NULL) return;
    if (ctx->data_length + data_length > XIAOTAI_HMAC_MAX_DATA) {
        ctx->overflow = 1;
        return;
    }
    memcpy(ctx->data + ctx->data_length, data, data_length);
    ctx->data_length += data_length;
}

void hmac_sha256_final(HMAC_SHA256_CTX *ctx, uint8_t digest[32])
{
    if (digest == NULL) return;
    memset(digest, 0, 32);
    if (ctx == NULL || ctx->overflow) return;
    const mbedtls_md_info_t *info =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (info == NULL) return;
    (void)mbedtls_md_hmac(info, ctx->key, ctx->key_length,
                          ctx->data, ctx->data_length, digest);
    memset(ctx, 0, sizeof(*ctx));
}
