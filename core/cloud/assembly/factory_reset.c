// SPDX-License-Identifier: MIT
#include "online_runtime.h"

typedef enum {
    FR_PHASE_IDLE = 0,
    FR_PHASE_WAIT_NET,
    FR_PHASE_WAIT_IDENTITY,
    FR_PHASE_WAIT_OWNER_FINISH,
    FR_PHASE_DONE
} factory_reset_phase_t;

typedef struct {
    bool pending;
    bool hold;
    bool finish_pending;
    factory_reset_phase_t phase;
    uint32_t gen;
    uint32_t timer;
    uint32_t timeout_ms;
    uint32_t finish_retries;
    uint32_t stop_retries;
    xiaotai_err_t erase_err;
} cloud_reset_t;
static cloud_reset_t cloud_reset;

xiaotai_err_t cloud_live_reprovision_bridge(void *ctx)
{
    (void)ctx;
    /* Route through the L4a local-only framework intent registered by
     * net/src/live_network.c (forgets stored Wi-Fi credentials and enters
     * provisioning without erasing bound device identity). */
    const xiaotai_args_t args = {.value = 0};
    const xiaotai_err_t err = xiaotai_intent_post("net.live.reprovision", &args);
    if (!err) cloud_cancel_pending_bind();
    return err;
}

static void abort_factory_reset_owner(uint32_t gen, const char *stage, xiaotai_err_t err)
{
    uint32_t tid = 0U;
    bool release_hold = false;
    bool matched = false;
    cloud_coord_lock();
    if (cloud_reset.pending && cloud_reset.gen == gen) {
        matched = true;
        cloud_reset.pending = false;
        cloud_reset.finish_pending = false;
        cloud_reset.phase = FR_PHASE_IDLE;
        cloud_reset.finish_retries = 0U;
        cloud_reset.stop_retries = 0U;
        tid = cloud_reset.timer;
        cloud_reset.timer = 0U;
        release_hold = cloud_reset.hold;
        cloud_reset.hold = false;
    }
    cloud_coord_unlock();
    if (!matched) return;
    if (tid != 0U && xiaotai_on_owner()) xiaotai_timer_cancel(tid);
    XIAOTAI_LOGE(TAG, "factory reset aborted at stage=%s: err=%d", stage ? stage : "?", (int)err);
    cloud_business.reset_failed();
    if (release_hold) xiaotai_restart_release();
    cloud_wake_worker();
}

static void owner_finish_factory_reset(void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    cloud_coord_lock();
    if (!cloud_reset.pending || cloud_reset.gen != gen ||
        cloud_reset.phase != FR_PHASE_WAIT_OWNER_FINISH) {
        cloud_coord_unlock();
        return;
    }
    cloud_reset.finish_pending = false;
    cloud_reset.phase = FR_PHASE_DONE;
    const xiaotai_err_t erase_err = cloud_reset.erase_err;
    const bool release_hold = cloud_reset.hold;
    cloud_reset.hold = false;
    if (erase_err != XIAOTAI_OK) {
        cloud_reset.pending = false;
        cloud_reset.phase = FR_PHASE_IDLE;
    }
    cloud_coord_unlock();

    if (erase_err == XIAOTAI_OK) {
        const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
        (void)cloud_business.binding(&unbound);
        xiaotai_err_t rerr = xiaotai_restart_request(XIAOTAI_QUIESCE_BINDING, 0U);
        if (rerr != XIAOTAI_OK) {
            rerr = xiaotai_restart_request_direct(XIAOTAI_QUIESCE_BINDING);
        }
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGE(TAG, "factory reset restart request failed: err=%d", (int)rerr);
            xiaotai_identity_publish_restart_erase();
            cloud_coord_lock();
            if (cloud_reset.gen == gen) {
                cloud_reset.pending = false;
                cloud_reset.phase = FR_PHASE_IDLE;
            }
            cloud_coord_unlock();
            cloud_business.reset_failed();
            cloud_wake_worker();
        } else {
            XIAOTAI_LOGI(TAG, "factory reset committed: wifi & identity erased, orderly restart scheduled");
        }
    } else {
        XIAOTAI_LOGE(TAG, "factory reset identity erase failed: err=%d", (int)erase_err);
        cloud_business.reset_failed();
        cloud_wake_worker();
    }

    if (release_hold) xiaotai_restart_release();
}

