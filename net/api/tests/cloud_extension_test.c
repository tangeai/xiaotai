// SPDX-License-Identifier: MIT
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "../src/cloud_rtc_run.h"
#include "xiaotai/json.h"
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/framework.h"
#include "xiaotai/presence.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include "xiaotai_os_host.h"
#include "xiaotai_mem_host.h"
#undef NDEBUG
#include <assert.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
#define EXPECT_RING_S XIAOTAI_PRODUCT_RING_TIMEOUT_S
#else
#define EXPECT_RING_S 30
#endif
#define PROFILE_CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)
#define STRINGIFY_VALUE(x) #x
#define STRINGIFY_RING(x) STRINGIFY_VALUE(x)
#define EXPECT_TIMEOUT "\"calling_timeout_sec\":" STRINGIFY_RING(EXPECT_RING_S)

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_service_access Access;
typedef xiaotai_cloud_service_rtc_event Event;
#define CS(name) xiaotai_cloud_service_##name
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name
/* On the HTTP thread only, inject real cross-thread lock contention or a
 * concurrent MQTT cancel exactly where the cached signal is parsed for replay. */
typedef struct {
    Session *session;
    const char *frame;
    xiaotai_err_t err;
    xiaotai_signal_t locked;
    bool hold_only;
} ConcurrentSignal;
static void *concurrent_worker(void *arg)
{
    ConcurrentSignal *c = arg;
    if (c->hold_only) {
        signal_lock(c->session);
        xiaotai_signal_give(&c->locked);
        xiaotai_delay_ms(5);
        signal_unlock(c->session);
    } else {
        c->err = cloud_signal(c->session, PRESENCE_CMD, c->frame, strlen(c->frame));
    }
    return NULL;
}
static _Thread_local Session *replay_session;
static _Thread_local size_t replay_trigger_size;
static _Thread_local bool replay_seen;
static _Thread_local bool fail_replay_payload;
static _Thread_local ConcurrentSignal *replay_concurrent;
static _Thread_local pthread_t replay_thread;
static _Thread_local bool replay_thread_started;
static Session *voip_lock_check_session;
xiaotai_err_t __real_xiaotai_json_parse(const char *, size_t, xiaotai_json_token_t *, size_t,
                                        size_t *, xiaotai_json_doc_t *);
xiaotai_err_t __wrap_xiaotai_json_parse(const char *data, size_t size, xiaotai_json_token_t *tokens,
                                        size_t cap, size_t *count, xiaotai_json_doc_t *doc)
{
    if (replay_session && size == replay_trigger_size && !replay_seen) {
        replay_seen = true;
        if (fail_replay_payload) xiaotai_mem_host_fail_nth(1);
        if (replay_concurrent) {
            assert(!signal_try_lock(replay_session));
            assert(!pthread_create(&replay_thread, NULL, concurrent_worker, replay_concurrent));
            replay_thread_started = true;
            if (!replay_concurrent->hold_only)
                xiaotai_delay_ms(5);
        }
    }
    return __real_xiaotai_json_parse(data, size, tokens, cap, count, doc);
}

static const char *response, *expected_id;
static bool reject_login, check_login;
static const char *expected_profiles;
char http_profile[2304];
static char http_voip_call[2304];
static char http_room_body[256];
static const char *report_response = NULL;
static const char late_ring[] =
    "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
    "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"old\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
static xiaotai_mqtt_t *early_ring;
static _Thread_local Session *watch_early;
static _Thread_local EarlySignal *early_to_free;
static _Thread_local InvitationData *invite_to_free;
const size_t cloud_test_invite_bytes = sizeof(InvitationData);

void __real_xiaotai_mem_free(void *ptr);
void __wrap_xiaotai_mem_free(void *ptr)
{
    if (ptr && ptr == invite_to_free) {
        for (size_t i = 0; i < sizeof *invite_to_free; ++i)
            assert(!((const unsigned char *)ptr)[i]);
        invite_to_free = NULL;
    }
    if (ptr && ptr == early_to_free) {
        assert(!watch_early->data->signals.early);
        for (size_t i = 0; i < EARLY_SIGNAL_SLOTS * sizeof *early_to_free; ++i)
            assert(!((const unsigned char *)ptr)[i]);
        early_to_free = NULL;
        watch_early = NULL;
    }
    __real_xiaotai_mem_free(ptr);
}

static bool early_notify;
static const char *cross_deadline, *second_ring, *overflow_ring;
static void message(xiaotai_mqtt_t *client, bool notify, const char *json);
static void stale_ring(xiaotai_mqtt_t *client)
{
    const char *fields[] = {"\"wx_user_openid\":\"openid\",", "",
                            "\"call_id\":\"second\",\"wx_user_openid\":\"openid\","};
    for (unsigned i = 0; i < 3; ++i) {
        char json[256];
        snprintf(json, sizeof json,
                 "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\",%s"
                 "\"wx_room_id\":\"r\",\"peer_id\":\"wrong\",\"token\":\"wrong\"}}", fields[i]);
        message(client, false, json);
    }
}
xiaotai_mqtt_t *online_client;
static xiaotai_err_t reject_fault, reject_completion;
static int reject_status = 200;
static unsigned reject_posts;
#define ASSERT_VOIP(expr) do { \
    if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); abort(); } \
} while (0)
static bool replace_invitation;
static void http(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = response;
    assert(!strstr(q->url, "/v1/wxvoip/reject"));
    if ((strstr(q->url, "/group/device/join") || strstr(q->url, "/group/device/create")) &&
        q->body && q->body_size < sizeof http_room_body) {
        memcpy(http_room_body, q->body, q->body_size);
        http_room_body[q->body_size] = '\0';
    }
    if (strstr(q->url, "/device/profile") || strstr(q->url, "/voip/device/call")) {
        char json[2304] = {0};
        assert(q->body_size < sizeof json);
        memcpy(json, q->body, q->body_size);
        if (strstr(q->url, "/voip/device/call")) {
            if (watch_early) {
                early_to_free = watch_early->data->signals.early;
                assert(early_to_free);
            }
            strcpy(http_voip_call, json);
            assert(strstr(json, EXPECT_TIMEOUT));
        }
        if (strstr(q->url, "/device/profile")) {
            assert(!strstr(json, "\"type\"") && !strstr(json, "\"build_number\":0"));
            strcpy(http_profile, json);
            if (expected_profiles)
                assert(strstr(json, expected_profiles));
            else
                assert(!strstr(json, "\"profiles\""));
        } else if (strstr(json, "\"wx_user_openid\":\"fallback\"")) {
            if (cross_deadline) {
                message(early_ring, early_notify, cross_deadline);
                if (overflow_ring) message(early_ring, false, cross_deadline);
                if (second_ring) message(early_ring, false, second_ring);
                if (overflow_ring) message(early_ring, false, overflow_ring);
                xiaotai_os_host_advance_us(1100000);
            } else if (early_ring) message(early_ring, false, late_ring);
            assert(strstr(json, "\"wx_app_id\":\"\"") && strstr(json, "\"wx_model_id\":\"\""));
        } else if (strstr(json, "\"wx_user_openid\":\"slot-")) {
            assert(strstr(json, "\"wx_room_type\":\"voice\""));
        } else if (strstr(json, "\"wx_user_openid\":\"openid_secret_")) {
            /* v3 multi-WeChat opaque-ref call */
        } else if (strstr(json, "\"wx_user_openid\":\"bob\"")) {
            stale_ring(early_ring);
            body = "{\"code\":200,\"data\":{\"call_id\":\"second\"}}";
        } else {
            assert(strstr(json, "\"wx_room_type\":\"video\"") && strstr(json, "\"wx_version_type\":0"));
            assert(strstr(json, "\"wx_app_id\":\"app\"") && strstr(json, "\"wx_model_id\":\"model\"") &&
                   strstr(json, "\"wx_user_openid\":\"openid\"") && strstr(json, "\"device_id\":\"fixture\""));
            if (early_ring)
                message(
                    early_ring, false,
                    "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_call_id\":\"out\",\"wx_user_openid\":\"openid\","
                    "\"wx_room_id\":\"r\",\"peer_id\":\"secret\",\"token\":\"secret\",\"wx_room_type\":\"video\"}}");
            body = "{\"code\":200,\"data\":{\"call_id\":\"out\"}}";
        }
    }
    if (strstr(q->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
               "\"voip-srv\":\"http://voip.test\",\"ai-srv\":\"http://ai.test\",\"tirtc-srv\":\"http://"
               "rtc.test\",\"mqtt-srv\":\"mqtt://"
               "broker.test\"}";
    else if (strstr(q->url, "/device/token"))
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    else if (strstr(q->url, "/device/report")) {
        const char expected[] = "{\"mac\":\"binding\"}";
        assert(q->body_size == sizeof expected - 1 && !memcmp(q->body, expected, q->body_size));
        body = report_response
                   ? report_response
                   : "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_client_id\":\"guest\",\"temp_token\":\"test\"}}";
    } else if (!body)
        body = "{\"code\":200,\"data\":{\"peer_id\":\"agent\",\"device_id\":\"peer\",\"token\":\"access\"}}";
    if (check_login && strstr(q->url, "/device/token")) {
        bool found = false;
        for (size_t i = 0; i < q->header_count; ++i)
            if (!strcmp(q->headers[i].name, "X-Mac")) {
                assert(!strcmp(q->headers[i].value, "other"));
                found = true;
            }
        assert(found);
        if (reject_login)
            body = "{}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

static xiaotai_signal_t delivered, stopped, frame;
static Event events[144 + 3 * 4 + 16 + 32 + 5 * 4 + 19 * 3 + 7 * 3 + 6 * 4], last; /* Includes session pool checks. */
static atomic_uint published;
static unsigned consumed;
static xiaotai_signal_t dialing, resume, tick;
static atomic_bool hold_dial, late, reconnected, natural, failed_start;
static unsigned polls_until_ready;
static atomic_bool expire_start, reject_stop, inline_stop;
static atomic_bool fail_event, permit_stop, listening, duplicate_inbound, rejected_callbacks;
static atomic_bool duplicate_inbound_then_closed, duplicate_inbound_reuse, poll_barrier;
static atomic_uint_fast64_t last_disconnected_conn;
static atomic_uint starts, releases, services, devices;
static bool quarantine;
enum { PEER_CLOSED = -777, LOCAL_ERROR = -778 };
typedef struct {
    bool video;
    xiaotai_err_t error;
    int detail;
    xiaotai_rtc_end_t reason;
    enum { INLINE_END, NEXT_POLL, LATER_POLL, FOREIGN_END, PRIOR_SEND, PRIOR_KEY } timing;
    bool remote;
} SendEnd;
static const SendEnd *send_end;
static unsigned end_polls;

xiaotai_rtc_end_t xiaotai_rtc_tirtc_end(int detail)
{
    return detail == PEER_CLOSED ? XIAOTAI_RTC_END_REMOTE : XIAOTAI_RTC_END_FAILED;
}
static pthread_key_t owner_exit;
static xiaotai_rtc_tirtc_config_t cfg;
static xiaotai_rtc_upcalls_t up;
static pthread_t owner;
static bool pending_stop, polling;
static bool idle_start;
static xiaotai_rtc_service_callback_t pending_reply;
static atomic_bool hold_reply;
static void *reply_ctx;
static atomic_bool pin, closed_lost;
static _Thread_local bool owner_thread, yielded;
static _Thread_local int64_t now;
static _Thread_local bool frame_producer;
static atomic_int_fast64_t frame_us;
static xiaotai_frame_sink_t hangup_sink;
static unsigned hangups;
static int64_t hangup_at;
static uint8_t voice[160] = {42};
static const xiaotai_media_frame_t voice_frame = {XIAOTAI_FRAME_PCMA, voice, sizeof voice, 123, false};
static _Thread_local unsigned spins;
static int64_t start_delay, dial_delay;
static bool inline_result;
static uint32_t delayed_request;
static atomic_uint disconnects;
static bool slow_poll_tail;
enum StopBatch { NONE, NO_RESULT, SUCCESS, CANCEL, DIAL_FAILURE };
static enum StopBatch batch;

enum DrainCase { DRAIN_NONE, ASYNC_CLOSE, MISSING_CLOSE, DISCONNECT_ERROR, STOP_FIRST, EXTRA_CLOSE, LATE_CONNECT };
static struct {
    enum DrainCase mode;
    unsigned polls, stops, mask, dial_polls;
    bool stopped;
} drain_case;

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    const int64_t stamp = frame_us;
    if (stamp && (owner_thread || frame_producer)) return stamp;
    return owner_thread ? now : __real_xiaotai_time_us();
}
static _Thread_local bool offline;
static xiaotai_signal_t inspected;
static _Thread_local bool expire_wait;
static atomic_bool hold_command;
static atomic_uint calls_to_backend;
static xiaotai_signal_t command_started;
static _Thread_local bool expire_executing;
bool __real_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (offline && ms && ms != XIAOTAI_WAIT_FOREVER) {
        xiaotai_signal_give(&inspected);
        assert(__real_xiaotai_signal_take(signal, 3000));
        return true;
    }
    /* Advancing the simulated clock does not wake the host semaphore. */
    if (expire_wait || expire_executing) {
        assert(ms && ms != XIAOTAI_WAIT_FOREVER);
        if (expire_executing)
            assert(__real_xiaotai_signal_take(&command_started, 3000));
        else
            xiaotai_os_host_advance_us(16000000);
        expire_wait = expire_executing = false;
        return false;
    }
    const bool taken = __real_xiaotai_signal_take(signal, ms);
    if (owner_thread && ms && !taken && pin && spins)
        yielded = true;
    return taken;
}
static CS(voip_signal) wx;
static CS(room_signal) room_event;
static CS(contacts_updated) update;
static atomic_uint updates;
static atomic_uint wx_count, wx_emitted, room_count;
static CS(call_signal) calls[12];
static atomic_uint signals, commands, keys, sent, received;
static bool final_command_seen;
static _Atomic(const char *) room_update;
static atomic_uint room_commands, signal_count, call_commands;
static atomic_uint snapshot_requests;
static _Atomic(const char *) call_update;
static CS(rtc_signal) domain_event;
static bool domain_room;
static unsigned rpc_id;
static xiaotai_err_t rpc_fault;
static atomic_uint_fast64_t last_key_gen;
static atomic_uint last_key_stream;
static atomic_bool inject_sub_nonkey, inject_sub_video_on, inject_sub_early_video;
static atomic_bool fatal_send;
static atomic_int video_error;
static atomic_bool lose_key, fail_send, hold_send;
static xiaotai_signal_t changed;
static void wait_count(atomic_uint *p, unsigned n)
{
    while (*p < n)
        assert(xiaotai_signal_take(&changed, 3000));
    assert(*p == n);
}
static void extra_event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL)) {
        assert(e->size == sizeof wx);
        memcpy(&wx, e->data, sizeof wx);
        for (size_t i = 0; i + 6 <= sizeof wx; i++)
            assert(memcmp((uint8_t *)&wx + i, "secret", 6));
        wx_count++;
    } else if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED)) {
        assert(e->size == sizeof update);
        memcpy(&update, e->data, sizeof update);
        updates++;
    } else if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL)) {
        assert(e->size == sizeof room_event);
        memcpy(&room_event, e->data, sizeof room_event);
        room_count++;
    } else if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL)) {
        assert(signals < 12 && e->size == sizeof calls[0]);
        memcpy(&calls[signals], e->data, e->size);
        signals++;
    } else if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL)) {
        assert(e->size == sizeof domain_event && published && events[published - 1].state == RTC(CONNECTED));
        memcpy(&domain_event, e->data, sizeof domain_event);
        signal_count++;
        xiaotai_signal_give(&changed);
    } else if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND)) {
        CS(rtc_command_event) c;
        assert(e->size == sizeof c && published && events[published - 1].state == RTC(CONNECTED));
        memcpy(&c, e->data, sizeof c);
        if (c.word == 0x2000) {
            call_commands++;
            xiaotai_signal_give(&changed);
            return;
        }
        if (c.generation == 37U) {
            assert(!final_command_seen && c.word == 31U && c.size == 1 && c.data[0] == 42);
            final_command_seen = true;
            return;
        }
        if (c.word == 0x2200) {
            room_commands++;
            xiaotai_signal_give(&changed);
            return;
        }
        assert(c.generation == 32 && c.word == UINT32_MAX);
        if (!commands)
            assert(c.size == 3 && c.data[2] == 77);
        else if (commands == 1)
            assert(c.size == 2048 && c.data[2047] == 81);
        else
            assert(commands == 2 && !c.size);
        for (size_t i = c.size; i < sizeof c.data; i++)
            assert(!c.data[i]);
        commands++;
    } else {
        CS(rtc_key_event) k;
        assert(e->size == sizeof k && events[published - 1].state == RTC(CONNECTED));
        memcpy(&k, e->data, sizeof k);
        if (k.generation == 37U) assert(final_command_seen);
        if (k.generation >= 50U) {
            atomic_store(&last_key_gen, k.generation);
            atomic_store(&last_key_stream, k.stream);
        } else {
            assert(commands == 3 && k.generation == (keys ? 37U : 32U) && k.stream == 9);
        }
        keys++;
    }
    xiaotai_signal_give(&changed);
}
static void event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    if (!strcmp(e->name, XIAOTAI_EVENT_PRESENCE_FRAME)) {
        assert(e->size == 2 && !memcmp(e->data, "{}", 2));
        xiaotai_signal_give(&frame);
        return;
    }
    assert(e->size == sizeof last);
    unsigned i = published;
    assert(i < sizeof events / sizeof events[0]);
    memcpy(&events[i], e->data, sizeof last);
    published++;
    xiaotai_signal_give(&delivered);
}
xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
atomic_uint diagnostic_events;
static atomic_int detail_reason;
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data,
                                        size_t n)
{
    ++diagnostic_events;
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL)) {
        const xiaotai_cloud_service_rtc_ended_event *d = data;
        assert(n == sizeof *d && d->event.state == RTC(ENDED));
        detail_reason = d->reason;
        /* Dropping the optional detail must not suppress the original ENDED. */
        if (d->event.generation == 5) return XIAOTAI_ERR_NO_MEM;
    }
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL)) {
        if (voip_lock_check_session) {
            assert(signal_try_lock(voip_lock_check_session));
            signal_unlock(voip_lock_check_session);
        }
        ++wx_emitted;
    }
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC) &&
        ((const Event *)data)->state == RTC(CLOSED) && atomic_exchange(&closed_lost, false))
        return XIAOTAI_ERR_NO_MEM;
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY) && atomic_exchange(&lose_key, false))
        return XIAOTAI_ERR_NO_MEM;
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC) && atomic_exchange(&fail_event, false))
        return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_event_emit(name, args, data, n);
}
static xiaotai_err_t subscribe(void)
{
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_PRESENCE_FRAME, event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, extra_event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, extra_event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, extra_event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL, extra_event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, extra_event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL, extra_event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, extra_event, NULL));
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, event, NULL);
}
static void restart(void) {}
static void expect(uint64_t run, xiaotai_cloud_service_rtc_state state)
{
    while (published == consumed)
        assert(xiaotai_signal_take(&delivered, 3000));
    last = events[consumed++];
    assert(last.generation == run && last.state == state);
}

static void owner_fence(void *ctx)
{
    xiaotai_signal_give(ctx);
}

/* Event callbacks wake the test before the framework frees the payload.
 * A FIFO job on the same owner runs after that cleanup. */
static int64_t outstanding_after_events(void)
{
    xiaotai_signal_t done;
    assert(!xiaotai_signal_init(&done));
    assert(!xiaotai_run(owner_fence, &done));
    assert(xiaotai_signal_take(&done, 3000));
    xiaotai_signal_deinit(&done);
    return xiaotai_mem_host_outstanding();
}

