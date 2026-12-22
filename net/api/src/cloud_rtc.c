// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/rtc_backend.h"
#ifdef XIAOTAI_CLOUD_TIRTC
#include "xiaotai/rtc_tirtc.h"
#endif

typedef xiaotai_cloud_service_rtc_mode Mode;
typedef xiaotai_cloud_service_rtc_state State;
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name

/* One backend per process. Only the holder touches the generation watermark. */
static atomic_bool occupied;
static uint64_t highest;

enum Phase { STARTING, READY, WRITING, PENDING, DIALING, CONNECTED, CLOSING };
typedef struct CloudRtc {
    Session *session;
    uint64_t generation;
    Mode mode;
    xiaotai_task_t task;
    xiaotai_signal_t wake;
    atomic_bool cancel, done;
    atomic_int phase;
    /* Published together by WRITING -> PENDING. */
    xiaotai_api_ai_t access;
    bool device;
    /* Owner only, including inline callbacks. */
    bool started, stopped, ended, expired;
    int64_t deadline;
    xiaotai_rtc_conn_t conn;
    xiaotai_err_t result;
} Run;

static void wake(void *ctx)
{
    /* Also called synchronously inside poll. Never dispatch work inline. */
    Run *r = ctx;
    xiaotai_signal_give(&r->wake);
}

static xiaotai_rtc_backend_t backend(Run *r)
{
#ifdef XIAOTAI_CLOUD_TIRTC
    return xiaotai_rtc_tirtc(
        &(xiaotai_rtc_tirtc_config_t){.wake = wake, .wake_ctx = r, .accept_inbound = r->mode == RTC(LISTEN)});
#else
    (void)r;
    return (xiaotai_rtc_backend_t){0};
#endif
}

static xiaotai_err_t mapped(xiaotai_err_t e)
{
    switch (e) {
    case XIAOTAI_OK:
    case XIAOTAI_ERR_BUSY:
    case XIAOTAI_ERR_INVALID_ARG:
    case XIAOTAI_ERR_INVALID_SIZE:
    case XIAOTAI_ERR_INVALID_STATE:
    case XIAOTAI_ERR_TIMEOUT:
    case XIAOTAI_ERR_NO_MEM:
    case XIAOTAI_ERR_INVALID_RESPONSE:
        return e;
    default:
        return XIAOTAI_FAIL;
    }
}

static void system_event(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    Run *r = ctx;
    (void)detail;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) {
        if (!r->started && !left_ms(r->deadline))
            r->expired = true;
        r->started = true;
    } else {
        /* Check before clearing the handle: a timely result can precede
         * STOPPED in the very same poll, before drive advances the phase. */
        if (!r->ended && !atomic_load(&r->cancel)) {
            int phase = atomic_load(&r->phase);
            if (((phase == STARTING && !r->started) || (phase == DIALING && !r->conn)) &&
                !left_ms(r->deadline))
                r->expired = true;
            r->result = XIAOTAI_FAIL;
        }
        r->stopped = true;
        r->conn = 0;
    }
}

static xiaotai_err_t reason_error(xiaotai_rtc_end_t reason)
{
    if (reason == XIAOTAI_RTC_END_TIMEOUT)
        return XIAOTAI_ERR_TIMEOUT;
    if (reason == XIAOTAI_RTC_END_LOCAL || reason == XIAOTAI_RTC_END_REMOTE)
        return XIAOTAI_OK;
    return XIAOTAI_FAIL;
}

static void connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason,
                      int detail)
{
    Run *r = ctx;
    (void)detail;
    if (request != 1 || r->mode != RTC(DIAL) || r->stopped || r->conn)
        return;
    /* Keep even a late handle for disconnect. Timestamp the upcall, not
     * the return of poll, which can deliver other events in the same batch. */
    if (!left_ms(r->deadline))
        r->expired = true;
    if (conn)
        r->conn = conn;
    else {
        r->ended = true;
        r->result = reason_error(reason);
    }
}

