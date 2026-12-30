// SPDX-License-Identifier: MIT
#include "live_ota_transfer.h"
#if defined(XIAOTAI_DESK_OTA) && XIAOTAI_DESK_OTA
#include "xiaotai/port/os.h"

#include <string.h>

#define TRANSFER_MS 600000U
enum { ABORT_FAST_MS = 100, ABORT_BACKOFF_MS = 1000, ABORT_MAX_MS = 32000 };

typedef struct {
    const xiaotai_ota_writer_t *writer;
    const xiaotai_ota_observer_t *observer;
    xiaotai_ota_release_t release;
    xiaotai_ota_txn_t *txn;
    live_ota_notify_fn notify;
    void *ctx;
    int64_t start_us;
    uint32_t total, offset, limit;
    live_ota_result_t failure;
} transfer_t;

static uint32_t remaining(const transfer_t *t)
{
    int64_t elapsed = xiaotai_time_us() - t->start_us;
    if (elapsed < 0 || elapsed >= TRANSFER_MS * 1000LL) return 0;
    return TRANSFER_MS - (uint32_t)((elapsed + 999) / 1000);
}

static uint8_t progress(const transfer_t *t)
{
    return (uint8_t)(100ULL * t->offset / t->total);
}

static bool checkpoint(transfer_t *t, live_ota_step_t step)
{
    if (remaining(t)) {
        if (!t->notify(step, progress(t), t->ctx)) {
            t->failure = LIVE_OTA_CANCELLED;
            return false;
        }
        if (remaining(t)) return true;
    }
    t->failure = LIVE_OTA_TIMEOUT;
    return false;
}

static xiaotai_err_t receive(void *ctx, uint32_t offset, const uint8_t *data, uint32_t bytes)
{
    transfer_t *t = ctx;
    if (!data || !bytes || offset != t->offset || bytes > t->total - t->offset) {
        t->failure = LIVE_OTA_MISMATCH;
        return XIAOTAI_FAIL;
    }
    while (bytes) {
        if (!checkpoint(t, LIVE_OTA_DOWNLOADING)) return XIAOTAI_FAIL;
        uint32_t n = bytes < t->limit ? bytes : t->limit;
        uint32_t ms = remaining(t);
        xiaotai_err_t err = ms ? t->writer->write(t->txn, t->offset, data, n, ms)
                               : XIAOTAI_ERR_TIMEOUT;
        if (err != XIAOTAI_OK) {
            t->failure = err == XIAOTAI_ERR_TIMEOUT ? LIVE_OTA_TIMEOUT : LIVE_OTA_WRITE_ERROR;
            return err;
        }
        t->offset += n;
        data += n;
        bytes -= n;
        if (!checkpoint(t, LIVE_OTA_DOWNLOADING)) return XIAOTAI_FAIL;
    }
    return XIAOTAI_OK;
}

static live_ota_result_t download_and_stage(transfer_t *t, xiaotai_cloud_service_session *session,
                                            const xiaotai_cloud_ota_candidate *candidate)
{
    if (!checkpoint(t, LIVE_OTA_DOWNLOADING)) return t->failure;
    uint32_t ms = remaining(t);
    if (!ms) return LIVE_OTA_TIMEOUT;
    xiaotai_cloud_ota_result result =
        xiaotai_cloud_ota_download(session, candidate, receive, t, ms);
    /* Preserve a local sink rejection even if transport reports a generic error. */
    if (t->failure != LIVE_OTA_TRANSFER_ERROR) return t->failure;
    switch (result) {
    case XIAOTAI_CLOUD_OTA_CANCELLED: return LIVE_OTA_CANCELLED;
    case XIAOTAI_CLOUD_OTA_TIMEOUT: return LIVE_OTA_TIMEOUT;
    case XIAOTAI_CLOUD_OTA_BUSY: return LIVE_OTA_BUSY;
    case XIAOTAI_CLOUD_OTA_INVALID_STATE: return LIVE_OTA_OFFLINE;
    case XIAOTAI_CLOUD_OTA_MISMATCH: return LIVE_OTA_MISMATCH;
    case XIAOTAI_CLOUD_OTA_OK: break;
    default: return LIVE_OTA_TRANSFER_ERROR;
    }

    /* Last chunk is not a verdict. Require cloud integrity and independent readback. */
    if (t->offset != t->total) return LIVE_OTA_MISMATCH;
    if (!checkpoint(t, LIVE_OTA_VERIFYING)) return t->failure;
    ms = remaining(t);
    if (!ms) return LIVE_OTA_TIMEOUT;
    xiaotai_err_t err = t->writer->verify(t->txn, ms);
    if (err == XIAOTAI_ERR_TIMEOUT || !remaining(t)) return LIVE_OTA_TIMEOUT;
    if (err != XIAOTAI_OK) return LIVE_OTA_VERIFY_ERROR;
    if (!checkpoint(t, LIVE_OTA_COMMITTING)) return t->failure;
    if (t->observer && t->observer->record) {
        /* Observation is optional; only the transfer deadline still applies. */
        (void)t->observer->record(t->txn, &t->release);
        if (!remaining(t)) return LIVE_OTA_TIMEOUT;
    }
    err = t->writer->stage(t->txn);
    if (err == XIAOTAI_ERR_TIMEOUT) return LIVE_OTA_TIMEOUT;
    return err == XIAOTAI_OK ? LIVE_OTA_STAGED : LIVE_OTA_COMMIT_ERROR;
}