static xiaotai_err_t start(void *self, const xiaotai_rtc_start_t *o, const xiaotai_rtc_upcalls_t *u,
                           int *detail)
{
    (void)self;
    owner = pthread_self();
    if (!cfg.wake_ctx) {
        assert(!strcmp(o->device_id, "fixture") && !strcmp(o->device_secret, "key"));
        assert(!strcmp(o->endpoint, "http://rtc.test"));
        up = *u;
        idle_start = true;
        return XIAOTAI_OK;
    }
    if (expected_id)
        assert(o->client_id && !strcmp(o->client_id, expected_id));
    else
        assert(!o->client_id);
    if (starts == 3 && !send_end) {
        assert(!strcmp(o->device_id, "other") && !strcmp(o->device_secret, "different"));
    } else {
        assert(!strcmp(o->device_id, "fixture") && !strcmp(o->device_secret, "key"));
    }
    assert(!strcmp(o->endpoint, "http://rtc.test") && o->links == 1);
    up = *u;
    starts++;
    if (quarantine) {
        assert(!pthread_setspecific(owner_exit, &stopped));
        *detail = starts == 1 ? -45 : 0;
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (failed_start)
        return XIAOTAI_ERR_NO_MEM;
    if (expire_start)
        return XIAOTAI_OK;
    if (start_delay && !inline_result)
        return 0;
    now += start_delay;
    if (starts == 2)
        polls_until_ready = 2;
    else
        up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    return 0;
}
static atomic_bool pause_bind, frame_and_end;
static atomic_uint bind_frames;
static unsigned big_mjpeg_frames;
static size_t big_mjpeg_last_size;
static xiaotai_frame_result_t big_mjpeg_down(uint64_t gen, const xiaotai_media_frame_t *f)
{
    assert(gen == 53U && f && f->format == XIAOTAI_FRAME_MJPEG && f->key &&
           f->size == 122880U && f->data[0] == 0xFFU && f->data[1] == 0xD8U &&
           f->data[f->size - 2U] == 0xFFU && f->data[f->size - 1U] == 0xD9U);
    big_mjpeg_last_size = f->size;
    ++big_mjpeg_frames;
    return XIAOTAI_FRAME_OK;
}

static void deliver_and_end(void)
{
    frame_and_end = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
}

/* Hold the binding worker until the owner finishes the entire batch. */
void cloud_test_bind_window(void)
{
    if (atomic_exchange(&pause_bind, false))
        deliver_and_end();
}

static xiaotai_frame_result_t bind_down(uint64_t gen, const xiaotai_media_frame_t *f)
{
    assert((gen == 38 || gen == 39) && f->format == XIAOTAI_FRAME_PCMA && f->size == 160);
    bind_frames++;
    return XIAOTAI_FRAME_OK;
}

static unsigned poll_backend(void *self)
{
    (void)self;
    assert(!polling && pthread_equal(owner, pthread_self()));
    if (!cfg.wake_ctx) {
        if (pending_reply) return 0; /* Accepted, no response yet. */
        assert(idle_start != pending_stop);
        up.on_system(up.ctx, idle_start ? XIAOTAI_RTC_SYSTEM_STARTED : XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        idle_start = pending_stop = false;
        return 1;
    }
    if (end_polls && !--end_polls)
        up.on_ended(up.ctx, 7, send_end->reason, PEER_CLOSED);
    if (pending_reply && !hold_reply) {
        pending_reply(reply_ctx, XIAOTAI_OK, 0, "{\"code\":200}");
        pending_reply = NULL;
        reply_ctx = NULL;
    }
    polling = true;
    /* A callback below wakes the test, which can immediately request a
     * barrier. Only the next poll may acknowledge it, after disconnects. */
    if (atomic_exchange(&poll_barrier, false))
        xiaotai_signal_give(&dialing);
    const char *call = atomic_exchange(&call_update, NULL);
    if (call)
        up.on_command(up.ctx, cfg.accept_inbound ? 8 : 7, 0x2000, (const uint8_t *)call, strlen(call));
    const char *update = atomic_exchange(&room_update, NULL);
    if (update)
        up.on_command(up.ctx, 7, 0x2200, (const uint8_t *)update, strlen(update));
    if (atomic_exchange(&frame_and_end, false)) {
        const uint8_t data[160] = {42};
        xiaotai_rtc_frame_t wire = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 3};
        up.on_frame(up.ctx, 7, &wire, data, sizeof data);
        up.on_ended(up.ctx, 7, XIAOTAI_RTC_END_REMOTE, 0);
        xiaotai_signal_give(&dialing);
    }
    if (atomic_exchange(&inject_sub_nonkey, false)) {
        up.on_subscription(up.ctx, 7, XIAOTAI_RTC_MEDIA_VIDEO, 11, false, true);
        up.on_subscription(up.ctx, 7, XIAOTAI_RTC_MEDIA_AUDIO, 10, true, true);
        up.on_subscription(up.ctx, 7, XIAOTAI_RTC_MEDIA_VIDEO, 11, true, false);
        xiaotai_signal_give(&dialing);
    }
    if (atomic_exchange(&inject_sub_video_on, false)) {
        up.on_subscription(up.ctx, 7, XIAOTAI_RTC_MEDIA_VIDEO, 11, true, true);
    }
    if (pin) {
        assert(++spins <= 4 && "owner must block so the producer can unpin");
        if (yielded) {
            pin = false;
            up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        } else {
            cfg.wake(cfg.wake_ctx);
        }
    }
    if ((start_delay && !inline_result) || delayed_request) {
        now += delayed_request ? dial_delay : start_delay;
        if (batch == CANCEL) {
            xiaotai_signal_give(&dialing);
            assert(xiaotai_signal_take(&resume, 3000));
        }
        if (batch == NONE || batch == SUCCESS) {
            if (delayed_request)
                up.on_connected(up.ctx, delayed_request, 7, XIAOTAI_RTC_END_NONE, 0);
            else
                up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
        }
        if (batch == DIAL_FAILURE) {
            up.on_connected(up.ctx, delayed_request, 0, XIAOTAI_RTC_END_FAILED, -42);
            now += 1000000; /* STOPPED crosses the deadline in the same poll. */
        }
        if (batch != NONE) {
            if (batch == SUCCESS)
                now += 20000000;
            up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, -71);
        }
        delayed_request = 0;
        start_delay = 0;
    }
    if (atomic_exchange(&expire_start, false))
        now += 16000000;
    if (polls_until_ready && !--polls_until_ready)
        up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    if (atomic_exchange(&natural, false))
        up.on_ended(up.ctx, 7, XIAOTAI_RTC_END_REMOTE, 0);
    if (atomic_exchange(&listening, false))
        up.on_inbound(up.ctx, 8);
    if (atomic_exchange(&duplicate_inbound, false))
        up.on_inbound(up.ctx, 9);
    if (atomic_exchange(&rejected_callbacks, false)) {
        const uint8_t junk[4] = {1, 2, 3, 4};
        xiaotai_rtc_frame_t wire = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 10};
        up.on_subscription(up.ctx, 9, XIAOTAI_RTC_MEDIA_VIDEO, 11, true, true);
        up.on_frame(up.ctx, 9, &wire, junk, sizeof junk);
        up.on_ended(up.ctx, 9, XIAOTAI_RTC_END_REMOTE, 0);
        xiaotai_signal_give(&dialing);
    }
    if (atomic_exchange(&duplicate_inbound_then_closed, false)) {
        up.on_inbound(up.ctx, 10);
        up.on_closed(up.ctx, 10);
        xiaotai_signal_give(&dialing);
    }
    if (atomic_exchange(&duplicate_inbound_reuse, false)) {
        up.on_inbound(up.ctx, 11);
        up.on_closed(up.ctx, 11);
        up.on_inbound(up.ctx, 11);
        xiaotai_signal_give(&dialing);
    }
    if (late && !hold_dial && !pending_stop) {
        now += 50000;
        if (drain_case.mode == LATE_CONNECT && ++drain_case.dial_polls == 2) {
            late = false;
            up.on_connected(up.ctx, 1, 7, XIAOTAI_RTC_END_NONE, 0);
        }
    } else if (drain_case.mask && !pending_stop) {
        const unsigned n = ++drain_case.polls;
        now += 50000;
        assert(n <= 20); /* A lost close must not wait forever. */
        if (drain_case.mode == STOP_FIRST) {
            drain_case.stopped = true;
            up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        } else if (drain_case.mode == EXTRA_CLOSE) {
            if (n == 1) up.on_inbound(up.ctx, 9);
            if (n == 2) {
                up.on_closed(up.ctx, 8);
                up.on_inbound(up.ctx, 9); /* duplicate while already closing */
            }
            if (n == 3) up.on_closed(up.ctx, 9);
        } else if (drain_case.mode == MISSING_CLOSE) {
            if (n == 3) up.on_inbound(up.ctx, 9); /* shares the original deadline */
        } else if (n == 1) {
            up.on_closed(up.ctx, 99); /* unrelated close cannot release the wait */
        } else if (n == 2) {
            up.on_closed(up.ctx, drain_case.mode == LATE_CONNECT ? 7 : 8);
        }
    }
    if (pending_stop) {
        if (atomic_exchange(&late, false))
            up.on_connected(up.ctx, 1, 7, XIAOTAI_RTC_END_NONE, 0);
        cfg.wake(cfg.wake_ctx); /* #202: synchronous owner re-arm */
        if (permit_stop) {
            pending_stop = false;
            drain_case.stopped = true;
            up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        }
    }
    if (slow_poll_tail)
        now += 20000000;
    polling = false;
    return 0;
}
static xiaotai_err_t stop(void *self, int *detail)
{
    (void)self;
    (void)detail;
    assert(!polling && !pending_stop && pthread_equal(owner, pthread_self()));
    if (!cfg.wake_ctx) {
        if (pending_reply) {
            pending_reply(reply_ctx, XIAOTAI_ERR_INVALID_STATE, 0, NULL);
            pending_reply = NULL;
            reply_ctx = NULL;
        }
        pending_stop = true;
        return XIAOTAI_OK;
    }
    if (drain_case.mode) {
        ++drain_case.stops;
        switch (drain_case.mode) {
        case ASYNC_CLOSE: case LATE_CONNECT: assert(drain_case.polls == 2); break;
        case MISSING_CLOSE: assert(drain_case.polls == 5); break; /* 250 ms total */
        case DISCONNECT_ERROR: assert(!drain_case.polls); break;
        case EXTRA_CLOSE: assert(drain_case.polls == 3); break;
        default: assert(false);
        }
    }
    if (atomic_exchange(&reject_stop, false))
        return XIAOTAI_ERR_BUSY;
    if (atomic_exchange(&inline_stop, false)) {
        up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        return XIAOTAI_OK;
    }
    pending_stop = true;
    xiaotai_signal_give(&stopped);
    return 0;
}
static void uninit(void *self)
{
    (void)self;
    assert(!pending_stop && !polling && pthread_equal(owner, pthread_self()));
    assert(!drain_case.mode || drain_case.stopped);
    if (cfg.wake_ctx) releases++;
}
static xiaotai_err_t connect_peer(void *self, const char *peer, const char *token, uint32_t request,
                                  int *detail)
{
    (void)self;
    (void)detail;
    assert(!strcmp(token, "access") && pthread_equal(owner, pthread_self()));
    assert(!strcmp(peer, "peer"));
    devices++;
    up.on_connected(up.ctx, request, 7, XIAOTAI_RTC_END_NONE, 0);
    return 0;
}
static atomic_bool with_events;
extern _Thread_local size_t cloud_test_bulk_bytes;
static atomic_int broken_batch;
static xiaotai_err_t connect_service(void *self, const char *peer, const char *token, uint32_t request,
                                     int *detail)
{
    (void)self;
    (void)detail;
    assert(pthread_equal(owner, pthread_self()));
    if (hold_dial) {
        xiaotai_signal_give(&dialing);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    assert(!strcmp(peer, "agent") && !strcmp(token, "access"));
    services++;
    if (dial_delay && !inline_result) {
        delayed_request = request;
        return 0;
    }
    now += dial_delay;
    if (!late)
        up.on_connected(up.ctx, request, 7, XIAOTAI_RTC_END_NONE, 0);
    if (broken_batch == 3) {
        uint8_t last = 42;
        up.on_command(up.ctx, 7, 31, &last, 1);
        last = 0;
        up.on_key_request(up.ctx, 7, 9);
        up.on_ended(up.ctx, 7, XIAOTAI_RTC_END_REMOTE, 0);
    }
    if (broken_batch == 4) {
        const uint8_t data[] = {1, 2, 3};
        up.on_command(up.ctx, 7, 1, data, sizeof data);
        xiaotai_mem_host_fail_nth(1);
        up.on_command(up.ctx, 7, 2, data, sizeof data);
        assert(!xiaotai_mem_host_fail_pending());
    }
    if (broken_batch == 1)
        up.on_command(up.ctx, 7, 0, NULL, 2049);
    if (broken_batch == 2)
        for (unsigned i = 0; i < 9; ++i)
            up.on_key_request(up.ctx, 7, 9);
    if (atomic_exchange(&inject_sub_early_video, false)) {
        up.on_subscription(up.ctx, 7, XIAOTAI_RTC_MEDIA_VIDEO, 11, true, true);
    }
    if (with_events) {
        const size_t before = cloud_test_bulk_bytes;
        uint8_t data[] = {1, 0, 77};
        up.on_command(up.ctx, 99, 1, NULL, 3000);
        up.on_command(up.ctx, 7, UINT32_MAX, data, sizeof data);
        data[2] = 0;
        uint8_t full[2048] = {0};
        full[2047] = 81;
        up.on_command(up.ctx, 7, UINT32_MAX, full, sizeof full);
        full[2047] = 0;
        up.on_command(up.ctx, 7, UINT32_MAX, NULL, 0);
        up.on_key_request(up.ctx, 7, 9);
        assert(cloud_test_bulk_bytes - before == sizeof data + sizeof full);
    }
    return 0;
}
static xiaotai_err_t disconnect_peer(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    (void)self;
    (void)detail;
    assert(!polling && pthread_equal(owner, pthread_self()));
    if (hangup_sink) {
        ASSERT_VOIP(conn == 7 && hangups == 1);
        ASSERT_VOIP(__real_xiaotai_time_us() - hangup_at >= 100000);
    }
    atomic_store(&last_disconnected_conn, (uint64_t)conn);
    disconnects++;
    if (drain_case.mode) {
        assert(conn >= 7 && conn <= 9 && !(drain_case.mask & (1U << conn)));
        drain_case.mask |= 1U << conn;
        if (drain_case.mode == DISCONNECT_ERROR) {
            *detail = -438;
            return XIAOTAI_FAIL;
        }
        return XIAOTAI_OK;
    }
    up.on_closed(up.ctx, conn);
    return 0;
}
static xiaotai_err_t audio(void *self, xiaotai_rtc_conn_t c, uint8_t stream, bool on, int *d)
{
    (void)self;
    (void)d;
    assert(pthread_equal(owner, pthread_self()) && c == 7 && stream == 3 && on);
    return XIAOTAI_OK;
}
static atomic_bool inject_delta, inject_incomplete;
static const uint8_t delta_frame[] = {0, 0, 1, 0x41, 1};
static xiaotai_err_t key(void *self, xiaotai_rtc_conn_t c, uint8_t stream, int *d)
{
    (void)self;
    (void)d;
    assert(pthread_equal(owner, pthread_self()) && c == 7 && stream == 9);
    if (atomic_exchange(&inject_incomplete, false)) {
        const uint8_t missing_params[] = {0, 0, 1, 5, 1};
        xiaotai_rtc_frame_t wire = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = stream,
                                   .codec = XIAOTAI_RTC_VIDEO_H264, .timestamp_ms = 123, .key = true};
        up.on_frame(up.ctx, c, &wire, missing_params, sizeof missing_params);
    }
    if (atomic_exchange(&inject_delta, false)) {
        xiaotai_rtc_frame_t wire = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = stream,
                                   .codec = XIAOTAI_RTC_VIDEO_H264, .timestamp_ms = 123};
        up.on_frame(up.ctx, c, &wire, delta_frame, sizeof delta_frame);
    }
    if (lose_key)
        up.on_key_request(up.ctx, c, stream);
    return XIAOTAI_OK;
}
static unsigned pulls;
static xiaotai_err_t command(void *self, xiaotai_rtc_conn_t c, uint32_t word, const uint8_t *data,
                             size_t n, int *d)
{
    (void)self;
    (void)d;
    if (word == 0x2001) {
        static const char expected[] = "{\"reason\":0}";
        ASSERT_VOIP(hangup_sink && c == 7 && !hangups && pthread_equal(owner, pthread_self()));
        ASSERT_VOIP(n == sizeof expected - 1 && !memcmp(data, expected, n));
        ASSERT_VOIP(hangup_sink(41, &voice_frame) == XIAOTAI_FRAME_INACTIVE);
        hangup_at = __real_xiaotai_time_us();
        ++hangups;
        return XIAOTAI_OK;
    }
    if (word == 0x2000) {
        const char expected[] = "{\"room_id\":\"abc\"}";
        assert(n == sizeof expected - 1 && !memcmp(data, expected, n));
        up.on_command(up.ctx, c, word, data, n);
        return XIAOTAI_OK;
    }
    if ((word & 0xffff) == 0x1105) {
        assert((word >> 16) == 1U + pulls % UINT16_MAX && n == 1 && *data == 1);
        if (++pulls == 1) up.on_command(up.ctx, c, 0x2000, NULL, 0);
        return XIAOTAI_OK;
    }
    if (word == 0x2200) {
        char json[1024] = {0};
        assert(n < sizeof json);
        memcpy(json, data, n);
        const char *reply;
        if (!strcmp(json, "{\"jsonrpc\":\"2.0\",\"method\":\"get_room_snapshot\"}")) {
            assert(pthread_equal(owner, pthread_self()) && c == 7);
            snapshot_requests++;
            xiaotai_signal_give(&changed);
            return XIAOTAI_OK;
        }
        if (domain_room && !strstr(json, "leave_room")) {
            const char *id = strstr(json, "\"id\":");
            assert(id && sscanf(id, "\"id\":%u", &rpc_id) == 1 && rpc_id && rpc_id < 100);
            if (strstr(json, "join_room"))
                assert(strstr(json, "\"mic_state\":\"off\"") && strstr(json, "\"room_id\":\"abc\""));
            else assert(strstr(json, "set_mic_state") && strstr(json, "\"mic_state\":\"speaking\""));
            return rpc_fault;
        }
        if (strstr(json, "join_room")) {
            assert(strstr(json, "\"id\":1") && strstr(json, "\"room_id\":\"abc\""));
            reply = "{\"method\":\"room_snapshot\",\"params\":{\"participants\":[{\"participant_id\":\"a\",\"mic_"
                    "state\":\"speaking\"},{\"participant_id\":\"b\",\"mic_state\":\"speaking\"}]}}";
        } else if (strstr(json, "set_mic_state")) {
            reply = "{\"method\":\"participant_mic_state_changed\",\"params\":{\"participant_id\":\"a\",\"mic_state\":"
                    "\"off\"}}";
        } else {
            assert(strstr(json, "leave_room") && !strstr(json, "\"id\""));
            return XIAOTAI_OK;
        }
        up.on_command(up.ctx, c, word, (const uint8_t *)reply, strlen(reply));
        return XIAOTAI_OK;
    }
    assert(pthread_equal(owner, pthread_self()) && c == 7 && word == UINT32_MAX);
    calls_to_backend++;
    if (hold_command) {
        xiaotai_os_host_advance_us(16000000);
        xiaotai_signal_give(&command_started);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    assert(!n || (n == 2048 && data[2047] == 42));
    return XIAOTAI_OK;
}
typedef struct {
    xiaotai_media_audio_pair_t pair;
    xiaotai_frame_format_t up, down;
    uint8_t wire_up, wire_down;
    size_t up_size, down_size;
} Profile;

enum { PROFILE_FIRST_GEN = 65U };
static const Profile profiles[] = {
    {{XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_PCMA_8K},
     XIAOTAI_FRAME_PCMA, XIAOTAI_FRAME_PCMA, XIAOTAI_RTC_AUDIO_PCMA_8K, XIAOTAI_RTC_AUDIO_PCMA_8K, 160, 320},
    {{XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K},
     XIAOTAI_FRAME_ALAW_16K, XIAOTAI_FRAME_OPUS_16K, XIAOTAI_RTC_AUDIO_ALAW_16K, XIAOTAI_RTC_AUDIO_OPUS_16K, 320, 160},
    {{XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET},
     XIAOTAI_FRAME_OPUS_16K, XIAOTAI_FRAME_OPUS_16K, XIAOTAI_RTC_AUDIO_OPUS_16K, XIAOTAI_RTC_AUDIO_OPUS_16K, 160, 400},
    {{XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_PCMA_8K},
     XIAOTAI_FRAME_OPUS_16K, XIAOTAI_FRAME_PCMA, XIAOTAI_RTC_AUDIO_OPUS_16K, XIAOTAI_RTC_AUDIO_PCMA_8K, 7, 1},
    {{XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET},
     XIAOTAI_FRAME_PCMA, XIAOTAI_FRAME_OPUS_16K, XIAOTAI_RTC_AUDIO_PCMA_8K, XIAOTAI_RTC_AUDIO_OPUS_16K, 160, 1},
    {{XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS},
     XIAOTAI_FRAME_PCMA, XIAOTAI_FRAME_OPUS_16K, XIAOTAI_RTC_AUDIO_PCMA_8K, XIAOTAI_RTC_AUDIO_OPUS_16K, 160, 160},
    {{XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS},
     XIAOTAI_FRAME_PCMA, XIAOTAI_FRAME_PCMA, XIAOTAI_RTC_AUDIO_PCMA_8K, XIAOTAI_RTC_AUDIO_PCMA_8K, 160, 160},
};
static const Profile *profile;
static atomic_uint profile_received;
static atomic_bool hold_caps;
static const xiaotai_rtc_caps_t *profile_caps(void *self)
{
    (void)self;
    static const xiaotai_rtc_caps_t fixed = {.alaw_16k_up_opus_16k_down = true};
    static const xiaotai_rtc_caps_t duplex = {.opus_16k_duplex = true};
    if (!profile)
        return NULL;
    assert(pthread_equal(owner, pthread_self()));
    if (atomic_exchange(&hold_caps, false)) {
        xiaotai_signal_give(&dialing);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    if (profile == profiles)
        return NULL;
    return profile == profiles + 1 ? &fixed : &duplex;
}

static xiaotai_frame_result_t profile_down(uint64_t gen, const xiaotai_media_frame_t *f)
{
    assert(gen == PROFILE_FIRST_GEN + (size_t)(profile - profiles));
    assert(!f->key && f->timestamp_ms == 123 && f->format == profile->down);
    assert(f->size == profile->down_size && f->data[0] == 42);
    ++profile_received;
    return XIAOTAI_FRAME_OK;
}

static void profile_send(const xiaotai_rtc_frame_t *f, const uint8_t *data, size_t n)
{
    assert(f->media == XIAOTAI_RTC_MEDIA_AUDIO && f->stream == 5 && !f->key);
    assert(f->codec == profile->wire_up && f->timestamp_ms == 123);
    assert(n == profile->up_size && data[0] == 42);
    const unsigned before = atomic_load(&profile_received);
    uint8_t payload[400] = {42};
    xiaotai_rtc_frame_t packet = *f;
    size_t bytes = profile->down_size;
    packet.codec = profile->wire_down == XIAOTAI_RTC_AUDIO_OPUS_16K
                       ? XIAOTAI_RTC_AUDIO_PCMA_8K : XIAOTAI_RTC_AUDIO_OPUS_16K;
    if (profile->pair.down == XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS)
        packet.codec = XIAOTAI_RTC_AUDIO_ALAW_16K;
    up.on_frame(up.ctx, 7, &packet, payload, 160);
    packet.codec = profile->wire_down;
    packet.key = true;
    up.on_frame(up.ctx, 7, &packet, payload, bytes);
    packet.key = false;
    up.on_frame(up.ctx, 7, &packet, payload, 0);
    up.on_frame(up.ctx, 8, &packet, payload, bytes);
    packet.stream++;
    up.on_frame(up.ctx, 7, &packet, payload, bytes);
    packet.stream--;
    if (packet.codec == XIAOTAI_RTC_AUDIO_PCMA_8K)
        up.on_frame(up.ctx, 7, &packet, payload, 321);
    assert(profile_received == before);
    up.on_frame(up.ctx, 7, &packet, payload, bytes);
    assert(profile_received == before + 1U);
}

static xiaotai_err_t send_frame(void *self, xiaotai_rtc_conn_t c, const xiaotai_rtc_frame_t *f,
                                const uint8_t *data, size_t n, int *d)
{
    (void)self;
    (void)d;
    assert(pthread_equal(owner, pthread_self()) && c == 7);
    if (send_end) {
        assert(send_end->video == (f->media == XIAOTAI_RTC_MEDIA_VIDEO));
        /* A fatal result normally stops both lanes before the next send.
         * Inject the earlier completion on the owner to exercise precedence. */
        if (send_end->timing == PRIOR_SEND)
            cloud_rtc_send_stopped(up.ctx, (xiaotai_rtc_backend_t){0}, XIAOTAI_FAIL, LOCAL_ERROR);
        if (send_end->timing == PRIOR_KEY) {
            lose_key = true;
            up.on_key_request(up.ctx, c, 9);
            assert(!lose_key);
        }
        if (send_end->timing == NEXT_POLL) end_polls = 1;
        else if (send_end->timing == LATER_POLL) end_polls = 2;
        else up.on_ended(up.ctx, send_end->timing == FOREIGN_END ? 9 : c, send_end->reason, PEER_CLOSED);
        *d = send_end->detail;
        return send_end->error;
    }
    if (profile) {
        profile_send(f, data, n);
        xiaotai_signal_give(&changed);
        return XIAOTAI_OK;
    }
    if (hold_send) {
        xiaotai_signal_give(&dialing);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    if (f->media == XIAOTAI_RTC_MEDIA_VIDEO && video_error) {
        *d = frame_us ? 0 : -43210;
        return atomic_exchange(&video_error, 0);
    }
    if (atomic_exchange(&fatal_send, false)) return XIAOTAI_ERR_INVALID_STATE;
    if (fail_send && !hold_send) {
        fail_send = false;
        return XIAOTAI_ERR_BUSY;
    }
    if (fail_send)
        return XIAOTAI_FAIL;
    assert(n && f->timestamp_ms == 123);
    if (f->media == XIAOTAI_RTC_MEDIA_AUDIO) {
        assert(f->stream == 3 && n == 160 && data[0] == 42 && f->codec == XIAOTAI_RTC_AUDIO_PCMA_8K);
        /* Same stream, connection and PCMA-sized payload. Only the codec differs. */
        unsigned before = received;
        xiaotai_rtc_frame_t other = *f;
        other.codec = XIAOTAI_RTC_AUDIO_ALAW_16K;
        up.on_frame(up.ctx, c, &other, data, n);
        other.codec = XIAOTAI_RTC_AUDIO_OPUS_16K;
        up.on_frame(up.ctx, c, &other, data, n);
        assert(received == before);
    } else if (!f->key)
        assert(f->stream == 9 && f->codec == XIAOTAI_RTC_VIDEO_H264 &&
               n == sizeof delta_frame && !memcmp(data, delta_frame, n));
    else
        assert(f->stream == 9 && f->key &&
               f->codec == (data[0] ? XIAOTAI_RTC_VIDEO_MJPEG : XIAOTAI_RTC_VIDEO_H264));
    xiaotai_rtc_frame_t wrong = *f;
    wrong.stream++;
    up.on_frame(up.ctx, 7, &wrong, data, n);
    up.on_frame(up.ctx, 8, f, data, n);
    up.on_frame(up.ctx, 7, f, data, n);
    sent++;
    xiaotai_signal_give(&changed);
    return XIAOTAI_OK;
}
static xiaotai_frame_result_t down(uint64_t gen, const xiaotai_media_frame_t *f)
{
    assert(gen == 32 && f->timestamp_ms == 123 && f->data);
    if (f->key)
        assert(f->format == (f->data[0] ? XIAOTAI_FRAME_MJPEG : XIAOTAI_FRAME_H264));
    else if (f->format == XIAOTAI_FRAME_H264)
        assert(f->size == sizeof delta_frame && !memcmp(f->data, delta_frame, f->size));
    else
        assert(f->format == XIAOTAI_FRAME_PCMA);
    received++;
    return XIAOTAI_FRAME_OK;
}
static xiaotai_err_t reject_invite(void *self, const char *path, const char *body, const char *token,
                                     xiaotai_rtc_service_callback_t cb, void *ctx, int *detail)
{
    (void)self;
    ASSERT_VOIP(pthread_equal(owner, pthread_self()));
    ASSERT_VOIP(!strcmp(path, "/v1/wxvoip/reject") && !token && cb && detail);
    ASSERT_VOIP(strstr(body, "wx_room_id") && !strstr(body, "secret"));
    ASSERT_VOIP(strstr(body, strstr(body, "busy-room-bare") ? "\"hangup_reason\":5" : "\"hangup_reason\":7"));
    if (strstr(body, "busy-room-2")) {
        ASSERT_VOIP(cfg.wake_ctx && !pending_reply);
        pending_reply = cb;
        reply_ctx = ctx;
        *detail = 0;
        return XIAOTAI_OK;
    }
    if (strstr(body, "busy-room-C")) {
        static bool retried;
        if (retried) return XIAOTAI_FAIL;
        retried = true;
        return XIAOTAI_ERR_BUSY;
    }
    if (strstr(body, "offline-A")) return XIAOTAI_FAIL;
    bool domain = strstr(body, "domain-") != NULL;
    if (domain) {
        ++reject_posts;
        if (strstr(body, "domain-timeout")) {
            ASSERT_VOIP(!cfg.wake_ctx && !pending_reply);
            pending_reply = cb;
            reply_ctx = ctx;
            *detail = 0;
            return XIAOTAI_OK;
        }
        if (strstr(body, "domain-log")) {
            ASSERT_VOIP(strstr(body, "\"wx_app_id\":\"app\"") && strstr(body, "\"wx_model_id\":\"model\""));
            ASSERT_VOIP(strstr(body, "\"wx_session_token\":\"server\"") && strstr(body, "\"wx_payload\":\"payload\""));
        }
        if (replace_invitation) {
            replace_invitation = false;
            message(online_client, false,
                    "{\"channel\":\"wx\",\"type\":\"room_cancel\",\"payload\":{\"wx_room_id\":\"domain-old\"}}");
            message(online_client, false,
                    "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"domain-new\","
                    "\"peer_id\":\"agent\",\"token\":\"secret\"}}");
        }
        if (reject_fault) return reject_fault;
    }
    *detail = 0;
    if (reject_completion) {
        cb(ctx, reject_completion, 0, NULL); /* Accepted. Cannot retry this ticket. */
        return XIAOTAI_OK;
    }
    cb(ctx, reject_status == 200 ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE,
       reject_status == 200 ? 0 : reject_status, domain ? response : "{\"code\":200}");
    return XIAOTAI_OK;
}
static bool transport_only;
xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *config)
{
    static const xiaotai_rtc_backend_v1_1_t ops = {
        .service_request = reject_invite,
        .base = {.ops_version = {1, 1, sizeof ops},
                 .caps = profile_caps,
                 .start = start,
                 .stop = stop,
                 .poll = poll_backend,
                 .uninit = uninit,
                 .connect = connect_peer,
                 .connect_service = connect_service,
                 .disconnect = disconnect_peer,
                 .subscribe_audio = audio,
                 .subscribe_video = audio,
                 .request_key = key,
                 .command = command,
                 .send = send_frame}};
    cfg = *config;
    /* The notice worker polls an idle stack without a wake context. */
    owner_thread = cfg.wake_ctx != NULL;
    assert(!cfg.wake_ctx || cfg.wake);
    static const xiaotai_rtc_backend_ops_t no_rejection = {0};
    return (xiaotai_rtc_backend_t){.ops = transport_only ? &no_rejection : &ops.base};
}
static void idle(Session *s, uint64_t gen)
{
    xiaotai_err_t e;
    for (unsigned i = 0; i < 3000; i++) {
        e = CS(rtc_start)(s, RTC(IDLE), gen);
        if (!e)
            return;
        assert(e == XIAOTAI_ERR_BUSY);
        xiaotai_delay_ms(1);
    }
    assert(false);
}
static void finish(Session *s, uint64_t gen)
{
    assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_signal_take(&stopped, 3000));
    expect(gen, RTC(ENDED));
    assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY);
    permit_stop = true;
    expect(gen, RTC(CLOSED));
    idle(s, gen);
    permit_stop = false;
}
/* Observe the scheduler seeing a new online generation before advancing the clock.
 * Snapshot calls run on the test thread and must not satisfy this barrier. */
static pthread_t caller;
static void *wait_online(void *ctx)
{
    offline = true;
    assert(CS(online_start)(ctx, 5000) == XIAOTAI_ERR_INVALID_STATE);
    return NULL;
}

void cloud_online_wake_test(Session *s)
{
    pthread_t thread;
    assert(!xiaotai_signal_init(&inspected));
    assert(!pthread_create(&thread, NULL, wait_online, s));
    assert(xiaotai_signal_take(&inspected, 1000));
    assert(CS(online_stop)(s) == XIAOTAI_ERR_BUSY);
    assert(!pthread_join(thread, NULL));
    assert(!CS(online_stop)(s));
    assert(!pthread_create(&thread, NULL, wait_online, s));
    assert(xiaotai_signal_take(&inspected, 1000));
    assert(CS(session_destroy)(&s) == XIAOTAI_ERR_BUSY && s);
    assert(!pthread_join(thread, NULL));
    assert(!CS(session_destroy)(&s) && !s);
    xiaotai_signal_deinit(&inspected);
}

void __real_xiaotai_presence_stats(const xiaotai_presence_t *, xiaotai_presence_stats_t *);
void __wrap_xiaotai_presence_stats(const xiaotai_presence_t *p, xiaotai_presence_stats_t *st)
{
    __real_xiaotai_presence_stats(p, st);
    if (offline) st->connected = false;
    if (reconnected && st->online == 2 && !pthread_equal(caller, pthread_self()))
        xiaotai_signal_give(&tick);
}
static void heartbeat(Session *s, unsigned count)
{
    /* The first retry also needs the previous target guard to have expired. */
    xiaotai_os_host_advance_us(count == 1 && EXPECT_RING_S > 30 ? (EXPECT_RING_S + 1) * 1000000LL : 31000000);
    for (unsigned i = 0; i < 3000; i++) {
        CS(online_stats) st;
        assert(!CS(online_snapshot)(s, &st));
        if (st.heartbeats == count)
            return;
        assert(st.heartbeats < count);
        xiaotai_delay_ms(1);
    }
    assert(false);
}
/* Keep the cursor in bounds even if a future fixture grows. */
#define APPEND_BODY(...) do { \
    const size_t remaining = sizeof body - (size_t)(p - body); \
    const int written = snprintf(p, remaining, __VA_ARGS__); \
    assert(written >= 0 && (size_t)written < remaining); \
    p += written; \
} while (0)
static void large_book(Session *s)
{
    static CS(contact) book[256];
    CS(contact_stats) stats;
    response = "{\"code\":200,\"data\":{\"contacts\":[]}}";
    assert(!CS(contacts)(s, book, 256, &stats) && !stats.count && !stats.skipped && !stats.dropped);
    static char body[512 * 1024];
    response = body;
    for (unsigned width = 96; width <= 256; width += 160) {
        char *p = body;
        APPEND_BODY("{\"code\":200,\"data\":{\"contacts\":[");
        for (unsigned i = 0; i < 256; i++) {
            APPEND_BODY("%s{\"type\":\"device\",\"device_id\":\"%u\",\"name\":\"", i ? "," : "", i);
            for (unsigned j = 0; j < width; j++)
                APPEND_BODY("%s", width == 96 ? "A" : "\\u0041");
            APPEND_BODY("\"}");
        }
        APPEND_BODY("]}}");
        assert(!CS(contacts)(s, book, 256, &stats));
        assert(stats.count == 256 && stats.devices == 256 && !stats.wechat && !stats.skipped && !stats.dropped);
        for (unsigned i = 0; i < 256; i++) {
            char id[8];
            snprintf(id, sizeof id, "%u", i);
            assert(!strcmp(book[i].id, id) && strlen(book[i].name) == 64 && strspn(book[i].name, "A") == 64);
        }
    }
    /* Initial storage, HTTP client, then the first growth allocation. */
    xiaotai_mem_host_fail_nth(3);
    assert(CS(contacts)(s, book, 256, &stats) == XIAOTAI_ERR_NO_MEM);
    assert(!stats.count && !book[255].name[0]);
    char *p = body;
    APPEND_BODY("{\"code\":200,\"data\":{\"contacts\":[");
    for (unsigned i = 0; i < 8200; i++)
        APPEND_BODY("%s0", i ? "," : "");
    APPEND_BODY("]}}");
    assert(CS(contacts)(s, book, 256, &stats) == XIAOTAI_ERR_INVALID_RESPONSE && !stats.skipped);
    static char oversized[2 * 1024 * 1024 + 2];
    memset(oversized, ' ', sizeof oversized - 1);
    response = oversized;
    assert(CS(contacts)(s, book, 256, &stats) == XIAOTAI_ERR_INVALID_RESPONSE && !stats.count);
    response = NULL;
}

#undef APPEND_BODY

static void deadline_case(Session *s, unsigned gen, bool dial, int64_t delay, bool sync)
{
    unsigned before = disconnects;
    inline_result = sync;
    start_delay = dial ? 0 : delay;
    dial_delay = dial ? delay : 0;
    inline_stop = true;
    assert(!CS(rtc_start)(s, dial ? RTC(DIAL) : RTC(LISTEN), gen));
    if (dial) {
        Access a;
        expect(gen, RTC(READY));
        assert(!CS(ai_access)(s, &a) && !CS(rtc_connect)(s, gen, a.ref));
    }
    expect(gen, RTC(ENDED));
    assert(detail_reason == RTC(END_TIMEOUT));
    assert(last.result == XIAOTAI_ERR_TIMEOUT);
    expect(gen, RTC(CLOSED));
    idle(s, gen);
    assert(disconnects == before + dial);
    start_delay = dial_delay = 0;
}

static void stopped_batch(Session *s, unsigned gen, bool dial, enum StopBatch result,
                          int64_t elapsed, xiaotai_err_t expected)
{
    unsigned before = releases;
    batch = result;
    inline_result = false;
    start_delay = dial ? 0 : elapsed;
    dial_delay = dial ? elapsed : 0;
    assert(!CS(rtc_start)(s, dial ? RTC(DIAL) : RTC(LISTEN), gen));
    if (dial) {
        Access a;
        expect(gen, RTC(READY));
        assert(!CS(ai_access)(s, &a) && !CS(rtc_connect)(s, gen, a.ref));
    }
    if (result == CANCEL) {
        assert(xiaotai_signal_take(&dialing, 3000));
        assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY);
        xiaotai_signal_give(&resume);
    }
    expect(gen, RTC(ENDED));
    assert(last.result == expected);
    expect(gen, RTC(CLOSED));
    idle(s, gen);
    assert(releases == before + 1);
    batch = NONE;
    dial_delay = 0;
}

static void verify_dial_log(Session *s, bool failed)
{
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    if (!log || saved < 0 || dup2(fileno(log), STDERR_FILENO) < 0) abort();
    if (failed) stopped_batch(s, 55, true, DIAL_FAILURE, 14831000, XIAOTAI_FAIL);
    else stopped_batch(s, 19, true, NO_RESULT, 16000000, XIAOTAI_ERR_TIMEOUT);
    if (fflush(stderr) || dup2(saved, STDERR_FILENO) < 0) abort();
    close(saved);
    rewind(log);
    char line[512];
    unsigned reports = 0;
    while (fgets(line, sizeof line, log)) {
        if (!strstr(line, "dial_stop=")) continue;
        /* STOPPED(-71) must not overwrite the earlier dial failure (-42). */
        const char *report = failed ? "dial_stop=backend_error rtc=55 elapsed_ms=14831 "
                                    : "dial_stop=dial_timeout rtc=19 elapsed_ms=16000 ";
        const char *detail = strstr(line, " detail=");
        if (!strstr(line, report) || !detail || strcmp(detail, failed ? " detail=-42\n" : " detail=-71\n") ||
            strstr(line, "agent") || strstr(line, "access")) abort();
        ++reports;
    }
    fclose(log);
    if (reports != 1) abort();
}

static void verify_id(Session *s, unsigned gen, const char *id, const CS(login_fields) *login)
{
    expected_id = id;
    inline_stop = true;
    assert(!CS(rtc_start)(s, RTC(LISTEN), gen));
    expect(gen, RTC(READY));
    assert(CS(session_login_with_client_id)(s, login, "busy", 500) == XIAOTAI_ERR_BUSY);
    idle(s, gen);
    expect(gen, RTC(ENDED));
    expect(gen, RTC(CLOSED));
    expected_id = NULL;
}

static void login_cases(Session *s, const CS(session_options) *options, const CS(login_fields) *login)
{
    Session *other;
    char id[66], original[65];
    memset(id, 'x', sizeof id);
    id[64] = 0;
    memcpy(original, id, sizeof original);
    check_login = true;
    assert(!CS(session_login_with_client_id)(s, login, id, 500));
    memset(id, 'y', 65);
    id[65] = 0;
    assert(CS(session_login_with_client_id)(s, login, id, 500) == XIAOTAI_ERR_INVALID_SIZE);
    assert(CS(session_login_with_client_id)(s, login, "invalid", 0) == XIAOTAI_ERR_INVALID_ARG);
    reject_login = true;
    assert(CS(session_login_with_client_id)(s, login, "rejected", 500) == XIAOTAI_ERR_INVALID_RESPONSE);
    reject_login = false;
    verify_id(s, 25, original, login);
    assert(!CS(session_create)(options, &other));
    assert(!CS(session_login_with_client_id)(other, login, "second", 500));
    verify_id(other, 26, "second", login);
    verify_id(s, 27, original, login);
    assert(!CS(session_destroy)(&other));
    assert(!CS(session_login_with_client_id)(s, login, "replacement", 500));
    CS(report_fields) report = {.fingerprint = "binding"};
    assert(!CS(bind_report)(s, &report, 500));
    assert(CS(session_login_with_client_id)(s, login, "busy", 500) == XIAOTAI_ERR_BUSY);
    assert(!CS(bind_close)(s));
    verify_id(s, 28, "replacement", login);
    assert(!CS(session_login_with_client_id)(s, login, "", 500));
    verify_id(s, 29, NULL, login);
    assert(!CS(session_login_with_client_id)(s, login, "before-null", 500));
    assert(!CS(session_login_with_client_id)(s, login, NULL, 500));
    verify_id(s, 30, NULL, login);
    assert(!CS(session_login_with_client_id)(s, login, "before-old", 500));
    assert(!CS(session_login)(s, login, 500));
    verify_id(s, 31, NULL, login);
    assert(!CS(session_login_with_client_id)(s, login, "rtc-only", 500));
    check_login = false;
}

static void message(xiaotai_mqtt_t *client, bool notify, const char *json)
{
    assert(!xiaotai_mqtt_host_message(client, notify ? "device/sn_fixture/notify" : "device/sn_fixture/cmd", json,
                                      strlen(json), 1, 5, false, false, NULL, 0));
    assert(!xiaotai_mqtt_host_flush(client, 3000));
}

#define CODEC(name) XIAOTAI_CLOUD_SERVICE_CODEC_##name
#define VOIP(name) XIAOTAI_CLOUD_SERVICE_VOIP_##name

