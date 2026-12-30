// SPDX-License-Identifier: MIT
/* RTC session core (xiaotai/rtc_session.h) over the backend contract
 * (xiaotai/rtc_backend.h). Plain C11, no allocation, one owner task. */
#include "xiaotai/rtc_session.h"

#include <string.h>

bool xiaotai_rtc_backend_valid(const xiaotai_rtc_backend_t *backend)
{
    const xiaotai_rtc_backend_ops_t *ops = backend ? backend->ops : NULL;
    return ops && ops->caps && ops->start && ops->stop && ops->uninit && ops->connect && ops->disconnect &&
           ops->send;
}

static void notify(xiaotai_rtc_session_t *s, xiaotai_rtc_session_event_t event)
{
    event.state = s->state;
    if (s->config.observer) s->config.observer(s->config.ctx, &event);
}

/* The call is over: back to READY and say why. */
static void call_over(xiaotai_rtc_session_t *s, xiaotai_rtc_end_t reason, int detail)
{
    s->state = XIAOTAI_RTC_SESSION_READY;
    s->request = 0;
    s->conn = 0;
    s->hangup_wanted = false;
    ++s->stats.ended;
    notify(s, (xiaotai_rtc_session_event_t){
        .kind = XIAOTAI_RTC_SESSION_EVENT_ENDED, .reason = reason, .detail = detail});
}

/* After disconnect, conn is only an ID for matching on_closed. */
static void release(xiaotai_rtc_session_t *s, xiaotai_rtc_end_t reason, int detail)
{
    s->state = XIAOTAI_RTC_SESSION_HANGING_UP;
    s->end_reason = reason;
    s->end_detail = detail;
    int code = 0;
    const xiaotai_rtc_conn_t conn = s->conn;
    const uint32_t request = s->request;
    const xiaotai_err_t rc = s->config.backend.ops->disconnect(s->config.backend.self, conn, &code);
    /* CLOSED or STOPPED can finish this call inside disconnect. Only settle
     * an outstanding release, preserving the peer's original diagnostic. */
    if (rc != XIAOTAI_OK && s->state == XIAOTAI_RTC_SESSION_HANGING_UP &&
        s->request == request && s->conn == conn)
        call_over(s, reason, detail ? detail : (code ? code : rc));
}

static void on_system(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    xiaotai_rtc_session_t *s = ctx;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) {
        if (s->state != XIAOTAI_RTC_SESSION_STARTING) {
            ++s->stats.stray;
            return;
        }
        s->state = XIAOTAI_RTC_SESSION_READY;
        notify(s, (xiaotai_rtc_session_event_t){.kind = XIAOTAI_RTC_SESSION_EVENT_READY});
        return;
    }
    if (s->state == XIAOTAI_RTC_SESSION_IDLE) {
        ++s->stats.stray;
        return;
    }
    const bool asked = s->state == XIAOTAI_RTC_SESSION_STOPPING;
    const bool in_call = s->state == XIAOTAI_RTC_SESSION_DIALING || s->state == XIAOTAI_RTC_SESSION_TALKING ||
                         s->state == XIAOTAI_RTC_SESSION_HANGING_UP;
    if (!asked) ++s->stats.unsolicited_stops;
    /* Every connection is gone with the stack. */
    if (in_call) call_over(s, XIAOTAI_RTC_END_FAILED, detail);
    s->config.backend.ops->uninit(s->config.backend.self);
    s->state = XIAOTAI_RTC_SESSION_IDLE;
    ++s->stats.stops;
    notify(s, (xiaotai_rtc_session_event_t){.kind = XIAOTAI_RTC_SESSION_EVENT_STOPPED, .detail = asked ? 0 : detail});
}

static void on_connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    xiaotai_rtc_session_t *s = ctx;
    if (s->state != XIAOTAI_RTC_SESSION_DIALING || request != s->request) {
        /* A late answer to a call that is gone: release what it brought. */
        ++s->stats.stray;
        if (conn && conn != s->conn) {
            int code = 0;
            (void)s->config.backend.ops->disconnect(s->config.backend.self, conn, &code);
        }
        return;
    }
    if (!conn) {
        call_over(s, reason == XIAOTAI_RTC_END_NONE ? XIAOTAI_RTC_END_FAILED : reason, detail);
        return;
    }
    s->conn = conn;
    if (s->hangup_wanted) {
        release(s, XIAOTAI_RTC_END_LOCAL, 0);
        return;
    }
    s->state = XIAOTAI_RTC_SESSION_TALKING;
    ++s->stats.connected;
    notify(s, (xiaotai_rtc_session_event_t){.kind = XIAOTAI_RTC_SESSION_EVENT_CONNECTED});
}

