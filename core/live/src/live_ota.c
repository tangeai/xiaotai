// SPDX-License-Identifier: MIT
/* The owner is the only writer of business stages. Workers publish to a
 * mailbox under the live lock, never to the UI or the lease manager. */
#include "live_policy.h"
#include "live_ota.h"
#include "live_session_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include <string.h>

#if defined(XIAOTAI_DESK_OTA) && XIAOTAI_DESK_OTA
#include "live_ota_transfer.h"
#include "xiaotai/port/log.h"

enum { POLL_MS = 20, DRAIN_MS = 5000, QUERY_MS = 15000, RESTART_RETRY_MS = 1000, TRIAL_POLL_MS = 1000 };
enum { PROBE_FIRST_MS = 250, PROBE_MAX_MS = 4000 };
typedef enum { PROBE, OBSERVE, QUERY, PREPARE, INSTALL } job_t;

typedef struct {
    bool running, cancelling, cancelled, listening, abort_deferred;
    xiaotai_task_t listener;
    live_ota_step_t step;
    uint8_t percent;
    xiaotai_ota_boot_result_t boot;
    xiaotai_cloud_ota_result query_result;
    live_ota_result_t transfer_result;
} mailbox_t;

static struct {
    xiaotai_cloud_service_session *session;
    const xiaotai_ota_writer_t *writer;
    const xiaotai_ota_observer_t *observer;
    xiaotai_cloud_ota_query_fields local;
    xiaotai_cloud_ota_candidate offer;
    xiaotai_ui_ota_snapshot_t view;
    uint64_t query_gen, online_gen, pending_gen;
    uintptr_t epoch;
    uint32_t ticket, timer, idle_timer;
    uint32_t probe_delay_ms;
    int64_t drain_until;
    uint8_t pending, pending_stage;
    unsigned owner_busy;
    bool stopping, stop_queued;
    job_t job;
    mailbox_t io;
} s;

/* Never reuse a gesture, even across a framework stop/start in one boot. */
static uint64_t s_generation;
static uintptr_t s_epoch;
/* A stopping owner must not compete with external callers for its wake.
 * Both latches outlive all epochs. External joiners pass completion on
 * before leaving, including when reset has already wiped the mailbox. */
static xiaotai_signal_t owner_progress, stop_progress;
static bool stop_sync_ready;
enum { RESET_WATCHDOG_MS = 100 };

static bool prepare_stops_locked(void)
{
    if (stop_sync_ready) return true;
    if (xiaotai_signal_init(&owner_progress)) return false;
    if (xiaotai_signal_init(&stop_progress)) {
        xiaotai_signal_deinit(&owner_progress);
        return false;
    }
    stop_sync_ready = true;
    return true;
}

static void wake_stops_locked(void)
{
    xiaotai_signal_give(&owner_progress);
    xiaotai_signal_give(&stop_progress);
}

static void wake_transfer_locked(void)
{
    if (s.io.listening) xiaotai_task_notify(&s.io.listener);
}

static void poll_owner(void *ctx);
static void retry_probe_owner(void *ctx);
static void request_owner(void *ctx);
static void stop_owner(void *ctx);

static bool current_locked(uintptr_t epoch)
{
    return !s.stopping && s.epoch == epoch;
}

/* A gate may call stop synchronously, and an external stop may race any
 * unlocked owner call. Only the last borrower can retire this epoch. */
static void close_owner_locked(void)
{
    if (!s.stopping || s.owner_busy || s.io.running || s.io.cancelling) return;
    if (s.idle_timer) {
        xiaotai_timer_cancel(s.idle_timer);
        s.idle_timer = 0;
    }
    if (s.timer) {
        xiaotai_timer_cancel(s.timer);
        s.timer = 0;
    }
    if (s.ticket && !xiaotai_restart_pending()) {
        const uint32_t ticket = s.ticket;
        const uintptr_t epoch = s.epoch;
        const bool staged = s.job == INSTALL && s.io.transfer_result == LIVE_OTA_STAGED;
        ++s.owner_busy;
        live_lock_release();
        xiaotai_err_t err = XIAOTAI_OK;
        if (staged) err = xiaotai_restart_request("ota", ticket);
        else xiaotai_quiesce_end(ticket);
        live_lock_acquire();
        --s.owner_busy;
        if (err) {
            /* The stage is irreversible. Retry only the restart handoff. */
            s.stop_queued = !xiaotai_timer_start(RESTART_RETRY_MS, stop_owner, (void *)epoch, &s.timer);
            wake_stops_locked();
            return;
        }
    }
    xiaotai_live_wipe(&s, sizeof s);
    wake_stops_locked();
    if (g_live.registered && !g_live.ai.io_stopping) live_publish_locked();
}

