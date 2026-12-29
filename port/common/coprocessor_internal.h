// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/coprocessor.h"
#include <string.h>

/* A fixed-width 32-byte descriptor field may have no terminator. */
enum { COPROCESSOR_LIMIT = 33 };
const xiaotai_chip_cap_t *bus_coprocessor_query(void);

static inline xiaotai_err_t identity_validate(const xiaotai_coprocessor_identity_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!out->project || !out->version || !out->platform || !out->protocol)
        return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t identity_publish(xiaotai_coprocessor_identity_t *out,
                                             const char *project, const char *version,
                                             const char *platform, const char *protocol,
                                             const uint8_t digest[32])
{
    /* Some firmware leaves the diagnostic ELF digest all zero. */
    if (!project || !version || !protocol || !*project || !*version || !*protocol)
        return XIAOTAI_ERR_NOT_FOUND;
    const char *src[] = {project, version, platform, protocol};
    char *dst[] = {out->project, out->version, out->platform, out->protocol};
    size_t lengths[4];
    for (size_t i = 0; i < 4; ++i) {
        lengths[i] = 0;
        while (lengths[i] < COPROCESSOR_LIMIT - 1 && src[i][lengths[i]]) ++lengths[i];
        if (lengths[i] >= out->capacity) return XIAOTAI_ERR_INVALID_SIZE;
    }
    for (size_t i = 0; i < 4; ++i) {
        memcpy(dst[i], src[i], lengths[i]);
        dst[i][lengths[i]] = 0;
    }
    memcpy(out->elf_sha256, digest, sizeof(out->elf_sha256));
    return XIAOTAI_OK;
}

#define COPROCESSOR_CAP(table) {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_COPROCESSOR, \
    XIAOTAI_COPROCESSOR_API_VERSION_MAJOR, XIAOTAI_COPROCESSOR_API_VERSION_MINOR, \
    XIAOTAI_COPROCESSOR_API_VERSION_PATCH, XIAOTAI_COPROCESSOR_IDENTITY, \
    COPROCESSOR_LIMIT, sizeof(table), &(table)}
