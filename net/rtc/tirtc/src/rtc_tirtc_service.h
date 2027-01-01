// SPDX-License-Identifier: MIT
#pragma once
/* The SDK returns the status separately from its optional body callback.
 * Only one owner can be inside admission. Stage inline bodies until its
 * return distinguishes a local failure from a remote completion. Later
 * callbacks borrow SDK bytes directly, pinned like the frame producers.
 * A cookie, never a context pointer, can safely outlive a cancelled run. */
enum { SERVICE_SLOTS = 4, EARLY_BODY_BYTES = 4096 };
typedef struct {
    uintptr_t id;
    xiaotai_rtc_service_callback_t callback;
    void *ctx;
    int64_t expires;
} service_t;
static service_t services[SERVICE_SLOTS];
static uintptr_t service_serial;
static unsigned service_callbacks;
static int64_t next_expiry; /* owner only, no clock reads when idle */
static struct {
    uintptr_t id;
    char *body;
    bool received, oversized;
} submitting;

static void service_reply(const char *body, void *user)
{
    if (!rtc_tirtc_enter_callback(false)) return;
    const uintptr_t id = (uintptr_t)user;
    service_t reply = {.id = 0};
    size_t n = 0;
    while (body && n < EARLY_BODY_BYTES && body[n]) ++n;
    xiaotai_critical_enter(&s.lock);
    if (id == submitting.id) {
        if (!submitting.received) {
            submitting.received = true;
            if (body && *body) {
                submitting.oversized = n == EARLY_BODY_BYTES;
                if (!submitting.oversized) memcpy(submitting.body, body, n + 1);
            }
        }
    } else if (s.admission & GATE_OPEN) {
        for (unsigned i = 0; i < SERVICE_SLOTS; ++i) {
            if (services[i].id != id) continue;
            ++service_callbacks;
            reply = services[i];
            services[i] = (service_t){.id = 0};
            break;
        }
    }
    xiaotai_critical_exit(&s.lock);
    if (reply.callback) {
        reply.callback(reply.ctx, XIAOTAI_OK, 0, n ? body : NULL);
        xiaotai_critical_enter(&s.lock);
        const bool last = --service_callbacks == 0;
        xiaotai_critical_exit(&s.lock);
        if (last) xiaotai_signal_give(&s.drained);
    }
    rtc_tirtc_leave_callback(reply.callback != NULL);
}

/* The SDK may return success without delivering a body. Bound the
 * lifetime of such requests even on a long-running media connection. */
static void finish_services(bool cancel)
{
    if (!next_expiry) return;
    const int64_t now = cancel ? 0 : xiaotai_time_us();
    if (!cancel && now < next_expiry) return;
    next_expiry = 0;
    for (unsigned i = 0; i < SERVICE_SLOTS; ++i) {
        xiaotai_critical_enter(&s.lock);
        const service_t pending = services[i];
        const bool stopped = cancel || !(s.admission & GATE_OPEN);
        const bool done = stopped || pending.expires <= now;
        if (done) services[i] = (service_t){.id = 0};
        else if (!next_expiry || pending.expires < next_expiry) next_expiry = pending.expires;
        xiaotai_critical_exit(&s.lock);
        if (done && pending.callback)
            pending.callback(pending.ctx, stopped ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT, 0, NULL);
    }
}

/* The wake-driven owner may defer SDK uninit until STOPPED. Even that
 * early return must not leave a claimed service callback using caller ctx. */
static void drain_services(void)
{
    finish_services(true);
    for (;;) {
        xiaotai_critical_enter(&s.lock);
        const bool active = service_callbacks != 0;
        xiaotai_critical_exit(&s.lock);
        if (!active) return;
        (void)xiaotai_signal_take(&s.drained, XIAOTAI_WAIT_FOREVER);
    }
}

static xiaotai_err_t op_service_request(void *self, const char *path, const char *json, const char *token,
                                         xiaotai_rtc_service_callback_t callback, void *ctx, int *detail)
{
    if (!detail) return XIAOTAI_ERR_INVALID_ARG;
    *detail = 0;
    if (self != &s || !path || !*path || (token && !*token) || !callback) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.ready || !accepts_work()) return XIAOTAI_ERR_INVALID_STATE;
    char *early = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, EARLY_BODY_BYTES);
    if (!early) return XIAOTAI_ERR_NO_MEM;
    *early = 0;
    xiaotai_critical_enter(&s.lock);
    unsigned i = 0;
    while (i < SERVICE_SLOTS && services[i].id) ++i;
    if (i == SERVICE_SLOTS || !(s.admission & GATE_OPEN)) {
        xiaotai_critical_exit(&s.lock);
        xiaotai_mem_free(early);
        return i == SERVICE_SLOTS ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
    }
    if (!++service_serial) ++service_serial;
    const uintptr_t id = service_serial;
    submitting.id = id;
    submitting.body = early;
    submitting.received = submitting.oversized = false;
    xiaotai_critical_exit(&s.lock);

    /* SDK 2.6.3 returns the final status but only calls back for data.
     * A device decline needs no response body. Keep waiting for services
     * that do require a reply, including asynchronous POSTs. */
    const bool status_only = json && !token && !strcmp(path, "/v1/wxvoip/reject");
    const int code = TiRtcServiceRequest(path, json, token, service_reply, (void *)id);
    const int64_t expires = xiaotai_time_us() + 30000000;
    const bool remote = code > 0 && (code < 200 || code >= 300);
    xiaotai_critical_enter(&s.lock);
    submitting.id = 0;
    submitting.body = NULL;
    const bool cancelled = !(s.admission & GATE_OPEN);
    const bool pending = !code && !status_only && !submitting.received && !cancelled;
    if (pending) {
        services[i] = (service_t){id, callback, ctx, expires};
        if (!next_expiry) next_expiry = expires;
    }
    xiaotai_critical_exit(&s.lock);
    if (code < 0)
        *detail = code;
    else if (cancelled)
        callback(ctx, XIAOTAI_ERR_INVALID_STATE, 0, NULL);
    else if (!pending) {
        const xiaotai_err_t result = remote ? XIAOTAI_ERR_INVALID_RESPONSE :
                                     submitting.oversized ? XIAOTAI_ERR_INVALID_SIZE : XIAOTAI_OK;
        callback(ctx, result, remote ? code : 0, *early ? early : NULL);
    }
    xiaotai_mem_free(early);
    return xiaotai_rtc_tirtc_err(code);
}
