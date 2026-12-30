// SPDX-License-Identifier: MIT
#include "live_internal.h"
#include "live_ota.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai/port/os.h"

#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>

struct xiaotai_cloud_service_session { int id; };
struct xiaotai_ota_txn { int id; };
static struct xiaotai_cloud_service_session session;
static xiaotai_ota_txn_t txn;
static xiaotai_signal_t done;
static const xiaotai_cloud_ota_query_fields local = {
    "fixture", "host", "xiaotai", "3.0.1", 1, 0
};
enum { MIC = XIAOTAI_RESOURCE_AUDIO_IN, OUT = XIAOTAI_RESOURCE_AUDIO_OUT,
       CAM = XIAOTAI_RESOURCE_CAMERA, LINK = XIAOTAI_RESOURCE_LINK };
static const xiaotai_lease_request_t activities[] = {
    {"call", 1, MIC | OUT | LINK, true, INT64_MAX},
    {"room", 2, OUT | LINK, true, INT64_MAX},
    {"view", 3, CAM | LINK, true, INT64_MAX},
    {"ai", 4, MIC | OUT | LINK, true, INT64_MAX},
};
static const xiaotai_lease_request_t newcomer = {
    "new", 5, XIAOTAI_RESOURCE_SCREEN, true, INT64_MAX
};
static const char *const locks[] = {"binding-save", "factory-reset", "reprovision"};
static const char *blocked;
static const xiaotai_lease_request_t *activity;
static xiaotai_lease_key_t key;
static uint32_t old_ticket, handed;
static unsigned fault;
static atomic_uint checks, releases, begins, aborts, stages, refusals, restarts;
static atomic_bool allow, approved, stop_during_abort;
static enum stop_point { NORMAL, IN_GUARD, IN_CHECK, IN_RELEASE, IN_RESTART } stop_at;

static xiaotai_err_t post_retry(const xiaotai_ui_request_t *request)
{
    for (int i = 0; i < 3000; ++i) {
        const xiaotai_err_t err = xiaotai_ui_post(request);
        if (err != XIAOTAI_ERR_BUSY) return err;
        xiaotai_delay_ms(1);
    }
    return XIAOTAI_ERR_BUSY;
}

static void expect_closed(void)
{
    for (int i = 0; i < 3000; ++i) {
        xiaotai_ui_ota_snapshot_t v = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof v};
        const xiaotai_err_t err = xiaotai_ui_ota_snapshot(&v);
        if (err == XIAOTAI_ERR_NOT_SUPPORTED) return;
        assert(err == XIAOTAI_ERR_BUSY || (xiaotai_on_owner() && err == XIAOTAI_OK));
        xiaotai_delay_ms(1);
    }
    assert(0);
}

static void stop_window(void)
{
    assert(xiaotai_on_owner());
    xiaotai_signal_give(&done);
    /* The caller may wait for this owner frame. Only wait for admission to close. */
    expect_closed();
}

static xiaotai_err_t guard(const char *reason, void *ctx)
{
    assert(reason && *reason);
    if (stop_at == IN_GUARD && ctx == locks[0]) stop_window();
    if (blocked != ctx) return XIAOTAI_OK;
    ++refusals;
    return XIAOTAI_ERR_BUSY;
}

static void release(const char *reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    ++releases;
    if (stop_at == IN_RELEASE) {
        live_ota_stop();
        xiaotai_signal_give(&done);
    }
}