static void on_factory_reset_erased(xiaotai_err_t result, void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    cloud_coord_lock();
    if (!cloud_reset.pending || cloud_reset.gen != gen ||
        cloud_reset.phase != FR_PHASE_WAIT_IDENTITY) {
        cloud_coord_unlock();
        return;
    }
    cloud_reset.erase_err = result;
    cloud_reset.phase = FR_PHASE_WAIT_OWNER_FINISH;
    cloud_reset.finish_pending = true;
    cloud_reset.finish_retries = 0U;
    cloud_coord_unlock();

    if (xiaotai_run(owner_finish_factory_reset, ctx) == XIAOTAI_OK) {
        cloud_coord_lock();
        if (cloud_reset.gen == gen) cloud_reset.finish_pending = false;
        cloud_coord_unlock();
        return;
    }

    /* Owner queue momentarily full: let cloud_online_worker retry boundedly rather
     * than silently dropping UNBOUND publication or orderly restart. */
    cloud_wake_worker();
}

static void on_factory_reset_net_timeout(void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    bool timed_out = false;
    cloud_coord_lock();
    if (cloud_reset.pending && cloud_reset.gen == gen && cloud_reset.phase == FR_PHASE_WAIT_NET) {
        cloud_reset.timer = 0U;
        timed_out = true;
    }
    cloud_coord_unlock();
    if (timed_out) {
        abort_factory_reset_owner(gen, "net_reprovision_timeout", XIAOTAI_ERR_TIMEOUT);
    }
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* Network erase and logout can finish in either order. Do not let identity
 * erasure overtake an open recognition request. Poll only on the owner. */
static void erase_when_idle(void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    cloud_coord_lock();
    const bool valid = cloud_reset.pending && cloud_reset.gen == gen &&
                       cloud_reset.phase == FR_PHASE_WAIT_IDENTITY;
    cloud_coord_unlock();
    if (!valid) return;
    xiaotai_err_t err;
    if (!cloud_business.idle()) {
        uint32_t timer;
        err = xiaotai_timer_start(LIVE_START_FACTORY_RESET_OWNER_RETRY_MS, erase_when_idle, ctx, &timer);
    } else {
        err = xiaotai_identity_erase_for_restart(on_factory_reset_erased, ctx);
    }
    if (err) abort_factory_reset_owner(gen, "identity_erase_enqueue", err);
}
#endif

void cloud_on_net_reprovision_done_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || event->args.value <= 0) return;
    const uint32_t req_gen = (uint32_t)event->args.value;
    xiaotai_err_t net_err = XIAOTAI_FAIL;
    if (event->data && event->size == sizeof(int32_t)) {
        int32_t code = (int32_t)XIAOTAI_FAIL;
        memcpy(&code, event->data, sizeof(code));
        net_err = (xiaotai_err_t)code;
    }

    uint32_t tid = 0U;
    bool matched = false;
    cloud_coord_lock();
    if (cloud_reset.pending && cloud_reset.gen == req_gen &&
        cloud_reset.phase == FR_PHASE_WAIT_NET) {
        matched = true;
        tid = cloud_reset.timer;
        cloud_reset.timer = 0U;
        if (net_err == XIAOTAI_OK) {
            cloud_reset.phase = FR_PHASE_WAIT_IDENTITY;
        }
    }
    cloud_coord_unlock();
    if (!matched) return;
    if (tid != 0U) xiaotai_timer_cancel(tid);

    if (net_err != XIAOTAI_OK) {
        /* Wi-Fi credential forget failed: NEVER proceed to erase identity! */
        abort_factory_reset_owner(req_gen, "net_reprovision", net_err);
        return;
    }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    cloud_business.pause();
    erase_when_idle((void *)(uintptr_t)req_gen);
