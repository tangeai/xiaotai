// SPDX-License-Identifier: MIT
#pragma once
/* Private to cloud_rtc_control.c. All SDK downcalls run on the current RTC owner. */
static xiaotai_err_t wait_control(Run *r);

/* Only post a bounded copy. The owner parses it outside the SDK callback.
 * On timeout the owner still owns the mailbox until completion or uninit. */
enum { REJECT_BODY_BYTES = 2304 };
typedef struct RejectReply {
    atomic_bool ready;
    bool detached; /* Owner only. The control slot has already been released. */
    xiaotai_err_t result;
    int detail;
    char *body;
} RejectReply;

static void reject_reply(void *ctx, xiaotai_err_t result, int detail, const char *body)
{
    RejectReply *reply = ctx;
    reply->result = result;
    reply->detail = detail;
    if (body) {
        size_t n = 0;
        while (n < REJECT_BODY_BYTES && body[n]) ++n;
        if (n == REJECT_BODY_BYTES) reply->result = XIAOTAI_ERR_INVALID_RESPONSE;
        else memcpy(reply->body, body, n + 1);
    }
    atomic_store_explicit(&reply->ready, true, memory_order_release);
}

static xiaotai_err_t reject_result(RejectReply *reply)
{
    /* Completion means admission succeeded. Even a transport-side BUSY
     * here must not invite a second submission of this notification. */
    if (reply->result == XIAOTAI_ERR_BUSY) return XIAOTAI_FAIL;
    if (!reply->body[0]) return reply->result;
    int64_t code = 0;
    const bool valid = !xiaotai_api_code(reply->body, strlen(reply->body), &code);
    if (reply->result == XIAOTAI_ERR_INVALID_RESPONSE && reply->detail == 410 &&
        valid && code == XIAOTAI_API_CODE_UNBOUND)
        return XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND;
    if (reply->result) return reply->result;
    if (!valid) return XIAOTAI_ERR_INVALID_RESPONSE;
    return code == 0 || code == XIAOTAI_API_CODE_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

void cloud_rtc_release_reply(RejectReply *reply)
{
    erase(reply->body, REJECT_BODY_BYTES);
    xiaotai_mem_free(reply->body);
    erase(reply, sizeof *reply);
    xiaotai_mem_free(reply);
}

static xiaotai_err_t submit_rejection(xiaotai_rtc_backend_t b, const char *body, RejectReply **out)
{
    xiaotai_rtc_service_request_t request = xiaotai_rtc_service_request_op(b.ops);
    if (!request) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* Atomic publication must stay in internal RAM on Cortex-M. */
    RejectReply *reply = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *reply);
    if (!reply) return XIAOTAI_ERR_NO_MEM;
    reply->body = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, REJECT_BODY_BYTES);
    if (!reply->body) {
        xiaotai_mem_free(reply);
        return XIAOTAI_ERR_NO_MEM;
    }
    atomic_init(&reply->ready, false);
    int detail = 0;
    xiaotai_err_t e = request(b.self, CLOUD_REJECT_PATH, body, NULL, reject_reply, reply, &detail);
    if (!e) *out = reply;
    else cloud_rtc_release_reply(reply);
    return e == XIAOTAI_ERR_INVALID_SIZE ? XIAOTAI_ERR_INVALID_RESPONSE : e;
}

#if XIAOTAI_CLOUD_TIRTC
/* A notification shares admission with call setup. Bound the wait for
 * a missing reply independently of the ordinary HTTP budget. */
static int64_t rejection_deadline(Session *s)
{
    const uint32_t ms = s->data->opts.http_ms;
    return after_ms(ms < 1000U ? ms : 1000U);
}

typedef struct { bool started, stopped; } IdleStack;

static void idle_system(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    (void)detail;
    IdleStack *stack = ctx;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) stack->started = true;
    else stack->stopped = true;
}

/* The notice worker owns an otherwise idle SDK. Never borrow its stack as
 * wake_ctx. Only confirmed STOPPED permits release and another RTC start. */