static xiaotai_err_t check(const char *reason, void *ctx, bool *ready)
{
    (void)reason;
    (void)ctx;
    *ready = allow;
    if (stop_at == IN_CHECK) stop_window();
    if (*ready && xiaotai_lease_idle()) approved = true;
    ++checks;
    if (fault == XIAOTAI_UI_OTA_FAILURE_TIMEOUT) return XIAOTAI_ERR_TIMEOUT;
    return XIAOTAI_OK;
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_query(
    xiaotai_cloud_service_session *s, uint64_t gen, const xiaotai_cloud_ota_query_fields *in,
    uint32_t ms, xiaotai_cloud_ota_candidate *out)
{
    assert(s == &session && gen && ms && in->max_image_bytes == 64);
    assert(!xiaotai_on_owner() && !xiaotai_quiesced() && xiaotai_live_cloud_online());
    *out = (xiaotai_cloud_ota_candidate){
        .ref.opaque = {1, 2}, .generation = gen, .firmware_version = "3.0.2",
        .build_number = 2, .image_bytes = 1, .sha256 = {1}
    };
    return XIAOTAI_CLOUD_OTA_AVAILABLE;
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_cancel(xiaotai_cloud_service_session *s, uint64_t gen)
{
    assert(s == &session && gen);
    return XIAOTAI_CLOUD_OTA_OK;
}

xiaotai_cloud_ota_result __wrap_xiaotai_cloud_ota_download(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_ota_candidate *c,
    xiaotai_cloud_ota_chunk_fn sink, void *ctx, uint32_t ms)
{
    const uint8_t data = 1;
    assert(s == &session && c->generation && ms && begins == 1);
    assert(xiaotai_quiesced() && xiaotai_live_cloud_online());
    assert(sink(ctx, 0, &data, 1) == XIAOTAI_OK);
    return fault == XIAOTAI_UI_OTA_FAILURE_TRANSFER ? XIAOTAI_CLOUD_OTA_TRANSFER_FAILED
                                                    : XIAOTAI_CLOUD_OTA_OK;
}

static xiaotai_err_t query(xiaotai_ota_writer_caps_t *out)
{
    assert(!xiaotai_on_owner());
    *out = (xiaotai_ota_writer_caps_t){64, 16};
    return XIAOTAI_OK;
}

static xiaotai_err_t begin(const xiaotai_ota_image_t *image, xiaotai_ota_txn_t **out)
{
    assert(approved && xiaotai_quiesced() && xiaotai_lease_idle() && !releases);
    assert(!xiaotai_on_owner() && image->image_bytes == 1 && ++begins == 1);
    *out = &txn;
    return XIAOTAI_OK;
}

static xiaotai_err_t write_block(xiaotai_ota_txn_t *t, uint32_t off, const uint8_t *data,
                                 uint32_t bytes, uint32_t ms)
{
    assert(t == &txn && !off && *data == 1 && bytes == 1 && ms && xiaotai_quiesced());
    return XIAOTAI_OK;
}

static void no_cancel(uint8_t stage_id)
{
    xiaotai_ui_ota_snapshot_t v = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof v};
    xiaotai_err_t err;
    for (int i = 0; i < 3000; ++i) {
        err = xiaotai_ui_ota_snapshot(&v);
        if (err != XIAOTAI_ERR_BUSY) break;
        xiaotai_delay_ms(1);
    }
    assert(!err && v.stage == stage_id && !v.actions && !v.progress_percent);
    const xiaotai_ui_request_t request = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof request,
        .action = XIAOTAI_UI_OTA_CANCEL, .generation = v.generation
    };
    assert(post_retry(&request) == XIAOTAI_ERR_INVALID_STATE);
}