static void owner_leave_locked(void)
{
    --s.owner_busy;
    if (s.stopping) {
        close_owner_locked();
        wake_stops_locked();
    }
}

static void publish_locked(uint8_t stage, uint8_t failure, uint8_t action)
{
    s.view.stage = stage;
    s.view.failure = failure;
    s.view.progress_percent = 0;
    s.view.actions = 0;
    if ((action || !s.view.generation) && s_generation < UINT64_MAX) {
        s.view.generation = ++s_generation;
        if (action) s.view.actions = UINT64_C(1) << action;
    }
    ++s.view.revision;
}

static void forget_offer_locked(void)
{
    xiaotai_live_wipe(&s.offer, sizeof s.offer);
    memset(s.view.candidate_version, 0, sizeof s.view.candidate_version);
    s.view.candidate_build_number = 0;
}

static void fail_locked(uint8_t why)
{
    forget_offer_locked();
    publish_locked(XIAOTAI_UI_OTA_FAILED, why, XIAOTAI_UI_OTA_RECHECK);
}

static bool online_locked(void)
{
    return g_live.registered && !g_live.ai.io_stopping && g_live.cloud_online &&
           g_live.online_gen && g_live.online_gen == s.online_gen &&
           live_snap_locked()->binding.state == XIAOTAI_UI_BOUND;
}

static bool occupied_locked(void)
{
    return g_live.system_action != SYS_IDLE ||
           g_live.sys_pending != SYS_IDLE ||
           live_snap_locked()->provisioning != XIAOTAI_UI_SETUP_OFF ||
           live_snap_locked()->binding.state == XIAOTAI_UI_BIND_SAVING ||
           live_snap_locked()->binding.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN;
}

bool live_ota_held_locked(void) { return s.ticket != 0; }

bool live_ota_borrowed_locked(void)
{
    return s.io.running || s.io.cancelling || s.owner_busy;
}

void live_ota_session_locked(xiaotai_cloud_service_session *session)
{
    /* Local boot observation may run while the new login is being prepared.
     * Neither local job uses the cloud session. */
    if (s.epoch && !s.stopping && !s.io.cancelling &&
        (!s.io.running || s.job == PROBE || s.job == OBSERVE)) s.session = session;
}

xiaotai_err_t live_ota_post_locked(const xiaotai_ui_request_t *req)
{
    if (!s.view.generation || s.stopping) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (req->generation != s.view.generation || !(s.view.actions & (UINT64_C(1) << req->action)))
        return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = xiaotai_run(request_owner, (void *)s.epoch);
    if (err) return err == XIAOTAI_ERR_NO_MEM ? XIAOTAI_ERR_BUSY : err;
    /* The owner must take this same lock. No failed enqueue consumes an opportunity. */
    s.pending = req->action;
    if (s.pending == XIAOTAI_UI_OTA_CANCEL) wake_transfer_locked();
    s.pending_gen = req->generation;
    s.pending_stage = s.view.stage;
    s.view.actions = 0;
    ++s.view.revision;
    return XIAOTAI_OK;
}

/* Never wait inside the chunk sink. Between download, readback and commit,
 * the worker waits for the owner to close the old gesture before continuing. */
static bool report(live_ota_step_t step, uint8_t percent, void *ctx)
{
    (void)ctx;
    for (;;) {
        live_lock_acquire();
        s.io.percent = percent;
        if (step == LIVE_OTA_CLEANUP) {
            const bool deferred = s.io.step == LIVE_OTA_CLEANUP && !s.io.abort_deferred;
            s.io.step = step;
            if (deferred) {
                s.io.abort_deferred = true;
                s.io.listening = false; /* Repeated stops must not defeat backoff. */
                wake_stops_locked();
            }
            live_lock_release();
            if (deferred) XIAOTAI_LOGW(LIVE_TAG, "OTA abort pending, retaining transaction and grant");
            return false;
        }
        s.io.step = step;
        const bool proceed = !s.stopping && !s.io.cancelled && !s.pending &&
                             online_locked() && !occupied_locked();
        const bool wait = (step == LIVE_OTA_VERIFYING && s.view.stage != XIAOTAI_UI_OTA_VERIFYING) ||
                          (step == LIVE_OTA_COMMITTING && s.view.stage != XIAOTAI_UI_OTA_COMMITTING);
        live_lock_release();
        if (!proceed || !wait) return proceed;
        if (!xiaotai_framework_active()) return false;
        /* Reset can discard the owner timer without running a stop job. */
        (void)xiaotai_task_wait_notify(RESET_WATCHDOG_MS);
    }
}

