// SPDX-License-Identifier: MIT
#include "live_ota_transfer.h"
#include "xiaotai/port/os.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct xiaotai_ota_txn { int active; };
struct xiaotai_cloud_service_session { int id; };
static struct xiaotai_cloud_service_session session;
static const uint8_t payload[] = {1, 2, 3, 4, 5, 6, 7};
static const xiaotai_cloud_ota_candidate candidate = {
    .firmware_version = "3.0.42", .build_number = 98765,
    .generation = 1, .image_bytes = sizeof(payload), .sha256 = {7, 8, 9}
};

static struct {
    xiaotai_ota_txn_t txn;
    xiaotai_ota_writer_caps_t caps;
    xiaotai_cloud_ota_result cloud;
    xiaotai_err_t begin_error, write_error, verify_error, stage_error;
    xiaotai_err_t record_error;
    unsigned records;
    bool expect_record, expire_commit, expire_record;
    unsigned begins, downloads, writes, verifies, stages, aborts, sleeps, cleanup;
    uint32_t accepted, budget, first_offset, first_size;
    int64_t now;
    int cancel_step;
    uint8_t percent, cancel_percent;
    bool short_body, expire_verify, expire_write, started, verifying, committing;
    unsigned abort_failures;
} f;

static void reset(void)
{
    assert(!f.txn.active);
    memset(&f, 0, sizeof(f));
    f.caps = (xiaotai_ota_writer_caps_t){sizeof(payload), 2};
    f.first_size = 5;
    f.cancel_step = -1;
}

int64_t __wrap_xiaotai_time_us(void) { return f.now; }

void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    (void)ms;
    assert(0 && "abort backoff must be interruptible");
}

bool xiaotai_task_wait_notify(uint32_t ms)
{
    static const uint32_t delays[] = {100, 1000, 2000, 4000, 8000, 16000, 32000, 32000};
    assert(f.sleeps < sizeof delays / sizeof delays[0] && ms == delays[f.sleeps]);
    assert(f.txn.active && f.cleanup && f.sleeps < f.aborts);
    ++f.sleeps;
    return f.sleeps == 1; /* interrupted once, then a real retry deadline */
}

static bool notify(live_ota_step_t step, uint8_t percent, void *ctx)
{
    assert(ctx == &f && percent == 100 * f.accepted / sizeof(payload));
    f.percent = percent;
    if (step == LIVE_OTA_CLEANUP) {
        assert(f.aborts && f.txn.active);
        ++f.cleanup;
        return false;
    }
    assert(!f.aborts);
    if (step == LIVE_OTA_DOWNLOADING) {
        assert(!f.verifying);
        f.started = true;
    } else if (step == LIVE_OTA_VERIFYING) {
        assert(percent == 100 && !f.verifies);
        f.verifying = true;
    } else {
        assert(step == LIVE_OTA_COMMITTING && f.verifies == 1 && !f.stages && !f.committing);
        if (f.expire_commit) f.now += 600000000;
        f.committing = true;
    }
    return (int)step != f.cancel_step || percent < f.cancel_percent;
}

static xiaotai_err_t query(xiaotai_ota_writer_caps_t *out)
{
    *out = f.caps;
    return XIAOTAI_OK;
}

static xiaotai_err_t begin(const xiaotai_ota_image_t *image, xiaotai_ota_txn_t **out)
{
    assert(!f.begins && image->image_bytes == sizeof(payload));
    assert(!memcmp(image->sha256, candidate.sha256, sizeof(image->sha256)));
    ++f.begins;
    if (f.begin_error) return f.begin_error;
    f.txn.active = 1;
    *out = &f.txn;
    return XIAOTAI_OK;
}

