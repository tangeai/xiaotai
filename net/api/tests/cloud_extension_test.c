// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/presence.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai/port/os.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include "xiaotai_os_host.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_service_access Access;
typedef xiaotai_cloud_service_rtc_event Event;
#define CS(name) xiaotai_cloud_service_##name
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name
static const char *response, *expected_id;
static bool reject_login, check_login;
xiaotai_mqtt_t *online_client;
static void http(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = response;
    if (strstr(q->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
               "\"ai-srv\":\"http://ai.test\",\"tirtc-srv\":\"http://rtc.test\",\"mqtt-srv\":\"mqtt://"
               "broker.test\"}";
    else if (strstr(q->url, "/device/token"))
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    else if (strstr(q->url, "/device/report")) {
        const char expected[] = "{\"mac\":\"binding\"}";
        assert(q->body_size == sizeof expected - 1 && !memcmp(q->body, expected, q->body_size));
        body = "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_client_id\":\"guest\",\"temp_token\":\"test\"}}";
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
static Event events[144], last;
static atomic_uint published;
static unsigned consumed;
static xiaotai_signal_t dialing, resume, tick;
static atomic_bool hold_dial, late, reconnected, natural, failed_start;
static unsigned polls_until_ready;
static atomic_bool expire_start, reject_stop, inline_stop;
static atomic_bool fail_event, permit_stop, listening;
static atomic_uint starts, releases, services, devices;
static xiaotai_rtc_tirtc_config_t cfg;
static xiaotai_rtc_upcalls_t up;
static pthread_t owner;
static bool pending_stop, polling;
static atomic_bool pin, closed_lost;
static _Thread_local bool owner_thread, yielded;
static _Thread_local int64_t now;
static _Thread_local unsigned spins;
static int64_t start_delay, dial_delay;
static bool inline_result;
static uint32_t delayed_request;
static atomic_uint disconnects;
static bool slow_poll_tail;
enum StopBatch { NONE, NO_RESULT, SUCCESS, CANCEL };
static enum StopBatch batch;

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    return owner_thread ? now : __real_xiaotai_time_us();
}
void __real_xiaotai_delay_ms(uint32_t ms);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    __real_xiaotai_delay_ms(ms);
    if (owner_thread && ms && pin && spins)
        yielded = true;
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
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data,
                                        size_t n)
{
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC) &&
        ((const Event *)data)->state == RTC(CLOSED) && atomic_exchange(&closed_lost, false))
        return XIAOTAI_ERR_NO_MEM;
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC) && atomic_exchange(&fail_event, false))
        return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_event_emit(name, args, data, n);
}
static xiaotai_err_t subscribe(void)
{
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_PRESENCE_FRAME, event, NULL));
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
static xiaotai_err_t start(void *self, const xiaotai_rtc_start_t *o, const xiaotai_rtc_upcalls_t *u,
                           int *detail)
{
    (void)self;
    (void)detail;
    owner = pthread_self();
    if (expected_id)
        assert(o->client_id && !strcmp(o->client_id, expected_id));
    else
        assert(!o->client_id);
    if (starts == 3) {
        assert(!strcmp(o->device_id, "other") && !strcmp(o->device_secret, "different"));
    } else {
        assert(!strcmp(o->device_id, "fixture") && !strcmp(o->device_secret, "key"));
    }
    assert(!strcmp(o->endpoint, "http://rtc.test") && o->links == 1);
    up = *u;
    starts++;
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
static unsigned poll_backend(void *self)
{
    (void)self;
    assert(!polling && pthread_equal(owner, pthread_self()));
    polling = true;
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
        if (batch != NONE) {
            if (batch == SUCCESS)
                now += 20000000;
            up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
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
    if (pending_stop) {
        if (atomic_exchange(&late, false))
            up.on_connected(up.ctx, 1, 7, XIAOTAI_RTC_END_NONE, 0);
        cfg.wake(cfg.wake_ctx); /* #202: synchronous owner re-arm */
        if (permit_stop) {
            pending_stop = false;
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
    releases++;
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
    return 0;
}
static xiaotai_err_t disconnect_peer(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    (void)self;
    (void)detail;
    assert(!polling && pthread_equal(owner, pthread_self()));
    disconnects++;
    up.on_closed(up.ctx, conn);
    return 0;
}
xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *config)
{
    static const xiaotai_rtc_backend_ops_t ops = {.start = start,
                                                  .stop = stop,
                                                  .poll = poll_backend,
                                                  .uninit = uninit,
                                                  .connect = connect_peer,
                                                  .connect_service = connect_service,
                                                  .disconnect = disconnect_peer};
    cfg = *config;
    owner_thread = true;
    assert(cfg.wake);
    return (xiaotai_rtc_backend_t){.ops = &ops};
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
void __real_xiaotai_presence_stats(const xiaotai_presence_t *, xiaotai_presence_stats_t *);
void __wrap_xiaotai_presence_stats(const xiaotai_presence_t *p, xiaotai_presence_stats_t *st)
{
    __real_xiaotai_presence_stats(p, st);
    if (reconnected && st->online == 2 && !pthread_equal(caller, pthread_self()))
        xiaotai_signal_give(&tick);
}
static void heartbeat(Session *s, unsigned count)
{
    xiaotai_os_host_advance_us(31000000);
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
        p += sprintf(p, "{\"code\":200,\"data\":{\"contacts\":[");
        for (unsigned i = 0; i < 256; i++) {
            p += sprintf(p, "%s{\"type\":\"device\",\"device_id\":\"%u\",\"name\":\"", i ? "," : "", i);
            for (unsigned j = 0; j < width; j++)
                p += sprintf(p, "%s", width == 96 ? "A" : "\\u0041");
            p += sprintf(p, "\"}");
        }
        strcpy(p, "]}}");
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
    p += sprintf(p, "{\"code\":200,\"data\":{\"contacts\":[");
    for (unsigned i = 0; i < 8200; i++)
        p += sprintf(p, "%s0", i ? "," : "");
    strcpy(p, "]}}");
    assert(CS(contacts)(s, book, 256, &stats) == XIAOTAI_ERR_INVALID_RESPONSE && !stats.skipped);
    static char oversized[2 * 1024 * 1024 + 2];
    memset(oversized, ' ', sizeof oversized - 1);
    response = oversized;
    assert(CS(contacts)(s, book, 256, &stats) == XIAOTAI_ERR_INVALID_RESPONSE && !stats.count);
    response = NULL;
}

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

void cloud_extension_test(const char *only)
{
    static const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    static const xiaotai_module_t *const modules[] = {&module};
    static const xiaotai_framework_config_t framework = {
        .modules = modules, .module_count = 1, .restart = restart};
    assert(!xiaotai_signal_init(&delivered) && !xiaotai_signal_init(&stopped) &&
           !xiaotai_signal_init(&frame));
    caller = pthread_self();
    assert(!xiaotai_signal_init(&dialing) && !xiaotai_signal_init(&resume) && !xiaotai_signal_init(&tick));
    assert(!xiaotai_framework_start(&framework));
    xiaotai_http_host_set_responder(http, NULL, true);
    CS(session_options)
    options = {.override_base = "http://base.test", .bind_budget_ms = 500, .cleanup_margin_ms = 50};
    CS(login_fields) login = {.identity = {"fixture", "key"}, .fingerprint = "other"};
    Session *s, *other;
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
    assert(stats.count == 2 && stats.devices == 2 && stats.wechat == 1 && stats.dropped == 1 &&
           stats.skipped == 2);
    assert(!strcmp(items[0].name, "A") && !items[0].online_known && items[1].online && items[1].online_known);
    assert(!strcmp(items[1].number, "+123") && !strcmp(items[1].name, "B"));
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
    finish(s, 2);
    CS(link)
    l = {.room = {.id = "abc", .assigned = true, .version = 1},
         .session_id = "0123456789abcdef0123456789abcdef"};
    assert(!CS(room_connect)(s, &l, &current));
    assert(!CS(rtc_start)(s, RTC(DIAL), 3));
    expect(3, RTC(READY));
    assert(!CS(rtc_connect)(s, 3, current.ref));
    expect(3, RTC(CONNECTED));
    finish(s, 3);
    assert(services == 2 && devices == 1);
    assert(!CS(rtc_start)(other, RTC(LISTEN), 4));
    expect(4, RTC(READY));
    assert(cfg.accept_inbound);
    assert(CS(rtc_connect)(other, 4, foreign.ref) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_start)(other, RTC(LISTEN), 4) == XIAOTAI_ERR_BUSY);
    listening = true;
    cfg.wake(cfg.wake_ctx);
    expect(4, RTC(CONNECTED));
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
    assert(xiaotai_signal_take(&stopped, 3000));
    assert(!last.result);
    expect(7, RTC(CLOSED));
    idle(s, 7);
    failed_start = true;
    assert(!CS(rtc_start)(s, RTC(LISTEN), 8));
    expect(8, RTC(ENDED));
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
        stopped_batch(s, 19, true, NO_RESULT, 16000000, XIAOTAI_ERR_TIMEOUT);
    if (!only) {
        stopped_batch(s, 20, false, SUCCESS, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 21, true, SUCCESS, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 22, false, NO_RESULT, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 23, true, NO_RESULT, 14999999, XIAOTAI_FAIL);
        stopped_batch(s, 24, true, CANCEL, 16000000, XIAOTAI_OK);
    }
    if (!only)
        login_cases(s, &options, &login);
    online_client = NULL;
    CS(online_stats) snapshot;
    assert(!CS(online_start)(s, 500));
    assert(online_client); /* MQTT still uses sn_fixture. */
    assert(!CS(online_snapshot)(s, &snapshot) && snapshot.connected && snapshot.online == 1);
    assert(!xiaotai_mqtt_host_message(online_client, "device/sn_fixture/cmd", "{}", 2, 1, 5, false, false, NULL, 0));
    assert(xiaotai_signal_take(&frame, 3000));
    heartbeat(s, 1);
    assert(!xiaotai_mqtt_host_disconnect(online_client));
    assert(!xiaotai_mqtt_host_flush(online_client, 3000));
    assert(!CS(online_snapshot)(s, &snapshot) && !snapshot.connected && snapshot.offline == 1 &&
           snapshot.heartbeats == 1);
    reconnected = true;
    xiaotai_mqtt_host_advance_ms(online_client, 30000);
    assert(xiaotai_signal_take(&tick, 3000));
    assert(!CS(online_snapshot)(s, &snapshot) && snapshot.online == 2 && snapshot.heartbeats == 1);
    reconnected = false;
    heartbeat(s, 2);
    assert(!CS(online_stop)(s));
    assert(CS(online_snapshot)(s, &snapshot) == XIAOTAI_ERR_INVALID_STATE && !snapshot.online);
    assert(!CS(online_start)(s, 500));
    assert(!CS(online_snapshot)(s, &snapshot) && snapshot.online == 1 && !snapshot.heartbeats);
    assert(!CS(session_destroy)(&s));
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&delivered);
    xiaotai_signal_deinit(&frame);
    xiaotai_signal_deinit(&stopped);
    xiaotai_signal_deinit(&tick);
    xiaotai_signal_deinit(&resume);
    xiaotai_signal_deinit(&dialing);
}