static void worker(void *ctx)
{
    (void)ctx;
    xiaotai_cloud_ota_result result = XIAOTAI_CLOUD_OTA_NOT_SUPPORTED;
    live_ota_result_t outcome = LIVE_OTA_TRANSFER_ERROR;
    xiaotai_ota_boot_result_t boot = XIAOTAI_OTA_BOOT_UNSUPPORTED;
    if (s.job == INSTALL) {
        live_lock_acquire();
        s.io.listening = !xiaotai_task_borrow_current(&s.io.listener);
        const bool start = s.io.listening && !s.stopping && !s.io.cancelled;
        live_lock_release();
        if (start) outcome = live_ota_transfer(s.session, &s.offer, s.writer, s.observer, report, NULL);
    } else if (s.job != OBSERVE) {
        xiaotai_ota_writer_caps_t caps = {0};
        const xiaotai_err_t err = s.writer->query(&caps);
        if (!err && caps.max_chunk_bytes && caps.max_image_bytes) {
            s.local.max_image_bytes = caps.max_image_bytes;
            result = s.job == PROBE ? XIAOTAI_CLOUD_OTA_OK :
                xiaotai_cloud_ota_query(s.session, s.query_gen, &s.local, QUERY_MS, &s.offer);
        } else if (err == XIAOTAI_ERR_BUSY) result = XIAOTAI_CLOUD_OTA_BUSY;
        else if (err == XIAOTAI_ERR_TIMEOUT) result = XIAOTAI_CLOUD_OTA_TIMEOUT;
    }
    if ((s.job == OBSERVE || (s.job == PROBE && result == XIAOTAI_CLOUD_OTA_OK)) &&
        s.observer && s.observer->read) {
        xiaotai_ota_release_t running = {.build_number = s.local.build_number};
        memcpy(running.version, s.local.firmware_version, sizeof running.version);
        boot = s.observer->read(&running);
    }
    if ((int)result == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) live_report_revocation(s.online_gen);
    live_lock_acquire();
    s.io.boot = boot;
    s.io.query_result = result;
    s.io.transfer_result = outcome;
    s.io.listening = false;
    s.io.running = false;
    if (s.stopping) {
        /* Reset may have removed the owner timer during deferred cleanup. */
        if (s.io.abort_deferred && !s.io.cancelling && !s.owner_busy && !xiaotai_framework_active())
            xiaotai_live_wipe(&s, sizeof s);
        wake_stops_locked();
    }
    live_lock_release();
    xiaotai_task_exit();
}

static void cancel_worker(void *ctx)
{
    (void)ctx;
    (void)xiaotai_cloud_ota_cancel(s.session, s.query_gen);
    live_lock_acquire();
    s.io.cancelling = false;
    if (s.stopping) wake_stops_locked();
    live_lock_release();
    xiaotai_task_exit();
}

static bool launch_locked(bool cancel)
{
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = cancel ? "live_ota_cancel" : "live_ota",
        .entry = cancel ? cancel_worker : worker,
        .stack_bytes = cancel ? 4096U : 12288U,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 3U, .core = XIAOTAI_CORE_ANY
    };
    bool *flag = cancel ? &s.io.cancelling : &s.io.running;
    *flag = true;
    live_lock_release();
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    live_lock_acquire();
    if (err) *flag = false;
    return err == XIAOTAI_OK;
}

static bool schedule_locked(job_t job)
{
    s.job = job;
    s.io = (mailbox_t){.transfer_result = LIVE_OTA_TRANSFER_ERROR};
    if (xiaotai_timer_start(POLL_MS, poll_owner, (void *)s.epoch, &s.timer)) return false;
    if (job == PREPARE || launch_locked(false)) return true;
    xiaotai_timer_cancel(s.timer);
    s.timer = 0;
    return false;
}

