// SPDX-License-Identifier: MIT
/* Production first-binding controller (#152): implements
 * xiaotai_live_first_bind_start() over core/cloud first_bind and verified
 * core/identity storage hooks. Never invokes setup drill, loopback grant, or
 * self-test.
 *
 * Worker lifetime & safety:
 * Every worker thread owns an independent heap-allocated, reference-counted
 * bind_worker_ctx_t carrying its own first_bind_t, env copy, and fingerprint.
 * Neither reset nor owner actions ever touch or clear a live worker's fb/env.
 * Reset detaches the controller reference and waits up to wait_ms for exit;
 * if a slow cloud/storage call returns later, the detached worker unwinds its
 * own intact fb cleanly and releases the final reference with zero UAF/leaks. */
#include "live_binding.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"

#define LIVE_BIND_STACK_BYTES 8192U
#define LIVE_BIND_STACK_BYTES_EXTERNAL 16384U

typedef enum {
    WORK_NONE = 0,
    WORK_START,
    WORK_RECOVER,
    WORK_CONFIRM,
    WORK_RETRY_RECEIPT,
    WORK_CLOSE_BOUND,
    WORK_DRAIN
} bind_work_t;

typedef struct {
    xiaotai_signal_t wake;
    xiaotai_signal_t done;
    atomic_uint refs;
} bind_sync_t;

typedef struct {
    /* The session payload can be external. Kernel state and the shared
     * reference count must remain internal, even after detach. */
    bind_sync_t *sync;

    /* Guarded by s_bind.lock. */
    bool stopping;
    bool detached;
    bool exited;
    bool cancel_requested, receiving, interrupting;
    bool confirm_requested;
    bind_work_t pending_work;
    xiaotai_live_binding_env_t pending_env;
    char pending_fingerprint[18];

    /* Exclusively owned by bind_worker thread (NEVER touched by reset/owner). */
    xiaotai_live_binding_env_t env;
    char fingerprint[18];
    first_bind_t fb;
} bind_worker_ctx_t;

enum {
    SYNC_UNINIT = 0U,
    SYNC_INITING = 1U,
    SYNC_DONE = 2U
};

static struct {
    xiaotai_mutex_t lock;
    xiaotai_signal_t idle_sig;
    xiaotai_signal_t workers_idle;
    atomic_uint init_state;
    bool configured;
    bool busy;
    bool receipt_retryable;
    bool close_pending;
    unsigned active_workers;
    bind_worker_ctx_t *worker;

    xiaotai_live_binding_env_t env;
    char fingerprint[18];
    xiaotai_ui_binding_t state;
    xiaotai_cloud_service_expiry expiry;
    int64_t code_deadline_us;
    enum { NOTICE_IDLE, NOTICE_PENDING, NOTICE_QUEUED } notice;
    uint8_t bind_reason;
    uint64_t last_generation;
    uint64_t config_epoch;
} s_bind;

static size_t bounded_length(const char *text, size_t capacity)
{
    size_t n = 0;
    while (n < capacity && text[n]) ++n;
    return n;
}

static void wipe_bytes(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *)p;
    if (!b) return;
    while (n--) *b++ = 0U;
}

static xiaotai_err_t ensure_sync(void)
{
    unsigned state = atomic_load_explicit(&s_bind.init_state, memory_order_acquire);
    if (state == SYNC_DONE) return XIAOTAI_OK;
    if (state != SYNC_UNINIT) return XIAOTAI_ERR_BUSY;
    if (!atomic_compare_exchange_strong_explicit(
            &s_bind.init_state, &state, SYNC_INITING,
            memory_order_acq_rel, memory_order_acquire)) {
        return state == SYNC_DONE ? XIAOTAI_OK : XIAOTAI_ERR_BUSY;
    }
    xiaotai_err_t err = xiaotai_mutex_init(&s_bind.lock);
    if (err == XIAOTAI_OK) {
        err = xiaotai_signal_init(&s_bind.idle_sig);
        if (err == XIAOTAI_OK) {
            err = xiaotai_signal_init(&s_bind.workers_idle);
            if (err == XIAOTAI_OK) {
                atomic_store_explicit(&s_bind.init_state, SYNC_DONE, memory_order_release);
                return XIAOTAI_OK;
            }
            xiaotai_signal_deinit(&s_bind.idle_sig);
        }
        xiaotai_mutex_deinit(&s_bind.lock);
    }
    atomic_store_explicit(&s_bind.init_state, SYNC_UNINIT, memory_order_release);
    return err;
}

static xiaotai_err_t lock_err(void)
{
    const xiaotai_err_t err = ensure_sync();
    if (err != XIAOTAI_OK) return err;
    return xiaotai_mutex_lock(&s_bind.lock, XIAOTAI_WAIT_FOREVER)
        ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

static bool lock(void)
{
    return lock_err() == XIAOTAI_OK;
}

static void unlock(void) { xiaotai_mutex_unlock(&s_bind.lock); }

/* One allocation for the cloud PCM and its WAV prefix. Only the download
 * task borrows the session. Owner jobs never carry a borrowed pointer:
 * reset may discard queued jobs without running them. */
enum { WAV_HEADER = 44, WAV_CAPACITY = WAV_HEADER + XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES };
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_live_bind_fetch_tts_fn bind_fetch_tts;
    uint64_t generation;
    uint32_t timeout_ms;
    char code[XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS + 1];
} voice_request_t;

/* Protected by s_bind.lock. Keep generations across binding resets. */
static struct {
    uint64_t generation;
    uint64_t playing;
    bool stop_posted;
    void (*stop)(uint64_t);
    uint8_t *ready;
    size_t bytes;
} voice;

static void free_wav(uint8_t *wav)
{
    if (!wav) return;
    wipe_bytes(wav, WAV_CAPACITY);
    xiaotai_mem_free(wav);
}

static void put_le32(uint8_t *dst, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) dst[i] = (uint8_t)(value >> (8U * i));
}

static void wrap_pcm(uint8_t *wav, uint32_t bytes)
{
    static const uint8_t header[WAV_HEADER] = {
        'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ',
        16,0,0,0, 1,0, 1,0, 0,0,0,0, 0,0,0,0, 2,0, 16,0, 'd','a','t','a'
    };
    memcpy(wav, header, sizeof header);
    put_le32(wav + 4, bytes + 36U);
    put_le32(wav + 24, XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_RATE_HZ);
    put_le32(wav + 28, XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_RATE_HZ * 2U);
    put_le32(wav + 40, bytes);
}

static void worker_finished(void);

/* Detach the asset before calling out. A concurrent reset waits for the
 * borrower, and a prompt callback may safely read the binding snapshot. */