static void on_ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    xiaotai_rtc_session_t *s = ctx;
    if (!conn || conn != s->conn || s->state != XIAOTAI_RTC_SESSION_TALKING) {
        ++s->stats.stray;
        return;
    }
    release(s, reason == XIAOTAI_RTC_END_NONE ? XIAOTAI_RTC_END_REMOTE : reason, detail);
}

static void on_closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    xiaotai_rtc_session_t *s = ctx;
    if (!conn || conn != s->conn || s->state != XIAOTAI_RTC_SESSION_HANGING_UP) {
        ++s->stats.stray;
        return;
    }
    call_over(s, s->end_reason, s->end_detail);
}

static void on_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame, const uint8_t *data,
                     size_t size)
{
    xiaotai_rtc_session_t *s = ctx;
    if (!frame || (size && !data) || !conn || conn != s->conn || s->state != XIAOTAI_RTC_SESSION_TALKING) {
        ++s->stats.stray;
        return;
    }
    ++s->stats.frames_in;
    notify(s, (xiaotai_rtc_session_event_t){
        .kind = XIAOTAI_RTC_SESSION_EVENT_FRAME, .frame = frame, .data = data, .size = size});
}

static void on_key_request(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    xiaotai_rtc_session_t *s = ctx;
    if (!conn || conn != s->conn || s->state != XIAOTAI_RTC_SESSION_TALKING) {
        ++s->stats.stray;
        return;
    }
    ++s->stats.key_requests_in;
    notify(s, (xiaotai_rtc_session_event_t){.kind = XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST, .stream = stream});
}