static xiaotai_err_t verify(xiaotai_ota_txn_t *t, uint32_t ms)
{
    assert(t == &txn && ms && xiaotai_quiesced());
    no_cancel(XIAOTAI_UI_OTA_VERIFYING);
    return fault == XIAOTAI_UI_OTA_FAILURE_VERIFY ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t stage(xiaotai_ota_txn_t *t)
{
    assert(t == &txn && xiaotai_quiesced() && ++stages == 1);
    no_cancel(XIAOTAI_UI_OTA_COMMITTING);
    return XIAOTAI_OK;
}

static xiaotai_err_t discard(xiaotai_ota_txn_t *t)
{
    if (stop_during_abort) {
        assert(t == &txn && xiaotai_quiesced() && !releases);
        return ++aborts == 1 ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
    }
    assert(t == &txn && xiaotai_quiesced() && !releases && ++aborts == 1);
    return XIAOTAI_OK;
}

xiaotai_err_t __real_xiaotai_restart_request(const char *, uint32_t);
xiaotai_err_t __wrap_xiaotai_restart_request(const char *reason, uint32_t ticket)
{
    bool ready;
    assert(stages == 1 && ticket && (!handed || handed == ticket) && !releases);
    assert(xiaotai_quiesce_check(ticket, &ready) == XIAOTAI_OK && ready);
    handed = ticket;
    if (++restarts == 1 && fault == XIAOTAI_UI_OTA_FAILURE_REBOOT) return XIAOTAI_FAIL;
    const xiaotai_err_t err = __real_xiaotai_restart_request(reason, ticket);
    if (stop_at == IN_RESTART) {
        assert(!err && xiaotai_restart_pending());
        live_ota_stop();
        xiaotai_signal_give(&done);
    }
    return err;
}

static xiaotai_err_t init(void)
{
    static const xiaotai_quiesce_gate_t gate = {guard, release, check};
    for (unsigned i = 0; i < 3; ++i)
        assert(xiaotai_quiesce_guard_register(locks[i], guard, (void *)locks[i]) == XIAOTAI_OK);
    assert(xiaotai_quiesce_gate_register("drain", &gate, &txn) == XIAOTAI_OK);
    return xiaotai_live_register(&(xiaotai_live_config_t){
        .version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof(xiaotai_live_config_t),
        .ring_timeout_ms = 120, .answer_timeout_ms = 150
    });
}

static void start_ota(void *ctx)
{
    (void)ctx;
    static const xiaotai_ota_writer_t writer = {query, begin, write_block, verify, stage, discard};
    live_ota_start(&session, &writer, NULL, &local);
}

static void start(void)
{
    assert(xiaotai_live_set_online(true, 1) == XIAOTAI_OK);
    assert(xiaotai_live_set_binding(&(xiaotai_ui_binding_t){
        .state = XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED}) == XIAOTAI_OK);
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    assert(!xiaotai_live_set_contacts(&peer, 1));
    if (activity) {
        assert(xiaotai_quiesce_begin("previous", &old_ticket) == XIAOTAI_OK);
        xiaotai_quiesce_end(old_ticket);
        releases = 0;
        assert(xiaotai_lease_request(activity, &key) == XIAOTAI_OK);
    }
    start_ota(NULL);
}

static void admission(void *ctx)
{
    (void)ctx;
    xiaotai_lease_key_t fresh;
    uint32_t other;
    if (stages && xiaotai_restart_pending()) xiaotai_quiesce_end(handed);
    assert(xiaotai_quiesced() && xiaotai_live_cloud_online() && !releases);
    assert(xiaotai_lease_request(&newcomer, &fresh) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_quiesce_begin("other", &other) == XIAOTAI_ERR_BUSY);
    if (!stages) {
        assert(!xiaotai_live_feed_call_signal(&(xiaotai_cloud_service_call_signal){
            .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
            .room_id = "incoming", .caller_id = "peer"}));
        xiaotai_ui_snapshot_t ui = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof ui};
        assert(!xiaotai_ui_snapshot(&ui) && ui.call.state == XIAOTAI_UI_CALL_IDLE && !ui.actions);
        assert(ui.contacts_generation && ui.device_count == 1);
        const xiaotai_ui_request_t dial = {
            .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof dial,
            .action = XIAOTAI_UI_DIAL, .generation = ui.contacts_generation,
        };
        assert(post_retry(&dial) == XIAOTAI_ERR_INVALID_STATE);
        bool ready;
        xiaotai_lease_snapshot_t view;
        assert(xiaotai_lease_snapshot(key, &view) == XIAOTAI_OK && view.returning == view.held && view.held);
        assert(xiaotai_quiesce_check(old_ticket, &ready) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_quiesce_check(UINT32_MAX, &ready) == XIAOTAI_ERR_INVALID_STATE);
        xiaotai_quiesce_end(old_ticket);
        xiaotai_quiesce_end(UINT32_MAX);
        assert(xiaotai_quiesced() && !begins);
        allow = false;
        assert(xiaotai_lease_confirm_return(key, view.held) == XIAOTAI_OK);
        checks = 0;
    }
    xiaotai_signal_give(&done);
}