static xiaotai_err_t write_block(xiaotai_ota_txn_t *txn, uint32_t offset,
                                 const uint8_t *data, uint32_t bytes, uint32_t ms)
{
    assert(txn == &f.txn && txn->active && !f.aborts && f.started);
    assert(offset == f.accepted && bytes && bytes <= f.caps.max_chunk_bytes);
    assert(data == payload + offset && ms && ms < f.budget);
    f.budget = ms;
    ++f.writes;
    f.now += f.expire_write ? 600000000 : 1000;
    if (!f.write_error) f.accepted += bytes;
    return f.write_error;
}

static xiaotai_err_t verify(xiaotai_ota_txn_t *txn, uint32_t ms)
{
    assert(txn == &f.txn && txn->active && !f.aborts && f.verifying);
    assert(ms && ms < f.budget && f.cloud == XIAOTAI_CLOUD_OTA_OK);
    ++f.verifies;
    if (f.expire_verify) f.now += 600000000;
    return f.verify_error;
}

static xiaotai_err_t record(xiaotai_ota_txn_t *txn, const xiaotai_ota_release_t *release)
{
    assert(txn == &f.txn && txn->active && !f.aborts && !f.stages && !f.records);
    assert(f.committing && f.verifies == 1 && !f.verify_error && !f.expire_commit);
    assert(!memcmp(release->version, candidate.firmware_version, sizeof(release->version)));
    assert(release->build_number == candidate.build_number);
    ++f.records;
    if (f.expire_record) f.now += 600000000;
    return f.record_error;
}

static xiaotai_err_t stage(xiaotai_ota_txn_t *txn)
{
    assert(txn == &f.txn && txn->active && !f.aborts && f.committing);
    assert(f.records == f.expect_record);
    ++f.stages;
    if (!f.stage_error) txn->active = 0;
    return f.stage_error;
}