static void peer_codec_cases(Session *s)
{
    static const struct {
        const char *array, *single;
        uint8_t device, wechat;
    } cases[] = {
        {"[\"h265\",\"h264\"]", "\"H264\"", CODEC(H264), CODEC(H264)},
        {"[\"h265\"]", "\"h265\"", CODEC(NONE), CODEC(NONE)},
        {"[\"H264\",\"JPEG\"]", "\"Jpeg\"", CODEC(H264_THEN_MJPEG), CODEC(MJPEG)},
        {"[\"Mjpeg\",\"jpeg\"]", "\"MJPEG\"", CODEC(MJPEG), CODEC(MJPEG)},
        {"[\"av1\",\"h264\",\"vp8\"]", "\"av1\"", CODEC(H264), CODEC(NONE)},
        {"[\"av1\"]", "\"none\"", CODEC(NONE), CODEC(NONE)},
        {"[\"none\"]", "\"future-codec\"", CODEC(NONE), CODEC(NONE)},
        {"[\"H265\",\"jpeg\",\"Mjpeg\",\"av1\",\"h264\",\"H264\"]", "\"\\u0048264\"",
         CODEC(MJPEG_THEN_H264), CODEC(H264)},
        {"\"h264\"", "[\"h264\"]", CODEC(UNKNOWN), CODEC(UNKNOWN)},
        {"[\"h264\",\"jpeg\",3]", "3", CODEC(UNKNOWN), CODEC(UNKNOWN)},
        {"[true]", "false", CODEC(UNKNOWN), CODEC(UNKNOWN)},
        {"[{}]", "{}", CODEC(UNKNOWN), CODEC(UNKNOWN)},
        {"[[]]", "[]", CODEC(UNKNOWN), CODEC(UNKNOWN)},
        {"[null]", "null", CODEC(UNKNOWN), CODEC(UNKNOWN)},
        {"[\"h264\",\"\"]", "\"\"", CODEC(UNKNOWN), CODEC(UNKNOWN)},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char json[384];
        int n = snprintf(json, sizeof json, "{\"code\":200,\"data\":{\"contacts\":["
                         "{\"type\":\"device\",\"device_id\":\"a\",\"profiles\":{\"call\":{\"up_video_mt\":%s}}},"
                         "{\"type\":\"voip\",\"device_id\":\"w\",\"down_video_mt\":%s}]}}",
                         cases[i].array, cases[i].single);
        assert(n > 0 && (size_t)n < sizeof json);
        response = json;
        CS(contact) items[2];
        CS(contact_stats) stats;
        assert(!CS(contacts)(s, items, 2, &stats) && stats.count == 2);
        assert(items[0].peer_video.up_video == cases[i].device);
        assert(items[1].peer_video.down_video == cases[i].wechat);
        response = NULL;
    }
}

static void peer_profiles(Session *s, xiaotai_mqtt_t *client)
{
    CS(contact) items[6];
    CS(contact_stats) stats;
    response = "{\"code\":200,\"data\":{\"contacts\":["
               "{\"type\":\"device\",\"device_id\":\"a\",\"up_video_mt\":[],\"down_video_mt\":[]},"
               "{\"type\":\"device\",\"device_id\":\"b\",\"profiles\":{\"call\":{\"up_video_mt\":[\"h264\"]}}},"
               "{\"type\":\"device\",\"device_id\":\"c\",\"up_video_mt\":[\"mjpeg\",\"h264\"],"
               "\"down_video_mt\":[\"h264\",\"mjpeg\"]},"
               "{\"type\":\"device\",\"device_id\":\"d\",\"up_video_mt\":[\"h264\",\"future\"],\"down_video_mt\":3},"
               "{\"type\":\"device\",\"device_id\":\"e\",\"up_video_mt\":[\"h264\"],\"up_video_mt\":[]},"
               "{\"type\":\"voip\",\"device_id\":\"w\",\"profiles\":{\"voip\":{\"up_video_mt\":\"mjpeg\","
               "\"down_video_mt\":\"none\"}}}]}}";
    assert(!CS(contacts)(s, items, 6, &stats) && stats.count == 6);
    assert(items[0].peer_video.up_video == CODEC(NONE) && items[0].peer_video.down_video == CODEC(NONE));
    assert(items[1].peer_video.up_video == CODEC(H264) && !items[1].peer_video.down_video);
    assert(items[2].peer_video.up_video == CODEC(MJPEG_THEN_H264));
    assert(items[2].peer_video.down_video == CODEC(H264_THEN_MJPEG));
    assert(items[3].peer_video.up_video == CODEC(H264) && items[3].peer_video.down_video == CODEC(UNKNOWN));
    assert(!items[4].peer_video.up_video && !items[4].peer_video.down_video);
    CS(wechat_entry) entry;
    assert(!CS(wechat_contact_get)(s, 0, &entry));
    assert(entry.peer_video.up_video == CODEC(MJPEG) && entry.peer_video.down_video == CODEC(NONE));
    assert(items[5].peer_video.up_video == entry.peer_video.up_video);

    /* The notification only invalidates the book. Read the new generation on the worker. */
    message(client, true, "{\"type\":\"callers_update\",\"payload\":{\"contact_type\":\"device\","
                          "\"peer_id\":\"b\",\"up_video_mt\":[\"h264\"]}}");
    wait_count(&updates, 5);
    assert(update.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_DEVICE);
    response = "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"device\",\"device_id\":\"b\","
               "\"down_video_mt\":[\"mjpeg\"]},{\"type\":\"voip\",\"device_id\":\"w\",\"video_capable\":true}]}}";
    assert(!CS(contacts)(s, items, 6, &stats) && stats.count == 2);
    assert(!items[0].peer_video.up_video && items[0].peer_video.down_video == CODEC(MJPEG));
    assert(!CS(wechat_contact_get)(s, 0, &entry) && entry.video_capable);
    assert(!entry.peer_video.up_video && !entry.peer_video.down_video);
    response = NULL;
}

static void incoming_modes(xiaotai_mqtt_t *client)
{
    static const struct {
        const char *mode;
        unsigned dir;
    } cases[] = {
        {"", VOIP(AUDIO)}, {"\"wx_room_type\":\"future\",", VOIP(AUDIO)},
        {"\"wx_room_type\":\"voice\",", VOIP(AUDIO)},
        {"\"wx_room_type\":\"video\",\"wx_room_type\":\"voice\",", VOIP(AUDIO)},
        {"\"wx_room_type\":42,", VOIP(AUDIO)},
        {"\"wx_room_type\":\"video\",\"wx_listener_camera_status\":1,", VOIP(RECVONLY)},
        {"\"wx_room_type\":\"video\",", VOIP(SENDRECV)},
        {"\"wx_room_type\":\"video\",\"wx_caller_camera_status\":1,", VOIP(SENDONLY)},
    };
    unsigned count = wx_count;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char frame_text[384];
        int n = snprintf(frame_text, sizeof frame_text,
                         "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{%s"
                         "\"wx_room_id\":\"cap-%u\",\"peer_id\":\"agent\",\"token\":\"access\","
                         "\"up_video_mt\":\"h264\",\"down_video_mt\":\"mjpeg\"}}", cases[i].mode, i);
        assert(n > 0 && (size_t)n < sizeof frame_text);
        message(client, false, frame_text);
        wait_count(&wx_count, ++count);
        assert(wx.kind == VOIP(INCOMING) && wx.video == (cases[i].dir != VOIP(AUDIO)));
        assert(wx.video_dir == cases[i].dir && wx.peer_video.up_video == CODEC(H264));
        assert(wx.peer_video.down_video == CODEC(MJPEG));
        snprintf(frame_text, sizeof frame_text,
                 "{\"channel\":\"wx\",\"type\":\"room_cancel\",\"payload\":{\"wx_room_id\":\"cap-%u\"}}", i);
        message(client, false, frame_text);
        wait_count(&wx_count, ++count);
    }
}

static void contact_notifications(xiaotai_mqtt_t *client, uint64_t generation)
{
    const char *brief = "{\"type\":\"callers_update\",\"channel\":\"wx\",\"payload\":{}}";
    message(client, false, brief);
    message(client, true, "[]");
    message(client, true, "{\"type\":\"callers_update\"");
    message(client, true, "{\"type\":\"callers_update_extra\",\"channel\":\"wx\"}");
    message(client, true, "{\"type\":\"callers_update\",\"channel\":\"012345678901234567890123456789012\"}");
    message(client, true, "{\"type\":\"callers_update\",\"channel\":42}");
    message(client, true, "{\"type\":\"callers_update\",\"type\":\"unknown\"}");
    message(client, true, brief);
    wait_count(&updates, 1);
    assert(update.online_generation == generation && update.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_WECHAT);
    message(client, true, "{\"type\":\"callers_update\",\"channel\":\"device\",\"payload\":"
                          "{\"action\":\"remark\",\"contact_type\":\"device\",\"peer_id\":\"peer\"}}");
    wait_count(&updates, 2);
    assert(update.online_generation == generation && update.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_DEVICE);
    message(client, true, "{\"type\":\"callers_update\",\"payload\":{}}");
    wait_count(&updates, 3);
    assert(update.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_ALL);
    message(client, true, "{\"type\":\"callers_update\",\"channel\":\"future\"}");
    wait_count(&updates, 4);
    assert(update.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_ALL);
}

