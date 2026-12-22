// SPDX-License-Identifier: MIT
/* Production first-binding controller (#152): implements
 * xiaotai_live_first_bind_start() over core/cloud first_bind and verified
 * core/identity storage hooks. Never invokes setup drill, loopback grant, or
 * self-test. */
#include "live_binding.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"

typedef enum {
    WORK_NONE = 0,
    WORK_START,
    WORK_CONFIRM,
    WORK_RETRY_RECEIPT,
    WORK_CANCEL
} bind_work_t;

static struct {
    xiaotai_mutex_t lock;
    xiaotai_signal_t wake;
    xiaotai_signal_t idle_sig;
    xiaotai_signal_t worker_done;
    atomic_bool init_done;
    bool configured;
    bool worker_running;
    bool worker_stopping;
    bool busy;
    bool cancel_requested;
    bool confirm_requested;
    bind_work_t pending_work;

    xiaotai_live_binding_env_t env;
    char fingerprint[18];
    first_bind_t fb;
    xiaotai_ui_binding_t state;
    uint64_t last_generation;
} s_bind;

static void wipe_bytes(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *)p;
    if (!b) return;
    while (n--) *b++ = 0U;
}

static void ensure_sync(void)
{
    if (!atomic_load(&s_bind.init_done)) {
        if (xiaotai_mutex_init(&s_bind.lock) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_bind.wake) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_bind.idle_sig) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_bind.worker_done) == XIAOTAI_OK) {
            atomic_store(&s_bind.init_done, true);
        }
    }
}

static void lock(void)
{
    ensure_sync();
    (void)xiaotai_mutex_lock(&s_bind.lock, XIAOTAI_WAIT_FOREVER);
}

static void unlock(void) { xiaotai_mutex_unlock(&s_bind.lock); }

static void notify_state_owner(void *ctx)
{
    (void)ctx;
    xiaotai_ui_binding_t copy;
    xiaotai_live_binding_state_fn cb = NULL;
    void *cb_ctx = NULL;
    lock();
    copy = s_bind.state;
    cb = s_bind.env.on_state;
    cb_ctx = s_bind.env.on_state_ctx;
    unlock();
    if (cb) cb(&copy, cb_ctx);
}

static void publish_state_locked(uint8_t state, uint8_t delivery, const char *code)
{
    s_bind.state.state = state;
    s_bind.state.delivery = delivery;
    if (state == XIAOTAI_UI_BIND_WAITING && code && code[0]) {
        const size_t n = strnlen(code, sizeof(s_bind.state.code) - 1U);
        memcpy(s_bind.state.code, code, n);
        s_bind.state.code[n] = '\0';
    } else {
        wipe_bytes(s_bind.state.code, sizeof(s_bind.state.code));
    }
    if (s_bind.env.on_state) {
        (void)xiaotai_run(notify_state_owner, NULL);
    }
}

static uint8_t map_delivery(first_delivery_t d, uint8_t previous)
{
    switch (d) {
    case XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED:
        return XIAOTAI_UI_DELIVERY_CONFIRMED;
    case XIAOTAI_CLOUD_SERVICE_UNKNOWN:
        return XIAOTAI_UI_DELIVERY_UNKNOWN;
    default:
        /* Never erase a previously observed UNKNOWN with NOT_SENT. */
        return previous == XIAOTAI_UI_DELIVERY_UNKNOWN ? XIAOTAI_UI_DELIVERY_UNKNOWN : XIAOTAI_UI_DELIVERY_NOT_SENT;
    }
}

static void close_attempt(first_bind_t *fb)
{
    if (!fb || !fb->session) return;
    for (unsigned i = 0U; i < 100U && fb->session; ++i) {
        const xiaotai_err_t err = first_bind_close(fb);
        if (err == XIAOTAI_OK || err != XIAOTAI_ERR_BUSY) break;
        xiaotai_delay_ms(10U);
    }
}

