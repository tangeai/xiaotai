// SPDX-License-Identifier: MIT
#include "live_internal.h"
#include "live_ota.h"
#include "live_state.h"
#include "xiaotai/needs.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/framework.h"
#include "xiaotai/framework_config.h"
#include "xiaotai/port/os.h"

#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

static const xiaotai_cloud_ota_query_fields local = {"board", "host", "xiaotai", "3.0.9", 7, 0};
static xiaotai_cloud_service_session *const session = (void *)(uintptr_t)1;
static xiaotai_ota_txn_t *const transaction = (void *)(uintptr_t)2;
static atomic_bool reject_post, reject_task, no_slot, hold_query, hold_download, cancel_seen;
static atomic_bool fail_install;
static atomic_bool fail_abort;
static atomic_uint cancellations;
static atomic_uint queries, downloads, aborts, writes;
static atomic_uint probes, transient_count;
static atomic_int probe_error;
static xiaotai_cloud_ota_result answer;
static uint64_t last_generation;
static xiaotai_signal_t wake, paused;
static atomic_uint observations, boot_result;
static atomic_llong observed_at;

static xiaotai_ota_boot_result_t read_boot(const xiaotai_ota_release_t *running)
{
    assert(!xiaotai_on_owner() && !xiaotai_quiesced());
    assert(!strcmp(running->version, "3.0.9") && running->build_number == 7);
    const int64_t now = xiaotai_time_us();
    const int64_t before = atomic_exchange(&observed_at, now);
    assert(!before || now - before >= 1000000);
    xiaotai_ota_boot_result_t result = boot_result;
    ++observations;
    return result;
}

static const xiaotai_ota_observer_t observer = {.read = read_boot};