static void stop_retired(void)
{
    if (!xiaotai_on_owner() && xiaotai_framework_active()) return;
    if (!lock()) return;
    const uint64_t playing = voice.playing;
    if (!playing || playing == voice.generation) {
        unlock();
        return;
    }
    void (*stop)(uint64_t) = voice.stop;
    voice.playing = 0;
    voice.stop_posted = false;
    ++s_bind.active_workers;
    unlock();
    stop(playing);
    worker_finished();
}

static void voice_owner(void *unused)
{
    (void)unused;
    stop_retired();
    if (!lock()) return;
    uint8_t *wav = voice.ready;
    if (!wav) {
        unlock();
        return;
    }
    const size_t bytes = voice.bytes;
    const uint64_t generation = voice.generation;
    const xiaotai_live_binding_env_t env = s_bind.env;
    voice.ready = NULL;
    ++s_bind.active_workers;
    unlock();

    const bool loaded = env.voice_load(wav, bytes);
    free_wav(wav);
    if (loaded && env.voice_start(generation, env.headless)) {
        if (lock()) {
            voice.playing = generation;
            voice.stop = env.voice_stop;
            unlock();
        }
        stop_retired(); /* Reset or cancellation during load/start. */
    }
    worker_finished();
}

static void schedule_stop_locked(void)
{
    if (voice.playing && voice.playing != voice.generation && !voice.stop_posted)
        voice.stop_posted = xiaotai_run(voice_owner, NULL) == XIAOTAI_OK;
}

static void retire_voice_locked(void)
{
    ++voice.generation;
    free_wav(voice.ready);
    voice.ready = NULL;
    schedule_stop_locked();
}

static void worker_finished(void)
{
    if (!lock()) return;
    if (--s_bind.active_workers == 0U) xiaotai_signal_give(&s_bind.workers_idle);
    unlock();
}

static void fetch_voice(void *arg)
{
    voice_request_t *req = arg;
    uint8_t *wav = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, WAV_CAPACITY);
    xiaotai_cloud_service_bind_pcm pcm = {
        .data = wav ? wav + WAV_HEADER : NULL, .capacity = WAV_CAPACITY - WAV_HEADER,
    };
    bool current = false;
    if (lock()) {
        current = voice.generation == req->generation;
        unlock();
    }
    xiaotai_err_t err = XIAOTAI_ERR_NO_MEM;
    if (wav && current) {
        err = req->bind_fetch_tts(req->session, req->code, req->timeout_ms, &pcm);
        if (!err && (!pcm.size || pcm.size > pcm.capacity || pcm.size % 2U))
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        if (!err) wrap_pcm(wav, (uint32_t)pcm.size);
    }
    if (lock()) {
        if (voice.generation == req->generation) {
            if (!err) err = xiaotai_run(voice_owner, NULL);
            if (!err) {
                voice.ready = wav;
                voice.bytes = WAV_HEADER + pcm.size;
                wav = NULL;
            } else {
                XIAOTAI_LOGW("binding", "voice unavailable (%d)", (int)err);
            }
        }
        unlock();
    }
    free_wav(wav);
    wipe_bytes(req, sizeof *req);
    xiaotai_mem_free(req);
    worker_finished();
    xiaotai_task_exit();
}

static void request_voice_locked(const char *code)
{
    if (!s_bind.env.bind_fetch_tts || !s_bind.env.voice_load ||
        !s_bind.env.voice_start || !s_bind.env.voice_stop) return;
    for (size_t i = 0; i < XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS; ++i) {
        if (code[i] < '0' || code[i] > '9') return;
    }
    if (code[XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS] != '\0') return;
    voice_request_t *req = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *req);
    if (!req) {
        XIAOTAI_LOGW("binding", "no memory for voice request");
        return;
    }
    req->session = s_bind.env.session;
    req->bind_fetch_tts = s_bind.env.bind_fetch_tts;
    req->generation = voice.generation;
    req->timeout_ms = s_bind.env.step_timeout_ms;
    memcpy(req->code, code, sizeof req->code);
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "bind_voice", .entry = fetch_voice, .arg = req,
        .stack_bytes = xiaotai_mem_has_external() ? LIVE_BIND_STACK_BYTES_EXTERNAL : LIVE_BIND_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    if (xiaotai_task_create(&cfg, &task) == XIAOTAI_OK) {
        ++s_bind.active_workers;
    } else {
        wipe_bytes(req, sizeof *req);
        xiaotai_mem_free(req);
        XIAOTAI_LOGW("binding", "voice task unavailable");
    }
}

static void worker_ctx_release(bind_worker_ctx_t *w)
{
    if (!w) return;
    if (atomic_fetch_sub(&w->sync->refs, 1U) == 1U) {
        xiaotai_signal_deinit(&w->sync->done);
        xiaotai_signal_deinit(&w->sync->wake);
        xiaotai_mem_free(w->sync);
        wipe_bytes(w, sizeof(*w));
        xiaotai_mem_free(w);
    }
}

static xiaotai_cloud_service_expiry remaining_locked(void)
{
    xiaotai_cloud_service_expiry expiry = s_bind.expiry;
    if (expiry.known) {
        const int64_t left = s_bind.code_deadline_us - xiaotai_time_us();
        expiry.remaining_ms = left > 0 ? (uint32_t)(left / 1000) : 0;
        expiry.remaining_s = (uint32_t)((expiry.remaining_ms + 999ULL) / 1000);
    }
    return expiry;
}

static void notify_state_owner(void *ctx)
{
    (void)ctx;
    xiaotai_ui_binding_t copy;
    xiaotai_cloud_service_expiry expiry;
    uint8_t bind_reason;
    xiaotai_live_binding_state_fn cb = NULL;
    xiaotai_live_binding_expiry_fn exp_cb = NULL;
    void *cb_ctx = NULL;
    stop_retired();
    if (!lock()) return;
    if (s_bind.notice == NOTICE_IDLE) {
        unlock();
        return;
    }
    s_bind.notice = NOTICE_IDLE;
    copy = s_bind.state;
    expiry = remaining_locked();
    bind_reason = s_bind.bind_reason;
    cb = s_bind.env.on_state;
    exp_cb = s_bind.env.on_expiry;
    cb_ctx = s_bind.env.on_state_ctx;
    unlock();
    /* Keep the remote transition visible while the signed report is
     * in flight, until either the real code or a failure is available. */
    if (copy.state == XIAOTAI_UI_BIND_WAITING && !copy.code[0] &&
        bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND) return;
    if (cb) cb(&copy, cb_ctx);
    if (exp_cb) exp_cb(&expiry, bind_reason, cb_ctx);
}

/* Queue one owner read of the latest state. A full queue keeps the
 * notification pending for the worker, including while MQTT drains. */
static void schedule_notice_locked(void)
{
    if (s_bind.notice == NOTICE_PENDING && xiaotai_run(notify_state_owner, NULL) == XIAOTAI_OK)
        s_bind.notice = NOTICE_QUEUED;
}

