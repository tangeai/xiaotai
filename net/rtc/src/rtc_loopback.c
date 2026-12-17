// SPDX-License-Identifier: MIT
/* Loopback RTC backend: include/xiaotai/rtc_loopback.h. Plain C11. */
#include "xiaotai/rtc_loopback.h"

#include <string.h>

static const xiaotai_rtc_caps_t CAPS = {.name = "loopback", .video = true, .cancel_pending = true};

static const xiaotai_rtc_caps_t *lb_caps(void *self)
{
    (void)self;
    return &CAPS;
}

static xiaotai_err_t lb_start(void *self, const xiaotai_rtc_start_t *options, const xiaotai_rtc_upcalls_t *up,
                              int *detail)
{
    (void)options;
    xiaotai_rtc_loopback_t *l = self;
    *detail = 0;
    if (l->started) return XIAOTAI_ERR_INVALID_STATE;
    l->up = up;
    l->started = true;
    up->on_system(up->ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    return XIAOTAI_OK;
}

static xiaotai_err_t lb_stop(void *self, int *detail)
{
    xiaotai_rtc_loopback_t *l = self;
    *detail = 0;
    if (!l->started) return XIAOTAI_ERR_INVALID_STATE;
    l->started = false;
    l->live = l->closing = 0;
    l->pending_request = 0;
    l->up->on_system(l->up->ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void lb_uninit(void *self) { ((xiaotai_rtc_loopback_t *)self)->up = NULL; }

static void answer(xiaotai_rtc_loopback_t *l, uint32_t request)
{
    if (l->refuse != XIAOTAI_RTC_END_NONE) {
        l->up->on_connected(l->up->ctx, request, 0, l->refuse, 0);
        return;
    }
    if (!++l->next_conn) ++l->next_conn;
    l->live = (xiaotai_rtc_conn_t)l->next_conn;
    l->up->on_connected(l->up->ctx, request, l->live, XIAOTAI_RTC_END_NONE, 0);
}

static xiaotai_err_t lb_connect(void *self, const char *peer, const char *token, uint32_t request, int *detail)
{
    (void)peer;
    (void)token;
    xiaotai_rtc_loopback_t *l = self;
    *detail = 0;
    if (!l->started) return XIAOTAI_ERR_INVALID_STATE;
    if (l->live || l->pending_request) return XIAOTAI_ERR_BUSY;
    ++l->connects;
    if (l->hold_answer) l->pending_request = request;
    else answer(l, request);
    return XIAOTAI_OK;
}

static xiaotai_err_t lb_cancel(void *self, uint32_t request)
{
    xiaotai_rtc_loopback_t *l = self;
    if (!request || request != l->pending_request) return XIAOTAI_ERR_INVALID_STATE;
    l->pending_request = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t lb_disconnect(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    xiaotai_rtc_loopback_t *l = self;
    *detail = 0;
    if (!conn || conn != l->live) return XIAOTAI_ERR_INVALID_STATE;
    l->live = 0;
    ++l->closes;
    if (l->hold_close) l->closing = conn;
    else l->up->on_closed(l->up->ctx, conn);
    return XIAOTAI_OK;
}

static xiaotai_err_t lb_send(void *self, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                             const uint8_t *data, size_t size, int *detail)
{
    xiaotai_rtc_loopback_t *l = self;
    *detail = 0;
    if (!conn || conn != l->live) return XIAOTAI_ERR_INVALID_STATE;
    ++l->frames;
    l->up->on_frame(l->up->ctx, conn, frame, data, size);
    return XIAOTAI_OK;
}

static const xiaotai_rtc_backend_ops_t OPS = {
    .caps = lb_caps, .start = lb_start, .stop = lb_stop, .uninit = lb_uninit, .connect = lb_connect,
    .cancel = lb_cancel, .disconnect = lb_disconnect, .send = lb_send,
};

xiaotai_rtc_backend_t xiaotai_rtc_loopback(xiaotai_rtc_loopback_t *l)
{
    if (l) memset(l, 0, sizeof(*l));
    return (xiaotai_rtc_backend_t){.ops = l ? &OPS : NULL, .self = l};
}

bool xiaotai_rtc_loopback_answer(xiaotai_rtc_loopback_t *l)
{
    if (!l || !l->pending_request || !l->up) return false;
    const uint32_t request = l->pending_request;
    l->pending_request = 0;
    answer(l, request);
    return true;
}

bool xiaotai_rtc_loopback_close(xiaotai_rtc_loopback_t *l)
{
    if (!l || !l->closing || !l->up) return false;
    const xiaotai_rtc_conn_t conn = l->closing;
    l->closing = 0;
    l->up->on_closed(l->up->ctx, conn);
    return true;
}

bool xiaotai_rtc_loopback_peer_hangup(xiaotai_rtc_loopback_t *l)
{
    if (!l || !l->live || !l->up) return false;
    l->up->on_ended(l->up->ctx, l->live, XIAOTAI_RTC_END_REMOTE, 0);
    return true;
}