xiaotai_err_t __real_xiaotai_run(void (*fn)(void *), void *ctx);
xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    if (!xiaotai_on_owner() && atomic_exchange(&reject_post, false)) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_run(fn, ctx);
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (!strncmp(cfg->name, "live_ota", 8)) {
        assert(cfg->stack == XIAOTAI_MEM_INTERNAL);
        if (atomic_exchange(&reject_task, false)) {
            assert(cfg->stack_bytes == 12288U);
            return XIAOTAI_ERR_NO_MEM;
        }
        if (atomic_exchange(&fail_install, false)) {
            xiaotai_ui_ota_snapshot_t v = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof v};
            assert(!xiaotai_ui_ota_snapshot(&v) && !v.actions && v.stage == XIAOTAI_UI_OTA_PREPARING);
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    return __real_xiaotai_task_create(cfg, task);
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_query(
    xiaotai_cloud_service_session *s, uint64_t gen, const xiaotai_cloud_ota_query_fields *fields,
    uint32_t ms, xiaotai_cloud_ota_candidate *out)
{
    assert(s == session && gen > last_generation && ms && !xiaotai_on_owner());
    assert(fields->max_image_bytes == 8192 && !xiaotai_quiesced());
    last_generation = gen;
    ++queries;
    while (hold_query) xiaotai_delay_ms(1);
    *out = (xiaotai_cloud_ota_candidate){
        .generation = gen, .firmware_version = "3.0.10", .build_number = 5,
        .image_bytes = 4, .sha256 = {1}
    };
    return answer;
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_download(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_ota_candidate *c,
    xiaotai_cloud_ota_chunk_fn sink, void *ctx, uint32_t ms)
{
    assert(!xiaotai_on_owner() && s == session && c->generation == last_generation && ms);
    ++downloads;
    assert(sink(ctx, 0, (const uint8_t *)"ab", 2) == XIAOTAI_OK);
    if (fail_abort) xiaotai_signal_give(&wake);
    while (hold_download) xiaotai_delay_ms(1);
    assert(cancel_seen && xiaotai_quiesced());
    return XIAOTAI_CLOUD_OTA_CANCELLED;
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_cancel(xiaotai_cloud_service_session *s, uint64_t gen)
{
    assert(s == session && gen == last_generation && !xiaotai_on_owner());
    ++cancellations;
    cancel_seen = true;
    hold_query = false;
    if (fail_abort) xiaotai_signal_give(&wake);
    return XIAOTAI_CLOUD_OTA_OK;
}

static xiaotai_err_t query(xiaotai_ota_writer_caps_t *caps)
{
    assert(!xiaotai_on_owner());
    *caps = (xiaotai_ota_writer_caps_t){8192, 1};
    if (++probes <= transient_count) return probe_error;
    return no_slot ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_OK;
}

static xiaotai_err_t begin(const xiaotai_ota_image_t *image, xiaotai_ota_txn_t **out)
{
    assert(xiaotai_quiesced() && image->image_bytes == 4);
    *out = transaction;
    return XIAOTAI_OK;
}

static xiaotai_err_t write_block(xiaotai_ota_txn_t *t, uint32_t offset, const uint8_t *data,
                                 uint32_t bytes, uint32_t timeout)
{
    assert(t == transaction && bytes == 1 && *data == 'a' + offset && offset == writes && timeout);
    ++writes;
    return XIAOTAI_OK;
}

static xiaotai_err_t discard(xiaotai_ota_txn_t *t)
{
    assert(t == transaction && xiaotai_quiesced());
    const unsigned attempt = ++aborts;
    if (fail_abort) {
        if (attempt == 2) xiaotai_signal_give(&wake);
        return XIAOTAI_FAIL;
    }
    return attempt == 1 ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t never_stage(xiaotai_ota_txn_t *t) { (void)t; assert(0); }
static xiaotai_err_t never_verify(xiaotai_ota_txn_t *t, uint32_t ms) { (void)ms; return never_stage(t); }
static const xiaotai_ota_writer_t writer = {query, begin, write_block, never_verify, never_stage, discard};

#ifdef TEST_PRODUCT_POLICY
#include "policy/observe_fixture.h"
static uint32_t needs;
static xiaotai_err_t no_preference(const char *key, int32_t fallback, int32_t *out)
{
    (void)key;
    (void)fallback;
    (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}
#endif

static void released(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event->args.value) xiaotai_signal_give(&paused);
}

static xiaotai_err_t init(void)
{
    if (fail_abort) assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_QUIESCE, released, NULL));
#ifdef TEST_PRODUCT_POLICY
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_CHANGED, observe_return, NULL));
#endif
    return xiaotai_live_register(&(xiaotai_live_config_t){
        .version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof(xiaotai_live_config_t),
        .ring_timeout_ms = 100, .answer_timeout_ms = 100
    });
}

static void start(void)
{
    assert(xiaotai_live_set_online(true, 1) == XIAOTAI_OK);
    assert(xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}) == XIAOTAI_OK);
#ifdef TEST_PRODUCT_POLICY
    assert(!live_restore_settings(needs, no_preference));
#endif
    live_ota_start(session, &writer, &observer, &local);
}

static void pause_owner(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&paused);
    assert(xiaotai_signal_take(&wake, 3000));
}

static xiaotai_ui_ota_snapshot_t wait_stage(unsigned stage)
{
    for (unsigned i = 0; i < 3000; ++i) {
        xiaotai_ui_ota_snapshot_t v = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof v};
        if (xiaotai_ui_ota_snapshot(&v) == XIAOTAI_OK && v.stage == stage) {
            assert(v.revision && v.generation && !v.reserved);
            assert(v.current_build_number == 7 && !strcmp(v.current_version, "3.0.9"));
            if (stage != XIAOTAI_UI_OTA_DOWNLOADING) assert(!v.progress_percent);
            return v;
        }
        xiaotai_delay_ms(1);
    }
    assert(0);
}

static xiaotai_ui_request_t req(uint8_t action, uint64_t gen)
{
    return (xiaotai_ui_request_t){.version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(xiaotai_ui_request_t), .action = action, .generation = gen};
}

