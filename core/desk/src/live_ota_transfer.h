// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/cloud_ota.h"
#include "xiaotai/ota_writer.h"

typedef enum {
    LIVE_OTA_DOWNLOADING, LIVE_OTA_VERIFYING, LIVE_OTA_COMMITTING, LIVE_OTA_CLEANUP
} live_ota_step_t;

typedef enum {
    LIVE_OTA_STAGED, LIVE_OTA_CANCELLED, LIVE_OTA_TIMEOUT, LIVE_OTA_MISMATCH,
    LIVE_OTA_WRITE_ERROR, LIVE_OTA_VERIFY_ERROR, LIVE_OTA_COMMIT_ERROR,
    LIVE_OTA_TRANSFER_ERROR, LIVE_OTA_BUSY, LIVE_OTA_OFFLINE
} live_ota_result_t;

/* Synchronous on the internal-stack worker. Keep the ready grant until return.
 * Accepting COMMITTING closes cancellation. CLEANUP cannot be cancelled. */
typedef bool (*live_ota_notify_fn)(live_ota_step_t step, uint8_t percent, void *ctx);

live_ota_result_t live_ota_transfer(xiaotai_cloud_service_session *session,
                                    const xiaotai_cloud_ota_candidate *candidate,
                                    const xiaotai_ota_writer_t *writer,
                                    const xiaotai_ota_observer_t *observer,
                                    live_ota_notify_fn notify, void *ctx);