static xiaotai_err_t idle_rejection(Session *s, const char *body)
{
    if (!cloud_rtc_acquire()) return XIAOTAI_ERR_BUSY;
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&(xiaotai_rtc_tirtc_config_t){.wake = NULL});
    if (!xiaotai_rtc_service_request_op(b.ops)) {
        cloud_rtc_release();
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    IdleStack stack = {.started = false};
    const xiaotai_rtc_upcalls_t up = {.ctx = &stack, .on_system = idle_system};
    const xiaotai_rtc_start_t options = start_options(s);
    const int64_t deadline = rejection_deadline(s);
    int detail = 0;
    xiaotai_err_t e = b.ops->start(b.self, &options, &up, &detail);
    if (e) {
        /* A rollback timeout with no SDK detail quarantines the singleton. */
        if (e != XIAOTAI_ERR_TIMEOUT || detail) cloud_rtc_release();
        return mapped(e);
    }
    RejectReply *reply = NULL;
    while (!stack.stopped && left_ms(deadline)) {
        if (b.ops->poll) b.ops->poll(b.self);
        if (stack.stopped) break;
        if (stack.started && !reply) {
            e = submit_rejection(b, body, &reply);
            if (e) break;
        }
        if (reply && atomic_load_explicit(&reply->ready, memory_order_acquire)) break;
        (void)xiaotai_task_wait_notify(10);
    }
    if (!e) {
        if (!left_ms(deadline)) e = XIAOTAI_ERR_TIMEOUT;
        else if (stack.stopped) e = XIAOTAI_ERR_INVALID_STATE;
        else e = reject_result(reply);
    }
    bool accepted = false;
    while (!stack.stopped) {
        if (!accepted) accepted = !b.ops->stop(b.self, &detail);
        if (!stack.stopped && b.ops->poll) b.ops->poll(b.self);
        if (!stack.stopped) (void)xiaotai_task_wait_notify(20);
    }
    b.ops->uninit(b.self);
    if (reply) cloud_rtc_release_reply(reply);
    cloud_rtc_release();
    return e;
}
#endif

xiaotai_err_t cloud_reject_invite(Session *s, const char *body)
{
#if XIAOTAI_CLOUD_TIRTC
    if (!service(s, "tirtc")) return XIAOTAI_ERR_NOT_FOUND;
    Run *r = s->rtc;
    if (!r || run_is_done(r)) return idle_rejection(s, body);
    if (stopping(r) || run_phase_get(r) == STARTING || xiaotai_task_is_current(&r->task)) return XIAOTAI_ERR_BUSY;
    Request *q = &r->control;
    if (!req_state_cas(r, FREE, BUILDING)) return XIAOTAI_ERR_BUSY;
    size_t n = strlen(body) + 1;
    q->rejection = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, n);
    if (!q->rejection) {
        req_state_set(r, FREE);
        return XIAOTAI_ERR_NO_MEM;
    }
    q->rejection_size = n;
    memcpy(q->rejection, body, n);
    q->op = REJECT_INVITE;
    q->deadline = rejection_deadline(s);
    req_state_set(r, QUEUED);
    return wait_control(r);
#else
    (void)s;
    (void)body;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
/* Owner only, once between sealing the generation and disconnecting it.
 * IDLE is also used to collect remote ends. Consume already queued SDK
 * events and check the MQTT invitation fence before sending anything. */
void cloud_rtc_hangup_voip(Run *r, xiaotai_rtc_backend_t b)
{
    xiaotai_critical_enter(&r->lock);
    const bool active_call = r->cancel == CANCEL_CONNECTED;
    xiaotai_critical_exit(&r->lock);
    if (!active_call || !r->invitation || r->voip_state != CONFIRMED ||
        r->result || r->delivery_failed || !b.ops->command)
        return;
    if (b.ops->poll) b.ops->poll(b.self);
    if (r->ended || r->stopped || !r->conn || r->voip_state == PEER_LEFT) return;
    Session *s = r->session;
    signal_lock(s);
    const bool active = r->invitation_epoch == online_generation(s) &&
                        r->invitation == s->data->signals.rtc_invitation;
    signal_unlock(s);
    if (!active || session_draining(s)) return;

    static const uint8_t body[] = "{\"reason\":0}";
    int detail = 0;
    if (b.ops->command(b.self, r->conn, HANGUP_WORD, body, sizeof body - 1, &detail)) return;
    /* A wake can be stale or come from a duplicate IDLE. Give the SDK a
     * full send window unless this connection has already gone away. */
    const int64_t deadline = after_ms(120);
    while (r->conn && !r->ended && !r->stopped) {
        const uint32_t left = left_ms(deadline);
        if (!left || !xiaotai_signal_take(&r->wake, left)) break;
        if (b.ops->poll) b.ops->poll(b.self);
    }
}

static bool collect_rejection(Run *r)
{
    if (!r->reply) return false;
    Request *q = &r->control;
    if (atomic_load_explicit(&r->reply->ready, memory_order_acquire)) {
        RejectReply *reply = r->reply;
        r->reply = NULL;
        if (!reply->detached)
            complete(r, q, left_ms(q->deadline) ? reject_result(reply) : XIAOTAI_ERR_TIMEOUT);
        cloud_rtc_release_reply(reply);
    } else if (!r->reply->detached) {
        /* A timed-out waiter has relinquished this slot. Retain only the
         * callback mailbox, so unrelated commands can run immediately. */
        if (!req_state_cas(r, ABANDONED, BUILDING)) return true;
        r->reply->detached = true;
        release_request(r, q);
        req_state_set(r, FREE);
    }
    return false;
}