static uint8_t map_bind_reason(first_reason_t r, uint8_t ui_state, xiaotai_err_t err)
{
    switch (r) {
    case XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH:
        return XIAOTAI_UI_BIND_REASON_IDENTITY_MISMATCH;
    case XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT:
        return XIAOTAI_UI_BIND_REASON_MALFORMED_GRANT;
    case XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED:
        return XIAOTAI_UI_BIND_REASON_SUBSCRIPTION_REJECTED;
    default:
        break;
    }
    if (err == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_UI_BIND_REASON_EXPIRED;
    if (ui_state == XIAOTAI_UI_BIND_FAILED || ui_state == XIAOTAI_UI_BIND_SAVE_FAILED) {
        return XIAOTAI_UI_BIND_REASON_NETWORK;
    }
    return XIAOTAI_UI_BIND_REASON_NONE;
}

static void publish_state_locked(uint8_t state, uint8_t delivery, const char *code)
{
    retire_voice_locked();
    s_bind.state.state = state;
    s_bind.state.delivery = delivery;
    if (state == XIAOTAI_UI_BIND_WAITING && code && code[0]) {
        const size_t n = bounded_length(code, sizeof(s_bind.state.code) - 1U);
        memcpy(s_bind.state.code, code, n);
        s_bind.state.code[n] = '\0';
    } else {
        wipe_bytes(s_bind.state.code, sizeof(s_bind.state.code));
        s_bind.expiry = (xiaotai_cloud_service_expiry){.known = false};
    }
    if (s_bind.env.on_state || s_bind.env.on_expiry) {
        if (s_bind.notice == NOTICE_IDLE) s_bind.notice = NOTICE_PENDING;
        schedule_notice_locked();
    }
    if (state == XIAOTAI_UI_BIND_WAITING && code) request_voice_locked(s_bind.state.code);
}

static void worker_publish_ex(bind_worker_ctx_t *w, uint8_t state, uint8_t delivery, const char *code,
                              const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason,
                              bool mark_idle, bool update_retryable, bool retryable)
{
    if (!lock()) return;
    if (!w->detached && s_bind.worker == w) {
        /* Cancel and publication share the lock. Never flash a late code. */
        if ((state == XIAOTAI_UI_BIND_WAITING || state == XIAOTAI_UI_BIND_PENDING_CONFIRM) &&
            (w->stopping || w->cancel_requested)) {
            unlock();
            return;
        }
        if (state == XIAOTAI_UI_BIND_FAILED && w->cancel_requested) {
            state = XIAOTAI_UI_UNBOUND;
            bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
        }
        if (state == XIAOTAI_UI_UNBOUND) w->cancel_requested = false;
        if (update_retryable) s_bind.receipt_retryable = retryable;
        s_bind.bind_reason = bind_reason;
        if (expiry) {
            s_bind.expiry = *expiry;
            s_bind.code_deadline_us = w->fb.code_deadline_us;
        } else {
            s_bind.expiry = (xiaotai_cloud_service_expiry){.known = false};
        }
        publish_state_locked(state, delivery, code);
        if (mark_idle) {
            s_bind.busy = false;
            xiaotai_signal_give(&s_bind.idle_sig);
        }
    }
    unlock();
}

static void worker_publish(bind_worker_ctx_t *w, uint8_t state, uint8_t delivery, const char *code,
                           bool mark_idle, bool update_retryable, bool retryable)
{
    worker_publish_ex(w, state, delivery, code, NULL, XIAOTAI_UI_BIND_REASON_NONE,
                      mark_idle, update_retryable, retryable);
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

/* BUSY retains the session. Wake on cancel/reset even during backoff, but
 * never let a new attempt or teardown overtake an outstanding close. */
static bool close_attempt_step(bind_worker_ctx_t *w)
{
    first_bind_t *fb = &w->fb;
    if (!fb->session || !fb->service) return true;
    for (unsigned i = 0U; i < 5U && fb->session; ++i) {
        const xiaotai_err_t err = first_bind_close(fb);
        if (err == XIAOTAI_OK) return true;
        if (xiaotai_signal_take(&w->sync->wake, 10U)) {
            /* Cancel may have left a wake behind. Only teardown needs
             * to interrupt this bounded batch of close attempts. */
            if (!lock()) break;
            const bool stop = w->stopping;
            unlock();
            if (stop) break;
        }
    }
    return fb->session == NULL;
}

static void drain_detached(bind_worker_ctx_t *w)
{
    /* Only this detached worker still owns the session. Never interpret
     * a wait timeout as permission to free a callback context. */
    while (!close_attempt_step(w)) (void)xiaotai_signal_take(&w->sync->wake, 100U);
}

/* Withdraw the code immediately. Separate the logical result from the
 * device fence: a slow close must neither hold busy nor admit a new client. */
static void finish_attempt(bind_worker_ctx_t *w, uint8_t state, uint8_t reason)
{
    if (!lock()) return;
    if (s_bind.worker == w && w->fb.session) {
        s_bind.close_pending = true;
        /* wait_idle covers the first bounded close batch. A manual
         * retry can replace this marker, but cannot bypass the drain. */
        w->pending_work = WORK_DRAIN;
    }
    unlock();
    worker_publish_ex(w, state, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL, NULL, reason, true, true, false);
}

static bool worker_aborted(bind_worker_ctx_t *w)
{
    if (!lock()) return true;
    const bool aborted = w->stopping || w->cancel_requested;
    unlock();
    return aborted;
}

static void finish_bound_delivery(bind_worker_ctx_t *w, uint8_t prev_deliv)
{
    const uint8_t deliv = map_delivery(w->fb.delivery, prev_deliv);
    const bool can_retry =
        (deliv == XIAOTAI_UI_DELIVERY_UNKNOWN || deliv == XIAOTAI_UI_DELIVERY_NOT_SENT) &&
        w->fb.session != NULL && w->fb.phase != FIRST_STOPPED;
    bool pending_close = false;
    if (deliv == XIAOTAI_UI_DELIVERY_CONFIRMED || !can_retry) {
        pending_close = !close_attempt_step(w);
    }

    if (lock()) {
        if (!w->detached && s_bind.worker == w) {
            s_bind.close_pending = pending_close;
        }
        unlock();
    }
    worker_publish(w, XIAOTAI_UI_BOUND, deliv, NULL, true, true, can_retry);
}

static void reset_fb_struct(first_bind_t *fb, const xiaotai_live_binding_env_t *env)
{
    memset(fb, 0, sizeof(*fb));
    fb->service = env->service;
    fb->load = env->load;
    fb->install = env->install;
    fb->rebind_generation = env->rebind_generation;
    fb->identity_generation = env->identity_generation;
    fb->replace = env->replace;
    fb->hold = env->hold;
    fb->release = env->release;
}

static xiaotai_err_t check_login_identity(const xiaotai_live_binding_env_t *env);

static bool recover_before_retry(bind_worker_ctx_t *w)
{
    const xiaotai_err_t err = w->env.recover();
    bool stop = true;
    if (lock()) {
        stop = w->stopping || w->detached || s_bind.worker != w;
        unlock();
    }
    if (stop) return false;
    /* An already committed replacement is ready for login, not a second
     * report or an acknowledgement against the discarded grant. */
    const xiaotai_err_t state = err ? err : check_login_identity(&w->env);
    if (!err && state == XIAOTAI_ERR_NOT_FOUND) {
        worker_publish(w, XIAOTAI_UI_BIND_WAITING, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL, false, true, false);
        return true;
    }
    worker_publish(w, state ? XIAOTAI_UI_BIND_SAVE_FAILED : XIAOTAI_UI_BOUND,
                   XIAOTAI_UI_DELIVERY_NOT_SENT, NULL, true, true, false);
    return false;
}

static void deliver_receipt(bind_worker_ctx_t *w, uint32_t step_ms, bool retry)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)step_ms * 1000;
    xiaotai_err_t err = XIAOTAI_ERR_BUSY;
    while (err == XIAOTAI_ERR_BUSY) {
        if (!lock()) break;
        const bool stopping = w->stopping;
        unlock();
        if (stopping) break;
        int64_t left = deadline - xiaotai_time_us();
        if (left <= 0) break;
        const uint32_t wait_ms = (uint32_t)((left + 999) / 1000);
        err = retry ? first_bind_retry(&w->fb, wait_ms) : first_bind_confirm(&w->fb, wait_ms);
        left = deadline - xiaotai_time_us();
        if (err != XIAOTAI_ERR_BUSY || left <= 0) break;
        (void)xiaotai_signal_take(&w->sync->wake, left < 10000 ? (uint32_t)((left + 999) / 1000) : 10U);
    }
}