static xiaotai_ui_ota_snapshot_t wait_stage(unsigned expected)
{
    for (int i = 0; i < 3000; ++i) {
        xiaotai_ui_ota_snapshot_t s = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof s};
        if (xiaotai_ui_ota_snapshot(&s) == XIAOTAI_OK && s.stage == expected) return s;
        xiaotai_delay_ms(1);
    }
    assert(0);
}

static void post(unsigned stage_id, uint8_t action)
{
    const xiaotai_ui_ota_snapshot_t s = wait_stage(stage_id);
    assert(s.actions & (UINT64_C(1) << action));
    assert(post_retry(&(xiaotai_ui_request_t){
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(xiaotai_ui_request_t),
        .action = action, .generation = s.generation}) == XIAOTAI_OK);
}

static void wait_pending(void)
{
    for (int i = 0; i < 1500 && checks < 2; ++i) xiaotai_delay_ms(1);
    assert(checks >= 2 && !begins && !releases && xiaotai_quiesced());
}

static void install(const xiaotai_lease_request_t *holder, const char *lock, unsigned failure)
{
    static const xiaotai_module_t module = {.name = "fixture", .init = init, .start = start};
    static const xiaotai_module_t *const modules[] = {&module};
    activity = holder;
    blocked = lock;
    fault = failure;
    handed = checks = begins = aborts = stages = releases = refusals = restarts = 0;
    approved = false;
    allow = true; /* Initially only the outstanding lease prevents readiness. */
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = modules, .module_count = 1, .restart_delay_ms = 60000}) == XIAOTAI_OK);
    post(XIAOTAI_UI_OTA_IDLE, XIAOTAI_UI_OTA_CHECK);
    post(XIAOTAI_UI_OTA_AVAILABLE, XIAOTAI_UI_OTA_CONFIRM_INSTALL);
}

static void barrier(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&done);
}

static _Thread_local bool in_stop;
static atomic_uint interrupted;

xiaotai_err_t __real_xiaotai_signal_init(xiaotai_signal_t *);
xiaotai_err_t __wrap_xiaotai_signal_init(xiaotai_signal_t *sig)
{
    if (in_stop) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_signal_init(sig);
}

void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    assert(!in_stop || ms != 5);
    __real_xiaotai_delay_ms(ms);
}

bool __real_xiaotai_task_wait_notify(uint32_t);
bool __wrap_xiaotai_task_wait_notify(uint32_t ms)
{
    assert(!in_stop);
    if (!stop_during_abort || !aborts || ms != 100) return __real_xiaotai_task_wait_notify(ms);
    xiaotai_signal_give(&done);
    assert(__real_xiaotai_task_wait_notify(2000));
    ++interrupted;
    return true;
}