static void signal_cases(Session *s, const CS(session_options) *opt, const CS(login_fields) *login, bool full)
{
    uint64_t first, second;
    assert(!CS(online_generation)(s, &first) && first);
    xiaotai_mqtt_t *one = online_client;
    contact_notifications(one, first);
    peer_codec_cases(s);
    peer_profiles(s, one);
    Session *other;
    assert(!CS(session_create)(opt, &other) && !CS(session_login)(other, login, 500));
    assert(!CS(online_start)(other, 500));
    assert(!CS(online_generation)(other, &second) && second && second != first);
    CS(profile_fields)
    profile = {.version = "3.0.0-dev",
               .chip = "model",
               .board = "board",
               .stream = {2, 2, 0, 0, 0},
               .call = {1, 0, 0, 0, 0},
               .voip = {2, 0, 0, 3, 1}};
    response = "{\"code\":200}";
    expected_profiles = "\"profiles\":{\"stream\":{\"up_audio_mt\":[\"alaw\"],\"audio_rate\":8000,\"audio_channels\":1,"
                        "\"up_audio_streamid\":10,\"down_audio_streamid\":14},\"call\":{},"
                        "\"voip\":{\"up_video_mt\":\"h264\",\"down_video_mt\":\"none\"," EXPECT_TIMEOUT "}}";
    assert(!CS(profile)(s, &profile));
    profile.stream = (CS(profile_scene)){2, 2, 2, 3, 0};
    profile.call = (CS(profile_scene)){2, 2, 2, 0, 0};
    profile.voip = (CS(profile_scene)){2, 2, 2, 1, 1};
    expected_profiles = "\"profiles\":{\"stream\":{\"up_audio_mt\":[\"alaw\"],\"down_audio_mt\":[\"alaw\"],"
                        "\"up_video_mt\":[\"h264\"],\"audio_rate\":8000,\"audio_channels\":1,\"up_audio_streamid\":10,"
                        "\"down_audio_streamid\":14,\"up_video_streamid\":11},"
                        "\"call\":{\"up_audio_mt\":[\"alaw\"],"
                        "\"down_audio_mt\":[\"alaw\"],\"audio_rate\":8000,\"audio_channels\":1},"
                        "\"voip\":{\"up_audio_mt\":\"alaw\",\"down_audio_mt\":\"alaw\",\"up_video_mt\":\"none\","
                        "\"down_video_mt\":\"none\",\"audio_rate\":8000,\"audio_channels\":1," EXPECT_TIMEOUT "}}";
    assert(!CS(profile)(s, &profile));
    CS(profile_fields) withdraw = profile;
    withdraw.stream = withdraw.call = (CS(profile_scene)){2, 0, 0, 1, 1};
    const char *prior = expected_profiles;
    expected_profiles = "\"stream\":{\"up_video_mt\":[],\"down_video_mt\":[],\"up_audio_streamid\":10,"
                        "\"down_audio_streamid\":14},\"call\":{\"up_video_mt\":[],\"down_video_mt\":[]}";
    assert(!CS(profile)(s, &withdraw));
    expected_profiles = prior;
    extern size_t profile_bytes;
    extern xiaotai_err_t profile_error;
    assert(profile_bytes && profile_bytes < 1024);
    CS(profile_fields) layout = profile;
    layout.build_number = 2026;
    layout.screen_width = 240;
    layout.screen_height = 320;
    const struct {
        uint16_t width, height, rotation, normalized;
        const char *ratio;
    } cases[] = {
        {320, 240, 270, 270, "0.75"}, {1280, 960, 270, 270, "0.75"},
        {1280, 720, 0, 0, "1.7777777778"}, {1280, 720, 180, 180, "1.7777777778"},
        {1280, 720, 45, 0, "1.7777777778"}, {0, 720, 0, 0, "1.3333333333"},
        {320, 0, 180, 180, "1.3333333333"}, {0, 0, 90, 90, "0.75"}, {0, 720, 270, 270, "0.75"},
    };
    expected_profiles = "\"build_number\":2026,";
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        layout.stream_layout = (CS(video_layout)){
            .up_width = cases[i].width,
            .up_height = cases[i].height,
            .camera_rotation_deg = cases[i].rotation,
            .has_video_layout = true,
        };
        assert(!layout.stream_layout.down_video_rotation_deg && !layout.stream_layout.has_down_video_rotation &&
               !layout.stream_layout.has_mirror && !layout.stream_layout.hor_mirror &&
               !layout.stream_layout.vert_mirror &&
               layout.stream_layout.video_res_mode == XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE);
        assert(!CS(profile)(s, &layout));
        char fields[128];
        snprintf(fields, sizeof fields, "\"aspect_ratio\":%s,\"camera_rotation\":%u,\"object_fit\":\"contain\"",
                 cases[i].ratio, cases[i].normalized);
        assert(strstr(http_profile, fields) && strstr(http_profile, fields) < strstr(http_profile, "\"call\":"));
        assert(strstr(strstr(http_profile, "\"voip\":"), "\"screen_width\":240,\"screen_height\":320"));
    }
    layout.build_number = 0;
    expected_profiles = "\"profiles\":";
    layout.call_layout = layout.voip_layout = layout.stream_layout;
    for (unsigned i = 0; i < 2; ++i) {
        layout.stream.up_video = i;
        layout.screen_width = i ? 240 : 0;
        layout.screen_height = i ? 0 : 320;
        assert(!CS(profile)(s, &layout));
        assert(!strstr(http_profile, "aspect_ratio") && !strstr(http_profile, "camera_rotation") &&
               !strstr(http_profile, "object_fit") && !strstr(http_profile, "screen_width") &&
               !strstr(http_profile, "screen_height") && !strstr(http_profile, "build_number"));
    }
    CS(profile_fields) large = profile;
    memset(large.chip, 1, sizeof large.chip - 1);
    memset(large.board, 1, sizeof large.board - 1);
    memset(large.family, 1, sizeof large.family - 1);
    memset(large.hw_rev, 1, sizeof large.hw_rev - 1);
    large.stream.up_video = large.stream.down_video = 5;
    large.call.up_video = large.call.down_video = 6;
    expected_profiles = "\"up_video_mt\":[\"h264\",\"mjpeg\"],\"down_video_mt\":[\"h264\",\"mjpeg\"]";
    assert(!CS(profile)(s, &large) && profile_bytes > 1024);
    large.voip.up_video = large.voip.down_video = 3;
    large.stream_layout = large.call_layout = large.voip_layout = (CS(video_layout)){
        .up_width = 65535, .up_height = 7, .camera_rotation_deg = 180, .has_video_layout = true};
    large.screen_width = large.screen_height = UINT16_MAX;
    large.build_number = UINT32_MAX;
    strcpy(large.version, "99999.99999.99999");
    assert(!CS(profile)(s, &large) && profile_bytes > 2048 && profile_bytes < 2560);
    assert(strstr(http_profile, "\"build_number\":4294967295,"));
    const char *cursor = http_profile;
    for (unsigned i = 0; i < 3; ++i) {
        cursor = strstr(cursor, "\"object_fit\":\"contain\"");
        assert(cursor);
        ++cursor;
    }
    assert(strstr(cursor, "\"screen_width\":65535,\"screen_height\":65535"));
    /* PR #431 profiles.voip downlink layout fields: single-string codecs,
     * down_video_rotation, hor_mirror/vert_mirror, video_res_mode, omission
     * boundaries, and H.264-only (down_video_mt: "none") vs duplex H.264+MJPEG. */
    CS(profile_fields) vp = {
        .version = "3.0.0-dev",
        .chip = "model",
        .board = "board",
        .screen_width = 640,
        .screen_height = 480,
        .stream = {2, 2, 2, 3, 0},
        .call = {2, 2, 2, 4, 4},
        .voip = {2, 2, 2, 3, 4},
        .stream_layout = {.up_width = 1280, .up_height = 720, .camera_rotation_deg = 270,
                          .has_video_layout = true, .has_mirror = true, .hor_mirror = false, .vert_mirror = false},
        .call_layout = {.up_width = 1280, .up_height = 960, .camera_rotation_deg = 270,
                        .has_video_layout = true, .has_mirror = true, .hor_mirror = false, .vert_mirror = false,
                        .has_down_video_rotation = true,
                        .video_res_mode = XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN},
        .voip_layout = {.up_width = 1280, .up_height = 960, .camera_rotation_deg = 180,
                        .has_video_layout = true, .down_video_rotation_deg = 0,
                        .has_down_video_rotation = true, .has_mirror = true,
                        .hor_mirror = false, .vert_mirror = false,
                        .video_res_mode = XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN},
    };
    expected_profiles = "\"voip\":";
    assert(!CS(profile)(s, &vp));
    const char *voip_json = strstr(http_profile, "\"voip\":");
    assert(voip_json != NULL);
    assert(strstr(voip_json, "\"up_video_mt\":\"h264\"") != NULL);
    assert(strstr(voip_json, "\"down_video_mt\":\"mjpeg\"") != NULL);
    assert(strstr(voip_json, "\"screen_width\":640,\"screen_height\":480") != NULL);
    assert(strstr(voip_json, "\"camera_rotation\":180,\"object_fit\":\"contain\"") != NULL);
    assert(strstr(voip_json, "\"down_video_rotation\":0") != NULL);
    assert(strstr(voip_json, "\"hor_mirror\":false,\"vert_mirror\":false") != NULL);
    assert(strstr(voip_json, "\"video_res_mode\":\"fit_screen\"") != NULL);
    /* Both scenes receive MJPEG, but only voip accepts downlink layout fields. */
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
    size_t count;
    assert(!xiaotai_json_parse(http_profile, strlen(http_profile), tokens, 128, &count, &doc));
    int call = xiaotai_json_find(&doc, 0, "profiles.call");
    assert(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, call, "up_video_mt[0]"), "mjpeg"));
    assert(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, call, "down_video_mt[0]"), "mjpeg"));
    assert(xiaotai_json_get(&doc, call, "down_video_rotation") == -1);
    assert(xiaotai_json_get(&doc, call, "video_res_mode") == -1);
    CS(profile_fields) rotated = vp;
    for (unsigned angle = 0; angle < 360; angle += 90) {
        rotated.stream_layout.camera_rotation_deg = angle;
        rotated.call_layout.camera_rotation_deg = angle;
        rotated.voip_layout.camera_rotation_deg = angle;
        PROFILE_CHECK(!CS(profile)(s, &rotated));
        PROFILE_CHECK(!xiaotai_json_parse(http_profile, strlen(http_profile), tokens, 128, &count, &doc));
        int stream = xiaotai_json_find(&doc, 0, "profiles.stream");
        PROFILE_CHECK(stream >= 0 && tokens[stream].children == 13);
        const char *keys[] = {"up_audio_mt", "down_audio_mt", "up_video_mt", "audio_rate", "audio_channels",
                              "up_audio_streamid", "down_audio_streamid", "up_video_streamid", "aspect_ratio",
                              "camera_rotation", "object_fit", "hor_mirror", "vert_mirror"};
        for (unsigned i = 0; i < sizeof keys / sizeof *keys; ++i)
            PROFILE_CHECK(xiaotai_json_get(&doc, stream, keys[i]) >= 0);
        PROFILE_CHECK(xiaotai_json_get(&doc, stream, "watch_revoke_v1") < 0);
        const char *paths[] = {"profiles.stream.aspect_ratio", "profiles.call.aspect_ratio",
                               "profiles.voip.aspect_ratio"};
        for (unsigned i = 0; i < 3; ++i) {
            int ratio = xiaotai_json_find(&doc, 0, paths[i]);
            const char *expected = angle % 180 ? (i ? "0.75" : "0.5625")
                                               : (i ? "1.3333333333" : "1.7777777778");
            PROFILE_CHECK(ratio >= 0 && tokens[ratio].end - tokens[ratio].start == strlen(expected) &&
                          !memcmp(doc.text + tokens[ratio].start, expected, strlen(expected)));
        }
    }
    /* Rotation normalization (90/180/270 preserved, arbitrary angle -> 0) and fill_screen / mirror=true. */
    vp.voip_layout.down_video_rotation_deg = 90;
    vp.voip_layout.hor_mirror = true;
    vp.voip_layout.vert_mirror = true;
    vp.voip_layout.video_res_mode = XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FILL_SCREEN;
    assert(!CS(profile)(s, &vp));
    voip_json = strstr(http_profile, "\"voip\":");
    assert(strstr(voip_json, "\"down_video_rotation\":90") != NULL);
    assert(strstr(voip_json, "\"hor_mirror\":true,\"vert_mirror\":true") != NULL);
    assert(strstr(voip_json, "\"video_res_mode\":\"fill_screen\"") != NULL);
    vp.voip_layout.down_video_rotation_deg = 45;
    assert(!CS(profile)(s, &vp));
    voip_json = strstr(http_profile, "\"voip\":");
    assert(strstr(voip_json, "\"down_video_rotation\":0") != NULL);
    /* Invalid video_res_mode enum must return XIAOTAI_ERR_INVALID_ARG. */
    vp.voip_layout.video_res_mode = (xiaotai_cloud_service_video_res_mode)99;
    assert(CS(profile)(s, &vp) == XIAOTAI_ERR_INVALID_ARG);
    vp.voip_layout.video_res_mode = XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN;
    /* Uplink H.264 without downlink decode capability -> up_video_mt="h264", down_video_mt="none",
     * screen_width/height 1x1 serialized cleanly, and downlink-only fields (down_video_rotation,
     * video_res_mode) MUST be omitted even if set. */
    CS(profile_fields) vp_sendonly = vp;
    vp_sendonly.voip.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    vp_sendonly.screen_width = 1;
    vp_sendonly.screen_height = 1;
    assert(!CS(profile)(s, &vp_sendonly));
    voip_json = strstr(http_profile, "\"voip\":");
    assert(strstr(voip_json, "\"up_video_mt\":\"h264\"") != NULL);
    assert(strstr(voip_json, "\"down_video_mt\":\"none\"") != NULL);
    assert(strstr(voip_json, "\"screen_width\":1,\"screen_height\":1") != NULL);
    assert(!strstr(voip_json, "\"down_video_rotation\""));
    assert(!strstr(voip_json, "\"video_res_mode\""));
    assert(strstr(voip_json, "\"hor_mirror\":true,\"vert_mirror\":true") != NULL);
    /* Audio-only voip: mirror, rotation and res_mode MUST all be omitted even when flags are set. */
    CS(profile_fields) vp_audio = vp;
    vp_audio.voip.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    vp_audio.voip.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    assert(!CS(profile)(s, &vp_audio));
    voip_json = strstr(http_profile, "\"voip\":");
    assert(strstr(voip_json, "\"up_video_mt\":\"none\"") != NULL);
    assert(strstr(voip_json, "\"down_video_mt\":\"none\"") != NULL);
    assert(!strstr(voip_json, "\"down_video_rotation\""));
    assert(!strstr(voip_json, "\"video_res_mode\""));
    assert(!strstr(voip_json, "\"hor_mirror\""));
    assert(!strstr(voip_json, "\"vert_mirror\""));
    assert(!strstr(voip_json, "\"aspect_ratio\""));
    expected_profiles = "\"up_video_mt\":[\"h264\",\"mjpeg\"],\"down_video_mt\":[\"h264\",\"mjpeg\"]";
    FILE *warnings = tmpfile();
    int original = dup(STDERR_FILENO);
    assert(warnings && original >= 0 && dup2(fileno(warnings), STDERR_FILENO) >= 0);
    profile_error = XIAOTAI_ERR_INVALID_SIZE;
    assert(CS(profile)(s, &large) == XIAOTAI_ERR_INVALID_SIZE);
    expected_profiles = prior;
    assert(CS(profile)(s, &profile) == XIAOTAI_ERR_INVALID_SIZE);
    profile_error = XIAOTAI_OK;
    fflush(stderr);
    assert(dup2(original, STDERR_FILENO) >= 0);
    close(original);
    rewind(warnings);
    for (unsigned i = 0; i < 2; ++i) {
        char warning[512];
        assert(fgets(warning, sizeof warning, warnings) && strstr(warning, "field=mqtt.device.profile") &&
               strstr(warning, "err=") && !strstr(warning, "firmware_version") && !strstr(warning, "token"));
    }
    fclose(warnings);
    CS(profile_fields) variant = {.version = "3.0.0", .chip = "model", .board = "board"};
    expected_profiles = NULL;
    assert(!CS(profile)(s, &variant));
    variant.stream.op = 1;
    variant.call = (CS(profile_scene)){2, 0, 0, 5, 6};
    variant.voip.op = 1;
    expected_profiles = "\"profiles\":{\"stream\":{},\"call\":{\"up_video_mt\":[\"h264\",\"mjpeg\"],"
                        "\"down_video_mt\":[\"mjpeg\",\"h264\"]},\"voip\":{}}";
    assert(!CS(profile)(s, &variant));
    profile = variant;
    profile.voip.op = 2;
    profile.voip.up_video = 5;
    assert(CS(profile)(s, &profile) == XIAOTAI_ERR_INVALID_ARG);
    profile.voip = (CS(profile_scene)){.op = 1};
    response = "{\"code\":403,\"token\":\"secret\"}";
    assert(CS(profile)(s, &profile) == XIAOTAI_FAIL);
    response = NULL;
    CS(voip_contact) target = {"app", "model", "openid", "Alice"};
    early_ring = one;
    assert(!CS(voip_call)(s, &target, 2, 42));
    assert(strstr(http_voip_call, "\"wx_room_type\":\"video\"") &&
           strstr(http_voip_call, EXPECT_TIMEOUT) &&
           strstr(http_voip_call, "\"wx_caller_camera_status\":0") &&
           strstr(http_voip_call, "\"wx_listener_camera_status\":0"));
    early_ring = NULL;
    wait_count(&wx_count, 1);
    message(one, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_call_id\":\"out\",\"wx_user_openid\":\"openid\","
            "\"wx_room_id\":\"r\",\"peer_id\":\"secret\",\"token\":\"secret\",\"wx_room_type\":\"video\"}}");
    wait_count(&wx_count, 1);
    assert(wx.online_gen == first && wx.attempt == 42 && wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && wx.video);
    assert(wx.video_dir == VOIP(AUDIO) && !wx.peer_video.up_video && !wx.peer_video.down_video);
    Access access;
    assert(!CS(voip_access)(s, wx.ref, &access) && !access.heartbeat_s);
    assert(CS(voip_cancel)(s, 41) == XIAOTAI_ERR_INVALID_STATE && !CS(voip_cancel)(s, 42));
    assert(CS(voip_access)(s, wx.ref, &access) == XIAOTAI_ERR_INVALID_STATE);
    strcpy(target.wx_user_openid, "bob");
    early_ring = one;
    assert(!CS(voip_call)(s, &target, 2, 43));
    early_ring = NULL;
    assert(wx_emitted == 1);
    message(one, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\",\"call_id\":\"second\","
            "\"wx_room_id\":\"wrong\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    message(one, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\",\"call_id\":\"other\","
            "\"wx_user_openid\":\"bob\",\"wx_room_id\":\"wrong\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    stale_ring(one);
    assert(wx_emitted == 1);
    message(one, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\",\"call_id\":\"second\","
            "\"wx_user_openid\":\"bob\",\"wx_room_id\":\"b\",\"wx_room_type\":\"voice\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, 2);
    assert(wx.attempt == 43 && wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && !wx.video);
    assert(!CS(voip_access)(s, wx.ref, &access));
    if (full) {
        expected_id = "rtc-only";
        permit_stop = false;
        assert(!CS(rtc_start)(s, RTC(DIAL), 40));
        expect(40, RTC(READY));
        assert(!CS(rtc_connect)(s, 40, access.ref)); /* connect_service checks both credentials. */
        expect(40, RTC(CONNECTED));
        pulls = 0;
        unsigned before_pull = signal_count;
        assert(!CS(rtc_send)(s, &(CS(rtc_request)){.generation = 40, .action = RTC(PULL_VIDEO)}));
        wait_count(&signal_count, before_pull + 1);
        assert(domain_event.kind == RTC(CALL_CONFIRMED) && !domain_event.room_id[0]);
        /* Exercise the real counter in one generation through 65535 -> 1. */
        for (unsigned i = 1; i <= UINT16_MAX + 1U; ++i)
            assert(!CS(rtc_send)(s, &(CS(rtc_request)){.generation = 40, .action = RTC(PULL_VIDEO)}));
        assert(pulls == UINT16_MAX + 2U); /* End generation 40 at sequence 2. */
        expected_id = NULL;
    }
    message(one, false,
            "{\"channel\":\"wx\",\"type\":\"room_cancel\",\"payload\":{\"wx_from\":\"fixture\",\"wx_room_id\":\"b\"}}");
    wait_count(&wx_count, 3);
    assert(wx.attempt == 43 && wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_ENDED);
    if (full) {
        xiaotai_frame_sink_t sink;
        xiaotai_cloud_media_bridge_options bridge = {.audio_stream = 3};
        assert(!xiaotai_cloud_media_bridge_bind(s, 40, &bridge, &sink));
        finish(s, 40);
        assert(!hangups); /* Peer MQTT cancellation won before local IDLE. */
    }
    if (full) {
        message(one, false,
                "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"primary\","
                "\"peer_id\":\"agent\",\"token\":\"access\"}}");
        wait_count(&wx_count, 4);
        CS(voip_ref) primary = wx.ref;
        message(one, false,
                "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"busy-room\","
                "\"peer_id\":\"second\",\"token\":\"secret\"}}");
        wait_count(&wx_count, 5);
        assert(!CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY));
        assert(!CS(voip_access)(s, primary, &access));
        expected_id = "rtc-only";
        assert(!CS(rtc_start)(s, RTC(DIAL), 41));
        expect(41, RTC(READY));
        assert(!CS(rtc_connect)(s, 41, access.ref));
        expect(41, RTC(CONNECTED));
        pulls = 0;
        unsigned before_pull = signal_count;
        assert(!CS(rtc_send)(s, &(CS(rtc_request)){.generation = 41, .action = RTC(PULL_VIDEO)}));
        wait_count(&signal_count, before_pull + 1);
        assert(pulls == 1U); /* The backend asserted a fresh sequence 1. */
        message(one, false,
                "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"busy-room-2\","
                "\"peer_id\":\"third\",\"token\":\"secret\"}}");
        wait_count(&wx_count, 6);
        ASSERT_VOIP(!CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY));
        ASSERT_VOIP(!CS(voip_access)(s, primary, &access));
        /* A timed-out secondary decline must leave the primary control
         * slot usable even before the delayed callback arrives. */
        message(one, false,
                "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"busy-room-2-late\","
                "\"peer_id\":\"third\",\"token\":\"secret\"}}");
        wait_count(&wx_count, 7);
        hold_reply = true;
        ASSERT_VOIP(CS(voip_reject)(s, wx.ref, VOIP(BUSY)) == XIAOTAI_ERR_TIMEOUT);
        ASSERT_VOIP(!CS(voip_access)(s, primary, &access));
        /* The first poll may already have begun at timeout. */
        for (unsigned pass = 0; pass < 2; ++pass) {
            poll_barrier = true;
            cfg.wake(cfg.wake_ctx);
            ASSERT_VOIP(xiaotai_signal_take(&dialing, 3000));
        }
        ASSERT_VOIP(!CS(rtc_subscribe_audio)(s, 41, 3, true));
        hold_reply = false;
        ASSERT_VOIP(!CS(rtc_subscribe_audio)(s, 41, 3, true));
        xiaotai_cloud_media_bridge_options bridge = {.audio_stream = 3};
        ASSERT_VOIP(!xiaotai_cloud_media_bridge_bind(s, 41, &bridge, &hangup_sink));
        ASSERT_VOIP(hangup_sink(41, &voice_frame) == XIAOTAI_FRAME_OK);
        finish(s, 41);
        ASSERT_VOIP(!CS(rtc_start)(s, RTC(IDLE), 41) && hangups == 1);
        hangup_sink = NULL;
        expected_id = NULL;
    }
    message(one, false,
            "{\"type\":\"call_incoming\",\"payload\":{\"channel\":\"wechat\",\"wx_room_id\":\"in\","
            "\"peer_id\":\"secret\",\"token\":\"secret\",\"wx_user_remark\":\"Alice\",\"wx_app_id\":\"app\",\"wx_model_"
            "id\":\"m\"}}");
    wait_count(&wx_count, full ? 8 : 4);
    assert(!wx.attempt && !strcmp(wx.name, "Alice"));
    /* A v1.0 backend must not trigger an HTTP fallback. */
    transport_only = true;
    assert(CS(voip_reject)(s, wx.ref, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    transport_only = false;
    assert(!owner_thread);
    assert(CS(voip_access)(s, wx.ref, &access) == XIAOTAI_ERR_INVALID_STATE);
    CS(voip_contact) fallback = {.wx_user_openid = "fallback"};
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    response = "{\"code\":40000,\"message\":\"invalid parameter\",\"token\":\"NEVER_PRINT\"}";
    assert(CS(voip_call)(s, &fallback, 0, 44) == XIAOTAI_FAIL);
    assert(CS(voip_access)(s, wx.ref, &access) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(voip_cancel)(s, 44) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(voip_reject)(s, wx.ref, 1) == XIAOTAI_ERR_INVALID_STATE);
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    const char *paths[] = {"/v1/voip/device/call", "/v1/voip/access", "/v1/voip/device/cancel", "/v1/wxvoip/reject"};
    for (unsigned i = 0; i < 4; ++i) {
        char line[512];
        assert(fgets(line, sizeof line, log) && strstr(line, paths[i]) && strstr(line, "http_status=") &&
               strstr(line, "has_code=") && strstr(line, "code=") && strstr(line, "transport=") &&
               strstr(line, "err=") && strstr(line, "msg=") && !strstr(line, "NEVER_PRINT"));
        if (!i) assert(strstr(line, "code=40000") && strstr(line, "msg=invalid parameter"));
    }
    fclose(log);
    const char *first_room =
        "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
        "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"x\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
    unsigned before = wx_count;
    for (unsigned i = 0; i < 2; ++i) {
        response = i ? "{\"code\":200,\"data\":{\"call_id\":\"\"}}" : "{\"code\":200,\"data\":{}}";
        assert(!CS(voip_call)(s, &fallback, 0, 45 + i));
        stale_ring(one);
        message(one, false,
                "{\"channel\":\"wx\",\"type\":\"callee_answered\",\"payload\":{\"wx_from\":\"other\","
                "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"y\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
        if (i) message(one, false, first_room);
        assert(wx_emitted == before);
        message(one, false, i ?
                "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"z\",\"peer_id\":\"agent\",\"token\":\"access\"}}"
                : first_room);
        wait_count(&wx_count, ++before);
        assert(wx.attempt == 45 + i && !CS(voip_cancel)(s, wx.attempt));
    }
    /* Cancel before a room exists. Replay both sides of the next HTTP response. */
    response = "{\"code\":200,\"data\":{}}";
    assert(!CS(voip_call)(s, &fallback, 0, 47));
    message(one, false, first_room); /* room x must survive cancellation of z */
    assert(wx_emitted == before);
    assert(!CS(voip_cancel)(s, 47));
    early_ring = one;
    assert(!CS(voip_call)(s, &fallback, 0, 48));
    early_ring = NULL;
    assert(wx_emitted == before);
    message(one, false, late_ring);
    assert(wx_emitted == before && !CS(voip_cancel)(s, 48));
    response = "{\"code\":200,\"data\":{\"call_id\":\"unique\"}}";
    assert(!CS(voip_call)(s, &fallback, 0, 49));
    message(one, false, late_ring);
    assert(wx_emitted == before);
    message(one, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\",\"call_id\":\"unique\","
            "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"fresh\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++before);
    assert(wx.attempt == 49 && !CS(voip_access)(s, wx.ref, &access) && !CS(voip_cancel)(s, 49));
    response = "{\"code\":200,\"data\":{\"room_id\":\"current\",\"assignment_version\":1}}";
    CS(room) assigned;
    assert(!CS(room_assignment)(s, &assigned));
    response = NULL;
    const char *change = "{\"type\":\"room_assignment_changed\",\"assignment_version\":2,\"request_id\":\"uuid\","
                         "\"expires_at\":1900000000}";
    message(one, false, "{\"type\":\"room_assignment_changed\",\"assignment_version\":9}");
    message(one, false, change);
    wait_count(&room_count, 1);
    assert(room_event.assignment_version == 2);
    message(one, true, change);
    extern atomic_uint room_acks;
    assert(room_acks == 2);
    message(one, true, "{\"type\":\"room_closed\",\"room_id\":\"old\",\"assignment_version\":4}");
    message(one, true, "{\"type\":\"room_closed\",\"room_id\":\"current\",\"assignment_version\":3}");
    wait_count(&room_count, 2);
    assert(room_event.kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED && !strcmp(room_event.room_id, "current"));
    const char *types[] = {"call_incoming", "callee_answered", "call_cancel", "call_reject", "room_cancel"};
    const char *invalid[] = {
        "{\"type\":\"call_incoming\",\"payload\":{\"room_id\":\"abc\"}}",
        "{\"type\":\"call_cancel\",\"payload\":{\"room_id\":5}}",
        "{\"type\":\"call_cancel\",\"channel\":\"app\",\"payload\":{\"room_id\":\"abc\",\"channel\":\"wx\"}}",
        "{\"type\":\"call_cancel\",\"channel\":\"wx\",\"payload\":{\"room_id\":\"abc\"}}",
        "{\"type\":\"call_cancel\",\"payload\":{\"room_id\":\"1234567890123456789012345678901234567890123456789012345678901234\"}}",
        "{\"type\":\"unknown\",\"payload\":{\"room_id\":\"abc\"}}"};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++)
        assert(!xiaotai_mqtt_host_message(one, "device/sn_fixture/cmd", invalid[i], strlen(invalid[i]),
                                            1, 5, false, false, NULL, 0));
    assert(!xiaotai_mqtt_host_flush(one, 3000));
    for (unsigned i = 0; i < 5; i++) {
        char json[256];
        int n =
            snprintf(json, sizeof json,
                     "{\"type\":\"%s\",\"payload\":{\"room_id\":\"abc\",\"caller_id\":\"me\","
                     "\"call_type\":\"video\",\"profiles\":{\"call\":{\"up_video_mt\":[\"h265\",\"H264\"],"
                     "\"down_video_mt\":[\"av1\"]}}}}",
                     types[i]);
        assert(!xiaotai_mqtt_host_message(i % 2 ? online_client : one, "device/sn_fixture/cmd", json,
                                            n, 1, 5, false, false, NULL, 0));
        wait_count(&signals, i + 1);
        assert(calls[i].video && calls[i].peer_video.up_video == CODEC(H264));
        assert(calls[i].peer_video.down_video == CODEC(NONE));
        assert(calls[i].video_dir == VOIP(RECVONLY));
        assert(calls[i].online_generation == (i % 2 ? second : first) && calls[i].kind == i);
        assert(!strcmp(calls[i].room_id, "abc") && !strcmp(calls[i].caller_id, "me"));
    }
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        message(one, true, invalid[i]);
    const char *ignored[] = {
        "{\"type\":\"call_incoming\",\"payload\":{\"room_id\":\"abc\",\"caller_id\":\"me\"}}",
        "{\"channel\":\"device\",\"type\":\"call_incoming\",\"payload\":{\"room_id\":\"abc\",\"caller_id\":\"me\"}}",
        "{\"type\":\"call_reject_extra\",\"payload\":{\"room_id\":\"abc\"}}",
        "{\"type\":\"call_reject\",\"type\":\"call_cancel\",\"payload\":{\"room_id\":\"abc\"}}",
        "{\"type\":\"room_cancel\",\"payload\":[]}",
        "{\"type\":\"room_cancel\",\"room_id\":\"abc\",\"payload\":{}}",
        "{\"type\":\"call_cancel\",\"payload\":{\"room_id\":\"\"}}",
        "{\"type\":\"call_reject\",\"payload\":{\"room_id\":\"abc\",\"room_id\":\"abc\"}}"};
    for (unsigned i = 0; i < sizeof ignored / sizeof *ignored; ++i)
        message(one, true, ignored[i]);
    assert(signals == 5);

    /* Both envelopes expose the same signal; only the call owner can deduplicate it. */
    signals = 0;
    const struct {
        const char *profile;
        uint8_t up, down, dir;
    } answers[] = {
        {"\"up_video_mt\":[\"h264\"],\"down_video_mt\":[]", CODEC(H264), CODEC(NONE), VOIP(RECVONLY)},
        {"\"up_video_mt\":[],\"down_video_mt\":[\"mjpeg\"]", CODEC(NONE), CODEC(MJPEG), VOIP(SENDONLY)},
    };
    unsigned expected = 0;
    for (unsigned i = 0; i < sizeof answers / sizeof *answers; ++i) {
        char json[256];
        snprintf(json, sizeof json,
                 "{\"channel\":\"device\",\"type\":\"callee_answered\",\"request_id\":\"uuid\","
                 "\"payload\":{\"room_id\":\"out\",\"call_type\":\"video\",\"profiles\":{\"call\":{%s}}}}",
                 answers[i].profile);
        for (unsigned copy = 0; copy < 2; ++copy) {
            message(one, copy == 0, json);
            wait_count(&signals, ++expected);
            const CS(call_signal) *sig = &calls[expected - 1];
            assert(sig->online_generation == first && sig->kind == XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED);
            assert(!strcmp(sig->room_id, "out") && sig->video && sig->video_dir == answers[i].dir);
            assert(sig->peer_video.up_video == answers[i].up && sig->peer_video.down_video == answers[i].down);
            assert(room_acks == 2);
        }
    }

    /* A retained command must neither wake the callee nor answer a later call. */
    const char *retained[] = {
        "{\"channel\":\"device\",\"type\":\"call_incoming\",\"payload\":{\"room_id\":\"old\",\"caller_id\":\"me\"}}",
        "{\"channel\":\"device\",\"type\":\"callee_answered\",\"payload\":{\"room_id\":\"old\"}}",
    };
    for (unsigned i = 0; i < sizeof retained / sizeof *retained; ++i)
        assert(!xiaotai_mqtt_host_message(one, "device/sn_fixture/cmd", retained[i], strlen(retained[i]),
                                          1, 5, true, false, NULL, 0));
    assert(!xiaotai_mqtt_host_flush(one, 3000));
    assert(signals == expected);

    const struct {
        bool notify;
        CS(signal_kind) kind;
    } frames[] = {
        {true, XIAOTAI_CLOUD_SERVICE_CALL_REJECT},
        {true, XIAOTAI_CLOUD_SERVICE_CALL_REJECT},
        {false, XIAOTAI_CLOUD_SERVICE_CALL_REJECT},
        {false, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL},
        {true, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL},
        {true, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL},
    };
    for (unsigned i = 0; i < sizeof frames / sizeof *frames; ++i) {
        char json[96];
        snprintf(json, sizeof json, "{\"type\":\"%s\",\"payload\":{\"room_id\":\"out\"}}", types[frames[i].kind]);
        message(one, frames[i].notify, json);
        wait_count(&signals, ++expected);
        const CS(call_signal) *sig = &calls[expected - 1];
        assert(sig->online_generation == first && sig->kind == frames[i].kind);
        assert(!strcmp(sig->room_id, "out") && !sig->caller_id[0]);
    }
    assert(!CS(session_destroy)(&other));
    online_client = one;
}
typedef struct {
    unsigned internal_calls, internal_large_calls, bulk_calls, bulk_large_calls;
    size_t internal_bytes, internal_max_bytes, bulk_bytes, bulk_max_bytes;
} cloud_test_mem_audit_t;
extern void cloud_test_mem_audit_snapshot(cloud_test_mem_audit_t *out);

/* Deliver from the real RTC owner and wait for its public command event. */
static unsigned room_push_async(const char *json)
{
    unsigned expected = room_commands + 1;
    room_update = json;
    cfg.wake(cfg.wake_ctx);
    return expected;
}

static void room_push(const char *json)
{
    wait_count(&room_commands, room_push_async(json));
}

/* The legacy command follows any typed signal in the same event queue. */
static void call_push(const char *json)
{
    unsigned expected = call_commands + 1;
    call_update = json;
    cfg.wake(cfg.wake_ctx);
    wait_count(&call_commands, expected);
}

static void domain_room_cases(Session *s)
{
    CS(link) l = {.room = {.id = "abc", .assigned = true, .version = 999},
                  .session_id = "0123456789abcdef0123456789abcdef"};
    Access a;
    CS(rtc_request) q = {.generation = 90, .action = RTC(JOIN_ROOM), .request_id = 101};
    assert(CS(rtc_send)(NULL, &q) == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(rtc_send)(s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    const CS(rtc_request) invalid[] = {
        {.action = RTC(PULL_VIDEO)},
        {.generation = 90},
        {.generation = 90, .action = RTC(LEAVE_ROOM) + 1},
        {.generation = 90, .action = RTC(JOIN_ROOM)},
        {.generation = 90, .action = RTC(SET_MIC)},
        {.generation = 90, .action = RTC(LEAVE_ROOM), .request_id = 123},
        {.generation = 90, .action = RTC(PULL_VIDEO), .room_id = "unexpected"},
    };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        assert(CS(rtc_send)(s, &invalid[i]) == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(room_connect)(s, &l, &a));
    assert(!CS(rtc_start)(s, RTC(DIAL), 90));
    expect(90, RTC(READY));
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(rtc_connect)(s, 90, a.ref));
    expect(90, RTC(CONNECTED));
    domain_room = true;
    assert(CS(rtc_send)(s, &(CS(rtc_request)){.generation = 89, .action = RTC(PULL_VIDEO)}) ==
           XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_send)(s, &(CS(rtc_request)){.generation = 90, .action = RTC(LEAVE_ROOM)}) ==
           XIAOTAI_ERR_INVALID_STATE);
    q.action = RTC(SET_MIC);
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    q.action = RTC(JOIN_ROOM);
    q.speaking = true;
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_ARG);
    q.speaking = false;
    assert(!cloud_enter(s, BUSINESS));
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_BUSY);
    cloud_leave(s, BUSINESS, 0);
    xiaotai_mem_host_fail_nth(1);
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_NO_MEM);
    unsigned count = signal_count;
    const xiaotai_err_t faults[] = {XIAOTAI_ERR_BUSY, XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_FAIL};
    for (unsigned i = 0; i < sizeof faults / sizeof *faults; ++i) {
        rpc_fault = faults[i];
        assert(CS(rtc_send)(s, &q) == rpc_fault);
    }
    rpc_fault = 0;
    assert(!CS(rtc_send)(s, &q));
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_ARG);
    room_push("{\"id\":101,\"result\":{}}");
    assert(signal_count == count);
    unsigned snapshots = snapshot_requests;
    char reply[384];
    snprintf(reply, sizeof reply, "{\"id\":%u,\"result\":{\"room_id\":\"wrong\"}}", rpc_id);
    room_push(reply);
    wait_count(&signal_count, ++count);
    assert(domain_event.kind == RTC(JOIN_RESULT) && domain_event.request_id == 101 &&
           domain_event.generation == 90 && domain_event.result == XIAOTAI_ERR_INVALID_RESPONSE);
    room_push(reply);
    assert(signal_count == count);
    q.request_id = 200;
    assert(!CS(rtc_send)(s, &q));
    snprintf(reply, sizeof reply, "{\"id\":%u,\"result\":{\"room_id\":\"abc\",\"session_id\":\"s\","
             "\"input_audio\":{\"codec\":\"g711a\",\"channels\":1,\"sample_rate\":8000},"
             "\"output_audio\":{\"codec\":\"g711a\",\"channels\":2,\"sample_rate\":8000}}}", rpc_id);
    room_push(reply);
    wait_count(&signal_count, ++count);
    assert(domain_event.request_id == 200 && domain_event.result == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(snapshot_requests == snapshots);
    q.request_id = 102;
    assert(!CS(rtc_send)(s, &q));
    snprintf(reply, sizeof reply, "{\"id\":%u,\"result\":{\"room_id\":\"room:abc\",\"session_id\":\"s\","
             "\"input_audio\":{\"codec\":\"g711a\",\"channels\":1,\"sample_rate\":8000},"
             "\"output_audio\":{\"codec\":\"g711a\",\"channels\":1,\"sample_rate\":8000}}}", rpc_id);
    room_push(reply);
    wait_count(&signal_count, ++count);
    assert(domain_event.kind == RTC(JOIN_RESULT) && domain_event.request_id == 102 && !domain_event.result);
    wait_count(&snapshot_requests, ++snapshots);
    q.request_id++;
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    q.action = RTC(SET_MIC);
    q.speaking = true;
    assert(!CS(rtc_send)(s, &q));
    snprintf(reply, sizeof reply, "{\"id\":%u,\"result\":{\"room_id\":\"a:b:abc\"}}", rpc_id);
    room_push(reply);
    wait_count(&signal_count, ++count);
    assert(domain_event.kind == RTC(MIC_RESULT) && domain_event.request_id == 103 && !domain_event.result);
    q.request_id = 101;
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_ARG);
    q.request_id = UINT32_MAX;
    assert(!CS(rtc_send)(s, &q));
    snprintf(reply, sizeof reply, "{\"id\":%u,\"error\":{\"code\":403}}", rpc_id);
    room_push(reply);
    wait_count(&signal_count, ++count);
    assert(domain_event.kind == RTC(MIC_RESULT) && domain_event.request_id == UINT32_MAX &&
           domain_event.result == XIAOTAI_ERR_INVALID_RESPONSE);
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"room_id\":\"other\","
              "\"participants\":[{\"device_id\":\"p\"}]}}");
    assert(signal_count == count);
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"participants\":[{\"device_id\":\"p\"}]}}");
    wait_count(&signal_count, ++count);
    assert(domain_event.kind == RTC(MEMBERS_CHANGED) && !domain_event.request_id);
    CS(room_member) m;
    const char *wrong[] = {":abc", "room:", "room:ab", "room:abcd"};
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
        snprintf(reply, sizeof reply, "{\"method\":\"room_snapshot\",\"params\":{\"room_id\":\"%s\","
                 "\"participants\":[{\"device_id\":\"wrong\"}]}}", wrong[i]);
        room_push(reply);
        assert(!CS(room_member_read)(s, 90, 0, 0, &m) && !strcmp(m.name, "p"));
    }
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"participants\":["
              "{\"participant_id\":null,\"device_id\":\"x\",\"device_name\":null},"
              "{\"participant_id\":\"\",\"device_id\":\"y\",\"device_name\":\"\"}]}}");
    assert(!CS(room_member_read)(s, 90, 0, 0, &m) && m.count == 2 && !strcmp(m.name, "x"));
    assert(!CS(room_member_read)(s, 90, 0, 1, &m) && !strcmp(m.name, "y"));
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"participants\":["
              "{\"device_id\":\"z\",\"device_name\":\"   \"},"
              "{\"device_id\":\"w\",\"device_name\":\"01234567890123456789012345678901234567890123456789012345678901234\"}]}}");
    assert(!CS(room_member_read)(s, 90, 0, 0, &m) && !strcmp(m.name, "z"));
    assert(!CS(room_member_read)(s, 90, 0, 1, &m) && !strcmp(m.name, "w"));
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"room_id\":\"012345678901234567890123456789"
              "0123456789012345678901234567890:abc\",\"participants\":[{\"device_id\":\"long\"}]}}");
    assert(!CS(room_member_read)(s, 90, 0, 0, &m) && !strcmp(m.name, "long"));
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"room_id\":\"room:abc\","
              "\"participants\":[{\"device_id\":\"a\",\"name\":\"Alice\"},{\"device_id\":\"b\"}]}}");
    assert(!CS(room_member_read)(s, 90, 0, 0, &m) && m.count == 2 && !strcmp(m.name, "Alice"));
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"participants\":["
              "{\"device_id\":\"a\",\"name\":null,\"device_name\":\"Alice\",\"mic_state\":\"muted\"},"
              "{\"device_id\":\"b\",\"name\":\"\",\"device_name\":\"Bob\",\"mic_state\":\"speaking\"}]}}");
    assert(!CS(room_member_read)(s, 90, 0, 0, &m) && m.count == 2 && !m.speaking && !strcmp(m.name, "Alice"));
    assert(!CS(room_member_read)(s, 90, 0, 1, &m) && m.speaking && !strcmp(m.name, "Bob"));
    const char *changes[] = {"", ",\"mic_state\":null", ",\"mic_state\":42", ",\"mic_state\":\"\"",
                             ",\"mic_state\":\"muted\"", ",\"mic_state\":\"speaking\"", ",\"mic_state\":\"off\""};
    const bool expected[] = {true, true, true, true, false, true, false};
    for (unsigned i = 0; i < sizeof changes / sizeof *changes; ++i) {
        snprintf(reply, sizeof reply, "{\"method\":\"participant_mic_state_changed\","
                 "\"params\":{\"device_id\":\"b\"%s}}", changes[i]);
        room_push(reply);
        wait_count(&snapshot_requests, ++snapshots);
        assert(!CS(room_member_read)(s, 90, 0, 1, &m) && m.speaking == expected[i]);
    }
    room_push("{\"method\":\"participant_left\",\"params\":{\"room_id\":\"room:other\",\"device_id\":\"b\"}}");
    assert(!CS(room_member_read)(s, 90, 0, 1, &m) && m.count == 2 && snapshot_requests == snapshots);
    room_push("{\"method\":\"participant_left\",\"params\":{\"room_id\":\"room:abc\",\"device_id\":\"b\"}}");
    wait_count(&snapshot_requests, ++snapshots);
    assert(!CS(room_member_read)(s, 90, 0, 0, &m) && m.count == 1);
    room_push("{\"method\":\"participant_joined\",\"params\":{\"device_id\":\"b\"}}");
    wait_count(&snapshot_requests, ++snapshots);
    room_push("{\"method\":\"participant_mic_state_changed\",\"params\":{\"device_id\":\"a\",\"mic_state\":\"off\"}}");
    wait_count(&snapshot_requests, ++snapshots);
    q = (CS(rtc_request)){.generation = 90, .action = RTC(LEAVE_ROOM)};
    assert(!CS(rtc_send)(s, &q));
    assert(CS(rtc_send)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    finish(s, 90);
    domain_room = false;
}

#define BRIDGE_CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "WeChat bridge %d: %s\n", __LINE__, #expr); abort(); } \
} while (0)

static void outgoing_bridge_cases(Session *s)
{
    CS(contact) rows[4];
    CS(contact_stats) stats;
    response = "{\"code\":200,\"data\":{\"contacts\":["
               "{\"type\":\"voip\",\"device_id\":\"a\",\"wx_user_openid\":\"openid_secret_bridge\"},"
               "{\"type\":\"voip\",\"device_id\":\"b\",\"video_capable\":false},"
               "{\"type\":\"voip\",\"device_id\":\"c\",\"profiles\":{\"voip\":{}}},"
               "{\"type\":\"voip\",\"device_id\":\"d\",\"profiles\":{\"voip\":{"
               "\"up_video_mt\":\"none\",\"down_video_mt\":\"none\"}}}]}}";
    BRIDGE_CHECK(!CS(contacts)(s, rows, 4, &stats) && stats.wechat == 4);
    CS(wechat_entry) entry;
    CS(profile_fields) profile = {.version = "3.0.0", .chip = "model", .board = "board"};
    expected_profiles = "\"voip\":{";
    const struct {
        uint8_t up, down, requested, agreed;
        const char *fields;
    } cases[] = {
        {CODEC(MJPEG), CODEC(NONE), VOIP(SENDONLY), VOIP(SENDONLY), ""},
        {CODEC(NONE), CODEC(MJPEG), VOIP(RECVONLY), VOIP(RECVONLY), ""},
        {CODEC(H264), CODEC(MJPEG), VOIP(SENDONLY), VOIP(SENDONLY), ""},
        {CODEC(H264), CODEC(MJPEG), VOIP(SENDONLY), VOIP(AUDIO), "\"wx_caller_camera_status\":1,"},
        {CODEC(H264), CODEC(MJPEG), VOIP(SENDRECV), VOIP(AUDIO), "\"profiles\":{\"voip\":{}},"},
        {CODEC(H264), CODEC(MJPEG), VOIP(SENDRECV), VOIP(SENDONLY), "\"wx_listener_camera_status\":1,"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        response = "{\"code\":200}";
        profile.voip = (CS(profile_scene)){.op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
            .up_video = cases[i].up, .down_video = cases[i].down};
        BRIDGE_CHECK(!CS(profile)(s, &profile));
        for (unsigned j = 1; j < 4; ++j) {
            BRIDGE_CHECK(!CS(wechat_contact_get)(s, j, &entry));
            BRIDGE_CHECK(!entry.bridge_up && !entry.bridge_down);
        }
        BRIDGE_CHECK(!CS(wechat_contact_get)(s, 0, &entry));
        BRIDGE_CHECK(entry.bridge_up == cases[i].up && entry.bridge_down == cases[i].down);
        char reply[96], frame[384];
        snprintf(reply, sizeof reply, "{\"code\":200,\"data\":{\"call_id\":\"dial-%zu\"}}", i);
        response = reply;
        const unsigned before = wx_count;
        BRIDGE_CHECK(!CS(voip_call_by_ref)(s, entry.ref, cases[i].requested, 300 + i));
        snprintf(frame, sizeof frame, "{\"channel\":\"wx\",\"type\":\"callee_answered\",\"payload\":{"
                 "\"wx_from\":\"fixture\",\"wx_call_id\":\"dial-%zu\",\"wx_room_id\":\"room-%zu\",%s"
                 "\"wx_room_type\":\"video\",\"peer_id\":\"agent\",\"token\":\"access\"}}", i, i, cases[i].fields);
        message(online_client, false, frame);
        wait_count(&wx_count, before + 1);
        BRIDGE_CHECK(wx.kind == VOIP(ANSWERED) && wx.attempt == 300 + i && wx.video_dir == cases[i].agreed);
        if (cases[i].agreed != VOIP(AUDIO)) {
            Access access;
            BRIDGE_CHECK(wx.bridge_up == entry.bridge_up && wx.bridge_down == entry.bridge_down);
            BRIDGE_CHECK(!CS(voip_access)(s, wx.ref, &access));
            response = "{\"code\":200}";
            if (!i) profile.voip = (CS(profile_scene)){.op = XIAOTAI_CLOUD_SERVICE_PROFILE_CLEAR};
            BRIDGE_CHECK(!CS(profile)(s, &profile));
            BRIDGE_CHECK(CS(voip_access)(s, wx.ref, &access) == XIAOTAI_ERR_INVALID_STATE);
            BRIDGE_CHECK(!CS(wechat_contact_get)(s, 0, &entry));
            if (!i) BRIDGE_CHECK(!entry.bridge_up && !entry.bridge_down);
        }
        BRIDGE_CHECK(!CS(voip_cancel)(s, 300 + i));
    }
    expected_profiles = response = NULL;
}

static void incoming_bridge_cases(Session *s, unsigned *arrivals)
{
    static const struct {
        const char *fields;
        uint8_t dir, bridge_up, bridge_down, peer_up, peer_down;
    } cases[] = {
        {"", VOIP(SENDONLY), CODEC(H264), CODEC(NONE), 0, 0},
        {"\"wx_caller_camera_status\":1,", VOIP(SENDONLY), CODEC(H264), CODEC(NONE), 0, 0},
        {"\"wx_listener_camera_status\":1,", VOIP(AUDIO), CODEC(H264), CODEC(NONE), 0, 0},
        {"\"wx_listener_camera_status\":0,\"wx_listener_camera_status\":1,",
         VOIP(AUDIO), CODEC(H264), CODEC(NONE), 0, 0},
        {"\"down_video_mt\":\"h264\",", VOIP(SENDONLY), 0, 0, 0, CODEC(H264)},
        {"\"up_video_mt\":\"mjpeg\",", VOIP(RECVONLY), 0, 0, CODEC(MJPEG), 0},
        {"\"profiles\":{\"voip\":{\"down_video_mt\":\"h264\",\"up_video_mt\":\"mjpeg\"}},",
         VOIP(SENDRECV), 0, 0, CODEC(MJPEG), CODEC(H264)},
        {"\"down_video_mt\":\"none\",", VOIP(AUDIO), 0, 0, 0, CODEC(NONE)},
        {"\"down_video_mt\":\"future\",", VOIP(AUDIO), 0, 0, 0, CODEC(NONE)},
        {"\"down_video_mt\":\"h264\",\"down_video_mt\":\"none\",", VOIP(AUDIO), 0, 0, 0, 0},
        {"\"profiles\":{\"voip\":{}},", VOIP(AUDIO), 0, 0, 0, 0},
        {"\"profiles\":null,", VOIP(AUDIO), 0, 0, 0, 0},
    };
    CS(profile_fields) profile = {.version = "3.0.0", .chip = "model", .board = "board",
        .voip = {.op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE, .up_video = CODEC(H264), .down_video = CODEC(NONE)}};
    expected_profiles = "\"voip\":{";
    response = "{\"code\":200}";
    assert(!CS(profile)(s, &profile));
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"audio\","
            "\"wx_room_type\":\"voice\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++*arrivals);
    assert(!wx.video && wx.video_dir == VOIP(AUDIO) && !wx.bridge_up && !wx.bridge_down);
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"room_cancel\",\"payload\":{\"wx_room_id\":\"audio\"}}");
    wait_count(&wx_count, ++*arrivals);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char frame_text[384];
        int n = snprintf(frame_text, sizeof frame_text,
                         "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{%s"
                         "\"wx_room_type\":\"video\",\"wx_room_id\":\"bridge\",\"peer_id\":\"agent\",\"token\":\"access\"}}",
                         cases[i].fields);
        assert(n > 0 && (size_t)n < sizeof frame_text);
        message(online_client, false, frame_text);
        wait_count(&wx_count, ++*arrivals);
        assert(wx.kind == VOIP(INCOMING) && wx.video && wx.video_dir == cases[i].dir);
        assert(wx.bridge_up == cases[i].bridge_up && wx.bridge_down == cases[i].bridge_down);
        assert(wx.peer_video.up_video == cases[i].peer_up && wx.peer_video.down_video == cases[i].peer_down);
        if (!i) {
            Access access;
            assert(!CS(voip_access)(s, wx.ref, &access));
            assert(!CS(profile)(s, &profile));
            assert(CS(voip_access)(s, wx.ref, &access) == XIAOTAI_ERR_INVALID_STATE);
        }
        message(online_client, false,
                "{\"channel\":\"wx\",\"type\":\"room_cancel\",\"payload\":{\"wx_room_id\":\"bridge\"}}");
        wait_count(&wx_count, ++*arrivals);
    }
    profile.voip.down_video = CODEC(MJPEG);
    assert(!CS(profile)(s, &profile));
    const char *incoming = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"clear\","
                           "\"wx_room_type\":\"video\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
    const char *cancel = "{\"channel\":\"wx\",\"type\":\"room_cancel\",\"payload\":{\"wx_room_id\":\"clear\"}}";
    message(online_client, false, incoming);
    wait_count(&wx_count, ++*arrivals);
    assert(wx.video_dir == VOIP(SENDRECV) && wx.bridge_up == CODEC(H264) && wx.bridge_down == CODEC(MJPEG));
    profile.voip = (CS(profile_scene)){.op = XIAOTAI_CLOUD_SERVICE_PROFILE_CLEAR};
    assert(!CS(profile)(s, &profile));
    Access stale;
    assert(CS(voip_access)(s, wx.ref, &stale) == XIAOTAI_ERR_INVALID_STATE);
    message(online_client, false, cancel);
    wait_count(&wx_count, ++*arrivals);
    message(online_client, false, incoming);
    wait_count(&wx_count, ++*arrivals);
    assert(wx.video && wx.video_dir == VOIP(AUDIO) && !wx.bridge_up && !wx.bridge_down);
    message(online_client, false, cancel);
    wait_count(&wx_count, ++*arrivals);
    expected_profiles = response = NULL;
}