static void run_start_flow(bind_worker_ctx_t *w)
{
    const xiaotai_live_binding_env_t *env = &w->env;
    const uint32_t step_ms = env->step_timeout_ms ? env->step_timeout_ms : 5000U;
    const uint32_t poll_ms = env->poll_timeout_ms ? env->poll_timeout_ms : 50U;
    char code[sizeof(s_bind.state.code)] = {0};

    reset_fb_struct(&w->fb, env);
    if (worker_aborted(w)) {
        worker_publish(w, XIAOTAI_UI_UNBOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL, true, true, false);
        return;
    }

    xiaotai_err_t err = first_bind_start(&w->fb, env->session, w->fingerprint, code, sizeof code, step_ms);
    if (err != XIAOTAI_OK) {
        const uint8_t br = map_bind_reason(w->fb.reason, XIAOTAI_UI_BIND_FAILED, err);
        wipe_bytes(code, sizeof code);
        finish_attempt(w, XIAOTAI_UI_BIND_FAILED, br);
        return;
    }

    worker_publish_ex(w, XIAOTAI_UI_BIND_WAITING, XIAOTAI_UI_DELIVERY_NOT_SENT, code, &w->fb.expiry,
                      XIAOTAI_UI_BIND_REASON_NONE, false, true, false);
    wipe_bytes(code, sizeof code);

    /* A queue outage cannot extend the receive budget, even when the
     * server supplies no expiry. */
    const int64_t receive_by = xiaotai_time_us() + (int64_t)poll_ms * 1000;
    for (;;) {
        if (!lock()) return;
        const bool stop = w->stopping || w->cancel_requested;
        /* A receive can wait for the whole code lifetime. First get
         * the owner read queued, without blocking cancel or expiry. */
        schedule_notice_locked();
        const int64_t now = xiaotai_time_us();
        if (!stop && (now >= receive_by || (w->fb.expiry.known && now >= w->fb.code_deadline_us))) {
            unlock();
            finish_attempt(w, XIAOTAI_UI_BIND_FAILED, XIAOTAI_UI_BIND_REASON_EXPIRED);
            return;
        }
        if (!stop && s_bind.notice == NOTICE_PENDING) {
            unlock();
            (void)xiaotai_signal_take(&w->sync->wake, 20);
            continue;
        }
        w->receiving = !stop;
        unlock();
        if (stop) {
            finish_attempt(w, XIAOTAI_UI_UNBOUND, XIAOTAI_UI_BIND_REASON_NONE);
            return;
        }
        err = first_bind_receive(&w->fb, (uint32_t)((receive_by - now + 999) / 1000));
        if (!lock()) return;
        w->receiving = false;
        while (w->interrupting) {
            unlock();
            (void)xiaotai_signal_take(&w->sync->wake, XIAOTAI_WAIT_FOREVER);
            if (!lock()) return;
        }
        unlock();
        if (err == XIAOTAI_OK) break;
        if (err == XIAOTAI_ERR_BUSY) {
            (void)xiaotai_signal_take(&w->sync->wake, 10);
            continue;
        }
        finish_attempt(w, XIAOTAI_UI_BIND_FAILED, map_bind_reason(w->fb.reason, XIAOTAI_UI_BIND_FAILED, err));
        return;
    }

    if (env->require_local_confirm) {
        /* Opt-in secondary-development mode (#311): valid grant arrived ->
         * PENDING_CONFIRM (clear code from display) and block waiting for
         * local physical BIND_CONFIRM or BIND_CANCEL (never external). */
        worker_publish(w, XIAOTAI_UI_BIND_PENDING_CONFIRM, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL, false, false, false);

        for (;;) {
            if (!lock()) return;
            const bool stop = w->stopping;
            schedule_stop_locked();
            schedule_notice_locked();
            const bool cancel = w->cancel_requested;
            const bool confirm = w->confirm_requested;
            if (confirm) w->confirm_requested = false;
            unlock();

            if (stop || cancel) {
                finish_attempt(w, XIAOTAI_UI_UNBOUND, XIAOTAI_UI_BIND_REASON_NONE);
                return;
            }
            if (confirm) break;
            (void)xiaotai_signal_take(&w->sync->wake, 50U);
        }
    } else {
        /* Default mode (#311): do NOT publish PENDING_CONFIRM and do NOT wait
         * for local key/touch confirmation. Atomically check stop/cancel with
         * entering SAVING (clearing code from display) so a concurrent cancel
         * during WAITING is never raced. */
        bool abort_before_save = false;
        if (!lock()) return;
        if (w->stopping || w->cancel_requested) {
            abort_before_save = true;
        } else if (!w->detached && s_bind.worker == w) {
            s_bind.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
            publish_state_locked(XIAOTAI_UI_BIND_SAVING, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        }
        unlock();
        if (abort_before_save) {
            finish_attempt(w, XIAOTAI_UI_UNBOUND, XIAOTAI_UI_BIND_REASON_NONE);
            return;
        }
    }

    /* Revalidate grant and perform durable save + matching readback. */
    err = first_bind_save(&w->fb, true);
    if (err != XIAOTAI_OK) {
        const bool storage_err = w->fb.storage_failed || err != XIAOTAI_ERR_INVALID_RESPONSE;
        const uint8_t fail_state = storage_err ? XIAOTAI_UI_BIND_SAVE_FAILED : XIAOTAI_UI_BIND_FAILED;
        const uint8_t br = map_bind_reason(w->fb.reason, fail_state, err);
        finish_attempt(w, fail_state, br);
        return;
    }

    /* Durable commit + readback matched both fields -> BOUND immediately
     * (independent of broker receipt delivery). */
    worker_publish(w, XIAOTAI_UI_BOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL, false, false, false);

    /* If teardown started while first_bind_save() was blocked in storage I/O,
     * unwind immediately without starting a new confirm wait. */
    bool stopping_after_save = true;
    if (lock()) {
        stopping_after_save = w->stopping;
        unlock();
    }
    if (stopping_after_save) {
        return;
    }

    /* Hold verified identity through receipt submission (inside first_bind_confirm),
     * retrying transient BUSY when concurrent login borrows the shared session lock. */
    deliver_receipt(w, step_ms, false);
    finish_bound_delivery(w, XIAOTAI_UI_DELIVERY_NOT_SENT);
}

static void run_retry_receipt(bind_worker_ctx_t *w)
{
    const uint32_t step_ms = w->env.step_timeout_ms ? w->env.step_timeout_ms : 5000U;
    deliver_receipt(w, step_ms, true);

    uint8_t prev_deliv = XIAOTAI_UI_DELIVERY_UNKNOWN;
    if (lock()) {
        prev_deliv = (!w->detached && s_bind.worker == w) ? s_bind.state.delivery : XIAOTAI_UI_DELIVERY_UNKNOWN;
        unlock();
    }
    finish_bound_delivery(w, prev_deliv);
}

static void bind_worker(void *arg)
{
    bind_worker_ctx_t *w = (bind_worker_ctx_t *)arg;
    for (;;) {
        bind_work_t work = WORK_NONE;

        if (!lock()) break;
        if (w->stopping) {
            if (!w->detached && s_bind.worker == w) {
                s_bind.busy = false;
                xiaotai_signal_give(&s_bind.idle_sig);
            }
            unlock();
            break;
        }
        schedule_stop_locked();
        schedule_notice_locked();
        /* A manual retry may arrive as soon as the terminal state is
         * visible. Keep it queued behind the old session's close fence. */
        if (s_bind.close_pending && s_bind.state.state != XIAOTAI_UI_BOUND) {
            work = WORK_DRAIN;
            if (w->cancel_requested && w->pending_work == WORK_START) {
                w->pending_work = WORK_NONE;
                w->cancel_requested = false;
                publish_state_locked(XIAOTAI_UI_UNBOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
                s_bind.busy = false;
                xiaotai_signal_give(&s_bind.idle_sig);
            }
        } else {
            work = w->pending_work;
            w->pending_work = WORK_NONE;
            if (work == WORK_NONE && s_bind.close_pending) {
                work = WORK_CLOSE_BOUND;
                s_bind.busy = true;
            }
        }
        if (work == WORK_START || work == WORK_RECOVER) {
            w->env = w->pending_env;
            memcpy(w->fingerprint, w->pending_fingerprint, sizeof w->fingerprint);
        }
        if (work != WORK_NONE) (void)xiaotai_signal_take(&w->sync->wake, 0);
        unlock();

        if (work == WORK_NONE) {
            (void)xiaotai_signal_take(&w->sync->wake, 50U);
            continue;
        }
        if (work == WORK_RECOVER && !recover_before_retry(w)) continue;
        if (work == WORK_START || work == WORK_RECOVER) {
            run_start_flow(w);
        } else if (work == WORK_RETRY_RECEIPT) {
            run_retry_receipt(w);
        } else if (work == WORK_CLOSE_BOUND) {
            uint8_t prev_deliv = XIAOTAI_UI_DELIVERY_NOT_SENT;
            if (lock()) {
                prev_deliv = (!w->detached && s_bind.worker == w) ? s_bind.state.delivery : XIAOTAI_UI_DELIVERY_NOT_SENT;
                unlock();
            }
            const bool closed = close_attempt_step(w);
            if (closed) {
                if (lock()) {
                    if (!w->detached && s_bind.worker == w) {
                        s_bind.close_pending = false;
                    }
                    unlock();
                }
                worker_publish(w, XIAOTAI_UI_BOUND, prev_deliv, NULL, true, true, false);
            } else {
                /* first_bind_close() already moved fb to FIRST_STOPPED and cleared ref;
                 * keep close_pending active and never restore receipt_retryable during backoff. */
                bool retry = false;
                if (lock()) {
                    if (!w->detached && s_bind.worker == w) {
                        s_bind.close_pending = true;
                        s_bind.receipt_retryable = false;
                        s_bind.busy = false;
                        xiaotai_signal_give(&s_bind.idle_sig);
                    }
                    retry = !w->stopping && w->pending_work == WORK_NONE;
                    unlock();
                }
                if (retry) (void)xiaotai_signal_take(&w->sync->wake, 20U);
            }
        } else if (work == WORK_DRAIN) {
            const bool closed = close_attempt_step(w);
            if (lock()) {
                if (!w->detached && s_bind.worker == w) {
                    s_bind.close_pending = !closed;
                    /* Identity invalidation owns busy until fully closed.
                     * Leave a queued successor and its busy flag intact. */
                    if (w->pending_work == WORK_DRAIN && (closed || !s_bind.busy)) {
                        w->pending_work = WORK_NONE;
                        s_bind.busy = false;
                        xiaotai_signal_give(&s_bind.idle_sig);
                    }
                }
                unlock();
            }
            if (!closed) (void)xiaotai_signal_take(&w->sync->wake, 100U);
        }
    }

    /* Exclusively unwind this worker's own fb before releasing our ref. */
    drain_detached(w);

    if (lock()) {
        w->exited = true;
        if (!w->detached && s_bind.worker == w) {
            s_bind.busy = false;
            xiaotai_signal_give(&s_bind.idle_sig);
        }
        xiaotai_signal_give(&w->sync->done);
        unlock();
    } else {
        xiaotai_signal_give(&w->sync->done);
    }

    /* Release worker ref BEFORE signaling workers_idle so leak checks see
     * the freed context immediately once wait_workers_idle() returns. */
    worker_ctx_release(w);

    worker_finished();

    xiaotai_task_exit();
}

static xiaotai_err_t ensure_worker_locked(void)
{
    if (s_bind.worker && !s_bind.worker->stopping && !s_bind.worker->exited) {
        return XIAOTAI_OK;
    }
    if (s_bind.worker) {
        bind_worker_ctx_t *old = s_bind.worker;
        s_bind.worker = NULL;
        old->detached = true;
        old->stopping = true;
        xiaotai_signal_give(&old->sync->wake);
        worker_ctx_release(old);
    }

    bind_worker_ctx_t *w = (bind_worker_ctx_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, sizeof(*w));
    if (!w) return XIAOTAI_ERR_NO_MEM;
    w->sync = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*w->sync));
    if (!w->sync || xiaotai_signal_init(&w->sync->wake) != XIAOTAI_OK) {
        xiaotai_mem_free(w->sync);
        xiaotai_mem_free(w);
        return XIAOTAI_ERR_NO_MEM;
    }
    if (xiaotai_signal_init(&w->sync->done) != XIAOTAI_OK) {
        xiaotai_signal_deinit(&w->sync->wake);
        xiaotai_mem_free(w->sync);
        xiaotai_mem_free(w);
        return XIAOTAI_ERR_NO_MEM;
    }
    /* 1 ref for s_bind.worker + 1 ref for the bind_worker thread. */
    atomic_init(&w->sync->refs, 2U);
    w->env = s_bind.env;
    memcpy(w->fingerprint, s_bind.fingerprint, sizeof w->fingerprint);

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_bind",
        .entry = bind_worker,
        .arg = w,
        .stack_bytes = xiaotai_mem_has_external() ? LIVE_BIND_STACK_BYTES_EXTERNAL : LIVE_BIND_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err != XIAOTAI_OK) {
        xiaotai_signal_deinit(&w->sync->done);
        xiaotai_signal_deinit(&w->sync->wake);
        xiaotai_mem_free(w->sync);
        wipe_bytes(w, sizeof(*w));
        xiaotai_mem_free(w);
        return err;
    }
    s_bind.worker = w;
    ++s_bind.active_workers;
    return XIAOTAI_OK;
}