static bool valid_version(const char *v, size_t capacity)
{
    if (strncmp(v, "3.0.", 4) || !v[4] || (v[4] == '0' && v[5])) return false;
    uint32_t patch = 0;
    for (size_t i = 4; i < capacity; ++i) {
        if (!v[i]) return true;
        if (v[i] < '0' || v[i] > '9') return false;
        const unsigned digit = (unsigned)(v[i] - '0');
        if (patch > (UINT32_MAX - digit) / 10U) return false;
        patch = patch * 10U + digit;
    }
    return false;
}

static void idle_owner(void *ctx);

/* A candidate is not an approval. Without a trusted approval source,
 * both cloud-confirmed and manual modes retain explicit local consent. */
static void arm_idle_locked(void)
{
    if (g_xiaotai_product_policy.ota.headless_policy != XIAOTAI_OTA_HEADLESS_AUTO_IDLE ||
        g_live.ota_input != LIVE_OTA_NO_TOUCH || s.idle_timer || s.stopping) return;
    (void)xiaotai_timer_start(250, idle_owner, (void *)s.epoch, &s.idle_timer);
}

static bool idle_locked(void)
{
    return !occupied_locked() && live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
           !g_live.call.lease.active && !g_live.ai.io_reserving && !g_live.media_gen &&
           !xiaotai_quiesced() && !xiaotai_restart_pending() && live_sess_background_only_locked();
}

/* Owner-only internal schedule. Never synthesize a local UI gesture or
 * grant a remote request. Stop after one check or a terminal result. */
static void idle_owner(void *ctx)
{
    live_lock_acquire();
    if (current_locked((uintptr_t)ctx)) {
        s.idle_timer = 0;
        const bool check = s.view.stage == XIAOTAI_UI_OTA_IDLE || s.view.stage == XIAOTAI_UI_OTA_CONFIRMED;
        const bool install = s.view.stage == XIAOTAI_UI_OTA_AVAILABLE;
        if (!s.pending && s.view.actions && (check || install)) {
            if (install && !online_locked()) fail_locked(XIAOTAI_UI_OTA_FAILURE_OFFLINE);
            else if (!g_live.cloud_online || !g_live.online_gen ||
                     live_snap_locked()->binding.state != XIAOTAI_UI_BOUND || !idle_locked()) arm_idle_locked();
            else {
                s.pending = check ? XIAOTAI_UI_OTA_CHECK : XIAOTAI_UI_OTA_CONFIRM_INSTALL;
                s.pending_gen = s.view.generation;
                s.pending_stage = s.view.stage;
                s.view.actions = 0;
                ++s.view.revision;
                live_lock_release();
                request_owner(ctx);
                return;
            }
        }
    }
    live_lock_release();
}

static void finish_query_locked(void)
{
    if (!online_locked()) {
        fail_locked(XIAOTAI_UI_OTA_FAILURE_OFFLINE);
        return;
    }
    switch (s.io.query_result) {
    case XIAOTAI_CLOUD_OTA_NO_UPDATE:
        forget_offer_locked();
        publish_locked(XIAOTAI_UI_OTA_NO_UPDATE, 0, XIAOTAI_UI_OTA_CHECK);
        break;
    case XIAOTAI_CLOUD_OTA_AVAILABLE:
        if (s.offer.generation != s.query_gen || !s.offer.build_number ||
            !valid_version(s.offer.firmware_version, sizeof s.offer.firmware_version)) {
            fail_locked(XIAOTAI_UI_OTA_FAILURE_MISMATCH);
            break;
        }
        live_copy_utf8(s.view.candidate_version, sizeof s.view.candidate_version, s.offer.firmware_version);
        s.view.candidate_build_number = s.offer.build_number;
        publish_locked(XIAOTAI_UI_OTA_AVAILABLE, 0, XIAOTAI_UI_OTA_CONFIRM_INSTALL);
        arm_idle_locked();
        break;
    case XIAOTAI_CLOUD_OTA_BUSY:
    case XIAOTAI_CLOUD_OTA_NO_MEM: fail_locked(XIAOTAI_UI_OTA_FAILURE_BUSY); break;
    case XIAOTAI_CLOUD_OTA_INVALID_STATE: fail_locked(XIAOTAI_UI_OTA_FAILURE_OFFLINE); break;
    case XIAOTAI_CLOUD_OTA_TIMEOUT: fail_locked(XIAOTAI_UI_OTA_FAILURE_TIMEOUT); break;
    case XIAOTAI_CLOUD_OTA_MISMATCH: fail_locked(XIAOTAI_UI_OTA_FAILURE_MISMATCH); break;
    default: fail_locked(XIAOTAI_UI_OTA_FAILURE_TRANSFER); break;
    }
}

