// SPDX-License-Identifier: MIT
#include "upgrade_fsm.h"

#include <string.h>

static bool check_ota0_valid(const xt_c6_updater_ops_t *ops,
                             void *ctx,
                             char project_out[32],
                             char version_out[32])
{
    char project[32] = {0};
    char version[32] = {0};
    if (ops->validate_ota0(ctx, project, version) != 0)
        return false;
    project[sizeof(project) - 1] = '\0';
    version[sizeof(version) - 1] = '\0';
    if (strcmp(project, XT_PRODUCT_PROJECT_NAME) != 0)
        return false;
    if (project_out)
        memcpy(project_out, project, sizeof(project));
    if (version_out)
        memcpy(version_out, version, sizeof(version));
    return true;
}

bool xt_c6_version_satisfies_target(uint32_t ver)
{
    if (XT_C6_VERSION_MAJOR(ver) >= XT_C6_TARGET_MAJOR)
        return true;
    return ver >= XT_C6_TARGET_VERSION;
}

bool xt_c6_version_needs_activate(bool unversioned_legacy, uint32_t ver)
{
    if (unversioned_legacy)
        return false;
    return ver >= XT_C6_ACTIVATE_MIN_VERSION;
}

static xt_c6_updater_result_t switch_to_ota0(const xt_c6_updater_ops_t *ops,
                                             void *ctx,
                                             xt_c6_updater_report_t *report,
                                             xt_c6_updater_result_t success_code)
{
    if (!check_ota0_valid(ops, ctx, report->ota0_project, report->ota0_version))
        return XT_C6_UPDATER_ERR_OTA0_INVALID;
    if (ops->set_boot_ota0(ctx) != 0)
        return XT_C6_UPDATER_ERR_SET_BOOT;
    ops->restart(ctx);
    return success_code;
}

xt_c6_updater_result_t xt_c6_updater_run(const xt_c6_updater_ops_t *ops,
                                         void *ctx,
                                         const uint8_t *image,
                                         size_t image_len,
                                         xt_c6_updater_report_t *report_out)
{
    xt_c6_updater_report_t local_report;
    memset(&local_report, 0, sizeof(local_report));
    xt_c6_updater_report_t *report = report_out ? report_out : &local_report;
    if (report_out)
        memset(report_out, 0, sizeof(*report_out));

    if (!ops || !image || image_len == 0 ||
        !ops->validate_ota0 || !ops->init_transport ||
        !ops->is_unversioned_c6 || !ops->get_init_fw_version ||
        !ops->get_rpc_fw_version || !ops->ota_begin ||
        !ops->ota_write || !ops->ota_end || !ops->ota_activate ||
        !ops->delay_ms || !ops->set_boot_ota0 || !ops->restart) {
        return XT_C6_UPDATER_ERR_INVALID_ARG;
    }

    /* Validate target ota_0 slot before touching the coprocessor or boot state. */
    if (!check_ota0_valid(ops, ctx, report->ota0_project, report->ota0_version))
        return XT_C6_UPDATER_ERR_OTA0_INVALID;

    if (ops->init_transport(ctx) != 0)
        return XT_C6_UPDATER_ERR_TRANSPORT;

    ops->delay_ms(ctx, XT_C6_INIT_SETTLE_MS);

    uint32_t version = 0;
    bool legacy = false;
    bool have_version = false;

    /* Prefer INIT TLV tag 0x17: 3.0.7 C6 reports 0x00030007 directly in the
     * 40-byte V2 INIT event without requiring a cross-gen RPC V1 call. */
    if (ops->get_init_fw_version(ctx, &version) && version != 0) {
        report->version_from_init_tlv = true;
        report->detected_version = version;
        have_version = true;
        if (xt_c6_version_satisfies_target(version)) {
            return switch_to_ota0(ops, ctx, report, XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0);
        }
    } else if (ops->is_unversioned_c6(ctx)) {
        legacy = true;
        report->unversioned_legacy = true;
        report->detected_version = 0;
        have_version = true;
    } else {
        for (uint32_t attempt = 0; attempt < XT_C6_RPC_MAX_ATTEMPTS; ++attempt) {
            uint32_t rpc_ver = 0;
            if (ops->get_rpc_fw_version(ctx, &rpc_ver) == 0 && rpc_ver != 0) {
                version = rpc_ver;
                report->detected_version = version;
                have_version = true;
                break;
            }
            if (attempt + 1u < XT_C6_RPC_MAX_ATTEMPTS)
                ops->delay_ms(ctx, XT_C6_RPC_RETRY_DELAY_MS);
        }
        if (have_version && xt_c6_version_satisfies_target(version)) {
            return switch_to_ota0(ops, ctx, report, XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0);
        }
        if (!have_version && ops->is_unversioned_c6(ctx)) {
            legacy = true;
            report->unversioned_legacy = true;
            report->detected_version = 0;
            have_version = true;
        }
    }

    if (!have_version)
        return XT_C6_UPDATER_ERR_VERSION_UNKNOWN;

    if (ops->ota_begin(ctx) != 0)
        return XT_C6_UPDATER_ERR_OTA_BEGIN;

    for (size_t pos = 0; pos < image_len;) {
        size_t chunk = image_len - pos;
        if (chunk > XT_C6_OTA_CHUNK_BYTES)
            chunk = XT_C6_OTA_CHUNK_BYTES;
        if (ops->ota_write(ctx, image + pos, chunk) != 0)
            return XT_C6_UPDATER_ERR_OTA_WRITE;
        pos += chunk;
        report->bytes_written = pos;
        if (ops->log_progress && (pos % (128u * 1024u) == 0 || pos == image_len))
            ops->log_progress(ctx, pos, image_len);
    }

    if (ops->ota_end(ctx) != 0)
        return XT_C6_UPDATER_ERR_OTA_END;

    if (xt_c6_version_needs_activate(legacy, version)) {
        if (ops->ota_activate(ctx) != 0)
            return XT_C6_UPDATER_ERR_OTA_ACTIVATE;
        report->ota_activated = true;
    }

    report->ota_performed = true;

    /* Allow C6 flash commit & reboot into 3.0.7 to settle before switching P4
     * directly to ota_0 (avoids rebooting back into factory with RPC V1). */
    ops->delay_ms(ctx, XT_C6_ACTIVATE_SETTLE_MS);
    return switch_to_ota0(ops, ctx, report, XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0);
}

const char *xt_c6_updater_result_name(xt_c6_updater_result_t result)
{
    switch (result) {
    case XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0: return "skipped-switched-ota0";
    case XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0: return "upgraded-switched-ota0";
    case XT_C6_UPDATER_ERR_INVALID_ARG: return "invalid-arg";
    case XT_C6_UPDATER_ERR_OTA0_INVALID: return "ota0-invalid";
    case XT_C6_UPDATER_ERR_TRANSPORT: return "transport-error";
    case XT_C6_UPDATER_ERR_VERSION_UNKNOWN: return "version-unknown";
    case XT_C6_UPDATER_ERR_OTA_BEGIN: return "ota-begin-failed";
    case XT_C6_UPDATER_ERR_OTA_WRITE: return "ota-write-failed";
    case XT_C6_UPDATER_ERR_OTA_END: return "ota-end-failed";
    case XT_C6_UPDATER_ERR_OTA_ACTIVATE: return "ota-activate-failed";
    case XT_C6_UPDATER_ERR_SET_BOOT: return "set-boot-failed";
    default: return "unknown";
    }
}