static void reject_log_cases(Session *s, unsigned *arrivals)
{
    static const struct {
        int status;
        const char *body;
        xiaotai_err_t error, transport;
    } cases[] = {
        {403, "{\"code\":40301,\"msg\":\"forbidden\"}", XIAOTAI_ERR_INVALID_RESPONSE, 0},
        {200, "{\"code\":40000,\"message\":\"invalid parameter\"}", XIAOTAI_FAIL, 0},
        {503, "{\"code\":0,\"message\":\"secret\"}", XIAOTAI_ERR_INVALID_RESPONSE, 0},
        {410, "{\"code\":6006}", XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND, 0},
        {40100, NULL, XIAOTAI_ERR_INVALID_RESPONSE, 0},
        {200, NULL, XIAOTAI_OK, 0},
        {200, "", XIAOTAI_OK, 0},
        {200, NULL, XIAOTAI_FAIL, XIAOTAI_ERR_BUSY},
        {200, "{}", XIAOTAI_ERR_INVALID_RESPONSE, 0},
        {200, "{}", XIAOTAI_ERR_INVALID_RESPONSE, XIAOTAI_ERR_INVALID_SIZE},
        {200, "{}", XIAOTAI_ERR_NO_MEM, XIAOTAI_ERR_NO_MEM},
        {200, "{}", XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_TIMEOUT},
        {200, "{\"code\":200,\"msg\":\"secret\"}", XIAOTAI_OK, 0},
        {200, "{\"code\":0,\"msg\":\"ok\"}", XIAOTAI_OK, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        message(online_client, false,
                "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"domain-log\","
                "\"wx_app_id\":\"app\",\"wx_model_id\":\"model\",\"wx_server_token\":\"server\","
                "\"wx_payload\":\"payload\",\"peer_id\":\"agent\",\"token\":\"secret\"}}");
        wait_count(&wx_count, ++*arrivals);
        const CS(reject_request) q = {wx.ref, VOIP(DECLINED)};
        reject_status = cases[i].status;
        reject_completion = cases[i].transport == XIAOTAI_ERR_BUSY ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
        reject_fault = reject_completion ? XIAOTAI_OK : cases[i].transport;
        response = cases[i].body;
        FILE *log = tmpfile();
        int saved = dup(STDERR_FILENO);
        ASSERT_VOIP(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
        const unsigned before = reject_posts;
        ASSERT_VOIP(!cloud_enter(s, BUSINESS));
        for (unsigned retry = 0; retry < 13; ++retry)
            ASSERT_VOIP(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_BUSY);
        ASSERT_VOIP(!cloud_leave(s, BUSINESS, XIAOTAI_OK) && reject_posts == before);
        xiaotai_err_t err = CS(reject_invitation)(s, &q);
        fflush(stderr);
        ASSERT_VOIP(dup2(saved, STDERR_FILENO) >= 0);
        close(saved);
        ASSERT_VOIP(err == cases[i].error && reject_posts == before + 1);
        ASSERT_VOIP(!(atomic_load(&s->gate) & BUSINESS));
        rewind(log);
        unsigned diagnostics = 0;
        char line[512];
        while (fgets(line, sizeof line, log)) {
            ASSERT_VOIP(!strstr(line, "secret") && !strstr(line, "server") && !strstr(line, "payload"));
            if (strstr(line, CLOUD_REJECT_PATH)) ++diagnostics;
            ASSERT_VOIP(!strstr(line, "forbidden") && !strstr(line, "invalid parameter"));
        }
        fclose(log);
        ASSERT_VOIP(diagnostics <= (err ? 1U : 0U));
        ASSERT_VOIP(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_STATE && reject_posts == before + 1);
    }
    reject_status = 200;
    reject_fault = 0;
    response = NULL;
}

static void reject_cases(Session *s, unsigned *arrivals)
{
    CS(reject_request) q = {.reason = XIAOTAI_CLOUD_SERVICE_VOIP_BUSY};
    assert(CS(reject_invitation)(s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(reject_invitation)(NULL, &q) == XIAOTAI_ERR_INVALID_ARG);
    q.invitation.opaque[1] = 1;
    assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    q.invitation = (CS(voip_ref)){{1, 0}};
    assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_err_t errors[] = {0, XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_ERR_TIMEOUT, XIAOTAI_FAIL,
                                    XIAOTAI_ERR_INVALID_RESPONSE, XIAOTAI_ERR_NOT_FOUND, XIAOTAI_ERR_NO_MEM};
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; i++) {
        char json[256];
        snprintf(json, sizeof json, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                 "\"wx_room_id\":\"domain-%u\",\"peer_id\":\"agent\",\"token\":\"secret\"}}", i);
        message(online_client, false, json);
        wait_count(&wx_count, ++*arrivals);
        q.invitation = wx.ref;
        q.reason = 257;
        assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_ARG);
        q.reason = i ? XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED : XIAOTAI_CLOUD_SERVICE_VOIP_BUSY;
        response = i == 4 ? "{}" : "{\"code\":200}";
        reject_fault = i < 4 ? errors[i] : 0;
        size_t saved = s->data->services.count;
        if (!i) {
            reject_fault = XIAOTAI_ERR_BUSY;
            assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_BUSY);
            reject_fault = 0;
        }
        if (i == 5) s->data->services.count = 0;
        if (i == 6) xiaotai_mem_host_fail_nth(1);
        assert(CS(reject_invitation)(s, &q) == errors[i]);
        s->data->services.count = saved;
        assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    }
    assert(reject_posts == 6);
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"domain-old\","
            "\"peer_id\":\"agent\",\"token\":\"secret\"}}");
    wait_count(&wx_count, ++*arrivals);
    q.invitation = wx.ref;
    replace_invitation = true;
    assert(!CS(reject_invitation)(s, &q));
    *arrivals += 2;
    wait_count(&wx_count, *arrivals);
    assert(!replace_invitation && wx.ref.opaque[1] != q.invitation.opaque[1]);
    assert(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_STATE);
    q.invitation = wx.ref;
    Access access;
    assert(!CS(voip_access)(s, q.invitation, &access));
    /* The session bearer is unrelated to device SDK authentication. */
    char saved = s->data->token[0];
    s->data->token[0] = '\n';
    assert(!CS(reject_invitation)(s, &q));
    s->data->token[0] = saved;
    assert(CS(voip_access)(s, q.invitation, &access) == XIAOTAI_ERR_INVALID_STATE);
    assert(reject_posts == 8);
    reject_log_cases(s, arrivals);

    /* An admitted, silent backend must time out before the next answer
     * budget. Its cancellation callback drains before the mailbox is freed. */
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"domain-timeout\","
            "\"peer_id\":\"agent\",\"token\":\"secret\"}}");
    wait_count(&wx_count, ++*arrivals);
    q.invitation = wx.ref;
    const unsigned before = reject_posts;
    const int64_t start_us = __real_xiaotai_time_us();
    ASSERT_VOIP(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_TIMEOUT);
    ASSERT_VOIP(__real_xiaotai_time_us() - start_us < 3000000);
    ASSERT_VOIP(!pending_reply && !reply_ctx && !(atomic_load(&s->gate) & BUSINESS));
    ASSERT_VOIP(CS(reject_invitation)(s, &q) == XIAOTAI_ERR_INVALID_STATE && reject_posts == before + 1);
}

static void room_roster_cases(Session *s, uint64_t revision)
{
    CS(room_member) m;
    wait_count(&room_commands, 2);
    xiaotai_mem_host_fail_nth(1);
    room_push("{\"method\":\"participant_joined\",\"params\":{\"participant_id\":\"c\"}}");
    assert(!xiaotai_mem_host_fail_pending());
    assert(!CS(room_member_read)(s, 3, revision, 1, &m) && m.count == 2 && !strcmp(m.name, "b"));
    /* A missed delta must not produce a new, incomplete revision. */
    room_push("{\"method\":\"participant_left\",\"params\":{\"participant_id\":\"b\"}}");
    assert(!CS(room_member_read)(s, 3, revision, 1, &m) && m.count == 2);
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"participants\":[{\"device_id\":\"p0\"}]}}");
    assert(!CS(room_member_read)(s, 3, 0, 0, &m) && m.count == 1 && m.revision == revision + 1);
    assert(!strcmp(m.name, "p0"));

    /* Grow via deltas (one command is limited to 2048 bytes). Race each
     * publication with a read; it must see a coherent old or new revision. */
    for (unsigned i = 1; i <= 100; ++i) {
        char json[128];
        snprintf(json, sizeof json, "{\"method\":\"participant_joined\",\"params\":{\"participant_id\":\"p%u\"}}", i);
        unsigned expected = room_push_async(json);
        assert(!CS(room_member_read)(s, 3, 0, 0, &m));
        assert((m.count == i || m.count == i + 1) && m.revision == revision + m.count && !strcmp(m.name, "p0"));
        wait_count(&room_commands, expected);
    }
    assert(!CS(room_member_read)(s, 3, revision + 100, 99, &m) && m.count == 100 && !strcmp(m.name, "p99"));
    room_push("{\"method\":\"participant_left\",\"params\":{\"participant_id\":\"p0\"}}");
    assert(!CS(room_member_read)(s, 3, 0, 0, &m) && m.count == 99 && !strcmp(m.name, "p1"));
    room_push("{\"method\":\"room_snapshot\",\"params\":{\"participants\":[]}}");
    assert(CS(room_member_read)(s, 3, 0, 0, &m) == XIAOTAI_ERR_NOT_FOUND);
}

typedef struct {
    xiaotai_frame_sink_t sink;
    uint64_t generation;
    atomic_bool stop;
    atomic_uint attempts;
} rtc_stress_ctx_t;

static void *rtc_uplink_stress_worker(void *arg)
{
    rtc_stress_ctx_t *ctx = arg;
    uint8_t pcma[XIAOTAI_PCMA_UP_BYTES];
    memset(pcma, 42, sizeof pcma);
    const xiaotai_media_frame_t f = {
        .format = XIAOTAI_FRAME_PCMA,
        .data = pcma,
        .size = sizeof pcma,
        .timestamp_ms = 123U,
    };
    while (!atomic_load(&ctx->stop)) {
        (void)ctx->sink(ctx->generation, &f);
        atomic_fetch_add(&ctx->attempts, 1U);
    }
    return NULL;
}

static void run_split_and_oom_cases(Session *s)
{
    /* 1. Two-stage OOM rollback: Run header (INTERNAL, 1st) and RunData (BULK, 2nd)
     *    must fail cleanly with XIAOTAI_ERR_NO_MEM, zero leaks, and release occupancy. */
    const int64_t live_before = outstanding_after_events();
    for (unsigned nth = 1U; nth <= 2U; ++nth) {
        xiaotai_mem_host_fail_nth(nth);
        assert(CS(rtc_start)(s, RTC(LISTEN), 60U) == XIAOTAI_ERR_NO_MEM);
        assert(!xiaotai_mem_host_fail_pending());
        assert(outstanding_after_events() == live_before);
    }

    /* Losing the second early command fails the batch and releases the first. */
    Access early_access = {0};
    assert(!CS(ai_access)(s, &early_access));
    assert(!CS(rtc_start)(s, RTC(DIAL), 59U));
    expect(59U, RTC(READY));
    broken_batch = 4;
    assert(!CS(rtc_connect)(s, 59U, early_access.ref));
    expect(59U, RTC(CONNECTED));
    expect(59U, RTC(ENDED));
    assert(last.result == XIAOTAI_FAIL);
    assert(xiaotai_signal_take(&stopped, 3000));
    permit_stop = true;
    expect(59U, RTC(CLOSED));
    idle(s, 59U);
    permit_stop = false;
    broken_batch = 0;
    assert(outstanding_after_events() == live_before);

    /* 2. Count RunData on this caller only, not the owner's optional video pool. */
    cloud_test_mem_audit_t before = {0}, after = {0};
    cloud_test_mem_audit_snapshot(&before);
    const size_t before_start = cloud_test_bulk_bytes;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 60U));
    cloud_test_mem_audit_snapshot(&after);
    assert(after.internal_calls - before.internal_calls == 1U);
    assert(after.internal_large_calls - before.internal_large_calls == 0U);
    assert(after.internal_bytes - before.internal_bytes > 0U &&
           after.internal_bytes - before.internal_bytes < 1024U);
    assert(after.bulk_calls - before.bulk_calls >= 1U);
    const size_t run_bytes = cloud_test_bulk_bytes - before_start;
    assert(run_bytes >= 4096U && run_bytes < 4608U);
    expect(60U, RTC(READY));
    finish(s, 60U);
    assert(outstanding_after_events() == live_before);

    /* 3. Concurrent uplink + transmit + stop/reclaim stress: 0 race, 0 deadlock, 0 UAF, 0 leak. */
    for (unsigned round = 0; round < 3U; ++round) {
        const uint64_t gen = 61U + round;
        Access acc = {0};
        assert(!CS(ai_access)(s, &acc));
        assert(!CS(rtc_start)(s, RTC(DIAL), gen));
        expect(gen, RTC(READY));
        assert(!CS(rtc_connect)(s, gen, acc.ref));
        expect(gen, RTC(CONNECTED));
        xiaotai_frame_sink_t sink = NULL;
        const xiaotai_cloud_media_bridge_options opt = {.audio_stream = 3U, .video_stream = 9U};
        assert(!xiaotai_cloud_media_bridge_bind(s, gen, &opt, &sink) && sink);

        rtc_stress_ctx_t stress = {.sink = sink, .generation = gen};
        atomic_init(&stress.stop, false);
        atomic_init(&stress.attempts, 0U);
        pthread_t t1, t2;
        assert(!pthread_create(&t1, NULL, rtc_uplink_stress_worker, &stress));
        assert(!pthread_create(&t2, NULL, rtc_uplink_stress_worker, &stress));
        while (atomic_load(&stress.attempts) < 200U)
            xiaotai_delay_ms(1);
        finish(s, gen);
        atomic_store(&stress.stop, true);
        assert(!pthread_join(t1, NULL) && !pthread_join(t2, NULL));
        assert(outstanding_after_events() == live_before);
    }
}

extern atomic_uint mock_video_pool_attempts;

static void profile_cases(Session *s)
{
    uint8_t data[320] = {42};
    const xiaotai_cloud_media_bridge_options opt = {5, 9, profile_down};
    for (size_t i = 0; i < sizeof profiles / sizeof *profiles; ++i) {
        const uint64_t gen = PROFILE_FIRST_GEN + i;
        profile = profiles + i;
        profile_received = 0;
        hold_caps = i == 2;
        Access acc = {0};
        assert(!CS(ai_access)(s, &acc));
        assert(!CS(rtc_start)(s, RTC(DIAL), gen));
        xiaotai_frame_sink_t sink = profile_down;
        if (i == 2) {
            assert(xiaotai_signal_take(&dialing, 3000));
            assert(xiaotai_cloud_media_bridge_bind_audio_profile(s, gen, &opt, profile->pair, &sink)
                   == XIAOTAI_ERR_BUSY && !sink);
            xiaotai_signal_give(&resume);
        }
        expect(gen, RTC(READY));
        assert(!cfg.video_pool.storage && !cfg.video_pool.slots && !cfg.video_pool.frame_bytes);
        const xiaotai_media_audio_pair_t invalid[] = {
            {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_PCMA_8K},
            {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K},
            {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS},
            {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS},
            {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET},
            {(xiaotai_audio_uplink_t)99, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET},
            {XIAOTAI_AUDIO_UP_PCMA_8K, (xiaotai_audio_downlink_t)99}
        };
        for (size_t k = 0; k < sizeof invalid / sizeof *invalid; ++k) {
            sink = profile_down;
            assert(xiaotai_cloud_media_bridge_bind_audio_profile(s, gen, &opt, invalid[k], &sink)
                   == XIAOTAI_ERR_INVALID_ARG && !sink);
        }
        const Profile *unsupported = i < 2 ? profiles + 2 : profiles + 1;
        sink = profile_down;
        assert(xiaotai_cloud_media_bridge_bind_audio_profile(s, gen, &opt, unsupported->pair, &sink)
               == XIAOTAI_ERR_NOT_SUPPORTED && !sink);
        assert(!xiaotai_cloud_media_bridge_bind_audio_profile(s, gen, &opt, profile->pair, &sink) && sink);
        xiaotai_frame_sink_t duplicate = sink;
        assert(xiaotai_cloud_media_bridge_bind(s, gen, &opt, &duplicate) == XIAOTAI_ERR_INVALID_STATE && !duplicate);
        assert(!CS(rtc_connect)(s, gen, acc.ref));
        expect(gen, RTC(CONNECTED));
        xiaotai_media_frame_t f = {profile->up, data, profile->up_size, 123, true};
        assert(sink(gen, &f) == XIAOTAI_FRAME_INVALID);
        f.key = false;
        f.format = profile->up == XIAOTAI_FRAME_PCMA ? XIAOTAI_FRAME_OPUS_16K : XIAOTAI_FRAME_PCMA;
        assert(sink(gen, &f) == XIAOTAI_FRAME_INVALID);
        f.format = profile->up;
        f.size = profile->up == XIAOTAI_FRAME_OPUS_16K ? 0 : profile->up_size - 1;
        assert(sink(gen, &f) == XIAOTAI_FRAME_INVALID);
        f.size = profile->up_size;
        assert(sink(gen - 1, &f) == XIAOTAI_FRAME_INACTIVE);
        assert(sink(gen, &f) == XIAOTAI_FRAME_OK);
        wait_count(&profile_received, 1);
        uint64_t ticket;
        assert(!CS(rtc_hold_audio)(gen, &ticket));
        assert(sink(gen, &f) == XIAOTAI_FRAME_AGAIN);
        assert(!CS(rtc_resume_audio)(gen, ticket));
        assert(sink(gen, &f) == XIAOTAI_FRAME_OK);
        wait_count(&profile_received, 2);
        assert(!CS(rtc_hold_audio)(gen, &ticket));
        if (!i) {
            natural = true;
            cfg.wake(cfg.wake_ctx);
            expect(gen, RTC(ENDED));
            assert(xiaotai_signal_take(&stopped, 3000));
        } else {
            assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY);
        }
        assert(CS(rtc_resume_audio)(gen, ticket) == XIAOTAI_ERR_INVALID_STATE);
        assert(CS(rtc_hold_audio)(gen, &ticket) == XIAOTAI_ERR_INVALID_STATE);
        if (!i) {
            permit_stop = true;
            expect(gen, RTC(CLOSED));
            idle(s, gen);
            permit_stop = false;
        } else finish(s, gen);
        assert(sink(gen, &f) == XIAOTAI_FRAME_INACTIVE);
        profile = NULL;
    }
}

static void listen_pool(Session *s, uint64_t gen, bool video)
{
    const unsigned before = atomic_load(&mock_video_pool_attempts);
    const int64_t live = outstanding_after_events();
    assert(!CS(rtc_start)(s, RTC(LISTEN), gen));
    expect(gen, RTC(READY));
    assert(atomic_load(&mock_video_pool_attempts) == before + (video ? 1U : 0U));
    assert((cfg.video_pool.storage != NULL) == video);
    finish(s, gen);
    assert(outstanding_after_events() == live);
}

static void mqtt_profile_failure(Session *s, const CS(profile_fields) *fields)
{
    extern size_t profile_bytes;
    extern xiaotai_err_t profile_error;
    profile_bytes = 0;
    profile_error = XIAOTAI_ERR_TIMEOUT;
    assert(CS(profile)(s, fields) == XIAOTAI_ERR_TIMEOUT);
    assert(profile_bytes); /* Reached MQTT after HTTP accepted the profile. */
    profile_error = XIAOTAI_OK;
}

static void online_pool_cases(Session *s, const CS(login_fields) *login, CS(profile_fields) audio)
{
    assert(!CS(online_start)(s, 500));
    expected_profiles = "\"profiles\":";
    mqtt_profile_failure(s, &audio);
    listen_pool(s, 80, true); /* A partial publication cannot disable video. */
    assert(!CS(profile)(s, &audio));

    /* HTTP restores uplink video while the audio-only owner is running.
     * Only the next owner may allocate a pool, even if MQTT failed. */
    assert(!CS(rtc_start)(s, RTC(LISTEN), 81));
    expect(81, RTC(READY));
    assert(!cfg.video_pool.storage);
    const unsigned before = atomic_load(&mock_video_pool_attempts);
    CS(profile_fields) patch = audio;
    patch.call = patch.voip = (CS(profile_scene)){0};
    patch.stream.up_video = CODEC(H264);
    mqtt_profile_failure(s, &patch);
    assert(!cfg.video_pool.storage && atomic_load(&mock_video_pool_attempts) == before);
    finish(s, 81);
    listen_pool(s, 82, true);

    /* Omitted scenes retain their previous state across both outcomes. */
    patch.stream = audio.stream;
    mqtt_profile_failure(s, &patch);
    listen_pool(s, 83, true);
    assert(!CS(profile)(s, &patch));
    mqtt_profile_failure(s, &patch);
    listen_pool(s, 84, false);

    patch = audio;
    patch.voip.down_video = CODEC(MJPEG);
    mqtt_profile_failure(s, &patch);
    listen_pool(s, 85, true);
    assert(!CS(profile)(s, &audio));
    patch = audio;
    patch.call = (CS(profile_scene)){.op = XIAOTAI_CLOUD_SERVICE_PROFILE_CLEAR};
    mqtt_profile_failure(s, &patch);
    listen_pool(s, 86, true);
    assert(!CS(profile)(s, &audio));
    patch.call = audio.call;
    patch.call.down_video = CODEC(UNKNOWN);
    mqtt_profile_failure(s, &patch);
    listen_pool(s, 87, true);

    assert(!CS(profile)(s, &audio));
    response = "{\"code\":403}";
    assert(CS(profile)(s, &patch) == XIAOTAI_FAIL);
    response = NULL;
    listen_pool(s, 88, false);
    expected_profiles = NULL;
    assert(!CS(online_stop)(s));
    check_login = reject_login = true;
    assert(CS(session_login)(s, login, 500) == XIAOTAI_ERR_INVALID_RESPONSE);
    check_login = reject_login = false;
    listen_pool(s, 89, false);
}

static void video_pool_cases(Session *s, const CS(login_fields) *login)
{
    const CS(profile_scene) audio = {XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE, CODEC(PCMA), CODEC(PCMA),
                                     CODEC(NONE), CODEC(NONE)};
    CS(profile_fields) f = {.version = "3.0.0", .chip = "model", .board = "board",
                            .stream = audio, .call = audio, .voip = audio};
    expected_profiles = "\"profiles\":";
    response = "{\"code\":403}";
    assert(CS(profile)(s, &f) == XIAOTAI_FAIL);
    response = NULL;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 64));
    expect(64, RTC(READY));
    assert(cfg.video_pool.storage); /* Failed publication cannot disable video. */
    const int64_t live = outstanding_after_events();
    assert(!CS(profile)(s, &f));
    assert(outstanding_after_events() == live); /* Keep the borrowed pool until teardown. */
    finish(s, 64);

    /* Exercise all audio bridges, including PCMA and A-law/Opus, with
     * the three explicitly audio-only scenes. Count even failed attempts. */
    const unsigned before = atomic_load(&mock_video_pool_attempts);
    profile_cases(s);
    extern atomic_bool mock_has_external;
    atomic_store(&mock_has_external, true);
    failed_start = true;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 72));
    expect(72, RTC(ENDED));
    assert(last.result == XIAOTAI_ERR_NO_MEM);
    expect(72, RTC(CLOSED));
    idle(s, 72);
    failed_start = false;
    assert(atomic_load(&mock_video_pool_attempts) == before);
    listen_pool(s, 73, false);
    atomic_store(&mock_has_external, false);

    /* OMIT keeps a scene. Replacement with an unknown direction, CLEAR
     * and a positive video capability each restore the normal pool. */
    f.stream = f.voip = (CS(profile_scene)){0};
    f.call.down_video = CODEC(UNKNOWN);
    assert(!CS(profile)(s, &f));
    listen_pool(s, 74, true);
    f.call = audio;
    assert(!CS(profile)(s, &f));
    listen_pool(s, 75, false);
    f.voip.op = XIAOTAI_CLOUD_SERVICE_PROFILE_CLEAR;
    assert(!CS(profile)(s, &f));
    listen_pool(s, 76, true);
    f.voip = f.stream = audio;
    f.stream.up_video = CODEC(H264);
    assert(!CS(profile)(s, &f));
    listen_pool(s, 77, true);
    f.stream = audio;
    assert(!CS(profile)(s, &f));
    listen_pool(s, 78, false);
    expected_profiles = NULL;
    assert(!CS(session_login)(s, login, 500));
    listen_pool(s, 79, true);
    online_pool_cases(s, login, f);
}

static void drain_cases(Session *s)
{
    for (enum DrainCase mode = ASYNC_CLOSE; mode <= LATE_CONNECT; ++mode) {
        const uint64_t gen = 97U + mode;
        const unsigned before = releases;
        memset(&drain_case, 0, sizeof drain_case);
        drain_case.mode = mode;
        permit_stop = true;
        if (mode == LATE_CONNECT) {
            Access access;
            assert(!CS(ai_access)(s, &access));
            assert(!CS(rtc_start)(s, RTC(DIAL), gen));
            expect(gen, RTC(READY));
            hold_dial = true;
            late = true;
            assert(!CS(rtc_connect)(s, gen, access.ref));
            assert(xiaotai_signal_take(&dialing, 3000));
            assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY);
            hold_dial = false;
            xiaotai_signal_give(&resume);
        } else {
            assert(!CS(rtc_start)(s, RTC(LISTEN), gen));
            expect(gen, RTC(READY));
            listening = true;
            cfg.wake(cfg.wake_ctx);
            expect(gen, RTC(CONNECTED));
            assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY);
        }
        expect(gen, RTC(ENDED));
        expect(gen, RTC(CLOSED));
        idle(s, gen);
        assert(releases == before + 1 && drain_case.stops == (mode != STOP_FIRST));
        unsigned mask = 1U << (mode == LATE_CONNECT ? 7 : 8);
        if (mode == EXTRA_CLOSE || mode == MISSING_CLOSE) mask |= 1U << 9;
        assert(drain_case.mask == mask);
    }
    drain_case.mode = DRAIN_NONE;
    permit_stop = false;
}

static void session_pool_cases(CS(session_options) options, const CS(login_fields) *login)
{
    const CS(profile_scene) scene = {XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE, CODEC(PCMA), CODEC(PCMA),
                                     CODEC(UNKNOWN), CODEC(UNKNOWN)};
    CS(profile_fields) fields = {.version = "3.0.0", .chip = "model", .board = "board",
                                 .stream = scene, .call = scene, .voip = scene};
    Session *s = NULL;
    options.rtc_video_rx_pool = XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DISABLED;
    assert(!CS(session_create)(&options, &s));
    options.rtc_video_rx_pool = UINT8_MAX; /* The running session owns its copy. */
    assert(!CS(session_login)(s, login, 500));
    expected_profiles = "\"profiles\":";
    assert(!CS(profile)(s, &fields));
    listen_pool(s, 91, false);

    const unsigned before = atomic_load(&mock_video_pool_attempts);
    assert(!CS(rtc_start)(s, RTC(LISTEN), 92));
    expect(92, RTC(READY));
    fields.call.down_video = CODEC(MJPEG);
    fields.stream.up_video = CODEC(H264);
    assert(!CS(profile)(s, &fields));
    assert(!cfg.video_pool.storage && atomic_load(&mock_video_pool_attempts) == before);
    finish(s, 92);
    listen_pool(s, 93, false);

    assert(!CS(session_login)(s, login, 500));
    failed_start = true;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 94));
    expect(94, RTC(ENDED));
    assert(last.result == XIAOTAI_ERR_NO_MEM);
    expect(94, RTC(CLOSED));
    idle(s, 94);
    failed_start = false;
    assert(atomic_load(&mock_video_pool_attempts) == before);
    listen_pool(s, 95, false);
    assert(!CS(session_destroy)(&s));

    /* Unknown values follow the default, including explicit scene withdrawals. */
    assert(!CS(session_create)(&options, &s));
    assert(!CS(session_login)(s, login, 500));
    listen_pool(s, 96, true);
    fields.voip.up_video = fields.voip.down_video = CODEC(NONE);
    fields.call = fields.stream = fields.voip;
    assert(!CS(profile)(s, &fields));
    listen_pool(s, 97, false);
    expected_profiles = NULL;
    drain_cases(s);
    assert(!CS(session_destroy)(&s));
}

/* The second synchronous request guarantees an intervening transmit pass,
 * even when the first command completes before the owner checks video. */
static void video_tick(Session *s, unsigned gen, int64_t us)
{
    frame_us = us;
    assert(!CS(rtc_request_key)(s, gen, 9));
    assert(!CS(rtc_request_key)(s, gen, 9));
}