static uint8_t failure(live_ota_result_t result)
{
    switch (result) {
    case LIVE_OTA_BUSY: return XIAOTAI_UI_OTA_FAILURE_BUSY;
    case LIVE_OTA_TIMEOUT: return XIAOTAI_UI_OTA_FAILURE_TIMEOUT;
    case LIVE_OTA_MISMATCH: return XIAOTAI_UI_OTA_FAILURE_MISMATCH;
    case LIVE_OTA_WRITE_ERROR: return XIAOTAI_UI_OTA_FAILURE_WRITE;
    case LIVE_OTA_VERIFY_ERROR: return XIAOTAI_UI_OTA_FAILURE_VERIFY;
    case LIVE_OTA_COMMIT_ERROR: return XIAOTAI_UI_OTA_FAILURE_COMMIT;
    case LIVE_OTA_OFFLINE: return XIAOTAI_UI_OTA_FAILURE_OFFLINE;
    default: return XIAOTAI_UI_OTA_FAILURE_TRANSFER;
    }
}

/* Quiesce callbacks can use the live lock. Drop it around framework calls. */
static void release_locked(uint8_t why)
{
    const uintptr_t epoch = s.epoch;
    const uint32_t ticket = s.ticket;
    live_lock_release();
    xiaotai_quiesce_end(ticket);
    live_lock_acquire();
    if (s.epoch != epoch) return;
    s.ticket = 0;
    if (s.stopping) return;
    live_publish_locked();
    if (why) fail_locked(why);
    else {
        forget_offer_locked();
        publish_locked(XIAOTAI_UI_OTA_CANCELLED, 0, XIAOTAI_UI_OTA_CHECK);
    }
}

static void prepare_locked(void)
{
    bool ready = false;
    const uintptr_t epoch = s.epoch;
    const uint32_t ticket = s.ticket;
    live_lock_release();
    const xiaotai_err_t err = xiaotai_quiesce_check(ticket, &ready);
    live_lock_acquire();
    if (!current_locked(epoch)) return;
    if (err == XIAOTAI_ERR_TIMEOUT) release_locked(XIAOTAI_UI_OTA_FAILURE_TIMEOUT);
    else if (err || occupied_locked()) release_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
    else if (!online_locked()) release_locked(XIAOTAI_UI_OTA_FAILURE_OFFLINE);
    else if (xiaotai_time_us() >= s.drain_until) release_locked(XIAOTAI_UI_OTA_FAILURE_TIMEOUT);
    else if (ready && !g_live.ai.io_reserving && g_live.ai.worker == AI_STOPPED &&
             !g_live.call.notice_count && !g_live.call.notice_running[LIVE_NOTICE_END] &&
             !g_live.call.notice_running[LIVE_NOTICE_REJECT] && (g_live.pump_gen == 0U) &&
             !g_live.draining_rtc_gen && g_live.view.close == VIEW_OPEN &&
             (g_live.media_gen == 0U) && !g_live.held_start.active) {
        s.job = INSTALL;
        const bool started = launch_locked(false);
        if (!current_locked(epoch)) return;
        if (!started) release_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
        else publish_locked(XIAOTAI_UI_OTA_DOWNLOADING, 0, XIAOTAI_UI_OTA_CANCEL);
    }
}

static void progress_locked(void)
{
    if (s.io.step == LIVE_OTA_CLEANUP) {
        if (s.view.stage != XIAOTAI_UI_OTA_FAILED)
            publish_locked(XIAOTAI_UI_OTA_FAILED, XIAOTAI_UI_OTA_FAILURE_WRITE, 0);
    } else if (s.io.step == LIVE_OTA_VERIFYING) {
        if (s.view.stage != XIAOTAI_UI_OTA_VERIFYING)
            publish_locked(XIAOTAI_UI_OTA_VERIFYING, 0, 0);
    } else if (s.io.step == LIVE_OTA_COMMITTING) {
        if (s.view.stage != XIAOTAI_UI_OTA_COMMITTING)
            publish_locked(XIAOTAI_UI_OTA_COMMITTING, 0, 0);
    } else if (s.view.progress_percent != s.io.percent) {
        s.view.progress_percent = s.io.percent;
        ++s.view.revision;
    }
}

