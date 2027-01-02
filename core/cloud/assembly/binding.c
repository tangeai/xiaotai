// SPDX-License-Identifier: MIT
#include "cloud_policy.h"
#include "online_runtime.h"

typedef struct {
    bool started;
    bool auto_retried;
    uint32_t retry_ms;      /* wait before the last scheduled code request */
    int64_t next_retry_us;  /* no new code before this time */
    int64_t code_us;        /* when the current code appeared; 0 without one */
    uint64_t failed_gen;    /* attempt whose failure is already scheduled */
    bool cancelled;         /* by the user: no new code until the network returns */
    bool require_local_confirm;
    uint64_t gen;
    uint64_t pending_bind_gen;
    uint64_t pending_retry_gen;
    uint32_t rebind_gen;
    uint64_t rebind_after_bind_gen;
    enum { REBIND_IDLE, REBIND_NEEDED, REBIND_POSTED, REBIND_DRAINING } rebind_transition;
} cloud_binding_t;
static cloud_binding_t cloud_binding = {.require_local_confirm = (XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM != 0)};

void cloud_bind_retry_clear_locked(void)
{
    cloud_binding.retry_ms = 0U;
    cloud_binding.next_retry_us = 0;
    cloud_binding.code_us = 0;
    cloud_binding.cancelled = false;
}

/* A code that could not be fetched or has expired is replaced without a user
 * action. Waits double up to the maximum unless the last code had its time. */
static void bind_retry_schedule(void)
{
    cloud_coord_lock();
    const int64_t now = xiaotai_time_us();
    if (cloud_binding.code_us != 0 && now - cloud_binding.code_us >= (int64_t)LIVE_START_BIND_RETRY_MAX_MS * 1000LL) {
        cloud_binding.retry_ms = 0U;
    }
    cloud_binding.code_us = 0;
    cloud_binding.retry_ms = cloud_binding.retry_ms == 0U ? LIVE_START_RETRY_MS : cloud_binding.retry_ms * 2U;
    if (cloud_binding.retry_ms > LIVE_START_BIND_RETRY_MAX_MS) cloud_binding.retry_ms = LIVE_START_BIND_RETRY_MAX_MS;
    cloud_binding.next_retry_us = now + (int64_t)cloud_binding.retry_ms * 1000LL;
    cloud_binding.started = false;
    cloud_coord_unlock();
    cloud_wake_worker();
}

static void owner_trigger_first_bind(void *ctx)
{
    (void)ctx;
    cloud_coord_lock();
    /* The worker may have asked just before the cancel reached the owner. */
    if (cloud_binding.cancelled) cloud_binding.started = false;
    const uint64_t gen = cloud_binding.cancelled ? 0U : cloud_binding.pending_bind_gen;
    cloud_binding.pending_bind_gen = 0U;
    cloud_coord_unlock();
    if (gen == 0U) return;
    const xiaotai_err_t err = xiaotai_live_first_bind_start(gen);
    if (err == XIAOTAI_ERR_BUSY) {
        cloud_coord_lock();
        cloud_binding.started = false;
        cloud_binding.next_retry_us = xiaotai_time_us() + (int64_t)LIVE_START_BUSY_RETRY_MS * 1000;
        cloud_coord_unlock();
        cloud_wake_worker();
    } else if (err != XIAOTAI_OK) {
        XIAOTAI_LOGW(TAG, "first bind start returned %d", (int)err);
        bind_retry_schedule();
    }
}

static void owner_retry_bind_receipt(void *ctx)
{
    (void)ctx;
    cloud_coord_lock();
    const uint64_t gen = cloud_binding.pending_retry_gen;
    cloud_coord_unlock();
    if (gen == 0U) return;
    const xiaotai_err_t err = xiaotai_live_binding_action(XIAOTAI_UI_BIND_RETRY, gen, false);
    if (err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY) {
        (void)xiaotai_live_binding_close_bound();
    }
    /* Clear pending_retry_gen only after BIND_RETRY has armed s_bind.busy (or closed),
     * so concurrent BUSY login retries never close the guest session before retry starts. */
    cloud_coord_lock();
    if (cloud_binding.pending_retry_gen == gen) cloud_binding.pending_retry_gen = 0U;
    cloud_coord_unlock();
}