static xiaotai_err_t discard(xiaotai_ota_txn_t *txn)
{
    assert(txn == &f.txn && txn->active && f.sleeps == f.aborts);
    if (++f.aborts <= f.abort_failures) return XIAOTAI_FAIL;
    txn->active = 0;
    return XIAOTAI_OK;
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_download(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_ota_candidate *c,
    xiaotai_cloud_ota_chunk_fn sink, void *ctx, uint32_t ms)
{
    assert(s == &session && c == &candidate && ms && ms <= 600000 && f.txn.active);
    ++f.downloads;
    f.budget = ms;
    f.now += 1000;
    if (sink(ctx, f.first_offset, payload, f.first_size) != XIAOTAI_OK)
        return XIAOTAI_CLOUD_OTA_SINK_FAILED;
    if (!f.short_body && sink(ctx, 5, payload + 5, 2) != XIAOTAI_OK)
        return XIAOTAI_CLOUD_OTA_SINK_FAILED;
    return f.cloud;
}

static void run_with(live_ota_result_t expected, const xiaotai_ota_observer_t *observer)
{
    const xiaotai_ota_writer_t writer = {query, begin, write_block, verify, stage, discard};
    f.expect_record = observer && observer->record &&
        (expected == LIVE_OTA_STAGED || expected == LIVE_OTA_COMMIT_ERROR || f.expire_record);
    live_ota_result_t result = live_ota_transfer(&session, &candidate, &writer, observer, notify, &f);
    assert(result == expected && !f.txn.active);
    assert(f.records == f.expect_record);
    assert(f.aborts == (f.begins && !f.begin_error && result != LIVE_OTA_STAGED
                        ? f.abort_failures + 1 : 0));
    assert(f.stages == (result == LIVE_OTA_COMMIT_ERROR || result == LIVE_OTA_STAGED));
}

static void run(live_ota_result_t expected)
{
    const xiaotai_ota_observer_t observer = {.record = record};
    run_with(expected, &observer);
}

int main(void)
{
    reset();
    run(LIVE_OTA_STAGED);
    assert(f.writes == 4 && f.percent == 100 && f.downloads == 1);
    reset();
    run_with(LIVE_OTA_STAGED, NULL);
    reset();
    run_with(LIVE_OTA_STAGED, &(xiaotai_ota_observer_t){0});
    reset();
    f.record_error = XIAOTAI_ERR_NOT_SUPPORTED;
    run(LIVE_OTA_STAGED);
    reset();
    f.record_error = XIAOTAI_ERR_TIMEOUT;
    run(LIVE_OTA_STAGED);
    reset();
    f.expire_commit = true;
    run(LIVE_OTA_TIMEOUT);
    reset();
    f.expire_record = true;
    f.abort_failures = 2;
    run(LIVE_OTA_TIMEOUT);
    reset();
    f.caps.max_image_bytes--;
    run(LIVE_OTA_MISMATCH);
    assert(!f.begins && !f.downloads);
    reset();
    f.caps.max_chunk_bytes = 0;
    run(LIVE_OTA_WRITE_ERROR);
    assert(!f.begins && !f.downloads);
    reset();
    f.caps.max_image_bytes = 0;
    run(LIVE_OTA_WRITE_ERROR);
    assert(!f.begins && !f.downloads);
    reset();
    f.begin_error = XIAOTAI_ERR_BUSY;
    run(LIVE_OTA_BUSY);
    assert(!f.downloads);
    reset();
    f.first_offset = UINT32_MAX;
    run(LIVE_OTA_MISMATCH);
    assert(!f.writes);
    reset();
    f.first_size = UINT32_MAX;
    run(LIVE_OTA_MISMATCH);
    assert(!f.writes);
    reset();
    f.short_body = true;
    run(LIVE_OTA_MISMATCH);
    assert(!f.verifies);
    reset();
    f.cloud = XIAOTAI_CLOUD_OTA_MISMATCH;
    run(LIVE_OTA_MISMATCH);
    assert(!f.verifies);
    reset();
    f.cloud = XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;
    run(LIVE_OTA_TRANSFER_ERROR);
    reset();
    f.cloud = XIAOTAI_CLOUD_OTA_CANCELLED;
    run(LIVE_OTA_CANCELLED);
    reset();
    f.write_error = XIAOTAI_FAIL;
    f.abort_failures = 2;
    run(LIVE_OTA_WRITE_ERROR);
    assert(f.writes == 1 && !f.verifies && f.sleeps == 2);
    reset();
    f.write_error = XIAOTAI_FAIL;
    f.abort_failures = 8;
    run(LIVE_OTA_WRITE_ERROR);
    assert(f.begins == 1 && f.downloads == 1 && f.writes == 1 && f.sleeps == 8);
    reset();
    f.expire_write = true;
    run(LIVE_OTA_TIMEOUT);
    assert(f.writes == 1);
    reset();
    f.verify_error = XIAOTAI_ERR_INVALID_CRC;
    run(LIVE_OTA_VERIFY_ERROR);
    reset();
    f.expire_verify = true;
    run(LIVE_OTA_TIMEOUT);
    assert(!f.committing);
    reset();
    f.stage_error = XIAOTAI_FAIL;
    f.record_error = XIAOTAI_FAIL;
    f.abort_failures = 2;
    run(LIVE_OTA_COMMIT_ERROR);
    reset();
    f.cancel_step = LIVE_OTA_DOWNLOADING;
    run(LIVE_OTA_CANCELLED);
    assert(!f.begins && !f.downloads);
    reset();
    f.cancel_step = LIVE_OTA_DOWNLOADING;
    f.cancel_percent = 100;
    run(LIVE_OTA_CANCELLED);
    assert(f.writes == 4 && !f.verifies);
    reset();
    f.cancel_step = LIVE_OTA_DOWNLOADING;
    f.cancel_percent = 1;
    run(LIVE_OTA_CANCELLED);
    assert(f.writes == 1);
    reset();
    f.cancel_step = LIVE_OTA_VERIFYING;
    run(LIVE_OTA_CANCELLED);
    assert(!f.verifies);
    reset();
    f.cancel_step = LIVE_OTA_COMMITTING;
    run(LIVE_OTA_CANCELLED);
    assert(f.verifies == 1);
    puts("live_ota_transfer: OK");
}