/* A server-unbound identity signs the report but is not a usable login. */
static xiaotai_err_t check_login_identity(const xiaotai_live_binding_env_t *env)
{
    first_credentials_t stored = {.device_id = ""};
    const xiaotai_err_t st = env->load(stored.device_id, sizeof stored.device_id,
                                       stored.device_key, sizeof stored.device_key);
    env->service->clear(&stored);
    if (env->rebind_generation && env->rebind_generation()) {
        return st == XIAOTAI_OK ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_INVALID_STATE;
    }
    return st;
}

xiaotai_err_t xiaotai_live_binding_configure(const xiaotai_live_binding_env_t *env)
{
    if (!env || !env->session || !env->fingerprint || !env->fingerprint[0] ||
        !env->service || !env->load || !env->install || !env->hold || !env->release) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const size_t fp_len = bounded_length(env->fingerprint, sizeof(s_bind.fingerprint));
    if (fp_len == 0U || fp_len == sizeof(s_bind.fingerprint)) return XIAOTAI_ERR_INVALID_SIZE;

    const xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (s_bind.busy || s_bind.close_pending || s_bind.receipt_retryable) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    s_bind.env = *env;
    memcpy(s_bind.fingerprint, env->fingerprint, fp_len + 1U);
    s_bind.configured = true;
    ++s_bind.config_epoch;
    unlock();
    return XIAOTAI_OK;
}