static void submit(xiaotai_ui_ota_snapshot_t v, uint8_t action)
{
    assert(v.actions == (UINT64_C(1) << action));
    xiaotai_ui_request_t r = req(action, v.generation);
    assert(xiaotai_ui_post_external(&r) == XIAOTAI_ERR_NOT_ALLOWED);
    xiaotai_err_t err;
    for (unsigned i = 0; i < 100; ++i) {
        err = xiaotai_ui_post(&r);
        if (err != XIAOTAI_ERR_BUSY) break;
        xiaotai_delay_ms(1);
    }
    assert(err == XIAOTAI_OK);
}

static void restart_probe(void *ctx)
{
    (void)ctx;
    live_ota_start(session, &writer, &observer, &local);
}

static void probe_retries(const xiaotai_framework_config_t *fw)
{
    const unsigned checks = queries;
    const struct {
        bool reject_create;
        xiaotai_err_t error;
        unsigned failures;
        int64_t min_delay_us;
    } cases[] = {
        {false, XIAOTAI_OK, 0, 0},
        {true, XIAOTAI_OK, 0, 250000},
        {false, XIAOTAI_ERR_BUSY, 1, 250000},
        {false, XIAOTAI_ERR_TIMEOUT, 2, 750000},
    };
    boot_result = XIAOTAI_OTA_BOOT_NORMAL;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        observed_at = observations = probes = 0;
        reject_task = cases[i].reject_create;
        probe_error = cases[i].error;
        transient_count = cases[i].failures;
        const int64_t before = xiaotai_time_us();
        assert(!xiaotai_framework_start(fw));
        xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_IDLE);
        assert(xiaotai_time_us() - before >= cases[i].min_delay_us);
        assert(v.revision == 1 && v.actions == (UINT64_C(1) << XIAOTAI_UI_OTA_CHECK));
        xiaotai_delay_ms(300);
        assert(wait_stage(v.stage).generation == v.generation);
        assert(!reject_task && probes == cases[i].failures + 1 && observations == 1 && queries == checks);
        live_ota_stop();
        xiaotai_framework_reset();
        xiaotai_live_reset();
    }

    /* Stop during backoff, then start another epoch on the same timer queue. */
    observed_at = observations = probes = transient_count = 0;
    reject_task = true;
    assert(!xiaotai_framework_start(fw));
    for (unsigned n = 0; n < 1000 && reject_task; ++n) xiaotai_delay_ms(1);
    assert(!reject_task && !probes);
    live_ota_stop();
    no_slot = true;
    assert(!xiaotai_run(restart_probe, NULL));
    for (unsigned n = 0; n < 1000 && !probes; ++n) xiaotai_delay_ms(1);
    assert(probes == 1);
    xiaotai_delay_ms(400);
    xiaotai_ui_ota_snapshot_t v = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof v};
    assert(xiaotai_ui_ota_snapshot(&v) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(probes == 1 && !observations && queries == checks);
    live_ota_stop();
    no_slot = false;
    xiaotai_framework_reset();
    xiaotai_live_reset();
}