static void replay_stop(enum stop_point point)
{
    stop_at = point;
    install(NULL, NULL, point == IN_RELEASE ? XIAOTAI_UI_OTA_FAILURE_TIMEOUT : 0);
    assert(xiaotai_signal_take(&done, 3000));
    xiaotai_task_t self;
    assert(!xiaotai_task_borrow_current(&self));
    xiaotai_task_notify(&self);
    in_stop = true;
    if (point == IN_GUARD || point == IN_CHECK) live_ota_stop();
    in_stop = false;
    assert(xiaotai_task_wait_notify(0));
    assert(xiaotai_run(barrier, NULL) == XIAOTAI_OK && xiaotai_signal_take(&done, 3000));
    expect_closed();
    assert(!aborts);
    if (point == IN_RESTART) {
        assert(begins == 1 && stages == 1 && restarts == 1 && !releases);
        assert(xiaotai_quiesced() && xiaotai_restart_pending());
    } else {
        assert(!begins && !stages && !restarts && releases == 1);
        assert(!xiaotai_quiesced() && !xiaotai_restart_pending());
        assert(!xiaotai_run(start_ota, NULL));
        post(XIAOTAI_UI_OTA_IDLE, XIAOTAI_UI_OTA_CHECK);
        wait_stage(XIAOTAI_UI_OTA_AVAILABLE);
    }
    xiaotai_framework_reset();
    live_ota_stop();
    xiaotai_live_reset();
    stop_at = NORMAL;
}

static void replay(const xiaotai_lease_request_t *holder, const char *lock, unsigned failure)
{
    install(holder, lock, failure);
    if (holder) {
        wait_stage(XIAOTAI_UI_OTA_PREPARING);
        wait_pending();
        assert(xiaotai_run(admission, NULL) == XIAOTAI_OK && xiaotai_signal_take(&done, 3000));
        wait_pending(); /* Even all leases returned is insufficient while the gate drains. */
        allow = true;
    }
    assert(wait_stage(fault ? XIAOTAI_UI_OTA_FAILED : XIAOTAI_UI_OTA_WAIT_REBOOT).failure == fault);
    if (lock) {
        assert(refusals && !begins && !releases && !xiaotai_quiesced());
    } else if (fault == XIAOTAI_UI_OTA_FAILURE_TIMEOUT) {
        assert(checks && !begins && !aborts && releases == 1 && !xiaotai_quiesced());
    } else if (!fault || fault == XIAOTAI_UI_OTA_FAILURE_REBOOT) {
        if (fault) {
            assert(!wait_stage(XIAOTAI_UI_OTA_FAILED).actions);
            assert(!wait_stage(XIAOTAI_UI_OTA_WAIT_REBOOT).actions && restarts == 2);
        }
        assert(xiaotai_run(admission, NULL) == XIAOTAI_OK && xiaotai_signal_take(&done, 3000));
        assert(handed && stages == 1 && !aborts && xiaotai_restart_pending());
    } else {
        assert(begins == 1 && aborts == 1 && !stages && releases == 1 && !xiaotai_quiesced());
    }
    assert(xiaotai_live_cloud_online());
    xiaotai_framework_reset();
    live_ota_stop();
    xiaotai_live_reset();
}

int main(void)
{
    assert(xiaotai_signal_init(&done) == XIAOTAI_OK);
    for (unsigned i = 0; i < 3; ++i) replay(NULL, locks[i], XIAOTAI_UI_OTA_FAILURE_BUSY);
    replay(NULL, NULL, XIAOTAI_UI_OTA_FAILURE_TIMEOUT);
    replay(&activities[0], NULL, XIAOTAI_UI_OTA_FAILURE_TRANSFER);
    replay(&activities[1], NULL, XIAOTAI_UI_OTA_FAILURE_VERIFY);
    replay(&activities[2], NULL, XIAOTAI_UI_OTA_FAILURE_REBOOT);
    replay(&activities[3], NULL, XIAOTAI_UI_OTA_FAILURE_NONE);
    replay_stop(IN_GUARD);
    replay_stop(IN_CHECK);
    replay_stop(IN_RELEASE);
    replay_stop(IN_RESTART);
    stop_during_abort = true;
    install(NULL, NULL, XIAOTAI_UI_OTA_FAILURE_VERIFY);
    assert(xiaotai_signal_take(&done, 3000));
    live_ota_stop();
    assert(aborts == 2 && interrupted == 1 && releases == 1 && !xiaotai_quiesced());
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_signal_deinit(&done);
    return 0;
}