/* Only interrupt an in-progress receive. The worker keeps the session
 * borrowed through the callback and handles all subsequent close retries. */
static bool cancel_locked(bind_worker_ctx_t *w)
{
    retire_voice_locked();
    w->cancel_requested = true;
    if (!w->interrupting && w->receiving && w->env.service && w->env.service->close) {
        w->interrupting = true;
        return true;
    }
    xiaotai_signal_give(&w->sync->wake);
    return false;
}

static void interrupt_receive(bind_worker_ctx_t *w)
{
    (void)w->env.service->close(w->env.session);
    if (lock()) {
        w->interrupting = false;
        xiaotai_signal_give(&w->sync->wake);
        unlock();
    }
}

void xiaotai_live_binding_reset_timeout(uint32_t wait_ms)
{
    bind_worker_ctx_t *w = NULL;
    bool interrupt = false;

    if (!lock()) return;
    w = s_bind.worker;
    s_bind.worker = NULL;
    if (w) {
        w->stopping = true;
        interrupt = cancel_locked(w);
        w->detached = true;
    }
    if (!w) schedule_stop_locked();
    memset(&s_bind.env, 0, sizeof s_bind.env);
    wipe_bytes(s_bind.fingerprint, sizeof s_bind.fingerprint);
    wipe_bytes(&s_bind.state, sizeof s_bind.state);
    s_bind.expiry = (xiaotai_cloud_service_expiry){.known = false};
    s_bind.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
    s_bind.configured = false;
    s_bind.busy = false;
    s_bind.receipt_retryable = false;
    s_bind.close_pending = false;
    s_bind.last_generation = 0U;
    ++s_bind.config_epoch;
    s_bind.notice = NOTICE_IDLE;
    unlock();

    stop_retired();
    if (w) {
        if (interrupt) interrupt_receive(w);
        const bool infinite = (wait_ms == XIAOTAI_WAIT_FOREVER);
        const int64_t deadline = infinite ? 0LL : (xiaotai_time_us() + (int64_t)wait_ms * 1000);
        for (;;) {
            if (!lock()) break;
            const bool done = w->exited;
            unlock();
            if (done) break;
            if (!infinite && xiaotai_time_us() >= deadline) break;
            (void)xiaotai_signal_take(&w->sync->done, 20U);
        }
        /* NEVER touch w->fb or w->env here; drop controller ref so w stays
         * valid until bind_worker finishes unwinding and drops its own ref. */
        worker_ctx_release(w);
    }
}

void xiaotai_live_binding_reset(void)
{
    xiaotai_live_binding_reset_timeout(XIAOTAI_WAIT_FOREVER);
    while (xiaotai_live_binding_wait_workers_idle(200U) != XIAOTAI_OK) {
    }
}

xiaotai_err_t xiaotai_live_binding_wait_workers_idle(uint32_t timeout_ms)
{
    if (ensure_sync() != XIAOTAI_OK) return XIAOTAI_OK;
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        stop_retired();
        if (!lock()) return XIAOTAI_OK;
        /* Off-owner reset can race a full or shutting-down owner queue.
         * Retry until the owner has erased the asset or teardown owns it. */
        schedule_stop_locked();
        const unsigned active = s_bind.active_workers + (voice.playing && voice.playing != voice.generation);
        unlock();
        if (active == 0U) return XIAOTAI_OK;
        if (xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
        (void)xiaotai_signal_take(&s_bind.workers_idle, 20U);
    }
}