static void inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (r->mode == RTC(LISTEN) && !r->stopped && !r->conn)
        r->conn = conn;
}

static void ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    Run *r = ctx;
    (void)detail;
    if (r->conn == conn) {
        r->ended = true;
        r->result = reason_error(reason);
    }
}

static void closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (r->conn == conn) {
        r->conn = 0;
        r->ended = true;
    }
}

static xiaotai_err_t emit(Run *r, State state)
{
    xiaotai_cloud_service_rtc_event event = {
        .generation = r->generation, .state = state, .result = state == RTC(ENDED) ? r->result : XIAOTAI_OK};
    return mapped(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &event, sizeof event));
}

static void drive(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    while (!atomic_load(&r->cancel)) {
        unsigned progress = b.ops->poll ? b.ops->poll(b.self) : 0;
        if (r->expired) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (r->stopped || r->ended || atomic_load(&r->cancel))
            break;
        int phase = atomic_load(&r->phase);
        if (phase == STARTING && r->started) {
            atomic_store(&r->phase, READY);
            if ((r->result = emit(r, RTC(READY))))
                break;
            continue;
        }
        if (phase == PENDING) {
            atomic_store(&r->phase, DIALING);
            r->deadline = after_ms(r->session->opts.http_ms);
            xiaotai_err_t (*dial)(void *, const char *, const char *, uint32_t, int *) =
                r->device ? b.ops->connect : b.ops->connect_service;
            xiaotai_err_t e = dial ? dial(b.self, r->access.peer, r->access.token, 1, &detail) : XIAOTAI_FAIL;
            if (e) {
                r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        if (r->conn && (phase == DIALING || (phase == READY && r->mode == RTC(LISTEN)))) {
            atomic_store(&r->phase, CONNECTED);
            if ((r->result = emit(r, RTC(CONNECTED))))
                break;
        } else if ((phase == STARTING || phase == DIALING) && !left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        /* A synchronous re-arm can keep the signal permanently set while
         * a lower priority producer still holds its pin. Block a tick. */
        if (xiaotai_signal_take(&r->wake, 20) && !progress)
            xiaotai_delay_ms(1);
    }
}

static void drain(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    bool stopping = false;
    while (!r->stopped) {
        if (r->conn) {
            b.ops->disconnect(b.self, r->conn, &detail);
            r->conn = 0;
        }
        if (!stopping && !r->stopped)
            stopping = !b.ops->stop(b.self, &detail);
        if (!r->stopped && b.ops->poll)
            b.ops->poll(b.self);
        if (!r->stopped) {
            /* A re-arming poll or a rejected stop must still let producers run. */
            if (xiaotai_signal_take(&r->wake, 20))
                xiaotai_delay_ms(1);
        }
    }
    /* The SDK callback ABI has no run identifier. As in the adapter, uninit
     * must join producers and no old callback may first enter after restart. */
    b.ops->uninit(b.self);
}

static void owner(void *arg)
{
    Run *r = arg;
    /* Login owns this identity copy. Login replacement and session release
     * both require done, so the owner can borrow it without taking the gate. */
    Session *s = r->session;
    xiaotai_rtc_backend_t b = backend(r);
    xiaotai_rtc_start_t options = {.device_id = s->device,
                                   .device_secret = s->device_secret,
                                   .endpoint = service(s, "tirtc"),
                                   .client_id = s->rtc_client_id[0] ? s->rtc_client_id : NULL,
                                   .links = 1};
    xiaotai_rtc_upcalls_t up = {.ctx = r,
                                .on_system = system_event,
                                .on_connected = connected,
                                .on_inbound = inbound,
                                .on_closed = closed,
                                .on_ended = ended};
    int detail = 0;
    r->deadline = after_ms(s->opts.http_ms);
    xiaotai_err_t e = b.ops ? b.ops->start(b.self, &options, &up, &detail) : XIAOTAI_FAIL;
    if (e)
        r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
    else
        drive(r, b);

    /* Never erase the command while the caller is pinning its access. */
    for (;;) {
        int phase = atomic_load(&r->phase);
        if (phase == WRITING)
            xiaotai_signal_take(&r->wake, 20);
        else if (atomic_compare_exchange_weak(&r->phase, &phase, CLOSING))
            break;
    }
    emit(r, RTC(ENDED));
    if (!e)
        drain(r, b);
    erase(&r->access, sizeof r->access);
    emit(r, RTC(CLOSED));
    atomic_store(&occupied, false);
    atomic_store(&r->done, true); /* final access; session caller reclaims */
    xiaotai_task_exit();
}

void cloud_rtc_collect(Session *s)
{
    Run *r = s->rtc;
    if (!r || !atomic_load(&r->done))
        return;
    xiaotai_signal_deinit(&r->wake);
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    s->rtc = NULL;
}

bool cloud_rtc_drain(Session *s)
{
    cloud_rtc_collect(s);
    if (!s->rtc)
        return true;
    atomic_store(&s->rtc->cancel, true);
    wake(s->rtc);
    return false;
}

static xiaotai_err_t launch(Session *s, Mode mode, uint64_t generation)
{
    if (generation <= highest)
        return XIAOTAI_ERR_INVALID_STATE;
    Run *r = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r);
    if (!r)
        return XIAOTAI_ERR_NO_MEM;
    r->session = s;
    r->generation = generation;
    r->mode = mode;
    atomic_init(&r->phase, STARTING);
    atomic_init(&r->cancel, false);
    atomic_init(&r->done, false);
    xiaotai_err_t e = xiaotai_signal_init(&r->wake);
    if (!e) {
        xiaotai_task_config_t cfg = {.name = "cloud_rtc",
                                     .entry = owner,
                                     .arg = r,
                                     .stack_bytes = 12288,
                                     .priority = 4,
                                     .core = XIAOTAI_CORE_ANY};
        uint64_t previous = highest;
        highest = generation;
        e = xiaotai_task_create(&cfg, &r->task);
        if (e) {
            highest = previous;
            xiaotai_signal_deinit(&r->wake);
        }
    }
    if (e) {
        xiaotai_mem_free(r);
        return mapped(e);
    }
    s->rtc = r;
    s->last_rtc = generation;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_rtc_start(Session *s, Mode mode, uint64_t generation)
{
    if (!generation || (mode != RTC(IDLE) && mode != RTC(DIAL) && mode != RTC(LISTEN)))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    cloud_rtc_collect(s);
    if (mode == RTC(IDLE)) {
        if (s->last_rtc != generation)
            e = XIAOTAI_ERR_INVALID_STATE;
        else if (!cloud_rtc_drain(s))
            e = XIAOTAI_ERR_BUSY;
    } else if (s->rtc || atomic_exchange(&occupied, true))
        e = XIAOTAI_ERR_BUSY;
    else {
        e = launch(s, mode, generation);
        if (e)
            atomic_store(&occupied, false);
    }
    return cloud_leave(s, BUSINESS, e);
}

xiaotai_err_t xiaotai_cloud_service_rtc_connect(Session *s, uint64_t generation,
                                                xiaotai_cloud_service_access_ref ref)
{
    if (!generation)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->mode != RTC(DIAL) || generation != r->generation || atomic_load(&r->cancel))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    int phase = atomic_load(&r->phase);
    if (phase == PENDING || phase == DIALING)
        e = XIAOTAI_ERR_BUSY;
    else if (phase != READY || !s->access.token[0] || ref.opaque[0] != s->serial ||
             ref.opaque[1] != s->access_generation ||
             !atomic_compare_exchange_strong(&r->phase, &phase, WRITING))
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        r->device = s->device_access;
        r->access = s->access;
        invalidate_access(s);
        atomic_store(&r->phase, PENDING);
        wake(r);
    }
    return cloud_leave(s, BUSINESS, e);
}
