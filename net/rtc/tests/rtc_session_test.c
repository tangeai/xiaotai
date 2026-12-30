// SPDX-License-Identifier: MIT
/* RTC session core (xiaotai/rtc_session.h) driven through the public backend
 * contract (xiaotai/rtc_backend.h) by a scripted plain-C backend: a whole call
 * from start to stop, a refused dial, the peer hanging up, hanging up while
 * dialing with and without cancel, a late answer to a call that is gone, the
 * stack stopping by itself in a call, failing downcalls, and calls in the
 * wrong state. */
#include <stdio.h>
#include <string.h>

#include "xiaotai/rtc_session.h"

static int failures;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

/* ------------------------------------------------------------ fake backend */

typedef struct {
    xiaotai_rtc_caps_t caps;
    const xiaotai_rtc_upcalls_t *up;
    xiaotai_err_t start_result, connect_result, send_result, disconnect_result;
    int disconnect_detail;
    bool stop_inline;
    bool started, uninited;
    uint32_t last_request;
    xiaotai_rtc_conn_t disconnected[4];
    unsigned disconnects, cancels, sends, stops;
    bool close_inline; /* disconnect reports on_closed before returning */
} fake_t;

static const xiaotai_rtc_caps_t *fake_caps(void *self) { return &((fake_t *)self)->caps; }

static xiaotai_err_t fake_start(void *self, const xiaotai_rtc_start_t *options, const xiaotai_rtc_upcalls_t *up,
                                int *detail)
{
    fake_t *f = self;
    (void)options;
    *detail = 0;
    if (f->start_result != XIAOTAI_OK) return f->start_result;
    f->up = up;
    f->started = true;
    f->uninited = false;
    up->on_system(up->ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0); /* before returning, as allowed */
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_stop(void *self, int *detail)
{
    fake_t *f = self;
    *detail = 0;
    ++f->stops;
    if (!f->started) return XIAOTAI_ERR_INVALID_STATE;
    f->started = false;
    f->up->on_system(f->up->ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void fake_uninit(void *self) { ((fake_t *)self)->uninited = true; }

static xiaotai_err_t fake_connect(void *self, const char *peer, const char *token, uint32_t request, int *detail)
{
    fake_t *f = self;
    (void)peer;
    (void)token;
    *detail = f->connect_result == XIAOTAI_OK ? 0 : -7;
    if (f->connect_result == XIAOTAI_OK) f->last_request = request;
    return f->connect_result;
}

static xiaotai_err_t fake_cancel(void *self, uint32_t request)
{
    fake_t *f = self;
    ++f->cancels;
    return request == f->last_request ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
}

static xiaotai_err_t fake_disconnect(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    fake_t *f = self;
    *detail = f->disconnect_detail;
    if (f->disconnects < 4) f->disconnected[f->disconnects] = conn;
    ++f->disconnects;
    if (f->close_inline) f->up->on_closed(f->up->ctx, conn);
    if (f->stop_inline) f->up->on_system(f->up->ctx, XIAOTAI_RTC_SYSTEM_STOPPED, -110);
    return f->disconnect_result;
}

static xiaotai_err_t fake_send(void *self, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                               const uint8_t *data, size_t size, int *detail)
{
    fake_t *f = self;
    (void)conn;
    (void)frame;
    (void)data;
    (void)size;
    *detail = 0;
    ++f->sends;
    return f->send_result;
}

static const xiaotai_rtc_backend_ops_t FAKE_OPS = {
    .caps = fake_caps, .start = fake_start, .stop = fake_stop, .uninit = fake_uninit,
    .connect = fake_connect, .cancel = fake_cancel, .disconnect = fake_disconnect, .send = fake_send,
};

/* ------------------------------------------------------------ observer */

typedef struct {
    xiaotai_rtc_session_event_kind_t kinds[16];
    xiaotai_rtc_session_state_t states[16];
    xiaotai_rtc_end_t last_reason;
    int last_detail;
    size_t last_size;
    unsigned count;
} seen_t;

static void observe(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    seen_t *seen = ctx;
    if (seen->count < 16) {
        seen->kinds[seen->count] = event->kind;
        seen->states[seen->count] = event->state;
    }
    ++seen->count;
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_ENDED || event->kind == XIAOTAI_RTC_SESSION_EVENT_STOPPED) {
        seen->last_reason = event->reason;
        seen->last_detail = event->detail;
    }
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_FRAME) seen->last_size = event->size;
}

static const xiaotai_rtc_start_t START = {.device_id = "device-a", .device_secret = "s", .links = 1};
static const xiaotai_rtc_frame_t AUDIO = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .timestamp_ms = 20};