static void boot_results(const xiaotai_framework_config_t *fw)
{
    const unsigned checks = queries;
    const xiaotai_ota_boot_result_t neutral[] = {
        XIAOTAI_OTA_BOOT_UNSUPPORTED, XIAOTAI_OTA_BOOT_NORMAL, XIAOTAI_OTA_BOOT_UNKNOWN
    };
    for (size_t i = 0; i < sizeof neutral / sizeof neutral[0]; ++i) {
        observed_at = observations = 0;
        boot_result = neutral[i];
        assert(!xiaotai_framework_start(fw));
        assert(wait_stage(XIAOTAI_UI_OTA_IDLE).actions == (UINT64_C(1) << XIAOTAI_UI_OTA_CHECK));
        assert(observations == 1);
        live_ota_stop();
        xiaotai_framework_reset();
        xiaotai_live_reset();
    }

    observed_at = observations = 0;
    boot_result = XIAOTAI_OTA_BOOT_TRIAL_PENDING;
    assert(!xiaotai_framework_start(fw));
    xiaotai_ui_ota_snapshot_t trial = wait_stage(XIAOTAI_UI_OTA_TRIAL);
    assert(!trial.actions && !trial.failure && !trial.candidate_version[0]);
    xiaotai_ui_request_t old = req(XIAOTAI_UI_OTA_CHECK, trial.generation);
    assert(xiaotai_ui_post(&old) == XIAOTAI_ERR_INVALID_STATE);
    reject_task = true; /* A missed observation must not unlock installation. */
    /* A failed confirmation leaves the same trial pending, not a success. */
    for (int i = 0; i < 4000 && observations < 2; ++i) xiaotai_delay_ms(1);
    assert(!reject_task && observations == 2 && wait_stage(trial.stage).revision == trial.revision);
    boot_result = XIAOTAI_OTA_BOOT_TRIAL_CONFIRMED;
    xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_CONFIRMED);
    assert(v.generation != trial.generation && observations == 3 && queries == checks);
    assert(xiaotai_ui_post(&old) == XIAOTAI_ERR_INVALID_STATE);
    assert(wait_stage(v.stage).revision == v.revision);
    answer = XIAOTAI_CLOUD_OTA_NO_UPDATE;
    submit(v, XIAOTAI_UI_OTA_CHECK);
    assert(wait_stage(XIAOTAI_UI_OTA_NO_UPDATE).generation != v.generation && observations == 3);
    live_ota_stop();
    xiaotai_framework_reset();
    xiaotai_live_reset();

    observed_at = observations = 0;
    boot_result = XIAOTAI_OTA_BOOT_ROLLED_BACK;
    assert(!xiaotai_framework_start(fw));
    v = wait_stage(XIAOTAI_UI_OTA_FAILED);
    assert(v.failure == XIAOTAI_UI_OTA_FAILURE_ROLLBACK && !v.candidate_version[0]);
    submit(v, XIAOTAI_UI_OTA_RECHECK);
    assert(!wait_stage(XIAOTAI_UI_OTA_NO_UPDATE).failure && observations == 1);
    live_ota_stop();
    xiaotai_framework_reset();
    xiaotai_live_reset();
}

static void shutdown_owner(void *ctx)
{
    (void)ctx;
    live_ota_stop();
    if (fail_abort) {
        /* The account drain must still see the outstanding OTA borrower. */
        assert(!xiaotai_live_set_online(false, 0));
        assert(!xiaotai_live_set_binding_expiry(NULL, XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND));
        assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_UNBOUND}));
    }
    xiaotai_signal_give(&paused);
}

static void stop_blocked_query(const xiaotai_framework_config_t *fw)
{
    observed_at = 0;
    boot_result = XIAOTAI_OTA_BOOT_NORMAL;
    hold_query = true;
    cancel_seen = false;
    const unsigned before = queries;
    assert(!xiaotai_framework_start(fw));
    submit(wait_stage(XIAOTAI_UI_OTA_IDLE), XIAOTAI_UI_OTA_CHECK);
    for (unsigned i = 0; i < 1000 && queries == before; ++i) xiaotai_delay_ms(1);
    assert(queries == before + 1 && !xiaotai_run(shutdown_owner, NULL));
    /* Only the cancel callback releases the blocked query. */
    assert(xiaotai_signal_take(&paused, 2000) && cancel_seen && !hold_query);
    xiaotai_framework_reset();
    xiaotai_live_reset();
}