static void finish_install_locked(void)
{
    if (s.io.transfer_result != LIVE_OTA_STAGED) {
        const uint8_t why = s.io.cancelled ? 0 : !online_locked() ? XIAOTAI_UI_OTA_FAILURE_OFFLINE :
                            failure(s.io.transfer_result);
        release_locked(why);
        return;
    }
    /* The selected image cannot be aborted or installed twice. Hand over
     * the original ticket without opening an admission window. */
    const uintptr_t epoch = s.epoch;
    const uint32_t ticket = s.ticket;
    (void)xiaotai_timer_start(RESTART_RETRY_MS, poll_owner, (void *)s.epoch, &s.timer);
    live_lock_release();
    const xiaotai_err_t err = xiaotai_restart_request("ota", ticket);
    live_lock_acquire();
    if (!current_locked(epoch)) return;
    if (!err) {
        xiaotai_timer_cancel(s.timer);
        s.timer = 0;
        publish_locked(XIAOTAI_UI_OTA_WAIT_REBOOT, 0, 0);
    } else if (s.view.failure != XIAOTAI_UI_OTA_FAILURE_REBOOT) {
        publish_locked(XIAOTAI_UI_OTA_FAILED, XIAOTAI_UI_OTA_FAILURE_REBOOT, 0);
    }
}

/* A trial can wait for connectivity indefinitely. Keep only a timer, not
 * an internal-stack task, between observations. No check while pending. */
static void observe_owner(void *ctx)
{
    live_lock_acquire();
    if (current_locked((uintptr_t)ctx) && s.view.stage == XIAOTAI_UI_OTA_TRIAL) {
        ++s.owner_busy;
        s.timer = 0;
        if (!schedule_locked(OBSERVE) && current_locked((uintptr_t)ctx))
            (void)xiaotai_timer_start(TRIAL_POLL_MS, observe_owner, ctx, &s.timer);
        owner_leave_locked();
    }
    live_lock_release();
}

/* Keep only the timer during resource pressure. Cap the delay, not the
 * recovery window: there is no manual action until the first snapshot. */
static void defer_probe_locked(void)
{
    if (s.stopping) return;
    if (!s.probe_delay_ms) s.probe_delay_ms = PROBE_FIRST_MS;
    else if (s.probe_delay_ms < PROBE_MAX_MS) s.probe_delay_ms *= 2;
    (void)xiaotai_timer_start(s.probe_delay_ms, retry_probe_owner, (void *)s.epoch, &s.timer);
}

static void retry_probe_owner(void *ctx)
{
    live_lock_acquire();
    if (current_locked((uintptr_t)ctx) && !s.view.generation) {
        ++s.owner_busy;
        s.timer = 0;
        if (!schedule_locked(PROBE)) defer_probe_locked();
        owner_leave_locked();
    }
    live_lock_release();
}

static void finish_probe_locked(void)
{
    if (s.job == PROBE && s.io.query_result != XIAOTAI_CLOUD_OTA_OK) {
        if (s.io.query_result == XIAOTAI_CLOUD_OTA_BUSY ||
            s.io.query_result == XIAOTAI_CLOUD_OTA_TIMEOUT) defer_probe_locked();
        return;
    }
    switch (s.io.boot) {
    case XIAOTAI_OTA_BOOT_TRIAL_PENDING:
        if (s.view.stage != XIAOTAI_UI_OTA_TRIAL)
            publish_locked(XIAOTAI_UI_OTA_TRIAL, 0, 0);
        (void)xiaotai_timer_start(TRIAL_POLL_MS, observe_owner, (void *)s.epoch, &s.timer);
        break;
    case XIAOTAI_OTA_BOOT_TRIAL_CONFIRMED:
        publish_locked(XIAOTAI_UI_OTA_CONFIRMED, 0, XIAOTAI_UI_OTA_CHECK);
        arm_idle_locked();
        break;
    case XIAOTAI_OTA_BOOT_ROLLED_BACK:
        fail_locked(XIAOTAI_UI_OTA_FAILURE_ROLLBACK);
        break;
    default:
        /* A usable writer does not imply that this boot has a known outcome. */
        publish_locked(XIAOTAI_UI_OTA_IDLE, 0, XIAOTAI_UI_OTA_CHECK);
        arm_idle_locked();
        break;
    }
}