live_ota_result_t live_ota_transfer(xiaotai_cloud_service_session *session,
                                    const xiaotai_cloud_ota_candidate *candidate,
                                    const xiaotai_ota_writer_t *writer,
                                    const xiaotai_ota_observer_t *observer,
                                    live_ota_notify_fn notify, void *ctx)
{
    if (!session) return LIVE_OTA_OFFLINE;
    if (!candidate || !candidate->generation || !candidate->image_bytes ||
        !memcmp(candidate->sha256, (uint8_t[32]){0}, 32)) return LIVE_OTA_MISMATCH;
    if (!notify) return LIVE_OTA_TRANSFER_ERROR;
    if (!writer || !writer->query || !writer->begin || !writer->write ||
        !writer->verify || !writer->stage || !writer->abort) return LIVE_OTA_WRITE_ERROR;

    transfer_t t = {
        .observer = observer, .release.build_number = candidate->build_number,
        .writer = writer, .notify = notify, .ctx = ctx, .start_us = xiaotai_time_us(),
        .total = candidate->image_bytes, .failure = LIVE_OTA_TRANSFER_ERROR
    };
    memcpy(t.release.version, candidate->firmware_version, sizeof(t.release.version));
    xiaotai_ota_writer_caps_t caps = {0};
    xiaotai_err_t err = writer->query(&caps);
    if (err == XIAOTAI_ERR_BUSY) return LIVE_OTA_BUSY;
    if (err == XIAOTAI_ERR_TIMEOUT) return LIVE_OTA_TIMEOUT;
    if (err != XIAOTAI_OK || !caps.max_chunk_bytes || !caps.max_image_bytes)
        return LIVE_OTA_WRITE_ERROR;
    if (t.total > caps.max_image_bytes) return LIVE_OTA_MISMATCH;
    t.limit = caps.max_chunk_bytes;
    if (!checkpoint(&t, LIVE_OTA_DOWNLOADING)) return t.failure;

    xiaotai_ota_image_t image = {.image_bytes = t.total};
    memcpy(image.sha256, candidate->sha256, sizeof(image.sha256));
    err = writer->begin(&image, &t.txn);
    if (err == XIAOTAI_ERR_BUSY) return LIVE_OTA_BUSY;
    if (err == XIAOTAI_ERR_INVALID_SIZE) return LIVE_OTA_MISMATCH;
    if (err == XIAOTAI_ERR_TIMEOUT) return LIVE_OTA_TIMEOUT;
    if (err != XIAOTAI_OK || !t.txn) return LIVE_OTA_WRITE_ERROR;

    live_ota_result_t result = download_and_stage(&t, session, candidate);
    if (result != LIVE_OTA_STAGED) {
        /* One fast retry. The same internal-stack worker then owns only
         * abort and its transaction until recovery, even across stop. */
        uint32_t delay = ABORT_FAST_MS;
        while (writer->abort(t.txn) != XIAOTAI_OK) {
            notify(LIVE_OTA_CLEANUP, progress(&t), ctx);
            (void)xiaotai_task_wait_notify(delay);
            if (delay == ABORT_FAST_MS) delay = ABORT_BACKOFF_MS;
            else if (delay < ABORT_MAX_MS) delay *= 2;
        }
    }
    return result;
}
#endif