static void setup(xiaotai_rtc_session_t *s, fake_t *f, seen_t *seen)
{
    memset(f, 0, sizeof(*f));
    memset(seen, 0, sizeof(*seen));
    f->caps = (xiaotai_rtc_caps_t){.name = "host fake", .cancel_pending = true};
    const xiaotai_rtc_session_config_t config = {
        .backend = {.ops = &FAKE_OPS, .self = f}, .observer = observe, .ctx = seen};
    CHECK(xiaotai_rtc_session_init(s, &config) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_start(s, &START) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(s) == XIAOTAI_RTC_SESSION_READY);
}

static void answer(fake_t *f, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason)
{
    f->up->on_connected(f->up->ctx, f->last_request, conn, reason, conn ? 0 : 486);
}

/* ------------------------------------------------------------ cases */

static void received(void *ctx, xiaotai_err_t result, int detail, const char *response)
{
    if (*(unsigned *)ctx == 0)
        CHECK(result == XIAOTAI_OK && detail == 0 && response && !strcmp(response, "{}"));
    else
        CHECK(result == XIAOTAI_ERR_INVALID_RESPONSE && detail == 403 && !response);
    ++*(unsigned *)ctx;
}

static xiaotai_err_t fake_request(void *self, const char *path, const char *json_body, const char *token,
                                  xiaotai_rtc_service_callback_t callback, void *ctx, int *detail)
{
    CHECK(self && path && callback && ctx && detail);
    *detail = 0;
    if (!strcmp(path, "/test")) {
        CHECK(json_body && !strcmp(json_body, "{}") && !token);
        callback(ctx, XIAOTAI_OK, 0, "{}");
    } else {
        CHECK(!strcmp(path, "/read") && !json_body && token && !strcmp(token, "client"));
        callback(ctx, XIAOTAI_ERR_INVALID_RESPONSE, 403, NULL);
    }
    return XIAOTAI_OK;
}

static void service_extension_is_optional(void)
{
    CHECK(!xiaotai_rtc_service_request_op(NULL));
    CHECK(!xiaotai_rtc_service_request_op(&FAKE_OPS));
    xiaotai_rtc_backend_ops_t legacy = FAKE_OPS;
    legacy.ops_version = (xiaotai_ops_version_t){1, 1, sizeof legacy};
    CHECK(!xiaotai_rtc_service_request_op(&legacy));

    xiaotai_rtc_backend_v1_1_t extended = {.base = FAKE_OPS};
    extended.base.ops_version = (xiaotai_ops_version_t){1, 1, sizeof extended};
    CHECK(!xiaotai_rtc_service_request_op(&extended.base));
    extended.service_request = fake_request;
    const xiaotai_rtc_backend_t backend = {.ops = &extended.base, .self = &extended};
    CHECK(xiaotai_rtc_backend_valid(&backend));
    xiaotai_rtc_service_request_t request = xiaotai_rtc_service_request_op(&extended.base);
    CHECK(request == fake_request);
    unsigned calls = 0;
    int detail = -1;
    CHECK(request && request(&extended, "/test", "{}", NULL, received, &calls, &detail) == XIAOTAI_OK);
    CHECK(calls == 1 && detail == 0);

    struct {
        xiaotai_rtc_backend_v1_1_t v1_1;
        unsigned extra;
    } v1_2 = {.v1_1 = extended};
    v1_2.v1_1.base.ops_version = (xiaotai_ops_version_t){1, 2, sizeof v1_2};
    request = xiaotai_rtc_service_request_op(&v1_2.v1_1.base);
    detail = -1;
    CHECK(request && request(&v1_2, "/read", NULL, "client", received, &calls, &detail) == XIAOTAI_OK);
    CHECK(calls == 2 && detail == 0);

    extended.base.ops_version.struct_size = sizeof extended - 1;
    CHECK(!xiaotai_rtc_service_request_op(&extended.base));
    extended.base.ops_version.struct_size = sizeof extended;
    extended.base.ops_version.minor = 0;
    CHECK(!xiaotai_rtc_service_request_op(&extended.base));
    extended.base.ops_version = (xiaotai_ops_version_t){2, 1, sizeof extended};
    CHECK(!xiaotai_rtc_service_request_op(&extended.base));
}