static void poll_owner(void *ctx)
{
    live_lock_acquire();
    if (s.epoch == (uintptr_t)ctx && s.stopping && s.job == INSTALL) {
        /* Retain this timer slot across stop, even if the action queue is
         * full. Only the owner may return the grant after the worker exits. */
        s.timer = 0;
        if (s.io.running || s.io.cancelling)
            (void)xiaotai_timer_start(RESET_WATCHDOG_MS, poll_owner, ctx, &s.timer);
        else close_owner_locked();
        live_lock_release();
        return;
    }
    if (!current_locked((uintptr_t)ctx)) {
        live_lock_release();
        return;
    }
    /* Reuse the just-fired timer slot before anything else can consume it.
     * A saturated action queue cannot lose a terminal worker result. */
    ++s.owner_busy;
    s.timer = 0;
    if (s.pending || s.io.running || s.io.cancelling || s.job == PREPARE) {
        (void)xiaotai_timer_start(POLL_MS, poll_owner, ctx, &s.timer);
        if (!s.pending && s.job == PREPARE) {
            prepare_locked();
            if (!s.ticket) {
                xiaotai_timer_cancel(s.timer);
                s.timer = 0;
            }
        } else if (!s.pending && s.job == INSTALL) {
            const uint8_t previous = s.view.stage;
            progress_locked();
            if (s.view.stage != previous &&
                (s.io.step == LIVE_OTA_VERIFYING || s.io.step == LIVE_OTA_COMMITTING))
                wake_transfer_locked();
        }
    } else if (s.job == PROBE || s.job == OBSERVE) finish_probe_locked();
    else if (s.job == QUERY) finish_query_locked();
    else finish_install_locked();
    owner_leave_locked();
    live_lock_release();
}

static void request_owner(void *ctx)
{
    live_lock_acquire();
    const uintptr_t epoch = (uintptr_t)ctx;
    if (s.epoch != epoch) {
        live_lock_release();
        return;
    }
    const uint8_t action = s.pending;
    s.pending = 0;
    if (s.stopping || !action || s.pending_gen != s.view.generation || s.pending_stage != s.view.stage) {
        live_lock_release();
        return;
    }
    ++s.owner_busy;
    if (action == XIAOTAI_UI_OTA_CANCEL) {
        s.io.cancelled = true;
        /* Even without a control stack the sink stays closed. Wait for the
         * bounded request and abort before releasing this ticket. */
        if (s.io.running && s.io.step != LIVE_OTA_CLEANUP) (void)launch_locked(true);
    } else if (occupied_locked() || xiaotai_quiesced() || xiaotai_restart_pending()) {
        fail_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
    } else if (action == XIAOTAI_UI_OTA_CONFIRM_INSTALL) {
        if (!online_locked()) fail_locked(XIAOTAI_UI_OTA_FAILURE_OFFLINE);
        else if (live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING)
            fail_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
        else {
            uint32_t ticket = 0;
            live_lock_release();
            const xiaotai_err_t err = xiaotai_quiesce_begin("ota", &ticket);
            live_lock_acquire();
            if (!current_locked(epoch)) {
                if (!err) {
                    live_lock_release();
                    xiaotai_quiesce_end(ticket);
                    live_lock_acquire();
                }
            } else if (err) fail_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
            else {
                s.ticket = ticket;
                live_publish_locked();
                s.drain_until = xiaotai_time_us() + DRAIN_MS * 1000LL;
                publish_locked(XIAOTAI_UI_OTA_PREPARING, 0, 0);
                if (!schedule_locked(PREPARE)) release_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
            }
        }
    } else {
        forget_offer_locked();
        s.query_gen = s.view.generation;
        s.online_gen = g_live.online_gen;
        if (!online_locked()) fail_locked(XIAOTAI_UI_OTA_FAILURE_OFFLINE);
        else {
            publish_locked(XIAOTAI_UI_OTA_CHECKING, 0, 0);
            if (!schedule_locked(QUERY) && current_locked(epoch)) fail_locked(XIAOTAI_UI_OTA_FAILURE_BUSY);
        }
    }
    owner_leave_locked();
    live_lock_release();
}