void cloud_handle_bound_receipt_busy(void)
{
    if (xiaotai_live_binding_close_pending()) {
        (void)xiaotai_live_binding_close_bound();
        return;
    }

    xiaotai_ui_binding_t b = {.generation = 0};
    if (xiaotai_live_binding_state(&b) != XIAOTAI_OK) return;
    if (b.state != XIAOTAI_UI_BOUND || b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED) return;
    if (xiaotai_live_binding_wait_idle(0U) != XIAOTAI_OK) return;

    bool retry_in_flight = false;
    bool schedule_retry = false;
    cloud_coord_lock();
    retry_in_flight = cloud_binding.pending_retry_gen != 0U;
    if (!retry_in_flight && !cloud_binding.auto_retried &&
        b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT && b.generation != 0U) {
        cloud_binding.auto_retried = true;
        cloud_binding.pending_retry_gen = b.generation;
        schedule_retry = true;
    }
    cloud_coord_unlock();

    if (retry_in_flight) return;
    if (schedule_retry) {
        if (xiaotai_run(owner_retry_bind_receipt, NULL) != XIAOTAI_OK) {
            cloud_coord_lock();
            if (cloud_binding.pending_retry_gen == b.generation) cloud_binding.pending_retry_gen = 0U;
            cloud_coord_unlock();
            (void)xiaotai_live_binding_close_bound();
        }
    } else {
        /* Both UNKNOWN (e.g. dropped PUBACK after auto-retry) and repeated NOT_SENT
         * cleanly close guest binding without ever forging CONFIRMED. */
        (void)xiaotai_live_binding_close_bound();
    }
}

uint32_t cloud_rebind_pending(void)
{
    cloud_coord_lock();
    const uint32_t gen = cloud_binding.rebind_gen;
    cloud_coord_unlock();
    return gen == xiaotai_identity_generation() ? gen : 0U;
}

/* Serialize invalidation with notification copies on the owner. The login
 * worker may have observed 410 while a previous BOUND was still in flight. */
static void owner_enter_rebind(void *ctx)
{
    (void)ctx;
    cloud_coord_lock();
    const bool enter = cloud_binding.rebind_transition == REBIND_POSTED && !cloud_worker.stop && !cloud_reset_pending_locked();
    if (!enter && cloud_binding.rebind_transition == REBIND_POSTED) cloud_binding.rebind_transition = REBIND_NEEDED;
    cloud_coord_unlock();
    if (!enter) return;
    if (cloud_rebind_pending() && xiaotai_live_binding_mark_unbound() != XIAOTAI_OK) {
        cloud_coord_lock();
        cloud_binding.rebind_transition = REBIND_NEEDED;
        cloud_coord_unlock();
        return;
    }
    const bool pending = cloud_rebind_pending() != 0U;
    if (pending) {
        cloud_publish_online(false, 0U);
        (void)cloud_business.resident(false);
        (void)cloud_business.device_id("");
        const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
        (void)cloud_business.expiry(NULL, XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND);
        (void)cloud_business.binding(&unbound);
        /* No old guest worker may borrow the session after rotation. */
        xiaotai_live_binding_reset_timeout(0);
    }
    cloud_coord_lock();
    if (pending) {
        cloud_binding.started = false;
        cloud_binding.cancelled = false;
        cloud_binding.auto_retried = false;
        cloud_bind_retry_clear_locked();
        cloud_link.next_retry_us = 0;
        cloud_link.retry_net_gen = 0U;
    }
    cloud_binding.rebind_transition = pending ? REBIND_DRAINING : REBIND_IDLE;
    cloud_coord_unlock();
    cloud_wake_worker();
}

xiaotai_err_t cloud_live_bind_action_bridge(uint8_t action, uint64_t generation, bool from_external,
                                             void *ctx)
{
    (void)ctx;
    return xiaotai_live_binding_action(action, generation, from_external);
}

void cloud_cancel_pending_bind(void)
{
    xiaotai_ui_binding_t b = {.generation = 0};
    if (xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.generation != 0U &&
        (b.state == XIAOTAI_UI_BIND_WAITING || b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM)) {
        (void)xiaotai_live_binding_action(XIAOTAI_UI_BIND_CANCEL, b.generation, false);
    }
}

void cloud_live_bind_expiry_bridge(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason, void *ctx)
{
    (void)ctx;
    (void)cloud_business.expiry(expiry, bind_reason);
}

