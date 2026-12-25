// SPDX-License-Identifier: MIT
/* Real board and firmware identity from the validated manifest. */
#include "xiaotai_platform_config.h"
#include "xiaotai/port/sys.h"
#include "digest_limits.h"
#include <openssl/sha.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <limits.h>
#include <string.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "xiaotai/port/log.h"

static atomic_uint s_system_level = XIAOTAI_LOG_LEVEL_WARN;

xiaotai_err_t xiaotai_log_set_system_level(uint8_t level)
{
    if (level > XIAOTAI_LOG_LEVEL_INFO) return XIAOTAI_ERR_INVALID_ARG;
    atomic_store(&s_system_level, level);
    return XIAOTAI_OK;
}

uint8_t xiaotai_log_system_level(void) { return (uint8_t)atomic_load(&s_system_level); }
uint8_t xiaotai_log_system_level_max(void) { return XIAOTAI_LOG_LEVEL_INFO; }
void xiaotai_log_start(void) {}
void xiaotai_log_quiet_for_restart(void) {}

void xiaotai_firmware(xiaotai_firmware_t *info)
{
    if (!info) return;
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    *info = (xiaotai_firmware_t){
        .version = XIAOTAI_FIRMWARE_VERSION,
        .platform = XIAOTAI_BOARD_PLATFORM,
        .chip = XIAOTAI_BOARD_TARGET,
        .cores = cores > 0 ? (unsigned)cores : 1U,
    };
}

uint32_t xiaotai_random(void)
{
    uint32_t value;
    if (RAND_bytes((unsigned char *)&value, sizeof(value)) != 1) abort();
    return value;
}

void xiaotai_restart(void)
{
    /* Exit only this service. Its supervisor owns a bounded restart policy. */
    _exit(EXIT_FAILURE);
}

xiaotai_err_t xiaotai_sha256(const void *data, size_t size, uint8_t out[XIAOTAI_SHA256_BYTES])
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if ((!data && size) || !digest_length_fits(size, 0)) {
        memset(out, 0, XIAOTAI_SHA256_BYTES);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return SHA256(data, size, out) ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_hmac_sha256(const void *key, size_t key_size, const void *data, size_t size,
                                  uint8_t out[XIAOTAI_SHA256_BYTES])
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!key || !key_size || key_size > INT_MAX || (!data && size) ||
        !digest_length_fits(size, SHA256_BLOCK_BYTES)) {
        memset(out, 0, XIAOTAI_SHA256_BYTES);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    unsigned n = 0;
    if (HMAC(EVP_sha256(), key, (int)key_size, data, size, out, &n) && n == XIAOTAI_SHA256_BYTES)
        return XIAOTAI_OK;
    memset(out, 0, XIAOTAI_SHA256_BYTES);
    return XIAOTAI_FAIL;
}

void xiaotai_port_report(xiaotai_port_write_fn_t write, void *ctx)
{
    if (write) write(ctx, XIAOTAI_BOARD_PLATFORM " " XIAOTAI_BOARD_TARGET " " XIAOTAI_FIRMWARE_VERSION);
}


xiaotai_err_t xiaotai_port_probe(const char *name, xiaotai_port_write_fn_t write, void *ctx)
{
    (void)name;
    (void)write;
    (void)ctx;
    return XIAOTAI_ERR_NOT_FOUND;
}

const char *const *xiaotai_port_probes(void)
{
    static const char *const none[] = {NULL};
    return none;
}

xiaotai_err_t xiaotai_task_list(xiaotai_task_info_t *tasks, size_t capacity, size_t *count)
{
    if (!count || (capacity && !tasks)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