static void stop_failed_abort(const xiaotai_framework_config_t *fw)
{
    observed_at = 0;
    boot_result = XIAOTAI_OTA_BOOT_NORMAL;
    answer = XIAOTAI_CLOUD_OTA_AVAILABLE;
    cancel_seen = false;
    cancellations = writes = downloads = aborts = 0;
    hold_download = fail_abort = true;
    assert(!xiaotai_framework_start(fw));
    submit(wait_stage(XIAOTAI_UI_OTA_IDLE), XIAOTAI_UI_OTA_CHECK);
    submit(wait_stage(XIAOTAI_UI_OTA_AVAILABLE), XIAOTAI_UI_OTA_CONFIRM_INSTALL);
    xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_DOWNLOADING);
    assert(xiaotai_signal_take(&wake, 2000) && writes == 2);
    submit(v, XIAOTAI_UI_OTA_CANCEL);
    assert(xiaotai_signal_take(&wake, 2000) && cancel_seen);
    hold_download = false;
    assert(xiaotai_signal_take(&wake, 2000));
    assert(!xiaotai_run(shutdown_owner, NULL));
    assert(xiaotai_signal_take(&paused, 1000));
    const int64_t before = xiaotai_time_us();
    live_ota_stop();
    assert(xiaotai_time_us() - before < 1000000);
    live_lock_acquire();
    assert(live_ota_held_locked());
    live_lock_release();
    assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_ERR_BUSY);
    v = wait_stage(XIAOTAI_UI_OTA_FAILED);
    assert(v.failure == XIAOTAI_UI_OTA_FAILURE_WRITE && !v.actions && xiaotai_quiesced());
    assert(cancellations == 1 && downloads == 1 && writes == 2);
    fail_abort = false;
    assert(xiaotai_signal_take(&paused, 4000));
    assert(!xiaotai_quiesced() && aborts >= 3 && downloads == 1 && writes == 2);
    live_ota_stop();
    live_lock_acquire();
    assert(!live_ota_held_locked());
    live_lock_release();
    assert(!xiaotai_live_wait_workers_idle(0));
    xiaotai_framework_reset();
    xiaotai_live_reset();
}

#ifdef TEST_PRODUCT_POLICY
#include "xiaotai_selected_policy.h"
const xiaotai_product_policy_t *test_product;

static void unexpected_timer(void *ctx)
{
    (void)ctx;
    assert(0);
}

static void check_timer_slots(void *ctx)
{
    (void)ctx;
    uint32_t ids[XIAOTAI_FRAMEWORK_MAX_TIMERS];
    for (unsigned i = 0; i < XIAOTAI_FRAMEWORK_MAX_TIMERS; ++i)
        assert(!xiaotai_timer_start(10000, unexpected_timer, NULL, &ids[i]));
    for (unsigned i = 0; i < XIAOTAI_FRAMEWORK_MAX_TIMERS; ++i) xiaotai_timer_cancel(ids[i]);
    xiaotai_signal_give(&paused);
}

static xiaotai_lease_key_t unrelated;

static xiaotai_video_mode_t camera(void) { return XIAOTAI_VIDEO_H264; }

static xiaotai_err_t listen_rtc(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_rtc_mode mode,
                                uint64_t gen)
{
    assert(cs == session && gen);
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN) xiaotai_signal_give(&paused);
    return XIAOTAI_OK;
}

static void hold_other(void *ctx)
{
    (void)ctx;
    xiaotai_lease_request_t request = {.name = "other", .resources = XIAOTAI_RESOURCE_SCREEN,
        .generation = 101, .deadline_us = xiaotai_time_us() + 1000000};
    assert(!xiaotai_lease_request(&request, &unrelated));
    xiaotai_signal_give(&paused);
}

static void release_other(void *ctx)
{
    (void)ctx;
    assert(!xiaotai_lease_confirm_return(unrelated, XIAOTAI_RESOURCE_SCREEN));
    xiaotai_signal_give(&paused);
}