void cloud_live_bind_state_bridge(const xiaotai_ui_binding_t *binding, void *ctx)
{
    (void)ctx;
    /* A zero-generation UNBOUND is the worker's invalidation, not a cancel. */
    if (!binding || !binding->generation) return;
    cloud_coord_lock();
    if (binding->generation <= cloud_binding.rebind_after_bind_gen) {
        cloud_coord_unlock();
        return;
    }
    if (binding->generation > cloud_binding.gen) cloud_binding.gen = binding->generation;
    cloud_coord_unlock();
    (void)cloud_business.binding(binding);
    if (binding->state == XIAOTAI_UI_BOUND) {
        cloud_coord_lock();
        /* A login can arm rebind during the UI handoff above. */
        if (binding->generation <= cloud_binding.rebind_after_bind_gen) {
            cloud_coord_unlock();
            return;
        }
        cloud_binding.rebind_gen = 0U;
        cloud_binding.started = false;
        /* When an auto-retry is already queued behind this BOUND(NOT_SENT) notice,
         * keep login backoff intact until owner_retry_bind_receipt runs. */
        const bool wait_retry = cloud_binding.pending_retry_gen != 0U &&
                                binding->delivery != XIAOTAI_UI_DELIVERY_CONFIRMED;
        if (!wait_retry) {
            cloud_link.next_retry_us = 0;
            cloud_link.retry_net_gen = 0U;
        }
        cloud_coord_unlock();
        if (!wait_retry) cloud_wake_worker();
    } else if (binding->state == XIAOTAI_UI_BIND_WAITING) {
        cloud_coord_lock();
        if (binding->code[0] != '\0' && cloud_binding.code_us == 0) cloud_binding.code_us = xiaotai_time_us();
        /* The user may have started this one by hand after a cancel. */
        cloud_binding.started = true;
        cloud_binding.cancelled = false;
        cloud_coord_unlock();
    } else if (binding->state == XIAOTAI_UI_BIND_FAILED) {
        cloud_coord_lock();
        /* The same state can be delivered twice; one attempt schedules once. */
        const bool fresh = cloud_binding.failed_gen != binding->generation;
        cloud_binding.failed_gen = binding->generation;
        cloud_coord_unlock();
        if (fresh) bind_retry_schedule();
    } else if (binding->state == XIAOTAI_UI_UNBOUND) {
        /* A retry scheduled before a manual one must not undo the user's cancel.
         * A factory reset cancels too; if it fails, binding goes on. */
        cloud_coord_lock();
        cloud_bind_retry_clear_locked();
        cloud_binding.started = false;
        cloud_binding.cancelled = !cloud_reset_pending_locked();
        cloud_coord_unlock();
    }
}

void xiaotai_live_start_set_bind_local_confirm(bool require_local_confirm)
{
    cloud_coord_lock();
    cloud_binding.require_local_confirm = require_local_confirm;
    cloud_coord_unlock();
}

void cloud_request_binding(const uint8_t *mac, const cloud_bind_snapshot_t *binding, uint32_t idle_wait)
{
    if (!binding->started && !binding->cancelled) {
        const int64_t bind_wait_us = binding->next_retry_us - xiaotai_time_us();
        if (binding->next_retry_us != 0 && bind_wait_us > 0) {
            const uint32_t ms = (uint32_t)((bind_wait_us + 999LL) / 1000LL);
            (void)xiaotai_signal_take(&cloud_worker.sig, ms < idle_wait ? ms : idle_wait);
            return;
        }
        const xiaotai_err_t cfg_err = xiaotai_live_start_bind_fingerprint(mac);
        if (cfg_err == XIAOTAI_OK) {
            /* The UI may already be unbound and its callback may still
             * be queued. Allocate above every admitted manual retry. */
            const uint64_t cur_gen = xiaotai_live_binding_last_generation();
            cloud_coord_lock();
            if (cur_gen > cloud_binding.gen) cloud_binding.gen = cur_gen;
            ++cloud_binding.gen;
            if (cloud_binding.gen == 0U) cloud_binding.gen = 1U;
            cloud_binding.started = true;
            cloud_binding.pending_bind_gen = cloud_binding.gen;
            cloud_coord_unlock();
            if (xiaotai_run(owner_trigger_first_bind, NULL) != XIAOTAI_OK) {
                cloud_coord_lock();
                cloud_binding.started = false;
                cloud_binding.pending_bind_gen = 0U;
                cloud_coord_unlock();
                (void)xiaotai_signal_take(&cloud_worker.sig, LIVE_START_RETRY_MS);
                return;
            }
        } else {
            /* A draining client has no later state transition to wake us. */
            const uint32_t delay = cfg_err == XIAOTAI_ERR_BUSY ? LIVE_START_BUSY_RETRY_MS : LIVE_START_RETRY_MS;
            (void)xiaotai_signal_take(&cloud_worker.sig, delay);
            return;
        }
    }
    (void)xiaotai_signal_take(&cloud_worker.sig, idle_wait);
}