static void reset_fb_struct(first_bind_t *fb, const xiaotai_live_binding_env_t *env)
{
    memset(fb, 0, sizeof(*fb));
    fb->service = env->service;
    fb->load = env->load;
    fb->install = env->install;
    fb->hold = env->hold;
    fb->release = env->release;
}

static void run_start_flow(const xiaotai_live_binding_env_t *env, const char *fingerprint)
{
    const uint32_t step_ms = env->step_timeout_ms ? env->step_timeout_ms : 5000U;
    const uint32_t poll_ms = env->poll_timeout_ms ? env->poll_timeout_ms : 50U;
    char code[sizeof(s_bind.state.code)] = {0};

    close_attempt(&s_bind.fb);
    reset_fb_struct(&s_bind.fb, env);

    xiaotai_err_t err = first_bind_start(&s_bind.fb, env->session, fingerprint, code, sizeof code, step_ms);
    if (err != XIAOTAI_OK) {
        close_attempt(&s_bind.fb);
        wipe_bytes(code, sizeof code);
        lock();
        publish_state_locked(XIAOTAI_UI_BIND_FAILED, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        s_bind.busy = false;
        xiaotai_signal_give(&s_bind.idle_sig);
        unlock();
        return;
    }

    lock();
    publish_state_locked(XIAOTAI_UI_BIND_WAITING, XIAOTAI_UI_DELIVERY_NOT_SENT, code);
    unlock();
    wipe_bytes(code, sizeof code);

    /* Wait for valid grant or cancellation while in WAITING. */
    for (;;) {
        lock();
        const bool stop = s_bind.worker_stopping || s_bind.cancel_requested;
        unlock();
        if (stop) {
            close_attempt(&s_bind.fb);
            lock();
            s_bind.cancel_requested = false;
            publish_state_locked(XIAOTAI_UI_UNBOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
            s_bind.busy = false;
            xiaotai_signal_give(&s_bind.idle_sig);
            unlock();
            return;
        }
        err = first_bind_receive(&s_bind.fb, poll_ms);
        if (err == XIAOTAI_OK) break;
        if (err == XIAOTAI_ERR_BUSY || err == XIAOTAI_ERR_TIMEOUT) continue;
        close_attempt(&s_bind.fb);
        lock();
        publish_state_locked(XIAOTAI_UI_BIND_FAILED, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        s_bind.busy = false;
        xiaotai_signal_give(&s_bind.idle_sig);
        unlock();
        return;
    }

    /* Valid grant arrived -> PENDING_CONFIRM (clear code from display). */
    lock();
    publish_state_locked(XIAOTAI_UI_BIND_PENDING_CONFIRM, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
    unlock();

    /* Block waiting for local BIND_CONFIRM or BIND_CANCEL (never external). */
    for (;;) {
        lock();
        const bool stop = s_bind.worker_stopping;
        const bool cancel = s_bind.cancel_requested;
        const bool confirm = s_bind.confirm_requested;
        if (cancel) s_bind.cancel_requested = false;
        if (confirm) s_bind.confirm_requested = false;
        unlock();

        if (stop || cancel) {
            close_attempt(&s_bind.fb);
            lock();
            publish_state_locked(XIAOTAI_UI_UNBOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
            s_bind.busy = false;
            xiaotai_signal_give(&s_bind.idle_sig);
            unlock();
            return;
        }
        if (confirm) break;
        (void)xiaotai_signal_take(&s_bind.wake, 50U);
    }

    /* Revalidate grant and perform durable save + matching readback. */
    err = first_bind_save(&s_bind.fb, true);
    if (err != XIAOTAI_OK) {
        const bool storage_err = s_bind.fb.storage_failed || err != XIAOTAI_ERR_INVALID_RESPONSE;
        close_attempt(&s_bind.fb);
        lock();
        /* On SAVE_FAILED never activate cached data or acknowledge! */
        publish_state_locked(storage_err ? XIAOTAI_UI_BIND_SAVE_FAILED : XIAOTAI_UI_BIND_FAILED,
                             XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        s_bind.busy = false;
        xiaotai_signal_give(&s_bind.idle_sig);
        unlock();
        return;
    }

    /* Durable commit + readback matched both fields -> BOUND immediately
     * (independent of broker receipt delivery). */
    lock();
    publish_state_locked(XIAOTAI_UI_BOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
    unlock();

    /* Hold verified identity through receipt submission (inside first_bind_confirm). */
    (void)first_bind_confirm(&s_bind.fb, step_ms);
    const uint8_t deliv = map_delivery(s_bind.fb.delivery, XIAOTAI_UI_DELIVERY_NOT_SENT);
    if (deliv == XIAOTAI_UI_DELIVERY_CONFIRMED) {
        close_attempt(&s_bind.fb);
    }

    lock();
    publish_state_locked(XIAOTAI_UI_BOUND, deliv, NULL);
    s_bind.busy = false;
    xiaotai_signal_give(&s_bind.idle_sig);
    unlock();
}

static void run_retry_receipt(const xiaotai_live_binding_env_t *env)
{
    const uint32_t step_ms = env->step_timeout_ms ? env->step_timeout_ms : 5000U;
    const int64_t deadline = xiaotai_time_us() + (int64_t)step_ms * 1000;
    xiaotai_err_t err = XIAOTAI_ERR_BUSY;
    while (err == XIAOTAI_ERR_BUSY) {
        lock();
        const bool stopping = s_bind.worker_stopping;
        unlock();
        if (stopping) break;
        err = first_bind_retry(&s_bind.fb, step_ms);
        if (err != XIAOTAI_ERR_BUSY || xiaotai_time_us() >= deadline) break;
        xiaotai_delay_ms(10U);
    }

    lock();
    const uint8_t deliv = map_delivery(s_bind.fb.delivery, s_bind.state.delivery);
    unlock();

    if (deliv == XIAOTAI_UI_DELIVERY_CONFIRMED) {
        close_attempt(&s_bind.fb);
    }

    lock();
    publish_state_locked(XIAOTAI_UI_BOUND, deliv, NULL);
    s_bind.busy = false;
    xiaotai_signal_give(&s_bind.idle_sig);
    unlock();
}

static void bind_worker(void *arg)
{
    (void)arg;
    for (;;) {
        bind_work_t work = WORK_NONE;
        xiaotai_live_binding_env_t env;
        char fp[18];

        lock();
        if (s_bind.worker_stopping) {
            s_bind.busy = false;
            unlock();
            break;
        }
        work = s_bind.pending_work;
        s_bind.pending_work = WORK_NONE;
        env = s_bind.env;
        memcpy(fp, s_bind.fingerprint, sizeof fp);
        unlock();

        if (work == WORK_NONE) {
            (void)xiaotai_signal_take(&s_bind.wake, 50U);
            continue;
        }
        if (work == WORK_START) {
            run_start_flow(&env, fp);
        } else if (work == WORK_RETRY_RECEIPT) {
            run_retry_receipt(&env);
        } else if (work == WORK_CANCEL) {
            close_attempt(&s_bind.fb);
            lock();
            publish_state_locked(XIAOTAI_UI_UNBOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
            s_bind.busy = false;
            xiaotai_signal_give(&s_bind.idle_sig);
            unlock();
        }
    }
    close_attempt(&s_bind.fb);
    lock();
    s_bind.worker_running = false;
    xiaotai_signal_give(&s_bind.worker_done);
    unlock();
    xiaotai_task_exit();
}

static xiaotai_err_t ensure_worker_locked(void)
{
    if (s_bind.worker_running) return XIAOTAI_OK;
    s_bind.worker_stopping = false;
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_bind",
        .entry = bind_worker,
        .arg = NULL,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err == XIAOTAI_OK) s_bind.worker_running = true;
    return err;
}

static xiaotai_err_t check_absent_identity(const xiaotai_live_binding_env_t *env)
{
    first_credentials_t stored = {0};
    const xiaotai_err_t st = env->load(stored.device_id, sizeof stored.device_id,
                                       stored.device_key, sizeof stored.device_key);
    env->service->clear(&stored);
    return st;
}

xiaotai_err_t xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *env)
{
    if (!env || !env->session || !env->fingerprint || !env->fingerprint[0] ||
        !env->service || !env->load || !env->install || !env->hold || !env->release) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const size_t fp_len = strnlen(env->fingerprint, sizeof(s_bind.fingerprint));
    if (fp_len == 0U || fp_len == sizeof(s_bind.fingerprint)) return XIAOTAI_ERR_INVALID_SIZE;

    lock();
    if (s_bind.busy) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    s_bind.env = *env;
    memcpy(s_bind.fingerprint, env->fingerprint, fp_len + 1U);
    s_bind.configured = true;
    unlock();
    return XIAOTAI_OK;
}

void xiaotai_live_binding_reset(void)
{
    ensure_sync();
    bool running = false;
    lock();
    running = s_bind.worker_running;
    if (running) {
        s_bind.worker_stopping = true;
        s_bind.cancel_requested = true;
    }
    unlock();

    if (running) {
        xiaotai_signal_give(&s_bind.wake);
        const int64_t deadline = xiaotai_time_us() + 5000000;
        for (;;) {
            lock();
            const bool still = s_bind.worker_running;
            unlock();
            if (!still) break;
            if (xiaotai_time_us() >= deadline) break;
            (void)xiaotai_signal_take(&s_bind.worker_done, 20U);
        }
    }

    lock();
    close_attempt(&s_bind.fb);
    memset(&s_bind.fb, 0, sizeof s_bind.fb);
    memset(&s_bind.env, 0, sizeof s_bind.env);
    wipe_bytes(s_bind.fingerprint, sizeof s_bind.fingerprint);
    wipe_bytes(&s_bind.state, sizeof s_bind.state);
    s_bind.configured = false;
    s_bind.busy = false;
    s_bind.cancel_requested = false;
    s_bind.confirm_requested = false;
    s_bind.pending_work = WORK_NONE;
    s_bind.worker_stopping = false;
    s_bind.last_generation = 0U;
    unlock();
}

xiaotai_err_t xiaotai_live_first_bind_start(uint64_t generation)
{
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;

    lock();
    if (!s_bind.configured) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (s_bind.busy || s_bind.state.state == XIAOTAI_UI_BIND_WAITING ||
        s_bind.state.state == XIAOTAI_UI_BIND_PENDING_CONFIRM ||
        s_bind.state.state == XIAOTAI_UI_BIND_SAVING) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    if (s_bind.state.state == XIAOTAI_UI_BOUND || generation <= s_bind.last_generation) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_live_binding_env_t env = s_bind.env;
    unlock();

    /* Verified absent identity is mandatory before starting first binding. */
    const xiaotai_err_t id_state = check_absent_identity(&env);
    if (id_state == XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
    if (id_state != XIAOTAI_ERR_NOT_FOUND) return id_state;

    lock();
    if (s_bind.busy || s_bind.state.state == XIAOTAI_UI_BOUND || generation <= s_bind.last_generation) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_err_t werr = ensure_worker_locked();
    if (werr != XIAOTAI_OK) {
        unlock();
        return werr;
    }
    s_bind.last_generation = generation;
    s_bind.state.generation = generation;
    s_bind.busy = true;
    s_bind.cancel_requested = false;
    s_bind.confirm_requested = false;
    s_bind.pending_work = WORK_START;
    publish_state_locked(XIAOTAI_UI_BIND_WAITING, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
    unlock();

    xiaotai_signal_give(&s_bind.wake);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_binding_action(xiaotai_ui_action_t action, uint64_t generation, bool from_external)
{
    if (from_external) return XIAOTAI_ERR_NOT_ALLOWED;
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;

    lock();
    if (!s_bind.configured || generation != s_bind.state.generation) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }

    switch (action) {
    case XIAOTAI_UI_BIND_CONFIRM:
        if (s_bind.state.state != XIAOTAI_UI_BIND_PENDING_CONFIRM ||
            s_bind.confirm_requested || s_bind.cancel_requested) {
            unlock();
            return XIAOTAI_ERR_INVALID_STATE;
        }
        s_bind.confirm_requested = true;
        publish_state_locked(XIAOTAI_UI_BIND_SAVING, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        unlock();
        xiaotai_signal_give(&s_bind.wake);
        return XIAOTAI_OK;

    case XIAOTAI_UI_BIND_CANCEL:
        if ((s_bind.state.state != XIAOTAI_UI_BIND_WAITING &&
             s_bind.state.state != XIAOTAI_UI_BIND_PENDING_CONFIRM) ||
            s_bind.cancel_requested || s_bind.confirm_requested) {
            unlock();
            return XIAOTAI_ERR_INVALID_STATE;
        }
        s_bind.cancel_requested = true;
        unlock();
        xiaotai_signal_give(&s_bind.wake);
        return XIAOTAI_OK;

    case XIAOTAI_UI_BIND_RETRY: {
        if (s_bind.busy) {
            unlock();
            return XIAOTAI_ERR_BUSY;
        }
        if (s_bind.state.state == XIAOTAI_UI_BOUND) {
            /* Never retry after broker confirmation! */
            if (s_bind.state.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED ||
                s_bind.state.delivery != XIAOTAI_UI_DELIVERY_UNKNOWN ||
                s_bind.fb.session == NULL) {
                unlock();
                return XIAOTAI_ERR_INVALID_STATE;
            }
            const xiaotai_err_t werr = ensure_worker_locked();
            if (werr != XIAOTAI_OK) {
                unlock();
                return werr;
            }
            s_bind.busy = true;
            s_bind.pending_work = WORK_RETRY_RECEIPT;
            unlock();
            xiaotai_signal_give(&s_bind.wake);
            return XIAOTAI_OK;
        }
        if (s_bind.state.state == XIAOTAI_UI_BIND_SAVE_FAILED ||
            s_bind.state.state == XIAOTAI_UI_BIND_FAILED) {
            const xiaotai_live_binding_env_t env = s_bind.env;
            unlock();
            /* Recheck storage before starting a fresh attempt. */
            const xiaotai_err_t id_st = check_absent_identity(&env);
            if (id_st == XIAOTAI_OK) {
                lock();
                publish_state_locked(XIAOTAI_UI_BOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
                unlock();
                return XIAOTAI_OK;
            }
            if (id_st != XIAOTAI_ERR_NOT_FOUND) return id_st;
            lock();
            const uint64_t fresh_gen = s_bind.last_generation + 1U;
            unlock();
            return xiaotai_live_first_bind_start(fresh_gen);
        }
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }

    default:
        unlock();
        return XIAOTAI_ERR_INVALID_ARG;
    }
}

xiaotai_err_t xiaotai_live_binding_state(xiaotai_ui_binding_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    lock();
    *out = s_bind.state;
    unlock();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_binding_recover_login(void)
{
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    lock();
    if (!s_bind.configured || s_bind.busy) {
        unlock();
        return s_bind.busy ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_live_binding_env_t env = s_bind.env;
    char fp[18];
    memcpy(fp, s_bind.fingerprint, sizeof fp);
    unlock();

    first_bind_t login_ctx;
    reset_fb_struct(&login_ctx, &env);
    const uint32_t step_ms = env.step_timeout_ms ? env.step_timeout_ms : 5000U;
    const xiaotai_err_t err = first_bind_login(&login_ctx, env.session, fp, step_ms);
    if (err == XIAOTAI_OK) {
        lock();
        if (s_bind.state.generation == 0U) {
            s_bind.last_generation = s_bind.last_generation + 1U;
            s_bind.state.generation = s_bind.last_generation;
        }
        publish_state_locked(XIAOTAI_UI_BOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        unlock();
    }
    return err;
}

xiaotai_err_t xiaotai_live_binding_wait_idle(uint32_t timeout_ms)
{
    ensure_sync();
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        lock();
        const bool is_busy = s_bind.busy;
        unlock();
        if (!is_busy) return XIAOTAI_OK;
        if (xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
        (void)xiaotai_signal_take(&s_bind.idle_sig, 20U);
    }
}