xiaotai_err_t xiaotai_live_first_bind_start(uint64_t generation)
{
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (!s_bind.configured) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    /* A failed attempt may queue its successor behind WORK_DRAIN.
     * A bound session still owns its receipt until fully closed. */
    if (s_bind.busy || s_bind.receipt_retryable ||
        (s_bind.close_pending && s_bind.state.state == XIAOTAI_UI_BOUND) ||
        s_bind.state.state == XIAOTAI_UI_BIND_WAITING ||
        s_bind.state.state == XIAOTAI_UI_BIND_PENDING_CONFIRM ||
        s_bind.state.state == XIAOTAI_UI_BIND_SAVING) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    if (s_bind.state.state == XIAOTAI_UI_BOUND || generation <= s_bind.last_generation) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const uint64_t epoch = s_bind.config_epoch;
    const xiaotai_live_binding_env_t env = s_bind.env;
    const bool pending = s_bind.notice != NOTICE_IDLE;
    unlock();

    /* An owner-side retry must not overwrite a previous terminal notice
     * that could not yet run on the owner queue. */
    if (pending) notify_state_owner(NULL);
    const xiaotai_err_t id_state = check_login_identity(&env);
    if (id_state == XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
    if (id_state != XIAOTAI_ERR_NOT_FOUND) return id_state;
    const bool signed_retry = env.recover && env.rebind_generation && env.rebind_generation();

    lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (!s_bind.configured || s_bind.config_epoch != epoch || s_bind.busy ||
        s_bind.receipt_retryable || s_bind.state.state == XIAOTAI_UI_BOUND ||
        generation <= s_bind.last_generation) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_err_t werr = ensure_worker_locked();
    if (werr != XIAOTAI_OK) {
        unlock();
        return werr;
    }
    bind_worker_ctx_t *w = s_bind.worker;
    const bool entering = signed_retry && s_bind.state.state == XIAOTAI_UI_UNBOUND && !s_bind.state.generation;
    s_bind.last_generation = generation;
    s_bind.state.generation = generation;
    s_bind.busy = true;
    s_bind.receipt_retryable = false;
    w->cancel_requested = false;
    w->confirm_requested = false;
    w->pending_env = s_bind.env;
    memcpy(w->pending_fingerprint, s_bind.fingerprint, sizeof w->pending_fingerprint);
    const bool recover = signed_retry && s_bind.state.state == XIAOTAI_UI_BIND_SAVE_FAILED;
    w->pending_work = recover ? WORK_RECOVER : WORK_START;
    s_bind.bind_reason = entering ? XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND : XIAOTAI_UI_BIND_REASON_NONE;
    publish_state_locked(recover ? XIAOTAI_UI_BIND_SAVING : XIAOTAI_UI_BIND_WAITING,
                         XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
    xiaotai_signal_give(&w->sync->wake);
    unlock();

    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_binding_action(uint8_t action, uint64_t generation, bool from_external)
{
    if (from_external) return XIAOTAI_ERR_NOT_ALLOWED;
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (!s_bind.configured || generation != s_bind.state.generation) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }

    switch (action) {
    case XIAOTAI_UI_BIND_REPLAY_CODE: {
        if (s_bind.state.state != XIAOTAI_UI_BIND_WAITING || s_bind.state.code[0] == '\0' ||
            !s_bind.worker || s_bind.worker->cancel_requested) {
            unlock();
            return XIAOTAI_ERR_INVALID_STATE;
        }
        char code_copy[sizeof(s_bind.state.code)] = {0};
        memcpy(code_copy, s_bind.state.code, sizeof code_copy);
        const xiaotai_live_binding_replay_fn replay_cb = s_bind.env.on_replay_code;
        void *cb_ctx = s_bind.env.on_state_ctx;
        unlock();
        /* A previous code may still have a queued stop on this owner. */
        stop_retired();
        if (replay_cb) replay_cb(code_copy, cb_ctx);
        wipe_bytes(code_copy, sizeof code_copy);
        return XIAOTAI_OK;
    }
    case XIAOTAI_UI_BIND_CONFIRM:
        if (!s_bind.worker ||
            s_bind.state.state != XIAOTAI_UI_BIND_PENDING_CONFIRM ||
            s_bind.worker->confirm_requested || s_bind.worker->cancel_requested) {
            unlock();
            return XIAOTAI_ERR_INVALID_STATE;
        }
        /* Commit to SAVING under the same lock that admits cancellation. */
        s_bind.worker->confirm_requested = true;
        s_bind.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
        publish_state_locked(XIAOTAI_UI_BIND_SAVING, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        xiaotai_signal_give(&s_bind.worker->sync->wake);
        unlock();
        return XIAOTAI_OK;

    case XIAOTAI_UI_BIND_CANCEL: {
        if (!s_bind.worker ||
            (s_bind.state.state != XIAOTAI_UI_BIND_WAITING &&
             s_bind.state.state != XIAOTAI_UI_BIND_PENDING_CONFIRM) ||
            s_bind.worker->cancel_requested || s_bind.worker->confirm_requested) {
            unlock();
            return XIAOTAI_ERR_INVALID_STATE;
        }
        bind_worker_ctx_t *w = s_bind.worker;
        const bool interrupt = cancel_locked(w);
        unlock();
        if (interrupt) interrupt_receive(w);
        stop_retired();
        return XIAOTAI_OK;
    }

    case XIAOTAI_UI_BIND_RETRY: {
        if (s_bind.busy) {
            unlock();
            return XIAOTAI_ERR_BUSY;
        }
        if (s_bind.state.state == XIAOTAI_UI_BOUND) {
            /* Never retry after broker confirmation or once close has started. */
            if (!s_bind.worker || s_bind.close_pending ||
                s_bind.state.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED ||
                (s_bind.state.delivery != XIAOTAI_UI_DELIVERY_UNKNOWN &&
                 s_bind.state.delivery != XIAOTAI_UI_DELIVERY_NOT_SENT) ||
                !s_bind.receipt_retryable) {
                unlock();
                return XIAOTAI_ERR_INVALID_STATE;
            }
            s_bind.busy = true;
            s_bind.close_pending = false;
            s_bind.worker->pending_work = WORK_RETRY_RECEIPT;
            xiaotai_signal_give(&s_bind.worker->sync->wake);
            unlock();
            return XIAOTAI_OK;
        }
        if (s_bind.state.state == XIAOTAI_UI_BIND_SAVE_FAILED ||
            s_bind.state.state == XIAOTAI_UI_BIND_FAILED ||
            s_bind.state.state == XIAOTAI_UI_UNBOUND) { /* cancelled */
            const uint64_t epoch = s_bind.config_epoch;
            const xiaotai_live_binding_env_t env = s_bind.env;
            unlock();
            /* Recheck storage before starting a fresh attempt. */
            const xiaotai_err_t id_st = check_login_identity(&env);
            if (id_st == XIAOTAI_OK) {
                lerr = lock_err();
                if (lerr != XIAOTAI_OK) return lerr;
                if (!s_bind.configured || s_bind.config_epoch != epoch ||
                    generation != s_bind.state.generation) {
                    unlock();
                    return XIAOTAI_ERR_INVALID_STATE;
                }
                if (s_bind.busy || s_bind.close_pending) {
                    unlock();
                    return XIAOTAI_ERR_BUSY;
                }
                if (s_bind.state.state != XIAOTAI_UI_BIND_SAVE_FAILED &&
                    s_bind.state.state != XIAOTAI_UI_BIND_FAILED &&
                    s_bind.state.state != XIAOTAI_UI_UNBOUND) {
                    unlock();
                    return XIAOTAI_ERR_INVALID_STATE;
                }
                s_bind.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
                publish_state_locked(XIAOTAI_UI_BOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
                unlock();
                return XIAOTAI_OK;
            }
            if (id_st != XIAOTAI_ERR_NOT_FOUND) return id_st;
            lerr = lock_err();
            if (lerr != XIAOTAI_OK) return lerr;
            if (!s_bind.configured || s_bind.config_epoch != epoch ||
                generation != s_bind.state.generation) {
                unlock();
                return XIAOTAI_ERR_INVALID_STATE;
            }
            if (s_bind.busy) {
                unlock();
                return XIAOTAI_ERR_BUSY;
            }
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

xiaotai_err_t xiaotai_live_binding_close_bound(void)
{
    const xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (s_bind.busy) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    if (s_bind.state.state != XIAOTAI_UI_BOUND || !s_bind.worker) {
        unlock();
        return XIAOTAI_OK;
    }
    if (!s_bind.receipt_retryable && !s_bind.close_pending) {
        unlock();
        return XIAOTAI_OK;
    }
    /* first_bind_close() immediately transitions phase to FIRST_STOPPED and wipes ref,
     * so receipt retry is permanently ended once closing begins. */
    s_bind.receipt_retryable = false;
    s_bind.close_pending = true;
    s_bind.busy = true;
    s_bind.worker->pending_work = WORK_CLOSE_BOUND;
    xiaotai_signal_give(&s_bind.worker->sync->wake);
    unlock();
    return XIAOTAI_OK;
}

bool xiaotai_live_binding_close_pending(void)
{
    if (!lock()) return false;
    const bool pending = s_bind.close_pending;
    unlock();
    return pending;
}

uint64_t xiaotai_live_binding_last_generation(void)
{
    if (!lock()) return 0U;
    const uint64_t generation = s_bind.last_generation;
    unlock();
    return generation;
}

xiaotai_err_t xiaotai_live_binding_state(xiaotai_ui_binding_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    *out = s_bind.state;
    unlock();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_binding_expiry(xiaotai_cloud_service_expiry *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    *out = remaining_locked();
    unlock();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_binding_mark_unbound(void)
{
    xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (!s_bind.configured) {
        unlock();
        return XIAOTAI_OK;
    }
    if (s_bind.busy || s_bind.close_pending) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    const uint64_t epoch = s_bind.config_epoch;
    const xiaotai_live_binding_env_t env = s_bind.env;
    unlock();

    const xiaotai_err_t id_state = check_login_identity(&env);
    if (id_state == XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
    if (id_state != XIAOTAI_ERR_NOT_FOUND) return id_state;

    lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (!s_bind.configured) {
        unlock();
        return XIAOTAI_OK;
    }
    if (s_bind.config_epoch != epoch) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (s_bind.busy || s_bind.close_pending) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    const bool need_close = s_bind.receipt_retryable && s_bind.worker &&
                            !s_bind.worker->stopping && !s_bind.worker->exited;
    retire_voice_locked();
    s_bind.receipt_retryable = false;
    s_bind.state.state = XIAOTAI_UI_UNBOUND;
    s_bind.state.generation = 0U; /* Identity invalidation is not user cancellation. */
    s_bind.state.delivery = XIAOTAI_UI_DELIVERY_NOT_SENT;
    s_bind.expiry = (xiaotai_cloud_service_expiry){.known = false};
    s_bind.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
    wipe_bytes(s_bind.state.code, sizeof(s_bind.state.code));
    if (need_close) {
        s_bind.busy = true;
        s_bind.close_pending = true;
        s_bind.worker->pending_work = WORK_DRAIN;
        xiaotai_signal_give(&s_bind.worker->sync->wake);
    }
    unlock();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_binding_recover_login(void)
{
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t lerr = lock_err();
    if (lerr != XIAOTAI_OK) return lerr;
    if (!s_bind.configured) {
        unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (s_bind.busy || s_bind.close_pending || s_bind.receipt_retryable) {
        unlock();
        return XIAOTAI_ERR_BUSY;
    }
    const uint64_t epoch = s_bind.config_epoch;
    const xiaotai_live_binding_env_t env = s_bind.env;
    char fp[18];
    memcpy(fp, s_bind.fingerprint, sizeof fp);
    s_bind.busy = true;
    ++s_bind.active_workers;
    unlock();

    first_bind_t login_ctx;
    reset_fb_struct(&login_ctx, &env);
    const uint32_t step_ms = env.step_timeout_ms ? env.step_timeout_ms : 5000U;
    const xiaotai_err_t err = first_bind_login(&login_ctx, env.session, fp, step_ms);
    wipe_bytes(fp, sizeof fp);

    lerr = lock_err();
    if (lerr != XIAOTAI_OK) return err == XIAOTAI_OK ? lerr : err;
    const bool same_epoch = (s_bind.config_epoch == epoch);
    const bool valid = same_epoch && s_bind.configured && s_bind.busy &&
                       !s_bind.close_pending && !s_bind.receipt_retryable;
    if (same_epoch && s_bind.busy) {
        s_bind.busy = false;
        xiaotai_signal_give(&s_bind.idle_sig);
    }
    xiaotai_err_t out_err = err;
    if (err == XIAOTAI_OK) {
        if (valid) {
            if (s_bind.state.generation == 0U) {
                s_bind.last_generation = s_bind.last_generation + 1U;
                s_bind.state.generation = s_bind.last_generation;
            }
            s_bind.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
            publish_state_locked(XIAOTAI_UI_BOUND, XIAOTAI_UI_DELIVERY_NOT_SENT, NULL);
        } else {
            out_err = XIAOTAI_ERR_INVALID_STATE;
        }
    }
    if (--s_bind.active_workers == 0U) xiaotai_signal_give(&s_bind.workers_idle);
    const bool pending = out_err == XIAOTAI_OK && s_bind.notice == NOTICE_PENDING;
    unlock();
    if (pending) notify_state_owner(NULL); /* Login may have no worker. */
    return out_err;
}

xiaotai_err_t xiaotai_live_binding_wait_idle(uint32_t timeout_ms)
{
    const xiaotai_err_t err = ensure_sync();
    if (err != XIAOTAI_OK) return err;
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        const xiaotai_err_t lerr = lock_err();
        if (lerr != XIAOTAI_OK) return lerr;
        const bool is_busy = s_bind.busy ||
                             (s_bind.worker && s_bind.worker->pending_work == WORK_DRAIN);
        unlock();
        if (!is_busy) return XIAOTAI_OK;
        if (xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
        (void)xiaotai_signal_take(&s_bind.idle_sig, 20U);
    }
}