void cloud_binding_stop_locked(void)
{
    cloud_binding.started = false;
    cloud_binding.auto_retried = false;
    cloud_bind_retry_clear_locked();
    cloud_binding.failed_gen = 0U;
    cloud_binding.pending_bind_gen = 0U;
    cloud_binding.pending_retry_gen = 0U;
    cloud_binding.rebind_gen = 0U;
    cloud_binding.rebind_after_bind_gen = 0U;
    cloud_binding.rebind_transition = REBIND_IDLE;
}

void cloud_forget_rebind_locked(void)
{
    cloud_binding.rebind_gen = 0U;
}

/* The login endpoints alone report a revoked identity as NOT_FOUND. All
 * other sources arrive here with a validated online generation. */
void cloud_confirm_revocation(uint32_t identity, uint32_t network, const uint8_t *mac, uint64_t online)
{
    const uint64_t prior_bind = xiaotai_live_binding_last_generation();
    if (!identity || xiaotai_identity_state() != XIAOTAI_IDENTITY_VALID) return;
    cloud_coord_lock();
    if (cloud_worker.stop || cloud_reset_pending_locked() || !cloud_link.mac_valid ||
        cloud_binding.rebind_transition != REBIND_IDLE || cloud_binding.rebind_gen == identity ||
        !cloud_link.net_up || cloud_link.net_gen != network ||
        memcmp(cloud_link.mac, mac, sizeof cloud_link.mac) || xiaotai_identity_generation() != identity ||
        (online && (!cloud_link.active || cloud_link.stop_pending || online != cloud_link.gen))) {
        cloud_coord_unlock();
        return;
    }
    cloud_link.notice_count = 0;
    cloud_link.revoked_login = 0;
    cloud_link.starting = false;
    cloud_link.pending_sig_count = 0;
    memset(cloud_link.pending_signals, 0, sizeof cloud_link.pending_signals);
    cloud_binding.pending_bind_gen = cloud_binding.pending_retry_gen = 0;
    cloud_binding.failed_gen = 0;
    cloud_binding.rebind_gen = xiaotai_identity_generation_advance();
    if (cloud_binding.gen < prior_bind) cloud_binding.gen = prior_bind;
    cloud_binding.rebind_after_bind_gen = cloud_binding.gen;
    cloud_binding.rebind_transition = REBIND_NEEDED;
    cloud_coord_unlock();
    cloud_post_rebind();
}

void cloud_finish_rebind(void)
{
    cloud_coord_lock();
    cloud_binding.rebind_transition = REBIND_IDLE;
    cloud_coord_unlock();
}

bool cloud_local_confirm_locked(void)
{
    return cloud_binding.require_local_confirm || g_xiaotai_product_policy.binding.require_local_confirm;
}

cloud_bind_snapshot_t cloud_binding_snapshot_locked(void)
{
    return (cloud_bind_snapshot_t){
        .started = cloud_binding.started,
        .cancelled = cloud_binding.cancelled,
        .rebinding = cloud_binding.rebind_transition != REBIND_IDLE,
        .draining = cloud_binding.rebind_transition == REBIND_DRAINING,
        .next_retry_us = cloud_binding.next_retry_us,
    };
}

void cloud_post_rebind(void)
{
    cloud_coord_lock();
    const bool post = cloud_binding.rebind_transition == REBIND_NEEDED;
    if (post) cloud_binding.rebind_transition = REBIND_POSTED;
    cloud_coord_unlock();
    if (post && xiaotai_run(owner_enter_rebind, NULL) != XIAOTAI_OK) {
        cloud_coord_lock();
        cloud_binding.rebind_transition = REBIND_NEEDED;
        cloud_coord_unlock();
    }
}
