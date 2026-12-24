// SPDX-License-Identifier: MIT
/* SHA-256 and HMAC-SHA256 on Beken BK7258 using Armino's mbedTLS 3.5.2. */
#include "xiaotai/port/sys.h"
#include "xiaotai/port/os.h"
#include "digest_limits.h"

#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <string.h>

#define BK_DIGEST_CHUNK 4096U

static xiaotai_err_t fail_zero(uint8_t *out, xiaotai_err_t err)
{
    if (out) memset(out, 0, XIAOTAI_SHA256_BYTES);
    return err;
}

xiaotai_err_t xiaotai_sha256(const void *data, size_t size, uint8_t out[XIAOTAI_SHA256_BYTES])
{
    if (!out || (!data && size) || !digest_length_fits(size, 0U)) {
        return fail_zero(out, XIAOTAI_ERR_INVALID_ARG);
    }

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int rc = mbedtls_sha256_starts(&ctx, 0);
    for (const uint8_t *p = (const uint8_t *)data; size && rc == 0;) {
        const size_t part = size > BK_DIGEST_CHUNK ? BK_DIGEST_CHUNK : size;
        rc = mbedtls_sha256_update(&ctx, p, part);
        p += part;
        size -= part;
        if (size && rc == 0) xiaotai_delay_ms(1U);
    }
    if (rc == 0) rc = mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
    return rc == 0 ? XIAOTAI_OK : fail_zero(out, XIAOTAI_FAIL);
}

xiaotai_err_t xiaotai_hmac_sha256(const void *key, size_t key_size, const void *data, size_t size,
                                  uint8_t out[XIAOTAI_SHA256_BYTES])
{
    if (!out || !key || !key_size || !digest_length_fits(key_size, 0U) ||
        (!data && size) || !digest_length_fits(size, SHA256_BLOCK_BYTES)) {
        return fail_zero(out, XIAOTAI_ERR_INVALID_ARG);
    }

    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) return fail_zero(out, XIAOTAI_FAIL);

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    int rc = mbedtls_md_setup(&ctx, info, 1);
    if (rc == 0) rc = mbedtls_md_hmac_starts(&ctx, (const unsigned char *)key, key_size);
    for (const uint8_t *p = (const uint8_t *)data; size && rc == 0;) {
        const size_t part = size > BK_DIGEST_CHUNK ? BK_DIGEST_CHUNK : size;
        rc = mbedtls_md_hmac_update(&ctx, p, part);
        p += part;
        size -= part;
        if (size && rc == 0) xiaotai_delay_ms(1U);
    }
    if (rc == 0) rc = mbedtls_md_hmac_finish(&ctx, out);
    mbedtls_md_free(&ctx);
    return rc == 0 ? XIAOTAI_OK : fail_zero(out, XIAOTAI_FAIL);
}