#else
    const xiaotai_err_t ierr =
        xiaotai_identity_erase_for_restart(on_factory_reset_erased, (void *)(uintptr_t)req_gen);
    if (ierr != XIAOTAI_OK) {
        abort_factory_reset_owner(req_gen, "identity_erase_enqueue", ierr);
    }
#endif
}

xiaotai_err_t cloud_live_factory_reset_bridge(void *ctx)
{
    (void)ctx;
    uint32_t timeout_ms = LIVE_START_FACTORY_RESET_NET_TIMEOUT_MS;
    cloud_coord_lock();
    if (cloud_reset.pending) {
        cloud_coord_unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    /* Acquire restart hold atomically before exposing cloud_reset.hold so no
     * concurrent teardown can release before hold or leak a hold on abort. */
    xiaotai_restart_hold();
    ++cloud_reset.gen;
    if (cloud_reset.gen == 0U || cloud_reset.gen > 0x7FFFFFFFU) cloud_reset.gen = 1U;
    const uint32_t gen = cloud_reset.gen;
    cloud_reset.pending = true;
    cloud_reset.hold = true;
    cloud_reset.finish_pending = false;
    cloud_reset.finish_retries = 0U;
    cloud_reset.stop_retries = 0U;
    cloud_reset.phase = FR_PHASE_WAIT_NET;
    cloud_reset.timer = 0U;
    cloud_reset.erase_err = XIAOTAI_OK;
    cloud_bind_retry_clear_locked();
    if (cloud_reset.timeout_ms != 0U) timeout_ms = cloud_reset.timeout_ms;
    cloud_coord_unlock();

    cloud_wake_worker();

    cloud_cancel_pending_bind();

    uint32_t tid = 0U;
    const xiaotai_err_t terr =
        xiaotai_timer_start(timeout_ms, on_factory_reset_net_timeout, (void *)(uintptr_t)gen, &tid);
    if (terr != XIAOTAI_OK) {
        abort_factory_reset_owner(gen, "net_timer", terr);
        return terr;
    }
    cloud_coord_lock();
    if (cloud_reset.pending && cloud_reset.gen == gen && cloud_reset.phase == FR_PHASE_WAIT_NET) {
        cloud_reset.timer = tid;
    } else {
        tid = 0U;
    }
    cloud_coord_unlock();

    const xiaotai_args_t args = {.value = (int32_t)gen};
    const xiaotai_err_t nerr = xiaotai_intent_post("net.live.reprovision", &args);
    if (nerr != XIAOTAI_OK) {
        abort_factory_reset_owner(gen, "net_reprovision_post", nerr);
        return nerr;
    }
    return XIAOTAI_OK;
}

void xiaotai_live_start_set_factory_reset_timeout_ms(uint32_t timeout_ms)
{
    cloud_coord_lock();
    cloud_reset.timeout_ms = timeout_ms;
    cloud_coord_unlock();
}

void cloud_reset_step(xiaotai_cloud_service_session *session, uint32_t factory_reset_gen,
                      bool factory_reset_finish_pending, bool needs_stop)
{
    /* Always prioritize delivering owner_finish_factory_reset ahead of
     * online_stop retries so a persistently failing online_stop can
     * never starve UNBOUND publication, restart, or restart_hold release. */
    if (factory_reset_finish_pending) {
        const xiaotai_err_t qerr =
            xiaotai_run(owner_finish_factory_reset, (void *)(uintptr_t)factory_reset_gen);
        if (qerr == XIAOTAI_OK) {
            cloud_coord_lock();
            if (cloud_reset.gen == factory_reset_gen) {
                cloud_reset.finish_pending = false;
            }
            cloud_coord_unlock();
            (void)xiaotai_signal_take(&cloud_worker.sig, XIAOTAI_WAIT_FOREVER);
            return;
        }
        bool exhaust = (qerr != XIAOTAI_ERR_NO_MEM);
        bool release_hold = false;
        xiaotai_err_t erase_err = XIAOTAI_FAIL;
        cloud_coord_lock();
        if (cloud_reset.gen == factory_reset_gen && cloud_reset.finish_pending) {
            ++cloud_reset.finish_retries;
            if (cloud_reset.finish_retries >= LIVE_START_FACTORY_RESET_OWNER_RETRY_MAX) {
                exhaust = true;
            }
            if (exhaust) {
                erase_err = cloud_reset.erase_err;
                cloud_reset.finish_pending = false;
                cloud_reset.pending = false;
                cloud_reset.phase = FR_PHASE_IDLE;
                release_hold = cloud_reset.hold;
                cloud_reset.hold = false;
            }
        } else {
            exhaust = false;
        }
        cloud_coord_unlock();
        if (exhaust) {
            XIAOTAI_LOGE(TAG, "factory reset owner finish delivery exhausted: qerr=%d erase_err=%d",
                         (int)qerr, (int)erase_err);
            if (erase_err == XIAOTAI_OK) {
                const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
                (void)cloud_business.binding(&unbound);
                xiaotai_identity_publish_restart_erase();
                if (release_hold) xiaotai_restart_release();
                xiaotai_args_t rargs = {.value = 0};
                cloud_copy_bounded(rargs.text, sizeof(rargs.text), XIAOTAI_QUIESCE_BINDING);
                if (xiaotai_intent_post(XIAOTAI_INTENT_SYSTEM_RESTART, &rargs) != XIAOTAI_OK) {
                    void (*volatile restart_fn)(void) = xiaotai_restart;
                    cloud_coord_lock();
                    cloud_worker.running = false;
                    cloud_coord_unlock();
                    xiaotai_signal_give(&cloud_worker.done);
                    restart_fn();
                    xiaotai_task_exit();
                }
            } else {
                cloud_business.reset_failed();
                if (release_hold) xiaotai_restart_release();
            }
            return;
        }
        (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_FACTORY_RESET_OWNER_RETRY_MS);
        return;
    }
    if (needs_stop) {
        cloud_coord_lock();
        const bool can_retry_stop = cloud_reset.stop_retries < LIVE_START_FACTORY_RESET_STOP_RETRY_MAX;
        if (can_retry_stop) ++cloud_reset.stop_retries;
        cloud_coord_unlock();
        if (can_retry_stop && cloud_stop_session(session) != XIAOTAI_OK) {
            (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_BUSY_RETRY_MS);
            return;
        }
        if (!can_retry_stop) {
            XIAOTAI_LOGW(TAG, "factory reset: online_stop retries exhausted; proceeding without waiting");
            cloud_coord_lock();
            cloud_link.active = false;
            cloud_link.stop_pending = false;
            cloud_coord_unlock();
        }
    }
    (void)xiaotai_signal_take(&cloud_worker.sig, XIAOTAI_WAIT_FOREVER);
}

bool cloud_reset_pending_locked(void)
{
    return cloud_reset.pending;
}

uint32_t cloud_reset_snapshot_locked(bool *finish_pending)
{
    *finish_pending = cloud_reset.finish_pending;
    return cloud_reset.pending ? cloud_reset.gen : 0U;
}

uint32_t cloud_reset_stop_locked(bool *release_hold)
{
    ++cloud_reset.gen;
    if (cloud_reset.gen == 0U || cloud_reset.gen > 0x7FFFFFFFU) cloud_reset.gen = 1U;
    cloud_reset.pending = false;
    cloud_reset.finish_pending = false;
    cloud_reset.phase = FR_PHASE_IDLE;
    cloud_reset.finish_retries = 0U;
    cloud_reset.stop_retries = 0U;
    const uint32_t cancel_tid = cloud_reset.timer;
    cloud_reset.timer = 0U;
    *release_hold = cloud_reset.hold;
    cloud_reset.hold = false;
    cloud_reset.erase_err = XIAOTAI_OK;
    return cancel_tid;
}