xiaotai_err_t xiaotai_rtc_session_init(xiaotai_rtc_session_t *s, const xiaotai_rtc_session_config_t *config)
{
    if (!s || !config || !xiaotai_rtc_backend_valid(&config->backend)) return XIAOTAI_ERR_INVALID_ARG;
    memset(s, 0, sizeof(*s));
    s->config = *config;
    s->upcalls = (xiaotai_rtc_upcalls_t){
        .ctx = s, .on_system = on_system, .on_connected = on_connected, .on_ended = on_ended,
        .on_closed = on_closed, .on_frame = on_frame, .on_key_request = on_key_request,
    };
    s->state = XIAOTAI_RTC_SESSION_IDLE;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_rtc_session_start(xiaotai_rtc_session_t *s, const xiaotai_rtc_start_t *options)
{
    if (!s || !options || !options->device_id || !*options->device_id || !options->links ||
        options->links > XIAOTAI_RTC_LINKS_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    if (s->state != XIAOTAI_RTC_SESSION_IDLE) return XIAOTAI_ERR_INVALID_STATE;
    s->state = XIAOTAI_RTC_SESSION_STARTING;
    int detail = 0;
    const xiaotai_err_t rc = s->config.backend.ops->start(s->config.backend.self, options, &s->upcalls, &detail);
    if (rc != XIAOTAI_OK) {
        s->state = XIAOTAI_RTC_SESSION_IDLE;
        return rc;
    }
    ++s->stats.starts;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_rtc_session_dial(xiaotai_rtc_session_t *s, const char *peer, const char *token)
{
    if (!s || !peer || !*peer) return XIAOTAI_ERR_INVALID_ARG;
    if (s->state != XIAOTAI_RTC_SESSION_READY) return XIAOTAI_ERR_INVALID_STATE;
    if (!++s->next_request) ++s->next_request; /* never 0 */
    s->request = s->next_request;
    s->hangup_wanted = false;
    s->state = XIAOTAI_RTC_SESSION_DIALING;
    ++s->stats.dials;
    int detail = 0;
    const uint32_t request = s->request;
    const xiaotai_err_t rc = s->config.backend.ops->connect(s->config.backend.self, peer, token, request, &detail);
    if (rc != XIAOTAI_OK && s->state == XIAOTAI_RTC_SESSION_DIALING && s->request == request) {
        s->state = XIAOTAI_RTC_SESSION_READY;
        s->request = 0;
    }
    return rc;
}

xiaotai_err_t xiaotai_rtc_session_send(xiaotai_rtc_session_t *s, const xiaotai_rtc_frame_t *frame,
                                       const uint8_t *data, size_t size)
{
    if (!s || !frame || (size && !data)) return XIAOTAI_ERR_INVALID_ARG;
    if (s->state != XIAOTAI_RTC_SESSION_TALKING) return XIAOTAI_ERR_INVALID_STATE;
    int detail = 0;
    const xiaotai_err_t rc =
        s->config.backend.ops->send(s->config.backend.self, s->conn, frame, data, size, &detail);
    if (rc == XIAOTAI_OK) ++s->stats.frames_out;
    else if (rc == XIAOTAI_ERR_BUSY) ++s->stats.send_busy;
    else ++s->stats.send_failed;
    return rc;
}

xiaotai_err_t xiaotai_rtc_session_request_key(xiaotai_rtc_session_t *s, uint8_t stream)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s->state != XIAOTAI_RTC_SESSION_TALKING) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_rtc_backend_ops_t *ops = s->config.backend.ops;
    const xiaotai_rtc_caps_t *caps = ops->caps(s->config.backend.self);
    if (!ops->request_key || !caps || !caps->key_requests) return XIAOTAI_ERR_NOT_SUPPORTED;
    int detail = 0;
    const xiaotai_err_t rc = ops->request_key(s->config.backend.self, s->conn, stream, &detail);
    if (rc == XIAOTAI_OK) ++s->stats.key_requests_out;
    return rc;
}

xiaotai_err_t xiaotai_rtc_session_hangup(xiaotai_rtc_session_t *s)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s->state == XIAOTAI_RTC_SESSION_TALKING) {
        release(s, XIAOTAI_RTC_END_LOCAL, 0);
        return XIAOTAI_OK;
    }
    if (s->state != XIAOTAI_RTC_SESSION_DIALING) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_rtc_backend_ops_t *ops = s->config.backend.ops;
    const xiaotai_rtc_caps_t *caps = ops->caps(s->config.backend.self);
    if (ops->cancel && caps && caps->cancel_pending &&
        ops->cancel(s->config.backend.self, s->request) == XIAOTAI_OK) {
        call_over(s, XIAOTAI_RTC_END_LOCAL, 0);
        return XIAOTAI_OK;
    }
    /* Without cancel the answer still comes: release it then. */
    s->hangup_wanted = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_rtc_session_stop(xiaotai_rtc_session_t *s)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s->state != XIAOTAI_RTC_SESSION_READY) return XIAOTAI_ERR_INVALID_STATE;
    s->state = XIAOTAI_RTC_SESSION_STOPPING;
    int detail = 0;
    const xiaotai_err_t rc = s->config.backend.ops->stop(s->config.backend.self, &detail);
    if (rc != XIAOTAI_OK && s->state == XIAOTAI_RTC_SESSION_STOPPING) s->state = XIAOTAI_RTC_SESSION_READY;
    return rc;
}

unsigned xiaotai_rtc_session_poll(xiaotai_rtc_session_t *s)
{
    if (!xiaotai_rtc_session_needs_poll(s) || s->state == XIAOTAI_RTC_SESSION_IDLE) return 0;
    return s->config.backend.ops->poll(s->config.backend.self);
}

bool xiaotai_rtc_session_needs_poll(const xiaotai_rtc_session_t *s)
{
    return s && s->config.backend.ops && s->config.backend.ops->poll;
}

xiaotai_rtc_session_state_t xiaotai_rtc_session_state(const xiaotai_rtc_session_t *s)
{
    return s ? s->state : XIAOTAI_RTC_SESSION_IDLE;
}

void xiaotai_rtc_session_stats(const xiaotai_rtc_session_t *s, xiaotai_rtc_session_stats_t *stats)
{
    if (!stats) return;
    *stats = s ? s->stats : (xiaotai_rtc_session_stats_t){0};
}

const char *xiaotai_rtc_session_state_name(xiaotai_rtc_session_state_t state)
{
    switch (state) {
    case XIAOTAI_RTC_SESSION_IDLE: return "idle";
    case XIAOTAI_RTC_SESSION_STARTING: return "starting";
    case XIAOTAI_RTC_SESSION_READY: return "ready";
    case XIAOTAI_RTC_SESSION_DIALING: return "dialing";
    case XIAOTAI_RTC_SESSION_TALKING: return "talking";
    case XIAOTAI_RTC_SESSION_HANGING_UP: return "hanging up";
    case XIAOTAI_RTC_SESSION_STOPPING: return "stopping";
    }
    return "?";
}