static void test_idle_schedule(const xiaotai_framework_config_t *fw, bool stop)
{
    static const xiaotai_product_policy_t automatic = {.ota.headless_policy = XIAOTAI_OTA_HEADLESS_AUTO_IDLE};
    test_product = &automatic;
    answer = XIAOTAI_CLOUD_OTA_AVAILABLE;
    hold_download = true;
    assert(!xiaotai_framework_start(fw));
    (void)wait_stage(XIAOTAI_UI_OTA_IDLE);
    if (stop) {
        live_ota_stop();
        assert(!xiaotai_run(check_timer_slots, NULL) && xiaotai_signal_take(&paused, 2000));
        xiaotai_delay_ms(300);
        assert(!queries);
    } else {
        xiaotai_live_set_media(&(xiaotai_live_media_ops_t){.get_preferred_video_mode = camera});
        xiaotai_live_set_cloud(session, &(xiaotai_live_cloud_ops_t){.rtc_start = listen_rtc});
        assert(xiaotai_signal_take(&paused, 2000));
        live_lock_acquire();
        assert(g_live.view.role == VIEW_STANDBY && g_live.fg_lease.active);
        g_live.view.role = VIEW_CONTROL_CONNECTED;
        live_lock_release();
        xiaotai_delay_ms(350);
        assert(!queries);
        assert(!xiaotai_run(observe_start, &paused) && xiaotai_signal_take(&paused, 2000));
        assert(!xiaotai_run(hold_other, NULL) && xiaotai_signal_take(&paused, 2000));
        live_lock_acquire();
        g_live.view.role = VIEW_STANDBY;
        live_lock_release();
        xiaotai_delay_ms(350);
        assert(!queries);
        live_lock_acquire();
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
        live_lock_release();
        assert(!xiaotai_run(release_other, NULL) && xiaotai_signal_take(&paused, 2000));
        xiaotai_delay_ms(350);
        assert(!queries);
        live_lock_acquire();
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_lock_release();
        xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_DOWNLOADING);
        for (unsigned n = 0; n < 1000 && writes != 2; ++n) xiaotai_delay_ms(1);
        assert(queries == 1 && downloads == 1 && writes == 2 && xiaotai_lease_idle() && observe_returned);
        submit(v, XIAOTAI_UI_OTA_CANCEL);
        for (unsigned n = 0; n < 1000 && !cancel_seen; ++n) xiaotai_delay_ms(1);
        assert(cancel_seen);
        hold_download = false;
        (void)wait_stage(XIAOTAI_UI_OTA_CANCELLED);
        live_ota_stop();
    }
    xiaotai_framework_reset();
    xiaotai_live_reset();
}