static void check_tx_window(Session *s, xiaotai_frame_sink_t sink, const xiaotai_media_frame_t *key_frame,
                            const xiaotai_media_frame_t *delta, unsigned *delivered)
{
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    /* Roll back from the budget replay. Its counters must not survive. */
    video_tick(s, 32, 100);
    assert(sink(32, key_frame) == XIAOTAI_FRAME_OK);
    wait_count(&sent, ++*delivered);
    video_tick(s, 32, 100);
    video_error = XIAOTAI_ERR_TIMEOUT;
    assert(sink(32, delta) == XIAOTAI_FRAME_OK);
    video_tick(s, 32, 500100);
    assert(!video_error && sink(32, delta) == XIAOTAI_FRAME_AGAIN);
    xiaotai_media_frame_t bad = *key_frame;
    bad.size = 3;
    assert(sink(32, &bad) == XIAOTAI_FRAME_INVALID);
    video_error = XIAOTAI_ERR_BUSY;
    assert(sink(32, key_frame) == XIAOTAI_FRAME_OK);
    video_tick(s, 32, 500100);
    assert(!video_error);
    video_tick(s, 32, 600100); /* first budget rejection backs off for 100 ms */
    assert(sink(32, key_frame) == XIAOTAI_FRAME_OK);
    wait_count(&sent, ++*delivered);
    video_tick(s, 32, 2000099);
    const long before = lseek(STDERR_FILENO, 0, SEEK_CUR);
    assert(before >= 0);
    video_tick(s, 32, 2000100);
    const long boundary = lseek(STDERR_FILENO, 0, SEEK_CUR);
    video_tick(s, 32, 4000100); /* idle window */
    video_tick(s, 32, 6000100);
    assert(!fflush(stderr) && dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    char line[512];
    unsigned reports = 0;
    while (fgets(line, sizeof line, log)) {
        if (!strstr(line, "uplink_h264:")) continue;
        assert(ftell(log) > before && ftell(log) <= boundary);
        assert(strstr(line, "tx_fps=1.0 bitrate_kbps=196 frames=2 bytes=49152 "
                                 "drop=4 drop_again=1 drop_invalid=1 drop_failed=0 "
                                 "drop_busy=1 drop_timeout=1 drop_send=0"));
        ++reports;
    }
    fclose(log);
    assert(reports == 1);
}

static void bridge_cases(Session *s)
{
    assert(!unsetenv("XIAOTAI_HOST_LOG_QUIET"));
    uint8_t data[2048] = {42};
    data[2047] = 42;
    xiaotai_media_frame_t a = {XIAOTAI_FRAME_PCMA, data, 160, 123, false};
    xiaotai_cloud_media_bridge_options opt = {3, 9, down};
    xiaotai_frame_sink_t sink, duplicate;
    Access access;
    expected_id = "rtc-only";
    response = "{\"code\":200,\"data\":{\"peer_id\":\"agent\",\"token\":\"access\","
               "\"role_id\":\"1234567890123456789012345678901234567890123456789012345678901234\"}}";
    assert(!CS(ai_access)(s, &access));
    response = NULL;
    char role[65] = "old";
    assert(CS(ai_role_id)(s, access.ref, role, 64) == XIAOTAI_ERR_INVALID_SIZE && !role[0]);
    assert(!CS(ai_role_id)(s, access.ref, role, sizeof role) && strlen(role) == 64);
    assert(!CS(rtc_start)(s, RTC(DIAL), 32));
    expect(32, RTC(READY));
    assert(!xiaotai_cloud_media_bridge_bind(s, 32, &opt, &sink));
    assert(sink(32, &a) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_cloud_media_bridge_bind(s, 32, &opt, &duplicate) == XIAOTAI_ERR_INVALID_STATE && !duplicate);
    with_events = true;
    assert(!CS(rtc_connect)(s, 32, access.ref));
    assert(CS(ai_role_id)(s, access.ref, role, sizeof role) == XIAOTAI_ERR_INVALID_STATE && !role[0]);
    expect(32, RTC(CONNECTED));
    wait_count(&keys, 1);
    with_events = false;
    assert(!CS(rtc_subscribe_audio)(s, 32, 3, true));
    assert(!CS(rtc_subscribe_video)(s, 32, 3, true));
    assert(!CS(rtc_request_key)(s, 32, 9));
    assert(CS(rtc_request_key)(s, 31, 9) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(rtc_send_command)(s, 32, UINT32_MAX, data, 2048));
    assert(!CS(rtc_send_command)(s, 32, UINT32_MAX, NULL, 0));
    assert(CS(rtc_send_command)(s, 32, 0, data, 2049) == XIAOTAI_ERR_INVALID_SIZE);
    assert(sink(31, &a) == XIAOTAI_FRAME_INACTIVE);
    /* The default binding must reject other tags even at the PCMA length. */
    xiaotai_media_frame_t wrong = a;
    wrong.format = XIAOTAI_FRAME_ALAW_16K;
    assert(sink(32, &wrong) == XIAOTAI_FRAME_INVALID);
    wrong.size = XIAOTAI_ALAW_16K_UP_BYTES;
    assert(sink(32, &wrong) == XIAOTAI_FRAME_INVALID);
    wrong.format = XIAOTAI_FRAME_OPUS_16K;
    assert(sink(32, &wrong) == XIAOTAI_FRAME_INVALID);
    a.size--;
    assert(sink(32, &a) == XIAOTAI_FRAME_INVALID);
    a.size++;
    fail_send = true;
    assert(sink(32, &a) == XIAOTAI_FRAME_OK);
    for (int i = 0; i < 500 && fail_send; i++) xiaotai_delay_ms(1);
    assert(!fail_send && !CS(rtc_subscribe_audio)(s, 32, 3, true));
    const int errors[] = {XIAOTAI_ERR_BUSY, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_BUSY};
    uint8_t image[] = {0xff, 0xd8, 1, 0xff, 0xd9};
    xiaotai_media_frame_t picture = {XIAOTAI_FRAME_MJPEG, image, sizeof image, 123, true};
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        video_error = errors[i];
        assert(sink(32, &picture) == XIAOTAI_FRAME_OK);
        for (int k = 0; k < 500 && video_error; ++k) xiaotai_delay_ms(1);
        assert(!video_error && !CS(rtc_subscribe_audio)(s, 32, 3, true));
    }
    assert(sink(32, &a) == XIAOTAI_FRAME_OK);
    data[0] = 0;
    wait_count(&sent, 1);
    uint8_t idr[] = {0, 0, 1, 7, 1, 0, 0, 1, 8, 1, 0, 0, 1, 5, 1};
    xiaotai_media_frame_t delta = {XIAOTAI_FRAME_H264, delta_frame, sizeof delta_frame, 123, false};
    assert(sink(32, &delta) == XIAOTAI_FRAME_AGAIN);
    xiaotai_media_frame_t v = {XIAOTAI_FRAME_H264, idr, sizeof idr, 123, true};
    uint8_t jpeg[] = {0xff, 0xd8, 1, 0xff, 0xd9};
    xiaotai_media_frame_t j = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 123, true};
    /* First video, then recovery after loss. A synchronous command is an
     * owner barrier after transmit. Inject downlink independently of uplink. */
    for (unsigned base = 1; base <= 4; base += 3) {
        if (base > 1) {
            inject_incomplete = true;
            assert(!CS(rtc_request_key)(s, 32, 9));
            assert(!inject_incomplete && received == base);
            j.key = false;
            assert(sink(32, &j) == XIAOTAI_FRAME_INVALID);
            j.key = true;
        }
        assert(sink(32, &j) == XIAOTAI_FRAME_OK);
        wait_count(&sent, base + 1);
        assert(received == base + 1);
        inject_delta = true;
        assert(!CS(rtc_request_key)(s, 32, 9));
        assert(!inject_delta && received == base + 1);
        assert(sink(32, &delta) == XIAOTAI_FRAME_AGAIN);
        assert(sink(32, &v) == XIAOTAI_FRAME_OK);
        wait_count(&sent, base + 2);
        assert(!CS(rtc_request_key)(s, 32, 9));
        assert(received == base + 2 && sink(32, &delta) == XIAOTAI_FRAME_OK);
        wait_count(&sent, base + 3);
        assert(!CS(rtc_request_key)(s, 32, 9));
        assert(received == base + 3);
    }
    /* Losing either a P frame or an IDR at send time breaks the chain. */
    for (unsigned i = 0; i < 2; ++i) {
        video_error = i ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_BUSY;
        assert(sink(32, i ? &v : &delta) == XIAOTAI_FRAME_OK);
        for (int k = 0; k < 500 && video_error; ++k) xiaotai_delay_ms(1);
        assert(!video_error && !CS(rtc_request_key)(s, 32, 9));
        assert(sink(32, &delta) == XIAOTAI_FRAME_AGAIN);
        xiaotai_media_frame_t bare = {XIAOTAI_FRAME_H264, idr + 10, sizeof idr - 10, 123, true};
        assert(sink(32, &bare) == XIAOTAI_FRAME_INVALID);
        assert(sink(32, &delta) == XIAOTAI_FRAME_AGAIN);
        assert(sink(32, &v) == XIAOTAI_FRAME_OK);
        wait_count(&sent, 8 + 2 * i);
        assert(!CS(rtc_request_key)(s, 32, 9));
        assert(sink(32, &delta) == XIAOTAI_FRAME_OK);
        wait_count(&sent, 9 + 2 * i);
        assert(!CS(rtc_request_key)(s, 32, 9));
    }
    /* Local send budget full. Media consumes AGAIN and requests a new IDR.
     * Advance the two frame endpoints together, independent of host timing. */
    static uint8_t large[24U * 1024U];
    memcpy(large, idr, sizeof idr);
    v.data = large;
    v.size = sizeof large;
    frame_us = 1000;
    frame_producer = true;
    const unsigned pauses[] = {100, 200, 400, 500, 500};
    unsigned delivered = sent;
    for (unsigned i = 0; i < sizeof pauses / sizeof pauses[0]; ++i) {
        video_error = XIAOTAI_ERR_BUSY;
        ASSERT_VOIP(sink(32, i ? &v : &delta) == XIAOTAI_FRAME_OK);
        for (int k = 0; k < 500 && video_error; ++k) xiaotai_delay_ms(1);
        ASSERT_VOIP(!video_error && !CS(rtc_request_key)(s, 32, 9));
        ASSERT_VOIP(sink(32, &delta) == XIAOTAI_FRAME_AGAIN);
        frame_us += pauses[i] * 1000U - 1U;
        ASSERT_VOIP(sink(32, &v) == XIAOTAI_FRAME_AGAIN);
        ASSERT_VOIP(sink(32, &voice_frame) == XIAOTAI_FRAME_OK);
        wait_count(&sent, ++delivered);
        ++frame_us;
    }
    ASSERT_VOIP(sink(32, &v) == XIAOTAI_FRAME_OK);
    wait_count(&sent, ++delivered);
    ASSERT_VOIP(!CS(rtc_request_key)(s, 32, 9));
    ASSERT_VOIP(sink(32, &delta) == XIAOTAI_FRAME_OK);
    wait_count(&sent, ++delivered);
    ASSERT_VOIP(!CS(rtc_request_key)(s, 32, 9) && sent == delivered && keys == 1);
    check_tx_window(s, sink, &v, &delta, &delivered);
    /* End this session with one unsummarized H.264 rejection. */
    xiaotai_media_frame_t invalid = v;
    invalid.size = 3;
    assert(sink(32, &invalid) == XIAOTAI_FRAME_INVALID);
    video_tick(s, 32, 6000100);
    lose_key = true;
    assert(!CS(rtc_request_key)(s, 32, 9));
    expect(32, RTC(ENDED));
    assert(last.result == XIAOTAI_FAIL && !lose_key);
    permit_stop = true;
    expect(32, RTC(CLOSED));
    idle(s, 32);
    assert(sink(32, &a) == XIAOTAI_FRAME_INACTIVE);
    assert(!CS(ai_access)(s, &access));
    assert(!CS(rtc_start)(s, RTC(DIAL), 33));
    expect(33, RTC(READY));
    assert(!CS(rtc_connect)(s, 33, access.ref));
    expect(33, RTC(CONNECTED));
    assert(!xiaotai_cloud_media_bridge_bind(s, 33, &opt, &sink));
    assert(sink(32, &a) == XIAOTAI_FRAME_INACTIVE);
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    assert(sink(33, &invalid) == XIAOTAI_FRAME_INVALID);
    video_tick(s, 33, 6000100);
    video_tick(s, 33, 8000100);
    assert(!fflush(stderr) && dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    char line[512];
    unsigned reports = 0;
    while (fgets(line, sizeof line, log)) {
        if (!strstr(line, "uplink_h264:")) continue;
        assert(strstr(line, "tx_fps=0.0 bitrate_kbps=0 frames=0 bytes=0 drop=1 drop_again=0 drop_invalid=1 "));
        ++reports;
    }
    fclose(log);
    assert(reports == 1);
    frame_producer = false;
    frame_us = 0;
    hold_send = fail_send = true;
    assert(sink(33, &a) == XIAOTAI_FRAME_OK);
    assert(xiaotai_signal_take(&dialing, 3000));
    for (unsigned slot = 0; slot < 8U; ++slot)
        assert(sink(33, &a) == XIAOTAI_FRAME_OK);
    assert(sink(33, &a) == XIAOTAI_FRAME_AGAIN);
    assert(sink(33, &v) == XIAOTAI_FRAME_OK);
    assert(sink(33, &v) == XIAOTAI_FRAME_AGAIN);
    expire_wait = true;
    assert(CS(rtc_send_command)(s, 33, UINT32_MAX, NULL, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(!expire_wait && calls_to_backend == 2);
    assert(CS(rtc_start)(s, RTC(IDLE), 33) == XIAOTAI_ERR_BUSY);
    assert(sink(33, &a) == XIAOTAI_FRAME_INACTIVE);
    xiaotai_signal_give(&resume);
    expect(33, RTC(ENDED));
    assert(last.result == XIAOTAI_FAIL);
    expect(33, RTC(CLOSED));
    assert(last.state == RTC(CLOSED) && calls_to_backend == 2);
    idle(s, 33);
    fail_send = hold_send = false;

    for (unsigned gen = 34; gen <= 35; gen++) {
        broken_batch = gen - 33;
        assert(!CS(ai_access)(s, &access));
        assert(!CS(rtc_start)(s, RTC(DIAL), gen));
        expect(gen, RTC(READY));
        assert(!CS(rtc_connect)(s, gen, access.ref));
        expect(gen, RTC(CONNECTED));
        expect(gen, RTC(ENDED));
        assert(last.result == XIAOTAI_FAIL);
        expect(gen, RTC(CLOSED));
        idle(s, gen);
    }
    broken_batch = 0;
    assert(!CS(ai_access)(s, &access));
    assert(!CS(rtc_start)(s, RTC(DIAL), 36));
    expect(36, RTC(READY));
    assert(!CS(rtc_connect)(s, 36, access.ref));
    expect(36, RTC(CONNECTED));
    assert(!xiaotai_signal_init(&command_started));
    hold_command = true;
    expire_executing = true;
    assert(CS(rtc_send_command)(s, 36, UINT32_MAX, data, 2048) == XIAOTAI_ERR_TIMEOUT);
    expire_executing = false;
    data[2047] = 0; /* backend must retain its own copy */
    assert(calls_to_backend == 3 && CS(rtc_request_key)(s, 36, 9) == XIAOTAI_ERR_BUSY);
    assert(CS(rtc_start)(s, RTC(IDLE), 36) == XIAOTAI_ERR_BUSY);
    xiaotai_signal_give(&resume);
    expect(36, RTC(ENDED));
    expect(36, RTC(CLOSED));
    idle(s, 36);
    hold_command = false;
    xiaotai_signal_deinit(&command_started);
    broken_batch = 3;
    assert(!CS(ai_access)(s, &access));
    assert(!CS(rtc_start)(s, RTC(DIAL), 37));
    expect(37, RTC(READY));
    assert(!CS(rtc_connect)(s, 37, access.ref));
    expect(37, RTC(CONNECTED));
    expect(37, RTC(ENDED));
    assert(keys == 2 && last.result == XIAOTAI_OK);
    expect(37, RTC(CLOSED));
    idle(s, 37);
    broken_batch = 0;

    opt.downlink = bind_down;
    for (unsigned gen = 38; gen <= 39; ++gen) {
        assert(!CS(ai_access)(s, &access));
        assert(!CS(rtc_start)(s, RTC(DIAL), gen));
        expect(gen, RTC(READY));
        assert(!CS(rtc_connect)(s, gen, access.ref));
        expect(gen, RTC(CONNECTED));
        pause_bind = gen == 38;
        xiaotai_err_t result = xiaotai_cloud_media_bridge_bind(s, gen, &opt, &sink);
        if (gen == 38) {
            assert(!pause_bind && result == XIAOTAI_ERR_BUSY && !sink);
            assert(bind_frames == 0);
        } else {
            assert(result == XIAOTAI_OK && sink);
            deliver_and_end();
            assert(bind_frames == 1 && sink(gen, &a) == XIAOTAI_FRAME_INACTIVE);
        }
        expect(gen, RTC(ENDED));
        expect(gen, RTC(CLOSED));
        idle(s, gen);
    }
    expected_id = NULL;
}

static void send_end_cases(Session *s)
{
    static const SendEnd cases[] = {
        {false, XIAOTAI_FAIL, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, NEXT_POLL, true},
        {true, XIAOTAI_ERR_INVALID_STATE, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, LATER_POLL, true},
        {false, XIAOTAI_FAIL, PEER_CLOSED, XIAOTAI_RTC_END_NONE, INLINE_END, false},
        {false, XIAOTAI_FAIL, PEER_CLOSED, XIAOTAI_RTC_END_FAILED, NEXT_POLL, false},
        {true, XIAOTAI_ERR_INVALID_STATE, PEER_CLOSED, XIAOTAI_RTC_END_TIMEOUT, INLINE_END, false},
        {false, XIAOTAI_FAIL, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, FOREIGN_END, false},
        {false, XIAOTAI_FAIL, LOCAL_ERROR, XIAOTAI_RTC_END_REMOTE, INLINE_END, false},
        {true, XIAOTAI_ERR_INVALID_STATE, LOCAL_ERROR, XIAOTAI_RTC_END_REMOTE, INLINE_END, false},
        {false, XIAOTAI_ERR_NO_MEM, 0, XIAOTAI_RTC_END_REMOTE, INLINE_END, false},
        {false, XIAOTAI_ERR_INVALID_ARG, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, INLINE_END, false},
        {true, XIAOTAI_ERR_INVALID_STATE, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, PRIOR_SEND, false},
        {true, XIAOTAI_ERR_INVALID_STATE, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, PRIOR_KEY, false},
        {false, XIAOTAI_FAIL, PEER_CLOSED, XIAOTAI_RTC_END_REMOTE, INLINE_END, true},
    };
    const uint8_t jpeg[] = {0xff, 0xd8, 1, 0xff, 0xd9};
    const xiaotai_media_frame_t video = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 123, true};
    const xiaotai_cloud_media_bridge_options opt = {3, 9, down};
    permit_stop = true;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const uint64_t gen = 100 + i;
        send_end = &cases[i];
        Access access;
        xiaotai_frame_sink_t sink;
        assert(!CS(call_info)(s, "peer", "abc", &access));
        assert(!CS(rtc_start)(s, RTC(DIAL), gen));
        expect(gen, RTC(READY));
        assert(!CS(rtc_connect)(s, gen, access.ref));
        expect(gen, RTC(CONNECTED));
        assert(!xiaotai_cloud_media_bridge_bind(s, gen, &opt, &sink));
        assert(sink(gen, cases[i].video ? &video : &voice_frame) == XIAOTAI_FRAME_OK);
        expect(gen, RTC(ENDED));
        assert(detail_reason == (cases[i].remote ? RTC(END_REMOTE) : RTC(END_FAILED)));
        assert(last.result == (cases[i].remote ? XIAOTAI_OK : XIAOTAI_FAIL));
        expect(gen, RTC(CLOSED));
        idle(s, gen);
    }
    send_end = NULL;
}