void live_ota_start(xiaotai_cloud_service_session *session, const xiaotai_ota_writer_t *writer,
                    const xiaotai_ota_observer_t *observer,
                    const xiaotai_cloud_ota_query_fields *local)
{
    if (!session || !writer || !writer->query || !writer->begin || !writer->write ||
        !writer->verify || !writer->stage || !writer->abort || !local || !local->build_number ||
        !valid_version(local->firmware_version, sizeof local->firmware_version)) return;
    live_lock_acquire();
    if (!s.epoch && s_epoch < UINTPTR_MAX && prepare_stops_locked()) {
        s.epoch = ++s_epoch;
        s.session = session;
        s.writer = writer;
        s.observer = observer;
        s.local = *local;
        s.view.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION;
        s.view.size = sizeof s.view;
        s.view.current_build_number = local->build_number;
        live_copy_utf8(s.view.current_version, sizeof s.view.current_version, local->firmware_version);
        ++s.owner_busy;
        if (!schedule_locked(PROBE)) defer_probe_locked();
        owner_leave_locked();
    }
    live_lock_release();
}

static void stop_owner(void *ctx)
{
    live_lock_acquire();
    if (s.stopping && s.epoch == (uintptr_t)ctx) {
        s.stop_queued = false;
        close_owner_locked();
    }
    live_lock_release();
}

void live_ota_stop(void)
{
    const bool owner = xiaotai_on_owner();
    live_lock_acquire();
    const uintptr_t epoch = s.epoch;
    if (!epoch) {
        live_lock_release();
        return;
    }
    const bool first = !s.stopping;
    s.stopping = true;
    wake_transfer_locked();
    if (owner && s.owner_busy) {
        /* Reentrant guard/release: the enclosing frame runs cleanup. */
        live_lock_release();
        return;
    }
    const bool cancel = first && s.io.running && !s.io.cancelling && s.query_gen &&
                        s.io.step != LIVE_OTA_CLEANUP;
    if (cancel && owner) {
        (void)launch_locked(true);
    } else if (cancel) {
        xiaotai_cloud_service_session *session = s.session;
        const uint64_t generation = s.query_gen;
        s.io.cancelling = true;
        live_lock_release();
        (void)xiaotai_cloud_ota_cancel(session, generation);
        live_lock_acquire();
        s.io.cancelling = false;
        wake_stops_locked();
    }
    while (s.epoch == epoch) {
        /* Cloud calls have returned. The worker retains the static writer,
         * transaction and ticket; leave the failed snapshot observable. */
        if (s.io.abort_deferred && s.io.running && !s.io.cancelling) {
            s.session = NULL;
            break;
        }
        if (!s.owner_busy && !s.io.running && !s.io.cancelling) {
            if (!xiaotai_framework_active() || (!s.ticket && !s.timer && !s.idle_timer)) {
                xiaotai_live_wipe(&s, sizeof s);
                wake_stops_locked();
                break;
            }
            if (owner) {
                close_owner_locked();
                break;
            }
            if (!s.stop_queued) s.stop_queued = !xiaotai_run(stop_owner, (void *)epoch);
        }
        /* Queue pressure has no space notification. A successful enqueue
         * is acknowledged by close_owner_locked, unless reset drops it. */
        const uint32_t wait_ms = (live_ota_borrowed_locked() || s.stop_queued) ?
                                 RESET_WATCHDOG_MS : POLL_MS;
        live_lock_release();
        (void)xiaotai_signal_take(owner ? &owner_progress : &stop_progress, wait_ms);
        live_lock_acquire();
    }
    if (!owner) xiaotai_signal_give(&stop_progress);
    live_lock_release();
}

static xiaotai_err_t copy_view(xiaotai_ui_ota_snapshot_t *out)
{
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    const bool pending = s.io.abort_deferred && s.io.running;
    const bool enabled = s.view.generation && (!s.stopping || pending);
    if (enabled) *out = s.view;
    if (enabled && pending && out->stage != XIAOTAI_UI_OTA_FAILED) {
        ++out->revision; /* Same transition as progress_locked if the owner is stopping. */
        out->stage = XIAOTAI_UI_OTA_FAILED;
        out->failure = XIAOTAI_UI_OTA_FAILURE_WRITE;
        out->progress_percent = 0;
        out->actions = 0;
    }
    live_lock_release();
    return enabled ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}
#else
bool live_ota_held_locked(void) { return false; }
xiaotai_err_t live_ota_post_locked(const xiaotai_ui_request_t *req)
{
    (void)req;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t copy_view(xiaotai_ui_ota_snapshot_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
#endif

xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_OTA_SNAPSHOT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof *out) return XIAOTAI_ERR_INVALID_SIZE;
    return copy_view(out);
}
