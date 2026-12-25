// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XT_C6_VERSION_PACK(major, minor, patch) \
    ((((uint32_t)(major) & 0xFFu) << 16) | (((uint32_t)(minor) & 0xFFu) << 8) | ((uint32_t)(patch) & 0xFFu))
#define XT_C6_VERSION_MAJOR(ver) (((uint32_t)(ver) >> 16) & 0xFFu)
#define XT_C6_VERSION_MINOR(ver) (((uint32_t)(ver) >> 8) & 0xFFu)
#define XT_C6_VERSION_PATCH(ver) ((uint32_t)(ver) & 0xFFu)

#define XT_C6_TARGET_MAJOR 3u
#define XT_C6_TARGET_MINOR 0u
#define XT_C6_TARGET_PATCH 7u
#define XT_C6_TARGET_VERSION XT_C6_VERSION_PACK(XT_C6_TARGET_MAJOR, XT_C6_TARGET_MINOR, XT_C6_TARGET_PATCH)
#define XT_C6_ACTIVATE_MIN_VERSION XT_C6_VERSION_PACK(2u, 6u, 0u)

#define XT_PRODUCT_PROJECT_NAME "xiaotai_app"
#define XT_C6_OTA_CHUNK_BYTES 1024u
#define XT_C6_INIT_SETTLE_MS 1200u
#define XT_C6_RPC_RETRY_DELAY_MS 500u
#define XT_C6_RPC_MAX_ATTEMPTS 3u
#define XT_C6_ACTIVATE_SETTLE_MS 10000u

typedef enum {
    XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0 = 0,
    XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0 = 1,
    XT_C6_UPDATER_ERR_INVALID_ARG = -1,
    XT_C6_UPDATER_ERR_OTA0_INVALID = -2,
    XT_C6_UPDATER_ERR_TRANSPORT = -3,
    XT_C6_UPDATER_ERR_VERSION_UNKNOWN = -4,
    XT_C6_UPDATER_ERR_OTA_BEGIN = -5,
    XT_C6_UPDATER_ERR_OTA_WRITE = -6,
    XT_C6_UPDATER_ERR_OTA_END = -7,
    XT_C6_UPDATER_ERR_OTA_ACTIVATE = -8,
    XT_C6_UPDATER_ERR_SET_BOOT = -9,
} xt_c6_updater_result_t;

typedef struct {
    int (*validate_ota0)(void *ctx, char project_name[32], char version[32]);
    int (*init_transport)(void *ctx);
    bool (*is_unversioned_c6)(void *ctx);
    bool (*get_init_fw_version)(void *ctx, uint32_t *ver_out);
    int (*get_rpc_fw_version)(void *ctx, uint32_t *ver_out);
    int (*ota_begin)(void *ctx);
    int (*ota_write)(void *ctx, const uint8_t *chunk, size_t len);
    int (*ota_end)(void *ctx);
    int (*ota_activate)(void *ctx);
    void (*delay_ms)(void *ctx, uint32_t ms);
    int (*set_boot_ota0)(void *ctx);
    void (*restart)(void *ctx);
    void (*log_progress)(void *ctx, size_t written, size_t total);
} xt_c6_updater_ops_t;

typedef struct {
    uint32_t detected_version;
    bool version_from_init_tlv;
    bool unversioned_legacy;
    bool ota_performed;
    bool ota_activated;
    size_t bytes_written;
    char ota0_project[32];
    char ota0_version[32];
} xt_c6_updater_report_t;

bool xt_c6_version_satisfies_target(uint32_t ver);
bool xt_c6_version_needs_activate(bool unversioned_legacy, uint32_t ver);

xt_c6_updater_result_t xt_c6_updater_run(const xt_c6_updater_ops_t *ops,
                                         void *ctx,
                                         const uint8_t *image,
                                         size_t image_len,
                                         xt_c6_updater_report_t *report_out);

const char *xt_c6_updater_result_name(xt_c6_updater_result_t result);

#ifdef __cplusplus
}
#endif