void cloud_extension_test(const char *only)
{
    static const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    static const xiaotai_module_t *const modules[] = {&module};
    static const xiaotai_framework_config_t framework = {
        .modules = modules, .module_count = 1, .restart = restart};
    assert(!xiaotai_signal_init(&delivered) && !xiaotai_signal_init(&stopped) &&
           !xiaotai_signal_init(&frame));
    assert(!xiaotai_signal_init(&changed));
    caller = pthread_self();
    assert(!xiaotai_signal_init(&dialing) && !xiaotai_signal_init(&resume) && !xiaotai_signal_init(&tick));
    assert(!xiaotai_framework_start(&framework));
    xiaotai_http_host_set_responder(http, NULL, true);
    CS(session_options)
    options = {.override_base = "http://base.test", .bind_budget_ms = 500, .cleanup_margin_ms = 50};
    CS(login_fields) login = {.identity = {"fixture", "key"}, .fingerprint = "other"};
    Session *s, *other;
    if (only && !strcmp(only, "send_end")) {
        assert(!CS(session_create)(&options, &s) && !CS(session_login)(s, &login, 500));
        send_end_cases(s);
        assert(!CS(session_destroy)(&s));
        xiaotai_framework_reset();
        return;
    }
    if (only && !strcmp(only, "quarantine")) {
        /* The thread-specific destructor fences the owner's final access.
         * This process deliberately ends with its second run quarantined. */
        quarantine = true;
        assert(!pthread_key_create(&owner_exit, owner_fence));
        assert(!CS(session_create)(&options, &s) && !CS(session_login)(s, &login, 500));
        for (unsigned gen = 1; gen <= 2; ++gen) {
            assert(!CS(rtc_start)(s, RTC(LISTEN), gen));
            expect(gen, RTC(ENDED));
            assert(last.result == XIAOTAI_ERR_TIMEOUT && xiaotai_signal_take(&stopped, 3000));
            if (gen == 1) {
                expect(gen, RTC(CLOSED)); /* ordinary SDK timeout */
                idle(s, gen);
            }
        }
        assert(!pthread_key_delete(owner_exit));
        assert(CS(rtc_start)(s, RTC(IDLE), 2) == XIAOTAI_ERR_BUSY);
        assert(CS(rtc_start)(s, RTC(LISTEN), 3) == XIAOTAI_ERR_BUSY);
        assert(CS(session_destroy)(&s) == XIAOTAI_ERR_BUSY && s);
        cfg.wake(cfg.wake_ctx); /* producer resumes after owner exit */
        assert(cfg.video_pool.storage);
        cfg.video_pool.storage[0] = 1;
        assert(outstanding_after_events() > 0 && published == 3 && !releases);
        xiaotai_framework_reset();
        return;
    }
    assert(!CS(session_create)(&options, &s) && !CS(session_create)(&options, &other));
    Access stale, current, foreign;
    assert(CS(ai_access)(s, &current) == XIAOTAI_ERR_INVALID_STATE && !current.ref.opaque[0]);
    CS(login_fields) another = {.identity = {"other", "different"}, .fingerprint = "unrelated"};
    assert(!CS(session_login)(s, &another, 500) && !CS(session_login)(other, &another, 500));
    CS(contact) items[2];
    CS(contact_stats) stats;
    response =
        "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"voip\",\"device_id\":\"a\",\"name\":\"A\"},"
        "{\"type\":\"device\",\"device_id\":\"a\",\"number\":\"+123\",\"remark\":\"B\",\"online\":true},"
        "{\"type\":\"device\",\"device_id\":\"a\"},null,{\"type\":\"device\",\"device_id\":\"b\"}]}}";
    assert(!CS(contacts)(s, items, 2, &stats));
    assert(!strcmp(stats.first_wechat.wx_user_openid, "a"));
    CS(voip_contact) peer = stats.first_wechat;
    assert(CS(match_peer)(&peer, "a").matches && CS(match_peer)(&peer, NULL).routable);
    assert(!CS(match_peer)(&peer, "A").matches && !CS(match_peer)(&peer, "").matches);
    assert(!CS(match_peer)(NULL, "a").routable);
    assert(!CS(match_peer)(&(CS(voip_contact)){0}, NULL).routable);
    assert(CS(match_peer)(&peer, "other").routable && !CS(match_peer)(&peer, "other").matches);
    assert(!CS(match_peer)(&peer, peer.name).matches && CS(match_peer)(&peer, peer.name).routable);
    peer.wx_model_id[0] = (char)0xff;
    assert(!CS(match_peer)(&peer, "a").matches && !CS(match_peer)(&peer, NULL).routable);
    memset(peer.wx_model_id, 'x', sizeof peer.wx_model_id);
    assert(!CS(match_peer)(&peer, "a").matches && !CS(match_peer)(&peer, NULL).routable);
    assert(stats.has_first_wechat && !strcmp(stats.first_wechat.name, "A"));
    assert(stats.count == 2 && stats.devices == 2 && stats.wechat == 1 && stats.dropped == 1 &&
           stats.skipped == 2);
    assert(!strcmp(items[0].name, "A") && !items[0].online_known && items[1].online && items[1].online_known);
    assert(!strcmp(items[1].number, "+123") && !strcmp(items[1].name, "B"));
    response = "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"device\",\"device_id\":\"a\"},"
               "{\"type\":\"voip\",\"device_id\":\"b\",\"wx_app_id\":\"app\",\"wx_model_id\":\"m\","
               "\"wx_user_openid\":\"u\",\"name\":\"B\"}]}}";
    assert(!CS(contacts)(s, items, 1, &stats) && stats.has_first_wechat && stats.dropped == 1);
    assert(!strcmp(stats.first_wechat.wx_user_openid, "u") && !strcmp(stats.first_wechat.wx_model_id, "m") &&
           !strcmp(stats.first_wechat.wx_app_id, "app") && !strcmp(stats.first_wechat.name, "B"));
    for (int i = 0; i < 2; ++i) {
        response = i ? "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"voip\",\"device_id\":\"a\",\"wx_user_openid\":null}]}}"
                     : "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"voip\",\"device_id\":\"a\",\"wx_user_openid\":\"\"}]}}";
        assert(!CS(contacts)(s, items, 2, &stats) && !strcmp(stats.first_wechat.wx_user_openid, "a"));
    }
    response = "{}";
    assert(CS(contacts)(s, items, 2, &stats) == XIAOTAI_ERR_INVALID_RESPONSE && !stats.count &&
           !items[1].name[0]);
    assert(CS(contacts)(s, items, 0, &stats) == XIAOTAI_ERR_INVALID_SIZE);
    response = "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"unknown\"},{\"type\":\"device\",\"device_"
               "id\":\"a\",\"number\":\"+\"},"
               "{\"type\":\"device\",\"device_id\":\"b\",\"name\":"
               "\"12345678901234567890123456789012345678901234567890123456789012云\"}]}}";
    assert(!CS(contacts)(s, items, 2, &stats) && stats.count == 1 && stats.skipped == 2);
    assert(strlen(items[0].name) == 62 && !items[1].id[0]);
    assert(CS(contacts)(s, items, 257, &stats) == XIAOTAI_ERR_INVALID_SIZE && items[0].id[0]);
    response = NULL;
    assert(!CS(ai_access)(other, &foreign) && !CS(ai_access)(s, &stale));
    assert(!CS(session_login)(s, &login, 500) && !CS(ai_access)(s, &current));
    char role[65] = "x";
    assert(!CS(ai_role_id)(s, current.ref, role, 1) && !role[0]);
    assert(CS(ai_role_id)(s, stale.ref, role, sizeof role) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(ai_role_id)(s, foreign.ref, role, sizeof role) == XIAOTAI_ERR_INVALID_STATE);
    Access replaced = current;
    assert(!CS(ai_access)(s, &current) && !current.heartbeat_s);
    response = "{}";
    Access invalid = current;
    assert(CS(ai_access)(s, &invalid) == XIAOTAI_ERR_INVALID_RESPONSE && !invalid.ref.opaque[0]);
    response = NULL;
    assert(!CS(rtc_start)(s, RTC(DIAL), 1));
    expect(1, RTC(READY));
    assert(CS(rtc_connect)(s, 1, foreign.ref) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_connect)(s, 1, stale.ref) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_start)(other, RTC(LISTEN), 2) == XIAOTAI_ERR_BUSY);
    assert(CS(rtc_start)(s, RTC(IDLE), 2) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(session_login)(s, &login, 500) == XIAOTAI_ERR_BUSY);
    assert(CS(rtc_connect)(s, 2, current.ref) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_connect)(s, 1, replaced.ref) == XIAOTAI_ERR_INVALID_STATE);
    hold_dial = true;
    assert(!CS(rtc_connect)(s, 1, current.ref));
    assert(xiaotai_signal_take(&dialing, 3000));
    assert(CS(rtc_connect)(s, 1, current.ref) == XIAOTAI_ERR_BUSY);
    Access pinned = current;
    assert(!CS(call_info)(s, "peer", "abc", &current));
    hold_dial = false;
    xiaotai_signal_give(&resume);
    expect(1, RTC(CONNECTED));
    assert(CS(rtc_connect)(s, 1, current.ref) == XIAOTAI_ERR_INVALID_STATE);
    finish(s, 1);
    assert(CS(rtc_start)(s, RTC(DIAL), 1) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(rtc_start)(s, RTC(DIAL), 2));
    expect(2, RTC(READY));
    assert(CS(rtc_connect)(s, 2, pinned.ref) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(rtc_connect)(s, 2, current.ref));
    expect(2, RTC(CONNECTED));
    CS(rtc_request) confirm = {.generation = 2, .action = RTC(CONFIRM_CALL)};
    assert(CS(rtc_send)(s, &confirm) == XIAOTAI_ERR_INVALID_ARG);
    memset(confirm.room_id, 'a', sizeof confirm.room_id);
    assert(CS(rtc_send)(s, &confirm) == XIAOTAI_ERR_INVALID_SIZE);
    strcpy(confirm.room_id, "other");
    assert(CS(rtc_send)(s, &confirm) == XIAOTAI_ERR_INVALID_STATE);
    strcpy(confirm.room_id, "abc");
    assert(!CS(rtc_send)(s, &confirm));
    wait_count(&signal_count, 1);
    assert(domain_event.kind == RTC(CALL_CONFIRMED) && !strcmp(domain_event.room_id, "abc"));
    wait_count(&call_commands, 1);
    call_push("{\"room_id\":\"wrong\"}");
    assert(signal_count == 2 && domain_event.generation == 2 && domain_event.kind == RTC(CALL_CONFIRMED) &&
           domain_event.result == XIAOTAI_ERR_INVALID_RESPONSE);
    confirm = (CS(rtc_request)){.generation = 2, .action = RTC(PULL_VIDEO)};
    assert(CS(rtc_send)(s, &confirm) == XIAOTAI_ERR_INVALID_STATE);
    finish(s, 2);
    CS(link)
    l = {.room = {.id = "abc", .assigned = true, .version = 1},
         .session_id = "0123456789abcdef0123456789abcdef"};
    assert(!CS(room_connect)(s, &l, &current));
    assert(CS(ai_role_id)(s, current.ref, role, sizeof role) == XIAOTAI_ERR_INVALID_STATE);
    const int64_t before_room = outstanding_after_events();
    assert(!CS(rtc_start)(s, RTC(DIAL), 3));
    expect(3, RTC(READY));
    cloud_test_mem_audit_t pre_connect, connected, joined;
    cloud_test_mem_audit_snapshot(&pre_connect);
    assert(!CS(rtc_connect)(s, 3, current.ref));
    cloud_test_mem_audit_snapshot(&connected);
    assert(connected.bulk_bytes - pre_connect.bulk_bytes <= 8192U);
    expect(3, RTC(CONNECTED));
    const int64_t empty_room = outstanding_after_events();
    assert(!CS(room_rtc_join)(s, 3));
    cloud_test_mem_audit_snapshot(&joined);
    assert(joined.bulk_bytes - connected.bulk_bytes <= 8192U);
    CS(room_member) one, two;
    assert(!CS(room_member_read)(s, 3, 0, 0, &one) && one.speaking && one.count == 2);
    assert(!CS(room_member_read)(s, 3, one.revision, 1, &two) && two.speaking);
    assert(!CS(room_rtc_mic)(s, 3, true));
    assert(CS(room_member_read)(s, 3, one.revision, 0, &two) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(room_member_read)(s, 3, 0, 0, &one) && !one.speaking);
    assert(!CS(room_member_read)(s, 3, one.revision, 1, &two) && two.speaking);
    assert(CS(room_member_read)(s, 3, one.revision, 2, &two) == XIAOTAI_ERR_NOT_FOUND);
    assert(CS(room_member_read)(s, 2, 0, 0, &two) == XIAOTAI_ERR_INVALID_STATE);
    room_roster_cases(s, one.revision);
    assert(outstanding_after_events() == empty_room);
    room_push("{\"method\":\"participant_joined\",\"params\":{\"participant_id\":\"last\"}}");
    assert(!CS(room_member_read)(s, 3, 0, 0, &one) && one.count == 1 && !strcmp(one.name, "last"));
    assert(!CS(room_rtc_leave)(s, 3));
    assert(CS(room_member_read)(s, 3, 0, 0, &two) == XIAOTAI_ERR_INVALID_STATE);
    finish(s, 3);
    assert(outstanding_after_events() == before_room);
    assert(services == 2 && devices == 1);
    assert(!CS(rtc_start)(other, RTC(LISTEN), 4));
    expect(4, RTC(READY));
    assert(cfg.accept_inbound);
    assert(CS(rtc_connect)(other, 4, foreign.ref) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_start)(other, RTC(LISTEN), 4) == XIAOTAI_ERR_BUSY);
    listening = true;
    cfg.wake(cfg.wake_ctx);
    expect(4, RTC(CONNECTED));
    const unsigned confirmations = signal_count;
    call_push("{");
    call_push("{}");
    call_push("{\"room_id\":\"\"}");
    call_push("{\"room_id\":123}");
    assert(signal_count == confirmations);
    call_push("{\"room_id\":\"caller-room\"}");
    assert(signal_count == confirmations + 1 && domain_event.generation == 4 &&
           domain_event.kind == RTC(CALL_CONFIRMED) && domain_event.result == XIAOTAI_OK &&
           !strcmp(domain_event.room_id, "caller-room"));
    /* Duplicate inbound connection while RTC(LISTEN) already holds conn=8:
     * MUST NOT be silently dropped; must explicitly disconnect conn=9 outside poll
     * without disturbing the active conn=8, and subsequent callbacks for conn=9
     * (on_subscription, on_frame, on_ended) must NOT prematurely end conn=8! */
    const unsigned disconnects_before_dup = disconnects;
    atomic_store(&last_disconnected_conn, 0U);
    duplicate_inbound = true;
    cfg.wake(cfg.wake_ctx);
    for (unsigned wait = 0; wait < 200U && disconnects == disconnects_before_dup; ++wait)
        xiaotai_delay_ms(5U);
    assert(disconnects == disconnects_before_dup + 1U);
    assert(atomic_load(&last_disconnected_conn) == 9U);
    rejected_callbacks = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
    xiaotai_delay_ms(20U);
    assert(atomic_load(&published) == consumed);
    /* Same-batch on_inbound(extra) + on_closed(extra): closed() must remove extra from
     * reject_conns so disconnect() is NEVER called on an already-closed handle (rtc_backend.h),
     * and active conn=8 stays unaffected. */
    const unsigned disconnects_before_closed = disconnects;
    atomic_store(&last_disconnected_conn, 0U);
    duplicate_inbound_then_closed = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
    poll_barrier = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
    assert(disconnects == disconnects_before_closed);
    assert(atomic_load(&last_disconnected_conn) == 0U);
    assert(atomic_load(&published) == consumed);
    /* Same-batch handle reuse: on_inbound(11) -> on_closed(11) -> on_inbound(11) must call
     * disconnect(11) EXACTLY once after poll() returns, without double-disconnect or miss. */
    const unsigned disconnects_before_reuse = disconnects;
    atomic_store(&last_disconnected_conn, 0U);
    duplicate_inbound_reuse = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
    poll_barrier = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
    assert(disconnects == disconnects_before_reuse + 1U);
    assert(atomic_load(&last_disconnected_conn) == 11U);
    assert(atomic_load(&published) == consumed);
    assert(CS(session_destroy)(&other) == XIAOTAI_ERR_BUSY && other);
    assert(xiaotai_signal_take(&stopped, 3000));
    expect(4, RTC(ENDED));
    permit_stop = true;
    expect(4, RTC(CLOSED));
    while (CS(session_destroy)(&other) == XIAOTAI_ERR_BUSY)
        xiaotai_delay_ms(1);
    assert(!other);
    fail_event = true;
    permit_stop = false;
    assert(!CS(rtc_start)(s, RTC(DIAL), 5));
    assert(xiaotai_signal_take(&stopped, 3000));
    expect(5, RTC(ENDED));
    assert(detail_reason == RTC(END_FAILED));
    assert(last.result == XIAOTAI_ERR_NO_MEM);
    permit_stop = true;
    expect(5, RTC(CLOSED));
    idle(s, 5);
    permit_stop = false;
    assert(starts == 5 && releases == 5);
    assert(!CS(ai_access)(s, &current));
    assert(!CS(rtc_start)(s, RTC(DIAL), 6));
    expect(6, RTC(READY));
    late = hold_dial = true;
    assert(!CS(rtc_connect)(s, 6, current.ref));
    assert(xiaotai_signal_take(&dialing, 3000));
    assert(CS(rtc_start)(s, RTC(IDLE), 6) == XIAOTAI_ERR_BUSY);
    hold_dial = false;
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&stopped, 3000));
    expect(6, RTC(ENDED));
    permit_stop = true;
    expect(6, RTC(CLOSED));
    idle(s, 6);
    assert(!late && releases == 6);
    assert(!CS(ai_access)(s, &current));
    assert(!CS(rtc_start)(s, RTC(DIAL), 7));
    expect(7, RTC(READY));
    assert(!CS(rtc_connect)(s, 7, current.ref));
    expect(7, RTC(CONNECTED));
    natural = true;
    expect(7, RTC(ENDED));
    assert(detail_reason == RTC(END_REMOTE));
    assert(xiaotai_signal_take(&stopped, 3000));
    assert(!last.result);
    expect(7, RTC(CLOSED));
    idle(s, 7);
    failed_start = true;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 8));
    expect(8, RTC(ENDED));
    assert(detail_reason == RTC(END_FAILED));
    assert(last.result == XIAOTAI_ERR_NO_MEM);
    expect(8, RTC(CLOSED));
    idle(s, 8);
    assert(starts == 8 && releases == 7);
    failed_start = false;
    permit_stop = false;
    assert(!CS(session_create)(&options, &other));
    assert(!CS(session_login)(other, &login, 500));
    assert(!CS(ai_access)(other, &current));
    assert(!CS(rtc_start)(other, RTC(DIAL), 9));
    expect(9, RTC(READY));
    hold_dial = true;
    assert(!CS(rtc_connect)(other, 9, current.ref));
    assert(xiaotai_signal_take(&dialing, 3000));
    assert(CS(session_destroy)(&other) == XIAOTAI_ERR_BUSY && other);
    assert(releases == 7);
    hold_dial = false;
    xiaotai_signal_give(&resume);
    expect(9, RTC(ENDED));
    assert(xiaotai_signal_take(&stopped, 3000));
    assert(CS(session_destroy)(&other) == XIAOTAI_ERR_BUSY && releases == 7);
    permit_stop = true;
    expect(9, RTC(CLOSED));
    while (CS(session_destroy)(&other) == XIAOTAI_ERR_BUSY)
        xiaotai_delay_ms(1);
    assert(!other && releases == 8);
    expire_start = reject_stop = inline_stop = true;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 10));
    expect(10, RTC(ENDED));
    assert(last.result == XIAOTAI_ERR_TIMEOUT);
    expect(10, RTC(CLOSED));
    idle(s, 10);
    assert(!reject_stop && !inline_stop && releases == 9);
    assert(!only || !strcmp(only, "pin") || !strcmp(only, "late_start") ||
           !strcmp(only, "late_dial") || !strcmp(only, "large") ||
           !strcmp(only, "stop_start") || !strcmp(only, "stop_dial"));
    if (!only || !strcmp(only, "pin")) {
        assert(!CS(rtc_start)(s, RTC(LISTEN), 11));
        expect(11, RTC(READY));
        pin = true;
        expect(11, RTC(ENDED));
        expect(11, RTC(CLOSED));
        idle(s, 11);
        assert(!pin && releases == 10);
    }
    if (!only || !strcmp(only, "late_start"))
        deadline_case(s, 12, false, 16000000, false);
    if (!only || !strcmp(only, "late_dial"))
        deadline_case(s, 13, true, 16000000, false);
    if (!only || !strcmp(only, "large"))
        large_book(s);
    if (!only) {
        options.http_ms = 500;
        assert(!CS(session_create)(&options, &other) && !CS(session_login)(other, &login, 500));
        deadline_case(other, 14, false, 500000, true);
        deadline_case(other, 15, true, 500000, true);
        assert(!CS(session_destroy)(&other));
        closed_lost = inline_stop = true;
        assert(!CS(rtc_start)(s, RTC(LISTEN), 16));
        expect(16, RTC(READY));
        idle(s, 16);
        expect(16, RTC(ENDED));
        assert(!closed_lost && releases == 15);

        /* Both callbacks arrive a microsecond early. The same poll returns
         * after the cutoff and the owner remains live past both deadlines. */
        inline_result = false;
        slow_poll_tail = true;
        start_delay = dial_delay = 14999999;
        assert(!CS(rtc_start)(s, RTC(DIAL), 17));
        expect(17, RTC(READY));
        assert(!CS(ai_access)(s, &current) && !CS(rtc_connect)(s, 17, current.ref));
        expect(17, RTC(CONNECTED));
        pin = true;
        expect(17, RTC(ENDED));
        expect(17, RTC(CLOSED));
        idle(s, 17);
        assert(!pin && releases == 16);
        slow_poll_tail = false;
        dial_delay = 0;
    }
    if (!only || !strcmp(only, "stop_start"))
        stopped_batch(s, 18, false, NO_RESULT, 15000000, XIAOTAI_ERR_TIMEOUT);
    if (!only || !strcmp(only, "stop_dial"))
        verify_dial_log(s, false);
    if (!only) {
        stopped_batch(s, 20, false, SUCCESS, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 21, true, SUCCESS, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 22, false, NO_RESULT, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 23, true, NO_RESULT, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 24, true, CANCEL, 16000000, XIAOTAI_OK);
    }
    if (!only)
        login_cases(s, &options, &login);
    if (!only)
        bridge_cases(s);
    online_client = NULL;
    CS(online_stats) snapshot;
    assert(!CS(online_start)(s, 500));
    assert(online_client); /* MQTT still uses sn_fixture. */
    assert(!CS(online_snapshot)(s, &snapshot) && snapshot.connected && snapshot.online == 1);
    assert(!xiaotai_mqtt_host_message(online_client, "device/sn_fixture/cmd", "{}", 2, 1, 5, false, false, NULL, 0));
    assert(xiaotai_signal_take(&frame, 3000));
    signal_cases(s, &options, &login, !only);
    if (!only) {
        expected_id = "rtc-only";
        Access access;
        uint8_t data[160] = {42};
        xiaotai_media_frame_t audio = {XIAOTAI_FRAME_PCMA, data, sizeof data, 123, false};
        xiaotai_cloud_media_bridge_options opt = {3, 9, down};
        xiaotai_frame_sink_t sink;
        assert(!CS(ai_access)(s, &access));
        assert(!CS(rtc_start)(s, RTC(DIAL), 42));
        expect(42, RTC(READY));
        assert(!CS(rtc_connect)(s, 42, access.ref));
        expect(42, RTC(CONNECTED));
        assert(!xiaotai_cloud_media_bridge_bind(s, 42, &opt, &sink));
        permit_stop = fatal_send = true;
        assert(sink(42, &audio) == XIAOTAI_FRAME_OK);
        expect(42, RTC(ENDED));
        assert(last.result == XIAOTAI_FAIL && !fatal_send);
        expect(42, RTC(CLOSED));
        idle(s, 42);

        /* Non-transient video errors must end and drain just like audio. */
        const int fatal_video[] = {XIAOTAI_FAIL, XIAOTAI_ERR_NO_MEM, XIAOTAI_ERR_INVALID_ARG};
        uint8_t jpeg[] = {0xff, 0xd8, 1, 0xff, 0xd9};
        xiaotai_media_frame_t picture = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 123, true};
        for (unsigned i = 0; i < sizeof fatal_video / sizeof fatal_video[0]; ++i) {
            uint64_t gen = 43 + i;
            assert(!CS(ai_access)(s, &access));
            assert(!CS(rtc_start)(s, RTC(DIAL), gen));
            expect(gen, RTC(READY));
            assert(!CS(rtc_connect)(s, gen, access.ref));
            expect(gen, RTC(CONNECTED));
            assert(!xiaotai_cloud_media_bridge_bind(s, gen, &opt, &sink));
            video_error = fatal_video[i];
            assert(sink(gen, &picture) == XIAOTAI_FRAME_OK);
            expect(gen, RTC(ENDED));
            assert(last.result == XIAOTAI_FAIL && !video_error);
            expect(gen, RTC(CLOSED));
            idle(s, gen);
            assert(sink(gen, &audio) == XIAOTAI_FRAME_INACTIVE);
        }
        expected_id = NULL;
        permit_stop = false;
    }
    uint64_t before, after;
    assert(!CS(online_generation)(s, &before));
    heartbeat(s, 1);
    unsigned arrivals = wx_count;
    CS(voip_contact) retry = {.wx_user_openid = "fallback"};
    response = "{\"code\":200,\"data\":{}}";
    assert(!CS(voip_call)(s, &retry, 0, 50));
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
            "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"new\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++arrivals);
    CS(reject_request) outgoing = {wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY};
    assert(CS(reject_invitation)(s, &outgoing) == XIAOTAI_ERR_INVALID_STATE);
    assert(wx.attempt == 50);
    if (!only) {
        /* A transport connection alone is not a confirmed WeChat call. */
        expected_id = "rtc-only";
        xiaotai_frame_sink_t sink;
        xiaotai_cloud_media_bridge_options bridge = {.audio_stream = 3};
        assert(!CS(voip_access)(s, wx.ref, &current));
        assert(!CS(rtc_start)(s, RTC(DIAL), 46));
        expect(46, RTC(READY));
        assert(!CS(rtc_connect)(s, 46, current.ref));
        expect(46, RTC(CONNECTED));
        assert(!xiaotai_cloud_media_bridge_bind(s, 46, &bridge, &sink));
        assert(!CS(voip_cancel)(s, 50));
        finish(s, 46);
        assert(hangups == 1);
        expected_id = NULL;
    } else assert(!CS(voip_cancel)(s, 50));
    incoming_bridge_cases(s, &arrivals);
    reject_cases(s, &arrivals);
    response = NULL;
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"offline-A\","
            "\"peer_id\":\"agent\",\"token\":\"secret\"}}");
    wait_count(&wx_count, ++arrivals);
    assert(!xiaotai_mqtt_host_disconnect(online_client));
    assert(!xiaotai_mqtt_host_flush(online_client, 3000));
    assert(!CS(online_snapshot)(s, &snapshot) && !snapshot.connected && snapshot.offline == 1 &&
           snapshot.heartbeats == 1);
    assert(CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED) == XIAOTAI_FAIL);
    reconnected = true;
    xiaotai_mqtt_host_advance_ms(online_client, 30000);
    assert(xiaotai_signal_take(&tick, 3000));
    assert(!CS(online_snapshot)(s, &snapshot) && snapshot.online == 2 && snapshot.heartbeats == 1);
    reconnected = false;
    heartbeat(s, 2);
    assert(!CS(online_generation)(s, &after) && after == before);
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"reconnected-B\","
            "\"peer_id\":\"agent\",\"token\":\"secret\"}}");
    wait_count(&wx_count, ++arrivals);
    CS(voip_ref) b_ref = wx.ref;
    Access incoming_access;
    assert(!CS(voip_access)(s, b_ref, &incoming_access));
    const char second[] = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_room_id\":\"busy-room-C\","
                          "\"peer_id\":\"agent\",\"token\":\"secret\"}}";
    const int64_t primary_only = outstanding_after_events();
    xiaotai_mem_host_fail_nth(1);
    assert(cloud_signal(s, PRESENCE_CMD, second, strlen(second)) == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_mem_host_fail_pending() && outstanding_after_events() == primary_only);
    assert(!CS(voip_access)(s, b_ref, &incoming_access));
    message(online_client, false, second);
    wait_count(&wx_count, ++arrivals);
    assert(outstanding_after_events() == primary_only + 1);
    invite_to_free = s->data->signals.secondary.data;
    assert(invite_to_free && s->data->signals.incoming.data != invite_to_free);
    assert(CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY) == XIAOTAI_ERR_BUSY);
    assert(invite_to_free && outstanding_after_events() == primary_only + 1);
    assert(CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY) == XIAOTAI_FAIL);
    assert(!invite_to_free && outstanding_after_events() == primary_only);
    assert(CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(voip_access)(s, b_ref, &incoming_access));
    assert(!CS(voip_reject)(s, b_ref, XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED));
    assert(!CS(online_stop)(s));
    assert(CS(online_generation)(s, &after) == XIAOTAI_ERR_INVALID_STATE && !after);
    assert(CS(online_snapshot)(s, &snapshot) == XIAOTAI_ERR_INVALID_STATE && !snapshot.online);
    assert(!CS(online_start)(s, 500));
    assert(!CS(online_snapshot)(s, &snapshot) && snapshot.online == 1 && !snapshot.heartbeats);
    assert(!CS(online_generation)(s, &after));
    /* Fill the four target guards, then exercise the conservative overflow
     * guard using a target absent from every slot. */
    response = "{\"code\":200,\"data\":{}}";
    for (unsigned i = 0; i < 5; ++i) {
        CS(voip_contact) target = {0};
        snprintf(target.wx_user_openid, sizeof target.wx_user_openid, "slot-%u", i);
        assert(!CS(voip_call)(s, &target, 0, 51 + i));
        assert(!CS(voip_cancel)(s, 51 + i));
    }
    assert(!CS(voip_call)(s, &retry, 0, 56));
    message(online_client, false, late_ring);
    assert(wx_emitted == arrivals && !CS(voip_cancel)(s, 56));
    /* Cache one second before expiry and replay 100 ms after it. */
    const int64_t guard_us = EXPECT_RING_S * 1000000LL;
    char rejected_delayed[256] = {0};
    for (unsigned attempt = 57; attempt <= 59; ++attempt) {
        /* 57 uses overflow, 58 a target slot, 59 a matching server ID. */
        const bool exact = attempt == 59;
        char delayed[256];
        snprintf(delayed, sizeof delayed,
                 "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                 "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"delayed-%u\",\"call_id\":\"cached-%u\","
                 "\"peer_id\":\"agent\",\"token\":\"access\"}}",
                 attempt, attempt);
        xiaotai_os_host_advance_us(guard_us - 1000000);
        early_ring = online_client;
        cross_deadline = delayed;
        response = exact ? "{\"code\":200,\"data\":{\"call_id\":\"cached-59\"}}" : "{\"code\":200,\"data\":{}}";
        assert(!CS(voip_call)(s, &retry, 0, attempt));
        cross_deadline = NULL;
        early_ring = NULL;
        if (exact) {
            wait_count(&wx_count, ++arrivals);
            assert(wx.attempt == attempt && !CS(voip_access)(s, wx.ref, &incoming_access));
        } else {
            /* MQTT QoS 1 redelivery of the rejected frame and any other
             * uncorrelated frame after the window expires stay blocked. */
            message(online_client, false, delayed);
            char uncached[256];
            snprintf(uncached, sizeof uncached,
                     "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                     "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"after-%u\",\"peer_id\":\"agent\","
                     "\"token\":\"access\"}}",
                     attempt);
            message(online_client, false, uncached);
            if (attempt == 58) strcpy(rejected_delayed, delayed);
        }
        assert(wx_emitted == arrivals);
        assert(!CS(voip_cancel)(s, attempt));
    }
    /* After the guard expires, a rejected ambiguous ring stays blocked by
     * the ring buffer while a normal unambiguous call still binds by target. */
    response = "{\"code\":200,\"data\":{}}";
    assert(!CS(voip_call)(s, &retry, 0, 60));
    message(online_client, false, rejected_delayed);
    assert(wx_emitted == arrivals);
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
            "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"normal-60\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++arrivals);
    assert(wx.attempt == 60 && !CS(voip_access)(s, wx.ref, &incoming_access) && !CS(voip_cancel)(s, 60));
    /* Strict call B caches stale A (both with and without wx_from). When B's
     * HTTP returns call_id B, replay must reject and retire A (never falling
     * back to incoming), so a later no-ID call C still blocks redelivered A. */
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned base = 61 + i * 3;
        char stale[256], stale_local[256], reply_b[64];
        snprintf(stale, sizeof stale,
                 "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{%s"
                 "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"stale-r-%u\",\"call_id\":\"stale-a-%u\","
                 "\"peer_id\":\"agent\",\"token\":\"access\"}}",
                 i ? "" : "\"wx_from\":\"fixture\",", i, i);
        snprintf(stale_local, sizeof stale_local,
                 "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                 "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"stale-r-%u\",\"call_id\":\"stale-a-%u\","
                 "\"peer_id\":\"agent\",\"token\":\"access\"}}",
                 i, i);
        snprintf(reply_b, sizeof reply_b, "{\"code\":200,\"data\":{\"call_id\":\"call-b-%u\"}}", i);
        response = "{\"code\":200,\"data\":{}}";
        assert(!CS(voip_call)(s, &retry, 0, base));
        assert(!CS(voip_cancel)(s, base));
        xiaotai_os_host_advance_us(guard_us - 1000000);
        early_ring = online_client;
        cross_deadline = stale;
        response = reply_b;
        assert(!CS(voip_call)(s, &retry, 0, base + 1));
        cross_deadline = NULL;
        early_ring = NULL;
        assert(wx_emitted == arrivals); /* must not emit incoming even without wx_from */
        assert(!CS(voip_cancel)(s, base + 1));
        response = "{\"code\":200,\"data\":{}}";
        assert(!CS(voip_call)(s, &retry, 0, base + 2));
        message(online_client, false, stale_local);
        if (i) message(online_client, false, stale);
        assert(wx_emitted == arrivals); /* retired A stays blocked on no-ID call C */
        assert(!CS(voip_cancel)(s, base + 2));
    }
    /* An early no-ID ring carrying room R is rejected under the strict guard,
     * but a subsequent exact call_id match for B in room R must still pass. */
    early_ring = online_client;
    cross_deadline =
        "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
        "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"shared-R\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
    response = "{\"code\":200,\"data\":{\"call_id\":\"exact-same-room\"}}";
    assert(!CS(voip_call)(s, &retry, 0, 67));
    cross_deadline = NULL;
    early_ring = NULL;
    assert(wx_emitted == arrivals);
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
            "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"shared-R\",\"call_id\":\"exact-same-room\","
            "\"peer_id\":\"agent\",\"token\":\"access\"}}");
    assert(wx_emitted == arrivals + 1);
    wait_count(&wx_count, ++arrivals);
    assert(wx.attempt == 67 && !CS(voip_access)(s, wx.ref, &incoming_access) && !CS(voip_cancel)(s, 67));
    /* Both rings arrive before HTTP. Only an exact reply can rescue the second. */
    const char *replies[] = {"{\"code\":200,\"data\":{\"call_id\":\"new-0\"}}",
                             "{\"code\":200,\"data\":{\"call_id\":\"different\"}}", "{\"code\":200,\"data\":{}}"};
    for (unsigned i = 0; i < 3; ++i) {
        char old[256], newer[256];
        const char *format = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                             "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"both-%u\",%s"
                             "\"peer_id\":\"agent\",\"token\":\"access\"}}";
        char id[32];
        snprintf(id, sizeof id, "\"call_id\":\"new-%u\",", i);
        snprintf(old, sizeof old, format, i, "");
        snprintf(newer, sizeof newer, format, i, id);
        unsigned attempt = 68 + 2 * i;
        response = "{\"code\":200,\"data\":{}}";
        assert(!CS(voip_call)(s, &retry, 0, attempt));
        assert(!CS(voip_cancel)(s, attempt));
        early_ring = online_client;
        cross_deadline = old;
        second_ring = newer;
        response = replies[i];
        assert(!CS(voip_call)(s, &retry, 0, attempt + 1));
        early_ring = NULL;
        cross_deadline = second_ring = NULL;
        if (!i) {
            assert(wx_emitted == arrivals + 1);
            wait_count(&wx_count, ++arrivals);
            assert(wx.attempt == attempt + 1 && !CS(voip_access)(s, wx.ref, &incoming_access));
        }
        assert(wx_emitted == arrivals);
        assert(!CS(voip_cancel)(s, attempt + 1));
        /* Without a sender, an unretired ID would now surface as incoming. */
        char *sender = strstr(newer, "\"wx_from\":");
        assert(sender);
        char *next = strchr(sender, ',') + 1;
        memmove(sender, next, strlen(next) + 1);
        message(online_client, false, newer);
        assert(wx_emitted == arrivals);
    }
    xiaotai_os_host_advance_us(guard_us + 1000000);
    FILE *errors = tmpfile();
    int saved_err = dup(STDERR_FILENO);
    assert(errors && saved_err >= 0 && dup2(fileno(errors), STDERR_FILENO) >= 0);
    response = "{\"code\":40000,\"message\":\"invalid parameter\",\"token\":\"NEVER_PRINT\"}";
    early_ring = online_client;
    assert(CS(voip_call)(s, &retry, 0, 74) == XIAOTAI_FAIL);
    early_ring = NULL;
    fflush(stderr);
    assert(dup2(saved_err, STDERR_FILENO) >= 0);
    close(saved_err);
    rewind(errors);
    char line[512];
    bool preserved = false;
    while (fgets(line, sizeof line, errors)) {
        assert(!strstr(line, "NEVER_PRINT"));
        if (strstr(line, "code=40000") && strstr(line, "msg=invalid parameter")) preserved = true;
    }
    fclose(errors);
    assert(preserved && wx_emitted == arrivals);

    response = "{\"code\":200,\"data\":{\"call_id\":\"peer-a\"}}";
    assert(!CS(voip_call)(s, &retry, 0, 75));
    FILE *bare_log = tmpfile();
    int saved_bare = dup(STDERR_FILENO);
    assert(bare_log && saved_bare >= 0 && dup2(fileno(bare_log), STDERR_FILENO) >= 0);
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_room_id\":\"busy-room-bare\",\"peer_id\":\"agent\",\"token\":\"secret\"}}");
    wait_count(&wx_count, ++arrivals);
    fflush(stderr);
    assert(dup2(saved_bare, STDERR_FILENO) >= 0);
    close(saved_bare);
    assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING && !wx.attempt);
    rewind(bare_log);
    bool bare_warned = false;
    while (fgets(line, sizeof line, bare_log)) {
        assert(!strstr(line, "secret") && !strstr(line, "busy-room-bare"));
        if (strstr(line, "W (cloud)") && strstr(line, "has_from=0") &&
            strstr(line, "has_mqtt_id=0") && strstr(line, "has_openid=0"))
            bare_warned = true;
    }
    fclose(bare_log);
    assert(bare_warned);
    assert(!CS(voip_reject)(s, wx.ref, XIAOTAI_CLOUD_SERVICE_VOIP_BUSY));
    message(online_client, false, "{\"channel\":\"wx\",\"type\":\"call_cancel\",\"payload\":{\"wx_call_id\":\"peer-a\"}}");
    wait_count(&wx_count, ++arrivals);
    assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED && wx.attempt == 75);
    response = "{\"code\":200,\"data\":{\"call_id\":\"peer-b\"}}";
    assert(!CS(voip_call)(s, &retry, 0, 76));
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"peer-late\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    assert(wx_emitted == arrivals);
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_call_id\":\"peer-b\",\"wx_room_id\":\"peer-valid\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++arrivals);
    assert(wx.attempt == 76 && !CS(voip_cancel)(s, 76));
    xiaotai_os_host_advance_us(guard_us + 1000000);
    const char *optional[] = {"\"wx_from\":\"fixture\",", "\"wx_call_id\":\"match-1\",", "null", "123", "true",
        "\"0123456789012345678901234567890123456789012345678901234567890123456789\""};
    for (unsigned i = 0; i < sizeof optional / sizeof *optional; ++i) {
        char fields[320], reply[80], ring[4097];
        if (i < 2) strcpy(fields, optional[i]);
        else if (i % 2)
            snprintf(fields, sizeof fields, "\"wx_call_id\":%s,\"wx_from\":%s,\"wx_user_openid\":\"fallback\",",
                     optional[i], optional[i]);
        else
            snprintf(fields, sizeof fields, "\"wx_call_id\":%s,\"wx_from\":\"fixture\",\"wx_user_openid\":%s,",
                     optional[i], optional[i]);
        snprintf(reply, sizeof reply, "{\"code\":200,\"data\":{\"call_id\":\"match-%u\"}}", i);
        response = reply;
        int n = snprintf(ring, sizeof ring, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{%s"
                         "\"wx_room_id\":\"new-room-%u\",\"peer_id\":\"agent\",\"token\":\"%0900u\"}}", fields, i, i);
        assert(n > 0 && n < 2600);
        size_t len = i == 1 ? 4095 : 2600;
        memset(ring + n, ' ', len - n);
        ring[len] = 0;
        if (i < 2) {
            early_ring = online_client;
            early_notify = !i;
            cross_deadline = ring;
        }
        ConcurrentSignal hold = {.session = s, .hold_only = true};
        if (i == 1) {
            assert(!xiaotai_signal_init(&hold.locked));
            replay_session = s;
            replay_trigger_size = 4095;
            replay_seen = false;
            replay_concurrent = &hold;
            replay_thread_started = false;
        }
        xiaotai_err_t result = CS(voip_call)(s, &retry, 0, 80 + i);
        if (i == 1) {
            if (replay_thread_started) assert(!pthread_join(replay_thread, NULL));
            assert(xiaotai_signal_take(&hold.locked, 3000));
            xiaotai_signal_deinit(&hold.locked);
            replay_session = NULL;
            replay_concurrent = NULL;
            assert(replay_seen && replay_thread_started);
        }
        assert(!result);
        early_ring = NULL;
        early_notify = false;
        cross_deadline = NULL;
        if (i >= 2) {
            message(online_client, false, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                    "\"wx_user_openid\":\"wrong\",\"wx_room_id\":\"wrong-room\",\"peer_id\":\"a\",\"token\":\"b\"}}");
            memset(ring + len, ' ', 4096 - len);
            ring[4096] = 0;
            message(online_client, i % 2, ring);
            ring[len] = 0;
            assert(!xiaotai_mqtt_host_message(online_client, i % 2 ? "device/sn_fixture/notify" : "device/sn_fixture/cmd",
                                              ring, len, 1, 5, true, false, NULL, 0));
            assert(!xiaotai_mqtt_host_flush(online_client, 3000));
            assert(wx_emitted == arrivals);
            message(online_client, i % 2, ring);
        }
        assert(wx_emitted == arrivals + 1);
        wait_count(&wx_count, ++arrivals);
        assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && wx.attempt == 80 + i);
        assert(!CS(voip_access)(s, wx.ref, &incoming_access) && !CS(voip_cancel)(s, wx.attempt));
    }
    /* An HTTP ID on cancelled A does not guarantee the late MQTT ring carries it. */
    response = "{\"code\":200,\"data\":{\"call_id\":\"cancelled-a\"}}";
    assert(!CS(voip_call)(s, &retry, 0, 90) && !CS(voip_cancel)(s, 90));
    response = "{\"code\":200,\"data\":{\"call_id\":\"active-b\"}}";
    assert(!CS(voip_call)(s, &retry, 0, 91));
    const char *rejected[] = {"\"wx_from\":\"fixture\",", "\"wx_call_id\":\"cancelled-a\",", "\"wx_call_id\":\"different-id\",",
                              "\"wx_call_id\":\"active-b\",\"wx_user_openid\":\"different-target\","};
    for (unsigned i = 0; i < sizeof rejected / sizeof *rejected; ++i) {
        char ring[256];
        snprintf(ring, sizeof ring, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{%s"
                 "\"wx_room_id\":\"late-%u\",\"peer_id\":\"agent\",\"token\":\"access\"}}", rejected[i], i);
        message(online_client, true, ring);
        assert(wx_emitted == arrivals);
    }
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_call_id\":\"active-b\",\"wx_room_id\":\"new-room-5\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    assert(wx_emitted == arrivals);
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_call_id\":\"active-b\",\"wx_room_id\":\"valid-b\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++arrivals);
    assert(wx.attempt == 91 && !CS(voip_cancel)(s, 91));
    xiaotai_os_host_advance_us(guard_us + 1000000);
    /* 1. Concurrent MQTT cancel during replay & under held signal_lock: must queue
     * cleanly, never return failure/drop, never invoke event_emit under lock, and
     * activate the ambiguous guard. */
    voip_lock_check_session = s;
    {
        char early_stale[2602];
        int n = snprintf(early_stale, sizeof early_stale,
                         "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                         "\"wx_call_id\":\"stale-conc\",\"wx_room_id\":\"conc-old\",\"peer_id\":\"agent\","
                         "\"token\":\"access\"}}");
        assert(n > 0 && n < 2601);
        memset(early_stale + n, ' ', 2601 - n);
        early_stale[2601] = 0;
        ConcurrentSignal cancel = {
            .session = s,
            .frame = "{\"channel\":\"wx\",\"type\":\"call_cancel\",\"payload\":{\"wx_call_id\":\"conc-a\"}}",
            .err = XIAOTAI_FAIL,
        };
        early_ring = online_client;
        cross_deadline = early_stale;
        response = "{\"code\":200,\"data\":{\"call_id\":\"conc-a\"}}";
        replay_session = s;
        replay_trigger_size = 2601;
        replay_seen = false;
        replay_concurrent = &cancel;
        replay_thread_started = false;
        assert(!CS(voip_call)(s, &retry, 0, 92));
        if (replay_thread_started) assert(!pthread_join(replay_thread, NULL));
        replay_session = NULL;
        replay_concurrent = NULL;
        early_ring = NULL;
        cross_deadline = NULL;
        assert(replay_seen && replay_thread_started && cancel.err == XIAOTAI_OK);
        wait_count(&wx_count, ++arrivals);
        assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED && wx.attempt == 92);
        response = "{\"code\":200,\"data\":{\"call_id\":\"conc-b\"}}";
        assert(!CS(voip_call)(s, &retry, 0, 93));
        message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"conc-late\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
        assert(wx_emitted == arrivals);
        message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                "\"wx_call_id\":\"conc-b\",\"wx_room_id\":\"conc-valid\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
        wait_count(&wx_count, ++arrivals);
        assert(wx.attempt == 93 && !CS(voip_cancel)(s, 93));
    }
    xiaotai_os_host_advance_us(guard_us + 1000000);
    {
        response = "{\"code\":200,\"data\":{\"call_id\":\"lock-a\"}}";
        assert(!CS(voip_call)(s, &retry, 0, 94));
        ConcurrentSignal cancel = {
            .session = s,
            .frame = "{\"channel\":\"wx\",\"type\":\"call_cancel\",\"payload\":{\"wx_call_id\":\"lock-a\"}}",
            .err = XIAOTAI_FAIL,
        };
        pthread_t t;
        signal_lock(s);
        assert(!pthread_create(&t, NULL, concurrent_worker, &cancel));
        xiaotai_delay_ms(5);
        signal_unlock(s);
        assert(!pthread_join(t, NULL));
        assert(cancel.err == XIAOTAI_OK);
        wait_count(&wx_count, ++arrivals);
        assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED && wx.attempt == 94);
        response = "{\"code\":200,\"data\":{\"call_id\":\"lock-b\"}}";
        assert(!CS(voip_call)(s, &retry, 0, 95));
        message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                "\"wx_user_openid\":\"fallback\",\"wx_room_id\":\"lock-late\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
        assert(wx_emitted == arrivals);
        message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                "\"wx_call_id\":\"lock-b\",\"wx_room_id\":\"lock-valid\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
        wait_count(&wx_count, ++arrivals);
        assert(wx.attempt == 95 && !CS(voip_cancel)(s, 95));
    }
    xiaotai_os_host_advance_us(guard_us + 1000000);
    /* 2. 2.1 real-packet compatibility: HTTP omits data.call_id, MQTT carries native
     * wx_call_id + local wx_from without wx_user_openid. Allowed when unambiguous and
     * unretired; strictly rejected when cancelled, contradictory openid, or ambiguous. */
    response = "{\"code\":200,\"data\":{}}";
    assert(!CS(voip_call)(s, &retry, 0, 96));
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_from\":\"fixture\",\"wx_call_id\":\"v21-ok\",\"wx_room_id\":\"v21-room-ok\","
            "\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, ++arrivals);
    assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && wx.attempt == 96);
    assert(!CS(voip_access)(s, wx.ref, &incoming_access) && !CS(voip_cancel)(s, 96));
    assert(!CS(voip_call)(s, &retry, 0, 97));
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_from\":\"fixture\",\"wx_call_id\":\"v21-ok\",\"wx_room_id\":\"v21-fresh-1\","
            "\"peer_id\":\"agent\",\"token\":\"access\"}}");
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_from\":\"fixture\",\"wx_call_id\":\"v21-bad\",\"wx_user_openid\":\"other-target\","
            "\"wx_room_id\":\"v21-fresh-2\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_from\":\"fixture\",\"call_id\":\"v21-alias\",\"wx_room_id\":\"v21-fresh-3\","
            "\"peer_id\":\"agent\",\"token\":\"access\"}}");
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_call_id\":\"v21-no-from\",\"wx_room_id\":\"v21-fresh-4\","
            "\"peer_id\":\"agent\",\"token\":\"access\"}}");
    assert(wx_emitted == arrivals && !CS(voip_cancel)(s, 97));
    assert(!CS(voip_call)(s, &retry, 0, 98));
    message(online_client, true, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
            "\"wx_from\":\"fixture\",\"wx_call_id\":\"v21-ambig\",\"wx_room_id\":\"v21-room-ambig\","
            "\"peer_id\":\"agent\",\"token\":\"access\"}}");
    assert(wx_emitted == arrivals && !CS(voip_cancel)(s, 98));
    /* HTTP has no ID. A cancel arriving at replay must see the newly bound ID. */
    xiaotai_os_host_advance_us(guard_us + 1000000);
    ConcurrentSignal race = {
        .session = s,
        .frame = "{\"channel\":\"wx\",\"type\":\"call_cancel\",\"payload\":{\"wx_call_id\":\"race\"}}",
        .err = XIAOTAI_FAIL,
    };
    early_ring = online_client;
    cross_deadline = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                     "\"wx_call_id\":\"race\",\"wx_room_id\":\"race-room\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
    replay_session = s;
    replay_trigger_size = strlen(cross_deadline);
    replay_seen = replay_thread_started = false;
    replay_concurrent = &race;
    assert(!CS(voip_call)(s, &retry, 0, 99));
    assert(replay_seen && replay_thread_started && !pthread_join(replay_thread, NULL));
    assert(!race.err && !s->data->signals.outgoing.attempt);
    arrivals += 2;
    wait_count(&wx_count, arrivals);
    assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED && wx.attempt == 99);
    replay_session = NULL;
    replay_concurrent = NULL;
    early_ring = NULL;
    cross_deadline = NULL;
    for (unsigned i = 0; i < 4; ++i) {
        char old[256], fresh[4096], stale[4096], reply[96];
        const char *format = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                             "\"wx_call_id\":\"queue-%u\",\"wx_room_id\":\"qr-%u\",\"peer_id\":\"agent\",\"token\":\"%0900u\"}}";
        snprintf(stale, sizeof stale, format, 2 * i, i < 2 ? i : i + 10, i);
        int n = snprintf(fresh, sizeof fresh, format, 2 * i + 1, i, i);
        assert(n > 0 && n < 4095);
        memset(fresh + n, ' ', 4095 - n);
        fresh[4095] = 0;
        snprintf(reply, sizeof reply, "{\"code\":200,\"data\":{\"call_id\":\"queue-%u\"}}", 2 * i + 1);
        unsigned attempt = 100 + 2 * i;
        response = "{\"code\":200,\"data\":{}}";
        assert(!CS(voip_call)(s, &retry, 0, attempt) && !CS(voip_cancel)(s, attempt));
        early_ring = online_client;
        cross_deadline = i % 2 ? fresh : stale;
        second_ring = i % 2 ? stale : fresh;
        overflow_ring = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                        "\"wx_call_id\":\"overflow\",\"wx_room_id\":\"overflow\",\"peer_id\":\"a\",\"token\":\"b\"}}";
        response = reply;
        assert(!CS(voip_call)(s, &retry, 0, attempt + 1));
        early_ring = NULL;
        cross_deadline = second_ring = overflow_ring = NULL;
        assert(wx_emitted == arrivals + 1);
        wait_count(&wx_count, ++arrivals);
        assert(wx.attempt == attempt + 1 && !CS(voip_access)(s, wx.ref, &incoming_access));
        assert(!CS(voip_cancel)(s, attempt + 1));
        snprintf(old, sizeof old, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_call_id\":\"queue-%u\","
                 "\"wx_room_id\":\"unrelated\",\"peer_id\":\"a\",\"token\":\"b\"}}", 2 * i);
        message(online_client, false, old);
        assert(wx_emitted == arrivals);
    }
    /* Cancel in slot two supersedes the unpublished answer and clears both tokens. */
    early_ring = online_client;
    cross_deadline = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                     "\"wx_call_id\":\"stop\",\"wx_room_id\":\"stop-room\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
    second_ring = "{\"channel\":\"wx\",\"type\":\"call_cancel\",\"payload\":{\"wx_call_id\":\"stop\"}}";
    response = "{\"code\":200,\"data\":{\"call_id\":\"stop\"}}";
    watch_early = s;
    assert(!CS(voip_call)(s, &retry, 0, 108));
    wait_count(&wx_count, ++arrivals);
    assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED && wx.attempt == 108);
    assert(!s->data->signals.outgoing.attempt && wx_emitted == arrivals);
    assert(!watch_early && !s->data->signals.early);
    /* An answer cached before HTTP completes must not pin the outgoing slot on OOM. */
    second_ring = NULL;
    cross_deadline = "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{\"wx_from\":\"fixture\","
                     "\"wx_call_id\":\"oom\",\"wx_room_id\":\"oom-room\",\"peer_id\":\"agent\",\"token\":\"access\"}}";
    response = "{\"code\":200,\"data\":{\"call_id\":\"oom\"}}";
    replay_session = s;
    replay_trigger_size = strlen(cross_deadline);
    replay_seen = false;
    fail_replay_payload = true;
    assert(CS(voip_call)(s, &retry, 0, 1000) == XIAOTAI_ERR_NO_MEM);
    assert(replay_seen && !xiaotai_mem_host_fail_pending());
    assert(!s->data->signals.outgoing.attempt && !s->data->signals.early && wx_emitted == arrivals);
    fail_replay_payload = false;
    replay_session = NULL;
    early_ring = NULL;
    cross_deadline = second_ring = NULL;

    /* Legacy business success, followed by the two observed MQTT frame lengths. */
    xiaotai_os_host_advance_us(guard_us + 1000000);
    for (unsigned i = 0; i < 2; ++i) {
        response = i ? "{\"code\":0,\"data\":{}}" : "{\"code\":0,\"data\":{\"call_id\":\"legacy-0\"}}";
        assert(!CS(voip_call)(s, &retry, i, 109 + i));
        assert(strstr(http_voip_call, EXPECT_TIMEOUT));
        if (i == 0) {
            assert(strstr(http_voip_call, "\"wx_room_type\":\"voice\"") &&
                   strstr(http_voip_call, "\"wx_caller_camera_status\":1") &&
                   strstr(http_voip_call, "\"wx_listener_camera_status\":1"));
        } else {
            assert(strstr(http_voip_call, "\"wx_room_type\":\"video\"") &&
                   strstr(http_voip_call, "\"wx_caller_camera_status\":0") &&
                   strstr(http_voip_call, "\"wx_listener_camera_status\":1"));
        }
        char ring[1984];
        int n = snprintf(ring, sizeof ring, "{\"channel\":\"wx\",\"type\":\"call_incoming\",\"payload\":{"
                         "\"wx_from\":\"fixture\",\"wx_call_id\":\"legacy-%u\",\"wx_room_id\":\"legacy-room-%u\","
                         "\"peer_id\":\"agent\",\"token\":\"%0900u\"}}", i, i, i);
        size_t len = i ? 1911 : 1983;
        assert(n > 0 && (size_t)n < len);
        memset(ring + n, ' ', len - n);
        ring[len] = 0;
        message(online_client, false, ring);
        wait_count(&wx_count, ++arrivals);
        assert(wx.kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && wx.attempt == 109 + i);
        assert(!CS(voip_access)(s, wx.ref, &incoming_access) && !CS(voip_cancel)(s, 109 + i));
    }
    response = "{\"code\":0,\"data\":{\"room_id\":\"legacy\",\"assignment_version\":900}}";
    char dial_room[64];
    CS(room) assignment;
    assert(!CS(call_request)(s, "peer", false, dial_room, sizeof dial_room) && !strcmp(dial_room, "legacy"));
    assert(!CS(room_assignment)(s, &assignment) && !strcmp(assignment.id, "legacy"));
    response = "{\"code\":0,\"data\":{\"contacts\":[{\"type\":\"device\",\"device_id\":\"legacy\"}]}}";
    assert(!CS(contacts)(s, items, 2, &stats) && stats.count == 1 && !strcmp(items[0].id, "legacy"));
    response = "{\"code\":0,\"data\":{\"peer_id\":\"agent\",\"token\":\"access\",\"role_id\":\"legacy\"}}";
    assert(!CS(ai_access)(s, &current));
    assert(!CS(ai_role_id)(s, current.ref, role, sizeof role) && !strcmp(role, "legacy"));
    response = "{\"code\":0,\"data\":{\"peer_id\":\"agent\"}}";
    assert(CS(ai_access)(s, &current) == XIAOTAI_ERR_INVALID_RESPONSE && !current.ref.opaque[0]);
    response = "{\"code\":0}";
    expected_profiles = NULL;
    const CS(profile_fields) legacy = {.version = "3.0.0", .chip = "model", .board = "board"};
    assert(!CS(profile)(s, &legacy));
    /* Issue #160: remote peer video subscribe emits RTC_KEY; unsubscribe/local/audio do not. */
    response = "{\"code\":200,\"data\":{\"peer_id\":\"agent\",\"token\":\"access\",\"role_id\":\"sub\"}}";
    assert(!CS(ai_access)(s, &current));
    const unsigned keys_before = keys;
    expected_id = only ? NULL : "rtc-only"; /* Focused runs skip login_cases. */
    permit_stop = false;
    assert(!CS(rtc_start)(s, RTC(DIAL), 50));
    expect(50, RTC(READY));
    assert(!CS(rtc_connect)(s, 50, current.ref));
    expect(50, RTC(CONNECTED));
    inject_sub_nonkey = true;
    cfg.wake(cfg.wake_ctx);
    assert(xiaotai_signal_take(&dialing, 3000));
    assert(!CS(rtc_subscribe_audio)(s, 50, 3, true));
    assert(keys == keys_before);
    inject_sub_video_on = true;
    cfg.wake(cfg.wake_ctx);
    wait_count(&keys, keys_before + 1);
    assert(atomic_load(&last_key_gen) == 50U && atomic_load(&last_key_stream) == 11U);
    finish(s, 50);

    /* Pre-CONNECTED remote video subscribe in same batch as on_connected delivers after CONNECTED. */
    assert(!CS(ai_access)(s, &current));
    inject_sub_early_video = true;
    assert(!CS(rtc_start)(s, RTC(DIAL), 51));
    expect(51, RTC(READY));
    assert(!CS(rtc_connect)(s, 51, current.ref));
    expect(51, RTC(CONNECTED));
    wait_count(&keys, keys_before + 2);
    assert(atomic_load(&last_key_gen) == 51U && atomic_load(&last_key_stream) == 11U);
    finish(s, 51);

    /* Tiered downlink video_pool sizing by xiaotai_mem_has_external():
     *   - internal-only (false): 2 x 65536 B
     *   - external PSRAM (true): 2 x 131072 B, delivers 120 KiB MJPEG intact
     *   - external PSRAM alloc failure fallback: drops back to 2 x 65536 B. */
    extern atomic_bool mock_has_external;
    extern atomic_bool mock_fail_large_pool_once;
    atomic_store(&mock_has_external, false);
    assert(!CS(ai_access)(s, &current));
    assert(!CS(rtc_start)(s, RTC(DIAL), 52));
    expect(52, RTC(READY));
    assert(cfg.video_pool.storage != NULL && cfg.video_pool.slots == 2U && cfg.video_pool.frame_bytes == 65536U);
    finish(s, 52);

    atomic_store(&mock_has_external, true);
    assert(!CS(ai_access)(s, &current));
    assert(!CS(rtc_start)(s, RTC(DIAL), 53));
    expect(53, RTC(READY));
    assert(cfg.video_pool.storage != NULL && cfg.video_pool.slots == 2U && cfg.video_pool.frame_bytes == 131072U);
    assert(!CS(rtc_connect)(s, 53, current.ref));
    expect(53, RTC(CONNECTED));
    static uint8_t big_mjpeg[122880U];
    memset(big_mjpeg, 0x33, sizeof big_mjpeg);
    big_mjpeg[0] = 0xFFU;
    big_mjpeg[1] = 0xD8U;
    big_mjpeg[sizeof big_mjpeg - 2U] = 0xFFU;
    big_mjpeg[sizeof big_mjpeg - 1U] = 0xD9U;
    xiaotai_cloud_media_bridge_options pool_opt = {
        .audio_stream = 0U, .video_stream = 1U, .downlink = big_mjpeg_down};
    xiaotai_frame_sink_t pool_sink = NULL;
    big_mjpeg_frames = 0U;
    big_mjpeg_last_size = 0U;
    assert(xiaotai_cloud_media_bridge_bind(s, 53, &pool_opt, &pool_sink) == XIAOTAI_OK && pool_sink != NULL);
    const xiaotai_rtc_frame_t big_wire = {.media = XIAOTAI_RTC_MEDIA_VIDEO,
                                          .stream = pool_opt.video_stream,
                                          .key = true,
                                          .timestamp_ms = 456,
                                          .codec = XIAOTAI_RTC_VIDEO_MJPEG};
    up.on_frame(up.ctx, 7, &big_wire, big_mjpeg, sizeof big_mjpeg);
    assert(big_mjpeg_frames == 1U && big_mjpeg_last_size == sizeof big_mjpeg);
    finish(s, 53);

    assert(!CS(ai_access)(s, &current));
    const unsigned attempts = atomic_load(&mock_video_pool_attempts);
    atomic_store(&mock_fail_large_pool_once, true);
    assert(!CS(rtc_start)(s, RTC(DIAL), 54));
    expect(54, RTC(READY));
    assert(!atomic_load(&mock_fail_large_pool_once));
    assert(atomic_load(&mock_video_pool_attempts) == attempts + 2U);
    assert(cfg.video_pool.storage != NULL && cfg.video_pool.slots == 2U && cfg.video_pool.frame_bytes == 65536U);
    finish(s, 54);
    verify_dial_log(s, true);
    atomic_store(&mock_has_external, false);
    expected_id = NULL;

    outgoing_bridge_cases(s);
    /* v3 Contract Extension: Multi-WeChat opaque routing (0 wx_* leak),
     * open-room create/join empty password, and server bind code exp passthrough. */
    response = "{\"code\":200,\"data\":{\"contacts\":["
               "{\"type\":\"voip\",\"device_id\":\"wx1\",\"name\":\"Alice\",\"video_capable\":true,"
               "\"wx_app_id\":\"wxappA\",\"wx_model_id\":\"wxmodA\",\"wx_user_openid\":\"openid_secret_A\",\"wx_sn\":\"sn_secret_A\"},"
               "{\"type\":\"voip\",\"device_id\":\"wx2\",\"name\":\"Bob\",\"video_capable\":false,"
               "\"wx_app_id\":\"wxappB\",\"wx_model_id\":\"wxmodB\",\"wx_user_openid\":\"openid_secret_B\",\"wx_sn\":\"sn_secret_B\"},"
               "{\"type\":\"device\",\"device_id\":\"dev-1\",\"name\":\"Desk\"}"
               "]}}";
    xiaotai_cloud_service_contact v3_items[4];
    xiaotai_cloud_service_contact_stats v3_stats = {0};
    assert(!CS(contacts)(s, v3_items, 4, &v3_stats) && v3_stats.count == 3 && v3_stats.wechat == 2);

    xiaotai_cloud_service_wechat_entry we0 = {0}, we1 = {0}, we2 = {0};
    assert(CS(wechat_contact_get)(NULL, 0, &we0) == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(wechat_contact_get)(s, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!CS(wechat_contact_get)(s, 0, &we0));
    assert(!CS(wechat_contact_get)(s, 1, &we1));
    assert(CS(wechat_contact_get)(s, 2, &we2) == XIAOTAI_ERR_NOT_FOUND);
    assert(!strcmp(we0.name, "Alice") && we0.video_capable);
    assert(!strcmp(we1.name, "Bob") && !we1.video_capable);
    /* Verify zero wx_* credentials leaked into wechat_entry bytes. */
    for (size_t i = 0; i + 6 <= sizeof we1; ++i) {
        assert(memcmp((const uint8_t *)&we1 + i, "openid", 6) != 0);
        assert(memcmp((const uint8_t *)&we1 + i, "wxappB", 6) != 0);
        assert(memcmp((const uint8_t *)&we1 + i, "secret", 6) != 0);
    }

    /* Dial 2nd WeChat contact purely via opaque wechat_ref; verify HTTP body carries Bob's real wx_* fields. */
    response = "{\"code\":200,\"data\":{\"call_id\":\"v3-bob\"}}";
    http_voip_call[0] = '\0';
    assert(!CS(voip_call_by_ref)(s, we1.ref, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, 201));
    assert(strstr(http_voip_call, "\"wx_user_openid\":\"openid_secret_B\"") != NULL);
    assert(strstr(http_voip_call, "\"wx_app_id\":\"wxappB\"") != NULL);
    assert(!CS(voip_cancel)(s, 201));

    incoming_modes(online_client);
    assert(CS(voip_call)(s, &retry, 4, 205) == XIAOTAI_ERR_INVALID_ARG);
    response = "{\"code\":200,\"data\":{\"call_id\":\"direct\"}}";
    assert(!CS(voip_call)(s, &retry, VOIP(RECVONLY), 205));
    assert(strstr(http_voip_call, "\"wx_caller_camera_status\":1") &&
           strstr(http_voip_call, "\"wx_listener_camera_status\":0"));
    assert(!CS(voip_cancel)(s, 205));
    response = "{\"code\":200,\"data\":{\"call_id\":\"receive\"}}";
    assert(CS(voip_call_by_ref)(s, we0.ref, 4, 204) == XIAOTAI_ERR_INVALID_ARG);
    assert(!CS(voip_call_by_ref)(s, we0.ref, VOIP(RECVONLY), 204));
    assert(strstr(http_voip_call, "\"wx_room_type\":\"video\"") &&
           strstr(http_voip_call, "\"wx_caller_camera_status\":1") &&
           strstr(http_voip_call, "\"wx_listener_camera_status\":0"));
    unsigned before_answer = wx_count;
    message(online_client, false,
            "{\"channel\":\"wx\",\"type\":\"callee_answered\",\"payload\":{\"wx_from\":\"fixture\","
            "\"wx_call_id\":\"receive\",\"wx_room_id\":\"receive-room\",\"wx_room_type\":\"video\","
            "\"up_video_mt\":\"h264\",\"down_video_mt\":\"mjpeg\",\"peer_id\":\"agent\",\"token\":\"access\"}}");
    wait_count(&wx_count, before_answer + 1);
    assert(wx.kind == VOIP(ANSWERED) && wx.video && wx.video_dir == VOIP(RECVONLY));
    assert(wx.peer_video.up_video == CODEC(H264) && wx.peer_video.down_video == CODEC(MJPEG));
    assert(!CS(voip_cancel)(s, 204));

    /* Reject zero ref and mutated/stale ref. */
    const xiaotai_cloud_service_wechat_ref zero_ref = {0};
    assert(CS(voip_call_by_ref)(s, zero_ref, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, 202) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_cloud_service_wechat_ref bad_ref = we1.ref;
    bad_ref.opaque[0] ^= 1U;
    assert(CS(voip_call_by_ref)(s, bad_ref, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, 202) == XIAOTAI_ERR_INVALID_STATE);

    /* Open room create & join accept empty password "", reject 1..3 digit passwords. */
    response = "{\"code\":200,\"data\":{\"room_id\":\"open-room\"}}";
    http_room_body[0] = '\0';
    assert(!CS(room_create)(s, ""));
    assert(strstr(http_room_body, "\"password\":\"\"") != NULL);
    http_room_body[0] = '\0';
    assert(!CS(room_join)(s, "654321", ""));
    assert(strstr(http_room_body, "\"password\":\"\"") != NULL);
    assert(CS(room_create)(s, "12") == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(room_join)(s, "654321", "123") == XIAOTAI_ERR_INVALID_ARG);
    assert(CS(room_join)(s, "654321", "12a4") == XIAOTAI_ERR_INVALID_ARG);

    /* Re-login invalidates previous opaque wechat_ref. */
    response = NULL;
    BRIDGE_CHECK(!CS(wechat_contact_get)(s, 0, &we0) && we0.bridge_up && we0.bridge_down);
    assert(!CS(online_stop)(s));
    BRIDGE_CHECK(!CS(wechat_contact_get)(s, 0, &we0) && !we0.bridge_up && !we0.bridge_down);
    const char stopped_frame[] = "{\"type\":\"callers_update\"}";
    assert(!cloud_signal(s, PRESENCE_NOTIFY, stopped_frame, sizeof stopped_frame - 1));
    assert(updates == 5);
    assert(!CS(session_login)(s, &login, 500));
    assert(CS(voip_call_by_ref)(s, we1.ref, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, 203) == XIAOTAI_ERR_INVALID_STATE);
    run_split_and_oom_cases(s);
    video_pool_cases(s, &login);
    domain_room_cases(s);
    session_pool_cases(options, &login);

    /* Server binding code exp passthrough (expires_in + 40901 reuse without reset + expired rejection). */
    Session *bs = NULL;
    const CS(session_options) bopt = {.builtin_url = "http://discovery.test/services",
                                      .http_ms = 500, .bind_budget_ms = 180000, .cleanup_margin_ms = 500};
    assert(!CS(session_create)(&bopt, &bs));
    const CS(report_fields) brep = {.fingerprint = "binding"};
    report_response = "{\"code\":200,\"data\":{\"code\":\"654321\",\"temp_client_id\":\"guest\","
                      "\"temp_token\":\"test\",\"expires_in\":120}}";
    assert(!CS(bind_report)(bs, &brep, 500));
    char bcode[16] = {0};
    CS(expiry) bexp1 = {0}, bexp2 = {0};
    assert(!CS(bind_code)(bs, bcode, sizeof bcode, &bexp1));
    assert(!strcmp(bcode, "654321") && bexp1.known && bexp1.remaining_s <= 120U && bexp1.remaining_s >= 115U);
    assert(bexp1.remaining_ms > 0U);
    /* Advance 10s, trigger 40901 idempotent reuse: countdown MUST continue decreasing, never reset! */
    xiaotai_os_host_advance_us(10000000);
    report_response = "{\"code\":40901,\"message\":\"exists\"}";
    assert(CS(bind_report)(bs, &brep, 500) == XIAOTAI_ERR_BUSY);
    assert(!CS(bind_code)(bs, bcode, sizeof bcode, &bexp2));
    assert(!strcmp(bcode, "654321") && bexp2.known && bexp2.remaining_s <= bexp1.remaining_s - 9U);
    /* Advance past 120s server expiry: bind_code MUST return INVALID_STATE and wipe code & expiry. */
    xiaotai_os_host_advance_us(120000000);
    assert(CS(bind_code)(bs, bcode, sizeof bcode, &bexp2) == XIAOTAI_ERR_INVALID_STATE);
    assert(bcode[0] == '\0' && !bexp2.known && bexp2.remaining_s == 0U && bexp2.remaining_ms == 0U);
    assert(!CS(bind_close)(bs));

    /* JWT temp_token exp claim fallback (exp = now + 600s, clamped to 180s bind_budget_ms). */
    const int64_t jwt_exp_s = (xiaotai_clock_unix_ms() / 1000LL) + 600LL;
    char jwt_payload[48] = {0};
    const int jwt_plen = snprintf(jwt_payload, sizeof jwt_payload, "{\"exp\":%lld}", (long long)jwt_exp_s);
    assert(jwt_plen > 0 && (size_t)jwt_plen < sizeof jwt_payload);
    static const char b64url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    char jwt_b64[80] = {0};
    size_t jout = 0U;
    for (size_t i = 0U; i < (size_t)jwt_plen; i += 3U) {
        const uint32_t b0 = (uint8_t)jwt_payload[i];
        const uint32_t b1 = (i + 1U < (size_t)jwt_plen) ? (uint8_t)jwt_payload[i + 1U] : 0U;
        const uint32_t b2 = (i + 2U < (size_t)jwt_plen) ? (uint8_t)jwt_payload[i + 2U] : 0U;
        const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        jwt_b64[jout++] = b64url[(v >> 18) & 0x3FU];
        jwt_b64[jout++] = b64url[(v >> 12) & 0x3FU];
        if (i + 1U < (size_t)jwt_plen) jwt_b64[jout++] = b64url[(v >> 6) & 0x3FU];
        if (i + 2U < (size_t)jwt_plen) jwt_b64[jout++] = b64url[v & 0x3FU];
    }
    jwt_b64[jout] = '\0';
    char jwt_resp[256] = {0};
    assert(snprintf(jwt_resp, sizeof jwt_resp,
                    "{\"code\":200,\"data\":{\"code\":\"998877\",\"temp_client_id\":\"guest\","
                    "\"temp_token\":\"eyJhbGciOiJIUzI1NiJ9.%s.sig\"}}",
                    jwt_b64) > 0);
    report_response = jwt_resp;
    assert(!CS(bind_report)(bs, &brep, 500));
    assert(!CS(bind_code)(bs, bcode, sizeof bcode, &bexp1));
    assert(!strcmp(bcode, "998877") && bexp1.known && bexp1.expires_at_unix_s == jwt_exp_s);
    assert(bexp1.remaining_s <= 180U && bexp1.remaining_s >= 170U); /* clamped to bind_budget_ms */
    assert(!CS(bind_close)(bs));

    /* Huge abs_exp (> INT64_MAX/1000) must not overflow or report known expiry (UBSan-safe). */
    report_response = "{\"code\":200,\"data\":{\"code\":\"112233\",\"temp_client_id\":\"guest\","
                      "\"temp_token\":\"test\",\"exp\":9223372036854775}}";
    assert(!CS(bind_report)(bs, &brep, 500));
    assert(!CS(bind_code)(bs, bcode, sizeof bcode, &bexp1));
    assert(!strcmp(bcode, "112233") && !bexp1.known && bexp1.expires_at_unix_s == 0LL);
    assert(!CS(bind_close)(bs));
    report_response = NULL;
    assert(!CS(session_destroy)(&bs));

    voip_lock_check_session = NULL;
    response = NULL;
    assert(!CS(session_destroy)(&s));
    assert(before != after && calls[0].online_generation == before && calls[0].online_generation != after);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&changed);
    xiaotai_signal_deinit(&delivered);
    xiaotai_signal_deinit(&frame);
    xiaotai_signal_deinit(&stopped);
    xiaotai_signal_deinit(&tick);
    xiaotai_signal_deinit(&resume);
    xiaotai_signal_deinit(&dialing);
}