static void contract_is_checked(void)
{
    xiaotai_rtc_session_t s;
    xiaotai_rtc_backend_ops_t missing = FAKE_OPS;
    missing.send = NULL;
    fake_t f = {0};
    xiaotai_rtc_session_config_t config = {.backend = {.ops = &missing, .self = &f}};
    CHECK(!xiaotai_rtc_backend_valid(&config.backend));
    CHECK(xiaotai_rtc_session_init(&s, &config) == XIAOTAI_ERR_INVALID_ARG);
    missing = FAKE_OPS;
    missing.cancel = NULL; /* optional */
    config.backend.ops = &missing;
    CHECK(xiaotai_rtc_backend_valid(&config.backend));
    CHECK(xiaotai_rtc_session_init(&s, &config) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_init(NULL, &config) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!xiaotai_rtc_backend_valid(NULL));
    /* Start options: a device and 1..XIAOTAI_RTC_LINKS_MAX links. */
    xiaotai_rtc_start_t bad = START;
    bad.links = 0;
    CHECK(xiaotai_rtc_session_start(&s, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = START;
    bad.device_id = "";
    CHECK(xiaotai_rtc_session_start(&s, &bad) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE);
}

static void whole_call(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    setup(&s, &f, &seen);
    CHECK(seen.count == 1 && seen.kinds[0] == XIAOTAI_RTC_SESSION_EVENT_READY);
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", "token") == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_DIALING);
    answer(&f, 7, XIAOTAI_RTC_END_NONE);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_TALKING);
    CHECK(seen.kinds[1] == XIAOTAI_RTC_SESSION_EVENT_CONNECTED);
    const uint8_t pcm[4] = {1, 2, 3, 4};
    CHECK(xiaotai_rtc_session_send(&s, &AUDIO, pcm, sizeof pcm) == XIAOTAI_OK);
    f.send_result = XIAOTAI_ERR_BUSY;
    CHECK(xiaotai_rtc_session_send(&s, &AUDIO, pcm, sizeof pcm) == XIAOTAI_ERR_BUSY);
    f.up->on_frame(f.up->ctx, 7, &AUDIO, pcm, 3);
    f.up->on_frame(f.up->ctx, 8, &AUDIO, pcm, 3); /* not the call's: dropped */
    CHECK(seen.kinds[2] == XIAOTAI_RTC_SESSION_EVENT_FRAME && seen.last_size == 3);
    /* No key-frame requests in this backend: refused either way, with or without the cap. */
    CHECK(xiaotai_rtc_session_request_key(&s, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    f.caps.key_requests = true; /* claimed without the op */
    CHECK(xiaotai_rtc_session_request_key(&s, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    f.caps.key_requests = false;
    CHECK(xiaotai_rtc_session_stop(&s) == XIAOTAI_ERR_INVALID_STATE); /* hang up first */
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_HANGING_UP);
    answer(&f, 7, XIAOTAI_RTC_END_NONE); /* duplicate result after release */
    CHECK(f.disconnects == 1 && f.disconnected[0] == 7);
    CHECK(xiaotai_rtc_session_send(&s, &AUDIO, pcm, sizeof pcm) == XIAOTAI_ERR_INVALID_STATE);
    f.up->on_closed(f.up->ctx, 7);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(seen.kinds[3] == XIAOTAI_RTC_SESSION_EVENT_ENDED && seen.last_reason == XIAOTAI_RTC_END_LOCAL);
    CHECK(xiaotai_rtc_session_stop(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE && f.uninited);
    CHECK(seen.kinds[4] == XIAOTAI_RTC_SESSION_EVENT_STOPPED && seen.states[4] == XIAOTAI_RTC_SESSION_IDLE);
    xiaotai_rtc_session_stats_t st;
    xiaotai_rtc_session_stats(&s, &st);
    CHECK(st.starts == 1 && st.stops == 1 && st.unsolicited_stops == 0);
    CHECK(st.dials == 1 && st.connected == 1 && st.ended == 1);
    CHECK(st.frames_in == 1 && st.frames_out == 1 && st.send_busy == 1 && st.stray == 2);
    /* The session can start again. */
    CHECK(xiaotai_rtc_session_start(&s, &START) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
}

static void refused_and_failed_dials(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    setup(&s, &f, &seen);
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    answer(&f, 0, XIAOTAI_RTC_END_REFUSED);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(seen.last_reason == XIAOTAI_RTC_END_REFUSED && seen.last_detail == 486);
    /* A failed answer without a reason still ends the call as FAILED. */
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    answer(&f, 0, XIAOTAI_RTC_END_NONE);
    CHECK(seen.last_reason == XIAOTAI_RTC_END_FAILED);
    /* The backend refuses the request itself: no call, back to READY. */
    f.connect_result = XIAOTAI_FAIL;
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_FAIL);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(xiaotai_rtc_session_dial(&s, "", NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_rtc_session_dial(&s, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
}

static void peer_hangs_up(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    setup(&s, &f, &seen);
    f.close_inline = true;
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    answer(&f, 9, XIAOTAI_RTC_END_NONE);
    f.up->on_ended(f.up->ctx, 3, XIAOTAI_RTC_END_REMOTE, 0); /* another connection: ignored */
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_TALKING);
    f.up->on_ended(f.up->ctx, 9, XIAOTAI_RTC_END_NONE, 0);
    CHECK(f.disconnects == 1 && f.disconnected[0] == 9);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(seen.last_reason == XIAOTAI_RTC_END_REMOTE);
}

static void hangup_while_dialing(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    /* With cancel: the call ends at once. */
    setup(&s, &f, &seen);
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(f.cancels == 1 && xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(seen.last_reason == XIAOTAI_RTC_END_LOCAL);
    /* A late answer to the cancelled call is released, not taken. */
    answer(&f, 11, XIAOTAI_RTC_END_NONE);
    CHECK(f.disconnects == 1 && f.disconnected[0] == 11);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    xiaotai_rtc_session_stats_t st;
    xiaotai_rtc_session_stats(&s, &st);
    CHECK(st.stray == 1 && st.connected == 0);

    /* Without cancel: the answer still comes and is released, then the call ends. */
    setup(&s, &f, &seen);
    f.caps.cancel_pending = false;
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(f.cancels == 0 && xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_DIALING);
    answer(&f, 12, XIAOTAI_RTC_END_NONE);
    CHECK(f.disconnects == 1 && xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_HANGING_UP);
    f.up->on_closed(f.up->ctx, 12);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY && seen.last_reason == XIAOTAI_RTC_END_LOCAL);
    xiaotai_rtc_session_stats(&s, &st);
    CHECK(st.connected == 0 && st.ended == 1);
}

static void disconnect_failure(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    setup(&s, &f, &seen);
    f.disconnect_result = XIAOTAI_ERR_BUSY;
    f.disconnect_detail = -77;
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    answer(&f, 7, XIAOTAI_RTC_END_NONE);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(seen.count == 3 && seen.kinds[2] == XIAOTAI_RTC_SESSION_EVENT_ENDED);
    CHECK(seen.last_reason == XIAOTAI_RTC_END_LOCAL && seen.last_detail == -77);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_ERR_INVALID_STATE);
    f.up->on_closed(f.up->ctx, 7);
    CHECK(f.disconnects == 1 && seen.count == 3);

    /* The original peer diagnostic takes precedence over a cleanup failure. */
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    answer(&f, 8, XIAOTAI_RTC_END_NONE);
    f.up->on_ended(f.up->ctx, 8, XIAOTAI_RTC_END_REMOTE, 486);
    CHECK(seen.count == 5 && seen.last_reason == XIAOTAI_RTC_END_REMOTE && seen.last_detail == 486);

    f.disconnect_detail = 0;
    f.caps.cancel_pending = false;
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    answer(&f, 9, XIAOTAI_RTC_END_NONE);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY);
    CHECK(seen.count == 6 && seen.last_detail == XIAOTAI_ERR_BUSY);

    /* Inline completion wins even if disconnect subsequently reports failure. */
    f.close_inline = true;
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    answer(&f, 10, XIAOTAI_RTC_END_NONE);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(seen.count == 8 && seen.last_reason == XIAOTAI_RTC_END_LOCAL && seen.last_detail == 0);
    f.close_inline = false;
    f.stop_inline = true;
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    answer(&f, 11, XIAOTAI_RTC_END_NONE);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE && f.uninited);
    CHECK(seen.count == 11 && seen.kinds[10] == XIAOTAI_RTC_SESSION_EVENT_STOPPED);
    xiaotai_rtc_session_stats_t st;
    xiaotai_rtc_session_stats(&s, &st);
    CHECK(st.ended == 5 && st.stray == 1 && f.disconnects == 5);
}

static void stack_stops_by_itself(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    setup(&s, &f, &seen);
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    answer(&f, 5, XIAOTAI_RTC_END_NONE);
    f.up->on_system(f.up->ctx, XIAOTAI_RTC_SYSTEM_STOPPED, -110);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE && f.uninited);
    /* ENDED(FAILED) for the call, then STOPPED with the stack's code. */
    CHECK(seen.kinds[seen.count - 2] == XIAOTAI_RTC_SESSION_EVENT_ENDED);
    CHECK(seen.kinds[seen.count - 1] == XIAOTAI_RTC_SESSION_EVENT_STOPPED && seen.last_detail == -110);
    xiaotai_rtc_session_stats_t st;
    xiaotai_rtc_session_stats(&s, &st);
    CHECK(st.unsolicited_stops == 1 && st.ended == 1);
    /* Upcalls after the stop are strays. */
    f.up->on_closed(f.up->ctx, 5);
    f.up->on_system(f.up->ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    xiaotai_rtc_session_stats(&s, &st);
    CHECK(st.stray == 2 && xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE);
}

static void wrong_states_and_failures(void)
{
    xiaotai_rtc_session_t s;
    fake_t f;
    seen_t seen;
    memset(&f, 0, sizeof f);
    memset(&seen, 0, sizeof seen);
    const xiaotai_rtc_session_config_t config = {.backend = {.ops = &FAKE_OPS, .self = &f}};
    CHECK(xiaotai_rtc_session_init(&s, &config) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_rtc_session_send(&s, &AUDIO, NULL, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_rtc_session_stop(&s) == XIAOTAI_ERR_INVALID_STATE);
    f.start_result = XIAOTAI_ERR_NO_MEM;
    CHECK(xiaotai_rtc_session_start(&s, &START) == XIAOTAI_ERR_NO_MEM);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE);
    f.start_result = XIAOTAI_OK;
    CHECK(xiaotai_rtc_session_start(&s, &START) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_start(&s, &START) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_rtc_session_send(&s, &AUDIO, NULL, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_rtc_session_send(&s, NULL, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    /* No observer is fine. */
    CHECK(xiaotai_rtc_session_dial(&s, "peer-b", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_DIALING);
    CHECK(strcmp(xiaotai_rtc_session_state_name(XIAOTAI_RTC_SESSION_DIALING), "dialing") == 0);
}

int main(void)
{
    service_extension_is_optional();
    contract_is_checked();
    whole_call();
    refused_and_failed_dials();
    peer_hangs_up();
    hangup_while_dialing();
    disconnect_failure();
    stack_stops_by_itself();
    wrong_states_and_failures();
    if (failures) {
        fprintf(stderr, "rtc_session: %d failures\n", failures);
        return 1;
    }
    puts("rtc_session: ok");
    return 0;
}