static void test_headless_policy(const xiaotai_framework_config_t *fw)
{
    static const xiaotai_product_policy_t profiles[] = {
        {.ota.headless_policy = XIAOTAI_OTA_HEADLESS_CLOUD_CONFIRMED},
        {.ota.headless_policy = XIAOTAI_OTA_HEADLESS_MANUAL_ONLY},
        {.ota.headless_policy = XIAOTAI_OTA_HEADLESS_AUTO_IDLE},
    };
    answer = XIAOTAI_CLOUD_OTA_AVAILABLE;
    for (unsigned i = 0; i < 5; ++i) {
        observed_at = 0;
        downloads = writes = aborts = 0;
        cancel_seen = false;
        needs = i == 2 ? XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH :
                i == 3 ? XIAOTAI_NEED_DISPLAY : 0;
        test_product = &profiles[i < 2 ? i : 2];
        hold_download = true;
        assert(!xiaotai_framework_start(fw));
        if (i < 3) {
            submit(wait_stage(XIAOTAI_UI_OTA_IDLE), XIAOTAI_UI_OTA_CHECK);
            xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_AVAILABLE);
            xiaotai_ui_request_t install = req(XIAOTAI_UI_OTA_CONFIRM_INSTALL, v.generation);
            assert(xiaotai_ui_post_external(&install) == XIAOTAI_ERR_NOT_ALLOWED);
            xiaotai_delay_ms(350);
            assert(wait_stage(v.stage).generation == v.generation && !downloads);
        } else {
            xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_DOWNLOADING);
            for (unsigned n = 0; n < 1000 && writes != 2; ++n) xiaotai_delay_ms(1);
            assert(downloads == 1 && writes == 2);
            submit(v, XIAOTAI_UI_OTA_CANCEL);
            for (unsigned n = 0; n < 1000 && !cancel_seen; ++n) xiaotai_delay_ms(1);
            assert(cancel_seen);
            hold_download = false;
            (void)wait_stage(XIAOTAI_UI_OTA_CANCELLED);
        }
        live_ota_stop();
        xiaotai_framework_reset();
        xiaotai_live_reset();
    }
}
#endif

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    xiaotai_ui_ota_snapshot_t prefix = {.version = 99, .size = 0, .generation = 88};
    assert(xiaotai_ui_ota_snapshot(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_ota_snapshot(&prefix) == XIAOTAI_ERR_NOT_SUPPORTED);
    prefix.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION;
    assert(xiaotai_ui_ota_snapshot(&prefix) == XIAOTAI_ERR_INVALID_SIZE);
    prefix.size = sizeof prefix;
    assert(xiaotai_ui_ota_snapshot(&prefix) == XIAOTAI_ERR_NOT_SUPPORTED && prefix.generation == 88);
    xiaotai_ui_request_t r = req(XIAOTAI_UI_OTA_CHECK, 0);
    r.version++;
    assert(xiaotai_ui_post_external(&r) == XIAOTAI_ERR_NOT_SUPPORTED);
    r.version--;
    r.size = 4;
    assert(xiaotai_ui_post_external(&r) == XIAOTAI_ERR_INVALID_SIZE);
    r.size = sizeof r;
    assert(xiaotai_ui_post_external(&r) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!xiaotai_signal_init(&wake) && !xiaotai_signal_init(&paused));
    static const xiaotai_module_t module = {.name = "ota", .init = init, .start = start};
    static const xiaotai_module_t *const modules[] = {&module};
    const xiaotai_framework_config_t fw = {.modules = modules, .module_count = 1};
#ifdef TEST_PRODUCT_POLICY
    if (argc == 2) test_idle_schedule(&fw, !strcmp(argv[1], "stop"));
    else test_headless_policy(&fw);
    xiaotai_signal_deinit(&wake);
    xiaotai_signal_deinit(&paused);
    return 0;
#endif
    assert(!xiaotai_framework_start(&fw));
    xiaotai_ui_ota_snapshot_t v = wait_stage(XIAOTAI_UI_OTA_IDLE);
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_STATE);
    r.generation = v.generation;
    r.muted = 1;
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_ARG);
    r.muted = 0;
    assert(!xiaotai_run(pause_owner, NULL) && xiaotai_signal_take(&paused, 2000));
    reject_post = true;
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_BUSY);
    assert(wait_stage(v.stage).revision == v.revision);
    answer = XIAOTAI_CLOUD_OTA_NO_UPDATE;
    submit(v, r.action);
    assert(!wait_stage(v.stage).actions && !queries);
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_signal_give(&wake);
    v = wait_stage(XIAOTAI_UI_OTA_NO_UPDATE);
    assert(queries == 1 && v.generation != r.generation && !v.candidate_version[0]);
    assert(xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_STATE);
    reject_task = true;
    submit(v, XIAOTAI_UI_OTA_CHECK);
    v = wait_stage(XIAOTAI_UI_OTA_FAILED);
    assert(v.failure == XIAOTAI_UI_OTA_FAILURE_BUSY && queries == 1);

    answer = XIAOTAI_CLOUD_OTA_AVAILABLE;
    hold_query = true;
    submit(v, XIAOTAI_UI_OTA_RECHECK);
    assert(!wait_stage(XIAOTAI_UI_OTA_CHECKING).actions);
    assert(!xiaotai_live_set_online(true, 2));
    hold_query = false;
    v = wait_stage(XIAOTAI_UI_OTA_FAILED);
    assert(v.failure == XIAOTAI_UI_OTA_FAILURE_OFFLINE && !v.candidate_version[0]);
    for (int i = 0; i < 2; ++i) {
        answer = i ? XIAOTAI_CLOUD_OTA_TIMEOUT : XIAOTAI_CLOUD_OTA_MISMATCH;
        submit(v, XIAOTAI_UI_OTA_RECHECK);
        const uint64_t previous = v.generation;
        for (int n = 0; n < 2000 && v.generation == previous; ++n) {
            xiaotai_delay_ms(1);
            v = wait_stage(XIAOTAI_UI_OTA_FAILED);
        }
        assert(v.generation != previous && !v.candidate_version[0]);
        assert(v.failure == (i ? XIAOTAI_UI_OTA_FAILURE_TIMEOUT : XIAOTAI_UI_OTA_FAILURE_MISMATCH));
    }
    answer = XIAOTAI_CLOUD_OTA_AVAILABLE;
    submit(v, XIAOTAI_UI_OTA_RECHECK);
    v = wait_stage(XIAOTAI_UI_OTA_AVAILABLE);
    assert(!strcmp(v.candidate_version, "3.0.10") && v.candidate_build_number == 5 && !downloads);
    /* Binding can enter its non-interruptible phase after a gesture was
     * queued. Refuse before disturbing activities, then require new consent. */
    assert(!xiaotai_run(pause_owner, NULL) && xiaotai_signal_take(&paused, 2000));
    submit(v, XIAOTAI_UI_OTA_CONFIRM_INSTALL);
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_SAVING}));
    xiaotai_signal_give(&wake);
    const uint64_t refused = v.generation;
    v = wait_stage(XIAOTAI_UI_OTA_FAILED);
    assert(v.failure == XIAOTAI_UI_OTA_FAILURE_BUSY && !downloads && !xiaotai_quiesced());
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}));
    submit(v, XIAOTAI_UI_OTA_RECHECK);
    v = wait_stage(XIAOTAI_UI_OTA_AVAILABLE);
    r = req(XIAOTAI_UI_OTA_CONFIRM_INSTALL, refused);
    assert(v.generation != refused && xiaotai_ui_post(&r) == XIAOTAI_ERR_INVALID_STATE);
    live_lock_acquire();
    g_live.ai.io_reserving = 1;
    live_lock_release();
    fail_install = true;
    submit(v, XIAOTAI_UI_OTA_CONFIRM_INSTALL);
    assert(!wait_stage(XIAOTAI_UI_OTA_PREPARING).actions);
    xiaotai_delay_ms(100);
    assert(fail_install && !downloads);
    live_lock_acquire();
    g_live.ai.io_reserving = 0;
    live_lock_release();
    v = wait_stage(XIAOTAI_UI_OTA_FAILED);
    assert(!fail_install && v.failure == XIAOTAI_UI_OTA_FAILURE_BUSY && !xiaotai_quiesced());
    submit(v, XIAOTAI_UI_OTA_RECHECK);
    v = wait_stage(XIAOTAI_UI_OTA_AVAILABLE);
    hold_download = true;
    submit(v, XIAOTAI_UI_OTA_CONFIRM_INSTALL);
    v = wait_stage(XIAOTAI_UI_OTA_DOWNLOADING);
    const uint64_t gen = v.generation;
    for (int n = 0; n < 2000 && v.progress_percent != 50; ++n) {
        xiaotai_delay_ms(1);
        v = wait_stage(XIAOTAI_UI_OTA_DOWNLOADING);
    }
    assert(v.generation == gen && v.progress_percent == 50 && writes == 2);
    submit(v, XIAOTAI_UI_OTA_CANCEL);
    for (int n = 0; n < 2000 && !cancel_seen; ++n) xiaotai_delay_ms(1);
    assert(cancel_seen && !aborts && xiaotai_quiesced() && !wait_stage(v.stage).actions);
    hold_download = false;
    v = wait_stage(XIAOTAI_UI_OTA_CANCELLED);
    assert(aborts == 2 && !xiaotai_quiesced() && !v.candidate_version[0]);
    assert(v.actions == (UINT64_C(1) << XIAOTAI_UI_OTA_CHECK));
    xiaotai_framework_reset();
    live_ota_stop();
    xiaotai_live_reset();
    no_slot = true;
    probes = 0;
    assert(!xiaotai_framework_start(&fw));
    xiaotai_delay_ms(400);
    assert(probes == 1);
    assert(xiaotai_ui_ota_snapshot(&prefix) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_framework_reset();
    live_ota_stop();
    xiaotai_live_reset();
    no_slot = false;
    stop_failed_abort(&fw);
    probe_retries(&fw);
    boot_results(&fw);
    stop_blocked_query(&fw);
    xiaotai_signal_deinit(&wake);
    xiaotai_signal_deinit(&paused);
    return 0;
}
