// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai/presence.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mem_host.h"
#include "xiaotai_mqtt_host.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdatomic.h>

/* Keep the frozen caller signatures under compile-time checks. */
#define CHECK_CLOUD_SIGNATURE(name, ...) \
    _Static_assert(_Generic(&xiaotai_cloud_service_##name, \
                            xiaotai_err_t (*)(xiaotai_cloud_service_session *, __VA_ARGS__): 1, default: 0), #name)
CHECK_CLOUD_SIGNATURE(session_login_with_client_id, const xiaotai_cloud_service_login_fields *,
                      const char *, uint32_t);
CHECK_CLOUD_SIGNATURE(contacts, xiaotai_cloud_service_contact *, size_t, xiaotai_cloud_service_contact_stats *);
CHECK_CLOUD_SIGNATURE(ai_access, xiaotai_cloud_service_access *);
CHECK_CLOUD_SIGNATURE(rtc_start, xiaotai_cloud_service_rtc_mode, uint64_t);
CHECK_CLOUD_SIGNATURE(rtc_connect, uint64_t, xiaotai_cloud_service_access_ref);
CHECK_CLOUD_SIGNATURE(online_snapshot, xiaotai_cloud_service_online_stats *);
#undef CHECK_CLOUD_SIGNATURE

_Static_assert(sizeof(((xiaotai_cloud_service_contact *)0)->id) == 65 &&
               sizeof(((xiaotai_cloud_service_contact *)0)->name) == 65 &&
               sizeof(((xiaotai_cloud_service_contact *)0)->number) == 21, "contact capacities include NUL");
_Static_assert(sizeof(((xiaotai_cloud_service_rtc_event *)0)->generation) == sizeof(uint64_t),
               "RTC events must preserve the full caller generation");
_Static_assert(XIAOTAI_CLOUD_SERVICE_RTC_IDLE != XIAOTAI_CLOUD_SERVICE_RTC_LISTEN &&
               XIAOTAI_CLOUD_SERVICE_RTC_IDLE != XIAOTAI_CLOUD_SERVICE_RTC_DIAL &&
               XIAOTAI_CLOUD_SERVICE_RTC_LISTEN != XIAOTAI_CLOUD_SERVICE_RTC_DIAL, "distinct RTC intents");

static atomic_bool hold_sub, hold_renew, renewed;
static atomic_bool hold_worker, paused, elapsed, hold_http, stalled, returned;
static const char *reply;
static void await_flag(atomic_bool *flag);

static void regression(const char *name);

#include <pthread.h>
#include "xiaotai_os_host.h"

#include <string.h>

static pthread_mutex_t fixture = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool pause_reject, rejecting;
static bool synced, stamp, busy;
static atomic_int renewals, heartbeat, nonce_calls;
static atomic_uint cloud_renew_creates, bind_guest_creates, room_renew_creates, cloud_rtc_creates;
static atomic_bool mem_audit_active;
static atomic_uint mem_internal_calls, mem_internal_large_calls, mem_bulk_calls, mem_bulk_large_calls;
static atomic_size_t mem_internal_bytes, mem_internal_max_bytes, mem_bulk_bytes, mem_bulk_max_bytes;
static atomic_size_t mem_bulk_small_bytes;
static _Thread_local unsigned in_port_alloc;
static _Thread_local size_t bulk_calloc_items;
_Thread_local size_t cloud_test_bulk_bytes;

typedef struct {
    unsigned internal_calls, internal_large_calls, bulk_calls, bulk_large_calls;
    size_t internal_bytes, internal_max_bytes, bulk_bytes, bulk_max_bytes;
} cloud_test_mem_audit_t;

void cloud_test_mem_audit_snapshot(cloud_test_mem_audit_t *out)
{
    out->internal_calls = atomic_load(&mem_internal_calls);
    out->internal_large_calls = atomic_load(&mem_internal_large_calls);
    out->internal_bytes = atomic_load(&mem_internal_bytes);
    out->internal_max_bytes = atomic_load(&mem_internal_max_bytes);
    out->bulk_calls = atomic_load(&mem_bulk_calls);
    out->bulk_large_calls = atomic_load(&mem_bulk_large_calls);
    out->bulk_bytes = atomic_load(&mem_bulk_bytes);
    out->bulk_max_bytes = atomic_load(&mem_bulk_max_bytes);
}

static void mem_audit_reset(bool active)
{
    atomic_store(&mem_audit_active, false);
    atomic_store(&mem_internal_calls, 0U);
    atomic_store(&mem_internal_large_calls, 0U);
    atomic_store(&mem_internal_bytes, 0U);
    atomic_store(&mem_internal_max_bytes, 0U);
    atomic_store(&mem_bulk_calls, 0U);
    atomic_store(&mem_bulk_large_calls, 0U);
    atomic_store(&mem_bulk_bytes, 0U);
    atomic_store(&mem_bulk_small_bytes, 0U);
    atomic_store(&mem_bulk_max_bytes, 0U);
    atomic_store(&mem_audit_active, active);
}

static void mem_audit_record(xiaotai_mem_kind_t kind, size_t total)
{
    if (kind == XIAOTAI_MEM_BULK && !in_port_alloc) cloud_test_bulk_bytes += total;
    if (!atomic_load(&mem_audit_active) || in_port_alloc > 0U)
        return;
    if (kind == XIAOTAI_MEM_INTERNAL) {
        atomic_fetch_add(&mem_internal_calls, 1U);
        atomic_fetch_add(&mem_internal_bytes, total);
        size_t prev = atomic_load(&mem_internal_max_bytes);
        while (total > prev && !atomic_compare_exchange_weak(&mem_internal_max_bytes, &prev, total))
            ;
        if (total >= 1024U)
            atomic_fetch_add(&mem_internal_large_calls, 1U);
    } else if (kind == XIAOTAI_MEM_BULK) {
        atomic_fetch_add(&mem_bulk_calls, 1U);
        atomic_fetch_add(&mem_bulk_bytes, total);
        if (total >= 1024U)
            atomic_fetch_add(&mem_bulk_large_calls, 1U);
        else
            atomic_fetch_add(&mem_bulk_small_bytes, total);
        size_t prev = atomic_load(&mem_bulk_max_bytes);
        while (total > prev && !atomic_compare_exchange_weak(&mem_bulk_max_bytes, &prev, total))
            ;
    }
}

void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size);
void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (count != 0U && size > SIZE_MAX / count)
        return NULL;
    if (kind == XIAOTAI_MEM_BULK && atomic_load(&mem_audit_active) && !in_port_alloc)
        bulk_calloc_items += count;
    mem_audit_record(kind, count * size);
    return __real_xiaotai_mem_calloc(kind, count, size);
}

atomic_bool mock_has_external;
atomic_bool mock_fail_large_pool_once;
atomic_uint mock_video_pool_attempts;

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    /* Count attempts before failure injection, including fallback. */
    if (kind == XIAOTAI_MEM_BULK && (size == 2U * 65536U || size == 2U * 131072U))
        atomic_fetch_add(&mock_video_pool_attempts, 1U);
    if (kind == XIAOTAI_MEM_BULK && size == 2U * 131072U &&
        atomic_exchange(&mock_fail_large_pool_once, false)) {
        return NULL;
    }
    mem_audit_record(kind, size);
    return __real_xiaotai_mem_alloc(kind, size);
}

bool __real_xiaotai_mem_has_external(void);
bool __wrap_xiaotai_mem_has_external(void)
{
    return atomic_load(&mock_has_external) || __real_xiaotai_mem_has_external();
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (cfg && cfg->name) {
        if (!strcmp(cfg->name, "cloud_renew")) {
            assert(cfg->stack == XIAOTAI_MEM_BULK);
            assert(cfg->stack_bytes == (atomic_load(&mock_has_external) ? 12288U : 6144U));
            atomic_fetch_add(&cloud_renew_creates, 1U);
        } else if (!strcmp(cfg->name, "bind_guest")) {
            assert(cfg->stack == XIAOTAI_MEM_BULK);
            atomic_fetch_add(&bind_guest_creates, 1U);
        } else if (!strcmp(cfg->name, "room_renew")) {
            assert(cfg->stack == XIAOTAI_MEM_BULK);
            assert(cfg->stack_bytes == 12288U);
            atomic_fetch_add(&room_renew_creates, 1U);
        } else if (!strcmp(cfg->name, "cloud_rtc")) {
            assert(cfg->stack == XIAOTAI_MEM_BULK);
            atomic_fetch_add(&cloud_rtc_creates, 1U);
        }
    }
    return __real_xiaotai_task_create(cfg, task);
}
uint32_t __wrap_xiaotai_random(void)
{
    return (uint32_t)++nonce_calls;
}
bool __wrap_xiaotai_clock_synced(void)
{
    return synced;
}
int64_t __wrap_xiaotai_clock_unix_ms(void)
{
    return 1800000000999LL;
}
static xiaotai_cloud_service_session_options config = {
    .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
typedef xiaotai_cloud_service_selftest_result Diagnostic;
static const xiaotai_cloud_service_profile_fields sample = {
    .version = "3.0.0-dev", .chip = "model", .board = "board", .family = "demo", .hw_rev = "1"};
static atomic_uint http_calls, hangup_calls;
static const char *expected_call_path;
extern atomic_uint diagnostic_events;
static xiaotai_cloud_service_session *during_login;
static const char *services_document;

static void diagnostic_error(const xiaotai_cloud_service_session *s,
                             const xiaotai_cloud_service_session_options *opts,
                             const xiaotai_cloud_service_profile_fields *f, xiaotai_err_t expected)
{
    Diagnostic r;
    memset(&r, 1, sizeof r);
    assert(xiaotai_cloud_service_selftest(s, opts, f, &r) == expected);
    assert(!r.demo_code && !r.bind_reports && !r.granted && !r.logged_in && !r.profiled &&
           !r.contacts && !r.devices && !r.wechat && !r.faults_total && !r.faults_safe &&
           !r.requests && !r.refused);
}

static void diagnostic_ok(const xiaotai_cloud_service_session *s,
                          const xiaotai_cloud_service_session_options *opts)
{
    unsigned calls = http_calls, events = diagnostic_events;
    int64_t live = xiaotai_mem_host_outstanding();
    Diagnostic r;
    assert(!xiaotai_cloud_service_selftest(s, opts, &sample, &r));
    assert(r.demo_code == 482913 && r.bind_reports == 2 && r.granted && r.logged_in && r.profiled);
    assert(r.contacts == 4 && r.devices == 2 && r.wechat == 2);
    assert(r.faults_total == 16 && r.faults_safe == 16 && r.requests == 21 && !r.refused);
    assert(http_calls == calls && diagnostic_events == events && live == xiaotai_mem_host_outstanding());
}

static void diagnostics(void)
{
    diagnostic_ok(NULL, NULL);
    diagnostic_error(NULL, NULL, NULL, XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_selftest(NULL, NULL, &sample, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_mem_host_fail_nth(1);
    diagnostic_error(NULL, NULL, &sample, XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_mem_host_fail_pending());

    xiaotai_cloud_service_session_options opts = {.builtin_url = "https://base.test/path/services"};
    diagnostic_ok(NULL, &opts);
    strcpy(opts.override_base, "ftp://x");
    diagnostic_error(NULL, &opts, &sample, XIAOTAI_FAIL);
    strcpy(opts.builtin_url, "ftp://x");
    strcpy(opts.override_base, "http://base.test/");
    diagnostic_ok(NULL, &opts);
    opts.override_base[0] = 0;
    diagnostic_error(NULL, &opts, &sample, XIAOTAI_FAIL);
    opts.builtin_url[0] = 0;
    diagnostic_error(NULL, &opts, &sample, XIAOTAI_FAIL);
    xiaotai_cloud_service_profile_fields f = sample;
#define UNTERMINATED(member) do { \
        f = sample; opts = config; \
        memset(member, 'x', sizeof member); \
        diagnostic_error(NULL, &opts, &f, XIAOTAI_ERR_INVALID_SIZE); \
    } while (0)
    UNTERMINATED(opts.override_base);
    UNTERMINATED(opts.builtin_url);
    UNTERMINATED(f.version);
    UNTERMINATED(f.chip);
    UNTERMINATED(f.board);
    UNTERMINATED(f.hw_rev);
    UNTERMINATED(f.family);
#undef UNTERMINATED
    Diagnostic r;
    f = sample;
    strcpy(f.version, "next");
    assert(xiaotai_cloud_service_selftest(NULL, NULL, &f, &r) == XIAOTAI_FAIL);
    assert(r.logged_in && !r.profiled && !r.contacts && !r.faults_total && r.requests == 3);

    const char *docs[] = {"{\"device-srv\":\"ftp://x\"}", "{\"device-srv\":\"http://dev.test\"}",
                          "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"ftp://x\"}"};
    xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    for (unsigned i = 0; i < 3; ++i) {
        xiaotai_cloud_service_session *s;
        assert(!xiaotai_cloud_service_session_create(&config, &s));
        diagnostic_error(s, &config, &sample, XIAOTAI_ERR_INVALID_ARG);
        diagnostic_ok(s, NULL);
        assert(xiaotai_cloud_service_profile(s, &sample) == XIAOTAI_ERR_INVALID_STATE);
        services_document = docs[i];
        during_login = s;
        xiaotai_err_t e = xiaotai_cloud_service_session_login(s, &login, 500);
        assert(!during_login);
        services_document = NULL;
        unsigned calls = http_calls, events = diagnostic_events;
        if (!i) {
            assert(e);
            diagnostic_error(s, NULL, &sample, XIAOTAI_FAIL);
            assert(http_calls == calls && diagnostic_events == events);
            assert(!xiaotai_cloud_service_session_login(s, &login, 500));
            diagnostic_ok(s, NULL);
        } else {
            assert(!e && xiaotai_cloud_service_selftest(s, NULL, &sample, &r) == XIAOTAI_FAIL);
            assert(r.logged_in && r.profiled && !r.contacts && r.requests == 4 && !r.faults_total);
            assert(http_calls == calls && diagnostic_events == events);
        }
        assert(!xiaotai_cloud_service_profile(s, &sample));
        assert(!xiaotai_cloud_service_session_destroy(&s));
    }
}

static atomic_int login_http_status;
static const char *login_http_body;
static const char *services_document_override;

static void login_unbound_classification(void)
{
    xiaotai_cloud_service_session *s = NULL;
    xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};

    /* Discovery document missing required "device-srv" MUST NOT return XIAOTAI_ERR_NOT_FOUND
     * (which is reserved for explicit login HTTP 410 + code=6006 UNBOUND). */
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    services_document_override = "{\"mqtt-srv\":\"mqtt://broker.test\"}";
    xiaotai_err_t e = xiaotai_cloud_service_session_login(s, &login, 500);
    services_document_override = NULL;
    assert(e == XIAOTAI_ERR_INVALID_RESPONSE);

    /* Explicit HTTP 410 + code=6006 -> XIAOTAI_ERR_NOT_FOUND. */
    atomic_store(&login_http_status, 410);
    login_http_body = "{\"code\":6006,\"msg\":\"unbound\"}";
    assert(xiaotai_cloud_service_session_login(s, &login, 500) == XIAOTAI_ERR_NOT_FOUND);

    /* Ordinary HTTP 404 (plain HTML or even with code=6006), HTTP 410 without code=6006,
     * HTTP 200 with code=6006, and HTTP 500/503 MUST NOT return XIAOTAI_ERR_NOT_FOUND. */
    const struct {
        int status;
        const char *body;
    } non_unbound[] = {
        {404, "<html>404 Not Found</html>"},
        {404, "{\"code\":6006,\"msg\":\"route not found\"}"},
        {410, "{\"code\":410,\"msg\":\"gone\"}"},
        {410, "<html>410 Gone</html>"},
        {200, "{\"code\":6006,\"msg\":\"wrong status\"}"},
        {500, "{\"code\":500,\"msg\":\"server error\"}"},
        {503, "{\"code\":503,\"msg\":\"unavailable\"}"},
    };
    for (size_t i = 0; i < sizeof non_unbound / sizeof non_unbound[0]; ++i) {
        atomic_store(&login_http_status, non_unbound[i].status);
        login_http_body = non_unbound[i].body;
        e = xiaotai_cloud_service_session_login(s, &login, 500);
        assert(e == XIAOTAI_FAIL);
    }

    atomic_store(&login_http_status, 0);
    login_http_body = NULL;
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    assert(!xiaotai_cloud_service_session_destroy(&s));
}

static bool check_signed_report;
static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    ++http_calls;
    if (!strcmp(q->url, "http://call.test/v1/call/hangup")) ++hangup_calls;
    if (expected_call_path) {
        bool authorized = false;
        for (size_t i = 0; i < q->header_count; ++i)
            if (!strcmp(q->headers[i].name, "Authorization") && !strcmp(q->headers[i].value, "Bearer test"))
                authorized = true;
        if (!authorized || q->method != XIAOTAI_HTTP_POST || strcmp(q->url, expected_call_path)) abort();
        if (strstr(q->url, "/hangup")) {
            char body[256] = {0};
            if (q->body_size >= sizeof body) abort();
            memcpy(body, q->body, q->body_size);
            if (!strstr(body, "\"room_id\":\"shared-room\"")) abort();
        }
    }
    if (check_signed_report && strstr(q->url, "/report")) {
        bool device = false, signature = false;
        for (size_t i = 0; i < q->header_count; ++i) {
            if (!strcmp(q->headers[i].name, "X-Device-Id"))
                device = !strcmp(q->headers[i].value, "peer");
            if (!strcmp(q->headers[i].name, "X-Signature"))
                signature = q->headers[i].value[0] != 0;
        }
        assert(device && signature);
    }
    if (strstr(q->url, "/presence")) {
        assert(!strcmp(q->url, "http://call.test/v1/call/group/device/presence") &&
               q->method == XIAOTAI_HTTP_POST);
        char text[512] = {0};
        assert(q->body_size < sizeof text);
        memcpy(text, q->body, q->body_size);
        assert(strstr(text, "\"room_id\":\"abc\"") && strstr(text, "\"assignment_version\":1") &&
               strstr(text, "\"session_id\":\"0123456789abcdef0123456789abcdef\""));
        if (strstr(text, "\"state\":\"joined\"")) {
            renewals++;
            if (atomic_exchange(&hold_http, false)) {
                stalled = true;
                await_flag(&returned);
                stalled = false;
            }
        } else
            assert(strstr(text, "\"state\":\"left\""));
    }
    if (strstr(q->url, "/assignment"))
        assert(q->method == XIAOTAI_HTTP_GET && !q->body_size &&
               !strcmp(q->url, "http://call.test/v1/call/group/device/assignment"));
    if (strstr(q->url, "/device/info")) {
        static const char expected[] = "{\"device_id\":\"peer\",\"purpose\":\"call\",\"room_id\":\"abc\"}";
        assert(q->method == XIAOTAI_HTTP_POST && !strcmp(q->url, "http://call.test/v1/call/device/info"));
        assert(q->body_size == sizeof expected - 1 && !memcmp(q->body, expected, q->body_size));
    }
    if (strstr(q->url, "/reject") && pause_reject) {
        rejecting = true;
        for (int i = 0; i < 1500 && pause_reject; i++)
            xiaotai_delay_ms(1);
        assert(!pause_reject);
    }
    const char *body = "{\"code\":200,\"data\":{\"room_id\":\"abc\",\"device_id\":\"peer\",\"peer_id\":\"peer\","
                       "\"token\":\"test\",\"assignment_version\":1,\"room_code\":\"123456\"}}";
    if (strstr(q->url, "/services"))
        body = services_document_override
                   ? services_document_override
                   : "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\",\"mqtt-srv\":\"mqtt://"
                     "broker.test\"}";
    int status_override = 0;
    if (strstr(q->url, "/device/token")) {
        for (size_t i = 0; i < q->header_count; i++)
            if (!strcmp(q->headers[i].name, "X-Timestamp"))
                stamp = !strcmp(q->headers[i].value, "1800000000");
        status_override = atomic_load(&login_http_status);
        body = login_http_body ? login_http_body : "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    }
    if (strstr(q->url, "/report"))
        body = busy ? "{\"code\":40901}"
                    : "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_client_id\":\"guest\",\"temp_token\":"
                      "\"test\"}}";
    if (during_login && strstr(q->url, "/services")) {
        diagnostic_error(during_login, NULL, &sample, XIAOTAI_ERR_BUSY);
        during_login = NULL;
        body = services_document;
    }
    if (reply)
        body = reply;
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = status_override ? status_override : (strstr(body, "\"code\":40000") ? 400 : 200);
}
static xiaotai_cloud_service_report_fields report = {.fingerprint = "fixture"};
static void matrix(void);
static void signed_rebind(void);
static void extra(void);
static void bulk_heap_allocations(void);
static void wechat_cache_follows_contacts(void);
static void authenticated(xiaotai_cloud_service_session *s);
void cloud_extension_test(const char *only);
void cloud_online_wake_test(xiaotai_cloud_service_session *s);
int main(int argc, char **argv)
{
    assert(strcmp(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, "cloud.service.rtc") == 0);
    xiaotai_http_host_set_responder(respond, NULL, true);
    if (argc == 3 && !strcmp(argv[1], "extension")) {
        synced = true;
        mem_audit_reset(true);
        cloud_extension_test(argv[2]);
        atomic_store(&mem_audit_active, false);
        return 0;
    }
    if (argc == 2) {
        synced = true;
        if (!strcmp(argv[1], "extension")) {
            mem_audit_reset(true);
            cloud_extension_test(NULL);
            atomic_store(&mem_audit_active, false);
        } else if (!strcmp(argv[1], "online_wake")) {
            xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
            for (unsigned i = 0; i < 5; ++i) {
                xiaotai_cloud_service_session *s = NULL;
                assert(!xiaotai_cloud_service_session_create(&config, &s));
                assert(!xiaotai_cloud_service_session_login(s, &login, 500));
                cloud_online_wake_test(s);
            }
        } else if (!strcmp(argv[1], "bulk_heap")) bulk_heap_allocations();
        else if (!strcmp(argv[1], "wechat_cache")) wechat_cache_follows_contacts();
        else regression(argv[1]);
        return 0;
    }
    xiaotai_cloud_service_session *s = NULL;
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    assert(xiaotai_cloud_service_session_login(s, &login, 500) == XIAOTAI_ERR_INVALID_STATE && !stamp);
    synced = true;
    assert(!xiaotai_cloud_service_session_login(s, &login, 500) && stamp && nonce_calls == 2);
    diagnostic_ok(s, NULL);
    authenticated(s);
    diagnostics();
    login_unbound_classification();
    assert(!xiaotai_cloud_service_session_destroy(&s) && !s);
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    char code[17];
    xiaotai_cloud_service_expiry expiry;
    busy = true;
    assert(xiaotai_cloud_service_bind_report(s, &report, 500) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) == XIAOTAI_ERR_INVALID_STATE);
    busy = false;
    assert(!xiaotai_cloud_service_bind_report(s, &report, 500));
    busy = true;
    assert(xiaotai_cloud_service_bind_report(s, &report, 500) == XIAOTAI_ERR_BUSY);
    diagnostic_ok(s, NULL);
    assert(!xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) && !strcmp(code, "123456") &&
           !expiry.known && !expiry.remaining_ms);
    assert(!xiaotai_cloud_service_session_destroy(&s));
    matrix();
    signed_rebind();
    extra();
    const char *cases[] = {"entry",  "queued", "deadline", "marker", "caller_first", "cutoff", "report",
                           "fields", "slow",   "protocol", "reference", "room", "refused", "disconnected", "cancelled"};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++)
        regression(cases[i]);
    mem_audit_reset(true);
    cloud_extension_test(NULL);
    atomic_store(&mem_audit_active, false);
    assert(atomic_load(&mem_internal_large_calls) == 0U);
    assert(atomic_load(&mem_bulk_large_calls) >= 10U);
    bulk_heap_allocations();
    wechat_cache_follows_contacts();
    assert(atomic_load(&cloud_renew_creates) > 0U);
    assert(atomic_load(&bind_guest_creates) > 0U);
    assert(atomic_load(&room_renew_creates) > 0U);
    assert(atomic_load(&cloud_rtc_creates) > 0U);
    return 0;
}

typedef xiaotai_mqtt_t Client;
typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_service_bind_reason Reason;
typedef xiaotai_cloud_service_delivery Delivery;
typedef xiaotai_cloud_service_grant_ref Grant;
static Client *guest;
enum { IN_COPY = 1, IN_QUEUE, ACK_PENDING, WRONG_ERROR, MATCH_ERROR, NO_ACK, CALLER_FIRST };
static atomic_int race;
static atomic_bool marker, grant_ready, notified, rearmed, advanced, sealed;
static atomic_bool entered, resume, armed, wake_requested;
static void await_flag(atomic_bool *flag)
{
    for (int i = 0; i < 1500 && !atomic_load(flag); i++)
        xiaotai_delay_ms(1);
    assert(atomic_load(flag));
}
static atomic_int opens, publishes;
static atomic_bool failed_stop;
static int sub = 1;
static enum {
    NORMAL,
    WRONG_ID,
    LATE,
    DISCONNECT_FIRST,
    CONFIRM_FIRST,
    START_HOLD,
    CREATE_FULL,
    FULL_OUTBOX,
    OVERFLOW
} scenario;
static xiaotai_mqtt_handler_t original;
static void intercept(void *ctx, const xiaotai_mqtt_event_t *event)
{
    xiaotai_mqtt_event_t copy = *event;
    if (event->kind == XIAOTAI_MQTT_SUBSCRIBED && (race == WRONG_ERROR || race == MATCH_ERROR)) {
        xiaotai_mqtt_event_t err = {.kind = XIAOTAI_MQTT_ERROR,
                                    .error = XIAOTAI_MQTT_ERROR_PROTOCOL,
                                    .message_id = copy.message_id + (race == WRONG_ERROR)};
        original(ctx, &err);
    }
    if (event->kind == XIAOTAI_MQTT_PUBLISHED) {
        xiaotai_mqtt_event_t offline = {.kind = XIAOTAI_MQTT_DISCONNECTED};
        if (scenario == WRONG_ID)
            copy.message_id++;
        if (scenario == LATE)
            xiaotai_os_host_advance_us(1000000);
        if (scenario == DISCONNECT_FIRST)
            original(ctx, &offline);
        original(ctx, &copy);
        if (scenario == CONFIRM_FIRST)
            original(ctx, &offline);
    } else {
        if (event->kind == XIAOTAI_MQTT_SUBSCRIBED && scenario == OVERFLOW) {
            xiaotai_mqtt_event_t wake = {.kind = XIAOTAI_MQTT_WAKE};
            for (int i = 0; i < 20; i++)
                original(ctx, &wake);
        }
        original(ctx, event);
    }
}
static xiaotai_err_t injection;
static bool drop, disconnect_now, auto_grant;
static const char frame[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"peer\",\"device_key\":\"secret\"}}";
static const char conflict[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"peer\",\"device_key\":\"secreT\"}}";

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
                                                      const xiaotai_mqtt_create_options_t *, Client **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
                                                      const xiaotai_mqtt_create_options_t *o, Client **out)
{
    assert(o->reconnect == XIAOTAI_MQTT_RECONNECT_DISABLED);
    assert(!strcmp(c->username, "guest") && !strcmp(c->client_id, "guest") && !strcmp(c->password, "test"));
    opens++;
    if (scenario == CREATE_FULL)
        return XIAOTAI_ERR_NO_MEM;
    xiaotai_mqtt_config_t copy = *c;
    if (scenario == FULL_OUTBOX)
        copy.outbox_limit_bytes = 1;
    if (!original)
        original = c->handler;
    assert(original == c->handler);
    copy.handler = intercept;
    ++in_port_alloc;
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(&copy, o, out);
    --in_port_alloc;
    if (!e) {
        guest = *out;
        if (scenario == START_HOLD)
            xiaotai_mqtt_host_pause(guest, MQTT_HOST_START, true);
        uint8_t qos = (uint8_t)sub;
        assert(!xiaotai_mqtt_host_suback(guest, sub >= 0, &qos, sub >= 0 ? 1 : 0));
    }
    return e;
}
static bool presence_stop_fail_once, presence_destroy_fail_once;
static unsigned presence_stop_calls;
xiaotai_err_t __real_xiaotai_presence_stop(xiaotai_presence_t *);
xiaotai_err_t __wrap_xiaotai_presence_stop(xiaotai_presence_t *p)
{
    presence_stop_calls++;
    if (presence_stop_fail_once) {
        presence_stop_fail_once = false;
        return XIAOTAI_ERR_BUSY;
    }
    return __real_xiaotai_presence_stop(p);
}
xiaotai_err_t __real_xiaotai_presence_destroy(xiaotai_presence_t *);
xiaotai_err_t __wrap_xiaotai_presence_destroy(xiaotai_presence_t *p)
{
    if (presence_destroy_fail_once) {
        presence_destroy_fail_once = false;
        return XIAOTAI_ERR_BUSY;
    }
    return __real_xiaotai_presence_destroy(p);
}

xiaotai_err_t __real_xiaotai_mqtt_wait_stopped(Client *, xiaotai_mqtt_stop_ticket_t, uint32_t);
xiaotai_err_t __wrap_xiaotai_mqtt_wait_stopped(Client *c, xiaotai_mqtt_stop_ticket_t ticket, uint32_t ms)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_wait_stopped(c, ticket, ms);
    if (e == XIAOTAI_FAIL)
        failed_stop = true;
    return e;
}
static void feed(Client *c, const char *data)
{
    pthread_mutex_lock(&fixture);
    size_t splits[] = {1, strlen(data) - 1};
    assert(!xiaotai_mqtt_host_message(c, "device/guest/cmd", data, strlen(data), 1, 5, false, false, splits,
                                      strlen(data) == 1 ? 1 : 2));
    assert(!xiaotai_mqtt_host_flush(c, 500));
    pthread_mutex_unlock(&fixture);
}
xiaotai_err_t __real_xiaotai_mqtt_subscribe(Client *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(Client *c, const xiaotai_mqtt_topic_t *topics, size_t n, int32_t *id)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, topics, n, id);
    if (!strcmp(topics->topic, "device/guest/cmd")) {
        assert(n == 1 && topics->qos == 1);
        if (hold_sub && sub < 0)
            assert(!xiaotai_mqtt_host_disconnect(c));
        if (scenario == OVERFLOW || hold_sub)
            assert(!xiaotai_mqtt_host_flush(c, 500));
        if (auto_grant)
            feed(c, frame);
    }
    return e;
}
xiaotai_err_t __real_xiaotai_mqtt_publish(Client *, const char *, const void *, size_t, uint8_t,
                                          xiaotai_mqtt_send_t, int32_t *);
atomic_uint room_acks;
size_t profile_bytes;
xiaotai_err_t profile_error;
xiaotai_err_t __wrap_xiaotai_mqtt_publish(Client *c, const char *topic, const void *data, size_t n, uint8_t qos,
                                          xiaotai_mqtt_send_t mode, int32_t *id)
{
    const char prefix[] = "{\"type\":\"device.profile\",";
    if (n >= sizeof prefix && !memcmp(data, prefix, sizeof prefix - 1)) {
        assert(!strcmp(topic, "device/sn_fixture/ack") && qos == 1 && mode == XIAOTAI_MQTT_SEND_QUEUED);
        assert(((const char *)data)[n - 1] == '}' && !memchr(data, 0, n));
        extern char http_profile[];
        assert(n == sizeof prefix - 2 + strlen(http_profile));
        assert(!memcmp((const char *)data + sizeof prefix - 1, http_profile + 1, strlen(http_profile) - 1));
        profile_bytes = n;
        if (profile_error) return profile_error;
    }
    const char ack[] = "{\"request_id\":\"uuid\",\"ack\":true}";
    if (!strcmp(topic, "device/sn_fixture/ack") && n == sizeof ack - 1 && !memcmp(data, ack, n)) {
        assert(qos == 1 && mode == XIAOTAI_MQTT_SEND_QUEUED);
        room_acks++;
    }
    if (qos == 0 && strstr(topic, "/up"))
        heartbeat++;
    if (mode == XIAOTAI_MQTT_SEND_NOW) {
        assert(!strcmp(topic, "device/guest/ack") && qos == 1 && n == 12 && !memcmp(data, "{\"ack\":true}", 12));
        publishes++;
        if (race == IN_COPY || race == IN_QUEUE)
            resume = true;
        if (race == ACK_PENDING)
            armed = true;
        if (injection)
            return injection;
        xiaotai_mqtt_host_puback(c, !drop && race != NO_ACK && race != CALLER_FIRST);
    }
    xiaotai_err_t e = __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
    if (mode == XIAOTAI_MQTT_SEND_NOW) {
        if (race == CALLER_FIRST) {
            await_flag(&notified);
            xiaotai_os_host_advance_us(2000000);
            advanced = true;
            await_flag(&sealed);
            return e;
        }
        if (race == ACK_PENDING || race == NO_ACK) {
            // A virtual jump changes left_ms(), not the real condition wait.
            // Let the caller consume the grant signal and recheck its budget first.
            await_flag(&rearmed);
            if (race == ACK_PENDING)
                await_flag(&entered);
            else
                armed = true;
            xiaotai_os_host_advance_us(2000000);
            return e;
        }
        assert(!xiaotai_mqtt_host_flush(c, 500));
        if (scenario == FULL_OUTBOX) {
            xiaotai_mqtt_stats_t stats;
            xiaotai_mqtt_stats(c, &stats);
            assert(e == XIAOTAI_ERR_NO_MEM && !*id && stats.outbox_full == 1 && !stats.published);
        }
        if (disconnect_now)
            assert(!xiaotai_mqtt_host_disconnect(c));
    }
    return e;
}

static void release(Session **s)
{
    for (int i = 0; i < 1000; i++) {
        xiaotai_err_t e = xiaotai_cloud_service_session_destroy(s);
        if (!e)
            return;
        assert(e == XIAOTAI_ERR_BUSY);
        xiaotai_delay_ms(1);
    }
    assert(0);
}
static Session *new_session(void)
{
    Session *s = NULL;
    busy = false;
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    assert(!xiaotai_cloud_service_bind_report(s, &report, 500));
    return s;
}
static Session *receive(Grant *ref)
{
    Session *s = new_session();
    Reason reason;
    assert(!xiaotai_cloud_service_bind_open(s, 500, &reason) && !reason);
    assert(xiaotai_mqtt_host_subscriptions(guest) == 1);
    feed(guest, frame);
    if (race == NO_ACK || race == ACK_PENDING || race == CALLER_FIRST)
        await_flag(&grant_ready);
    assert(!xiaotai_cloud_service_bind_receive(s, 500, ref, &reason));
    xiaotai_cloud_service_identity got;
    assert(!xiaotai_cloud_service_bind_read_identity(s, *ref, &got) && !strcmp(got.device_id, "peer"));
    xiaotai_cloud_service_identity_clear(&got);
    assert(!got.device_key[0]);
    return s;
}
/* The caller deleted the room. A late END remains a business failure at
 * the API boundary, terminal for the notice worker, with login intact. */
static void check_late_hangup(Session *callee)
{
    Session *caller = NULL;
    xiaotai_cloud_service_login_fields login = {.identity = {"caller", "test"}, .fingerprint = "fixture"};
    uint64_t generation, after;
    xiaotai_cloud_service_online_stats stats;
    if (xiaotai_cloud_service_session_create(&config, &caller) ||
        xiaotai_cloud_service_session_login(caller, &login, 500) ||
        xiaotai_cloud_service_online_generation(callee, &generation) || !generation) abort();

    const unsigned before = http_calls, ends = hangup_calls;
    expected_call_path = "http://call.test/v1/call/hangup";
    reply = "{\"code\":200}";
    if (xiaotai_cloud_service_call_hangup(caller, "shared-room") ||
        http_calls != before + 1 || hangup_calls != ends + 1) abort();
    reply = "{\"code\":40400}";
    if (xiaotai_cloud_service_call_hangup(callee, "shared-room") != XIAOTAI_FAIL ||
        http_calls != before + 2 || hangup_calls != ends + 2) abort();

    char room[64];
    expected_call_path = "http://call.test/v1/call/request";
    reply = "{\"code\":200,\"data\":{\"room_id\":\"next-room\"}}";
    if (xiaotai_cloud_service_call_request(callee, "peer", false, room, sizeof room) ||
        strcmp(room, "next-room") || http_calls != before + 3 || hangup_calls != ends + 2 ||
        xiaotai_cloud_service_online_generation(callee, &after) || after != generation ||
        xiaotai_cloud_service_online_snapshot(callee, &stats) || !stats.connected) abort();
    reply = expected_call_path = NULL;
    if (xiaotai_cloud_service_session_destroy(&caller)) abort();
}

static void check_call_lock_response(Session *s)
{
    char room[64] = "previous";
    const unsigned before = http_calls, ends = hangup_calls;
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    if (!log || saved < 0 || dup2(fileno(log), STDERR_FILENO) < 0) abort();
    reply = "{\"code\":40202,\"message\":\"PRIVATE_MESSAGE\",\"data\":{\"room_id\":\"PRIVATE_ROOM\"}}";
    const xiaotai_err_t err = xiaotai_cloud_service_call_request(s, "peer", false, room, sizeof room);
    if (err != XIAOTAI_FAIL || room[0] || http_calls != before + 1 || hangup_calls != ends) abort();
    reply = "{\"code\":403,\"message\":\"PRIVATE_MESSAGE\"}";
    if (!xiaotai_cloud_service_call_cancel(s, "PRIVATE_ROOM") ||
        !xiaotai_cloud_service_call_reject(s, "PRIVATE_ROOM") ||
        !xiaotai_cloud_service_call_hangup(s, "PRIVATE_ROOM")) abort();
    reply = NULL;
    fflush(stderr);
    if (dup2(saved, STDERR_FILENO) < 0) abort();
    close(saved);
    rewind(log);
    char text[2048] = {0};
    if (!fread(text, 1, sizeof text - 1, log) || ferror(log)) abort();
    fclose(log);
    if (!strstr(text, "call request conflict") || !strstr(text, "code=40202") ||
        !strstr(text, "END /v1/call/cancel") ||
        !strstr(text, "END /v1/call/reject") || !strstr(text, "END /v1/call/hangup") ||
        strstr(text, "PRIVATE_")) {
        fprintf(stderr, "unexpected call diagnostics: %s\n", text);
        abort();
    }
}

static void authenticated(Session *s)
{
    xiaotai_cloud_service_profile_fields f = {.version = "3.0.0-rc.2", .chip = "model", .board = "board"};
    assert(!xiaotai_cloud_service_profile(s, &f));
    memset(f.board, 'b', sizeof f.board);
    assert(xiaotai_cloud_service_profile(s, &f) == XIAOTAI_ERR_INVALID_SIZE);
    f.board[47] = 0;
    assert(!xiaotai_cloud_service_profile(s, &f));
    f.board[0] = (char)0xff;
    assert(xiaotai_cloud_service_profile(s, &f) == XIAOTAI_ERR_INVALID_ARG);
    f.board[0] = 'b';
    strcpy(f.version, "01.0.0");
    assert(xiaotai_cloud_service_profile(s, &f) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_cloud_service_room_join(s, "123456", "0123"));
    assert(!xiaotai_cloud_service_room_create(s, "1234"));
    xiaotai_cloud_service_link l = {.session_id = "0123456789abcdef0123456789abcdef"};
    assert(!xiaotai_cloud_service_room_assignment(s, &l.room) && l.room.assigned);
    xiaotai_cloud_service_access access;
    assert(!xiaotai_cloud_service_room_connect(s, &l, &access) && access.heartbeat_s == 30);
    assert(!xiaotai_cloud_service_room_presence(s, &l, XIAOTAI_CLOUD_SERVICE_JOINED));
    assert(!xiaotai_cloud_service_room_presence(s, &l, XIAOTAI_CLOUD_SERVICE_LEFT));
    assert(!xiaotai_cloud_service_room_leave(s, &l.room));
    assert(!xiaotai_cloud_service_call_info(s, "peer", "abc", &access) && !access.heartbeat_s);
    char room[64];
    assert(!xiaotai_cloud_service_call_request(s, "peer", true, room, sizeof room) && !strcmp(room, "abc"));
    assert(!xiaotai_cloud_service_call_reject(s, room));
    assert(!xiaotai_cloud_service_call_cancel(s, room));
    assert(!xiaotai_cloud_service_call_hangup(s, room));
}
static void matrix(void)
{
    Reason reason;
    Delivery out;
    Grant ref;
    Session *s;
    xiaotai_cloud_service_identity expected = {"peer", "secret"};
    for (sub = -1; sub <= 128; sub += sub == 0 ? 128 : 1) {
        s = new_session();
        assert(xiaotai_cloud_service_bind_open(s, 100, &reason) ==
               (sub < 0 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_INVALID_RESPONSE));
        if (sub >= 0)
            assert(reason == XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
        release(&s);
    }
    sub = 1;
    const char *bad[] = {
        "{", "{\"type\":\"auth_grant\"}",
        "{\"type\":\"auth_grant\",\"payload\":{\"device_key\":\"x\",\"device_id\":\"x\",\"device_id\":\"x\"}}"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        s = new_session();
        assert(!xiaotai_cloud_service_bind_open(s, 500, &reason));
        feed(guest, bad[i]);
        assert(xiaotai_cloud_service_bind_receive(s, 500, &ref, &reason) == XIAOTAI_ERR_INVALID_RESPONSE &&
               reason == XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
        release(&s);
    }
    s = receive(&ref);
    feed(guest, conflict);
    assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &reason) == XIAOTAI_ERR_INVALID_RESPONSE &&
           reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH && out == XIAOTAI_CLOUD_SERVICE_NOT_SENT &&
           !publishes);
    release(&s);
    const xiaotai_err_t errors[] = {XIAOTAI_ERR_NO_MEM, XIAOTAI_ERR_INVALID_ARG, XIAOTAI_ERR_INVALID_STATE,
                                    XIAOTAI_FAIL, 0};
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; i++) {
        s = receive(&ref);
        feed(guest, frame);
        injection = errors[i];
        assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &reason) ==
               (injection == XIAOTAI_ERR_INVALID_STATE ? XIAOTAI_FAIL : injection));
        assert(out == (!injection                  ? XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED
                       : injection == XIAOTAI_FAIL ? XIAOTAI_CLOUD_SERVICE_UNKNOWN
                                                   : XIAOTAI_CLOUD_SERVICE_NOT_SENT));
        if (!injection) {
            int before = opens;
            assert(xiaotai_cloud_service_bind_retry(s, ref, &expected, XIAOTAI_CLOUD_SERVICE_SAVED, 500, &out,
                                                    &reason) == XIAOTAI_ERR_INVALID_STATE &&
                   out == XIAOTAI_CLOUD_SERVICE_NOT_SENT && before == opens);
        }
        release(&s);
    }
    s = receive(&ref);
    drop = true;
    assert(xiaotai_cloud_service_bind_confirm(s, ref, 40, &out, &reason) == XIAOTAI_ERR_TIMEOUT &&
           out == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
    xiaotai_cloud_service_identity other = {"peer", "wrong"};
    assert(xiaotai_cloud_service_bind_retry(s, ref, &other, XIAOTAI_CLOUD_SERVICE_SAVED, 500, &out, &reason) ==
               XIAOTAI_ERR_INVALID_RESPONSE &&
           reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH && out == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
    release(&s);
    for (int pending = 0; pending < 2; pending++) {
        s = receive(&ref);
        failed_stop = false;
        xiaotai_mqtt_host_fail_stop(guest, false);
        if (pending)
            assert(!xiaotai_mqtt_host_disconnect(guest));
        else {
            disconnect_now = true;
            assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &reason) == XIAOTAI_FAIL &&
                   out == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
            disconnect_now = false;
        }
        for (int j = 0; j < 1000 && !failed_stop; j++)
            xiaotai_delay_ms(1);
        assert(failed_stop);
        int before = opens, prior = publishes;
        xiaotai_cloud_service_save_state state =
            pending ? XIAOTAI_CLOUD_SERVICE_SAVE_PENDING : XIAOTAI_CLOUD_SERVICE_SAVED;
        assert(xiaotai_cloud_service_bind_retry(s, ref, &expected, state, 500, &out, &reason) ==
                   XIAOTAI_ERR_BUSY &&
               out == XIAOTAI_CLOUD_SERVICE_NOT_SENT && before == opens);
        drop = false;
        auto_grant = true;
        xiaotai_mqtt_host_allow_retry(guest);
        xiaotai_err_t e = XIAOTAI_ERR_BUSY;
        for (int j = 0; j < 1000 && e == XIAOTAI_ERR_BUSY; j++) {
            xiaotai_delay_ms(1);
            e = xiaotai_cloud_service_bind_retry(s, ref, &expected, state, 500, &out, &reason);
        }
        assert(!e && opens == before + 1);
        if (pending) {
            assert(out == XIAOTAI_CLOUD_SERVICE_NOT_SENT && publishes == prior);
            assert(!xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &reason));
        }
        assert(out == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED && publishes == prior + 1);
        auto_grant = false;
        release(&s);
    }
}

// The test peer borrows a pointer only until it hands the message to the
// owner. Serialize that observation with shutdown, never with the handler.
xiaotai_err_t __real_xiaotai_mqtt_request_stop(Client *, xiaotai_mqtt_stop_ticket_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_request_stop(Client *c, xiaotai_mqtt_stop_ticket_t *t)
{
    pthread_mutex_lock(&fixture);
    xiaotai_err_t e = __real_xiaotai_mqtt_request_stop(c, t);
    pthread_mutex_unlock(&fixture);
    return e;
}
static unsigned fallback;
xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, Client **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *c, Client **out)
{
    if (!strcmp(c->client_id, "guest")) {
        assert(c->reconnect_ms >= config.bind_budget_ms + config.cleanup_margin_ms);
        fallback++;
    }
    ++in_port_alloc;
    xiaotai_err_t result = __real_xiaotai_mqtt_create(c, out);
    --in_port_alloc;
    extern Client *online_client;
    if (!result && !strcmp(c->client_id, "sn_fixture")) online_client = *out;
    return result;
}
static void *rejecting_task(void *arg)
{
    assert(!xiaotai_cloud_service_call_reject(arg, "abc"));
    return NULL;
}
static atomic_uint waits;
static atomic_int receive_result;
static void *receiving_task(void *arg)
{
    Grant ref;
    Reason reason;
    receive_result = (int)xiaotai_cloud_service_bind_receive(arg, 60000, &ref, &reason);
    return NULL;
}
// Nobody has entered the code yet. Close must not wait out the binding budget.
static void close_ends_receive(void)
{
    Session *s = new_session();
    Reason reason;
    assert(!xiaotai_cloud_service_bind_open(s, 500, &reason));
    waits = 0;
    receive_result = XIAOTAI_OK;
    pthread_t task;
    assert(!pthread_create(&task, NULL, receiving_task, s));
    for (int i = 0; i < 2000 && !waits; i++)
        xiaotai_delay_ms(1);
    assert(waits); // the receive is inside and holds the session
    assert(xiaotai_cloud_service_bind_close(s) == XIAOTAI_ERR_BUSY);
    for (int i = 0; i < 2000 && receive_result == XIAOTAI_OK; i++)
        xiaotai_delay_ms(1);
    assert(receive_result == XIAOTAI_ERR_INVALID_STATE);
    int tries = 0;
    while (xiaotai_cloud_service_bind_close(s) && ++tries < 2000)
        xiaotai_delay_ms(1);
    assert(tries < 2000);
    assert(!pthread_join(task, NULL));
    // The next attempt is not affected by the earlier close.
    assert(!xiaotai_cloud_service_bind_report(s, &report, 500));
    assert(!xiaotai_cloud_service_bind_open(s, 500, &reason));
    feed(guest, frame);
    Grant ref;
    assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &reason));
    release(&s);
}
static void timings(void);
// Hold the three process slots until close. A fourth session may not
// borrow another session's reference or start a client without a slot.
static void isolation(void)
{
    Session *held[3];
    Grant refs[3];
    for (unsigned i = 0; i < 3; ++i)
        held[i] = receive(&refs[i]);
    Session *next = new_session();
    int before = opens, sent = publishes;
    Reason reason;
    Delivery out;
    assert(xiaotai_cloud_service_bind_open(next, 500, &reason) == XIAOTAI_ERR_BUSY && opens == before);
    assert(xiaotai_cloud_service_bind_confirm(held[1], refs[0], 500, &out, &reason) == XIAOTAI_ERR_INVALID_STATE);
    assert(out == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
    for (unsigned i = 0; i < 3; ++i) {
        assert(xiaotai_cloud_service_bind_close(held[i]) == XIAOTAI_ERR_BUSY);
        release(&held[i]);
    }
    assert(!xiaotai_cloud_service_bind_open(next, 500, &reason));
    release(&next);
    assert(publishes == sent);
}
static void extra(void)
{
    timings();
    isolation();
    close_ends_receive();
    Reason reason;
    Session *s = new_session();
    char code[17];
    xiaotai_cloud_service_expiry expiry;
    assert(xiaotai_cloud_service_bind_code(s, code, 2, &expiry) == XIAOTAI_ERR_INVALID_SIZE && !code[0]);
    xiaotai_cloud_service_report_fields changed = {.fingerprint = "other"};
    busy = true;
    assert(xiaotai_cloud_service_bind_report(s, &changed, 500) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) == XIAOTAI_ERR_INVALID_STATE);
    release(&s);
    s = new_session();
    xiaotai_mqtt_host_support_disabled(false);
    assert(!xiaotai_cloud_service_bind_open(s, 500, &reason) && fallback == 1);
    xiaotai_mqtt_host_support_disabled(true);
    Grant grant;
    assert(xiaotai_cloud_service_bind_receive(s, 30, &grant, &reason) == XIAOTAI_ERR_TIMEOUT);
    /* A discarded attempt must not lend the dead code while MQTT drains. */
    if (xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) != XIAOTAI_ERR_INVALID_STATE ||
        code[0] || expiry.known) abort();
    release(&s);
    s = new_session();
    assert(!xiaotai_cloud_service_bind_close(s));
    assert(xiaotai_cloud_service_call_reject(s, "abc") == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    assert(!xiaotai_cloud_service_online_start(s, 500));
    check_late_hangup(s);
    assert(xiaotai_cloud_service_online_start(s, 500) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_os_host_advance_us(31000000);
    for (int i = 0; i < 500 && !heartbeat; i++)
        xiaotai_delay_ms(1);
    assert(heartbeat == 1);
    assert(!xiaotai_cloud_service_online_stop(s));
    xiaotai_os_host_advance_us(31000000);
    assert(heartbeat == 1);
    /* P0-2: online_stop transient failure in stop/destroy must allow retry without
     * leaking s->online or leaving login/online_start permanently BUSY. */
    assert(!xiaotai_cloud_service_online_start(s, 500));
    presence_stop_fail_once = true;
    assert(xiaotai_cloud_service_online_stop(s) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_session_login(s, &login, 500) == XIAOTAI_ERR_BUSY);
    presence_destroy_fail_once = true;
    const unsigned stops_before_destroy_retry = presence_stop_calls;
    assert(xiaotai_cloud_service_online_stop(s) == XIAOTAI_ERR_BUSY);
    assert(presence_stop_calls == stops_before_destroy_retry + 1U);
    assert(!xiaotai_cloud_service_online_stop(s));
    /* Second retry after presence_stop already succeeded must NOT redundantly re-stop. */
    assert(presence_stop_calls == stops_before_destroy_retry + 1U);
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    assert(!xiaotai_cloud_service_online_start(s, 500));
    assert(!xiaotai_cloud_service_online_stop(s));
    pthread_t task;
    pause_reject = true;
    assert(!pthread_create(&task, NULL, rejecting_task, s));
    for (int i = 0; i < 500 && !rejecting; i++)
        xiaotai_delay_ms(1);
    assert(rejecting);
    assert(xiaotai_cloud_service_call_reject(s, "abc") == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_session_login(s, &login, 500) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_session_login_with_client_id(s, &login, "busy", 500) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_online_stop(s) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_bind_close(s) == XIAOTAI_ERR_BUSY);
    assert(!xiaotai_cloud_service_call_cancel(s, "abc"));
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_ERR_BUSY && s);
    diagnostic_error(s, NULL, &sample, XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_service_call_reject(s, "abc") == XIAOTAI_ERR_INVALID_STATE);
    pause_reject = false;
    assert(!pthread_join(task, NULL));
    release(&s);
}

static void timings(void)
{
    Reason reason;
    Grant ref;
    Delivery out;
    for (scenario = WRONG_ID; scenario <= CONFIRM_FIRST; scenario++) {
        Session *s = receive(&ref);
        xiaotai_err_t e = xiaotai_cloud_service_bind_confirm(s, ref, 60, &out, &reason);
        if (scenario == CONFIRM_FIRST)
            assert(!e && out == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
        else
            assert(e == (scenario == DISCONNECT_FIRST ? XIAOTAI_FAIL : XIAOTAI_ERR_TIMEOUT) &&
                   out == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
        release(&s);
    }
    scenario = FULL_OUTBOX;
    Session *full = receive(&ref);
    assert(xiaotai_cloud_service_bind_confirm(full, ref, 500, &out, &reason) == XIAOTAI_ERR_NO_MEM);
    assert(out == XIAOTAI_CLOUD_SERVICE_NOT_SENT && !reason);
    release(&full);
    scenario = CREATE_FULL;
    Session *s = new_session();
    assert(xiaotai_cloud_service_bind_open(s, 500, &reason) == XIAOTAI_ERR_NO_MEM && !fallback);
    release(&s);
    scenario = OVERFLOW;
    s = new_session();
    assert(xiaotai_cloud_service_bind_open(s, 500, &reason) == XIAOTAI_FAIL);
    release(&s);
    scenario = START_HOLD;
    s = new_session();
    assert(xiaotai_cloud_service_bind_open(s, 100, &reason) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_mqtt_wake(guest) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_mqtt_host_pause(guest, MQTT_HOST_START, false);
    release(&s);
    scenario = NORMAL;
    s = new_session();
    busy = true;
    xiaotai_os_host_advance_us(9000000);
    assert(xiaotai_cloud_service_bind_report(s, &report, 500) == XIAOTAI_ERR_BUSY);
    xiaotai_os_host_advance_us(2000000);
    assert(xiaotai_cloud_service_bind_open(s, 500, &reason) == XIAOTAI_ERR_INVALID_STATE);
    release(&s);
}

// Test binary only. Hold the real port owner after entry, before ring publication.
void cloud_test_probe(const char *point)
{
    if (!strcmp(point, "wait"))
        waits++;
    if (race == NO_ACK || race == ACK_PENDING || race == CALLER_FIRST) {
        // Receive sees the already-ready grant, leaving its binary signal
        // pending for confirm. Exercise both sides of the caller recheck.
        if (!strcmp(point, "grant_ready"))
            grant_ready = true;
        if (grant_ready && !strcmp(point, "notified") && !notified) {
            notified = true;
            if (race == CALLER_FIRST)
                await_flag(&advanced);
        }
        if (!strcmp(point, "wait") && notified)
            rearmed = true;
        if (!strcmp(point, "sealed"))
            sealed = true;
    }
    if (hold_renew && !strcmp(point, "renewed"))
        renewed = true;
    if ((hold_renew && !strcmp(point, "renew")) || (hold_sub && !strcmp(point, "subscription")) ||
        (hold_worker && !strcmp(point, "published"))) {
        paused = true;
        await_flag(&resume);
    }
    if ((hold_sub || hold_worker) && !strcmp(point, "elapsed"))
        elapsed = true;
    if (!race)
        return;
    if (!strcmp(point, "entry") && atomic_exchange(&armed, false)) {
        entered = true;
        await_flag(&resume);
    }
    if (!strcmp(point, "commit") && (race == IN_COPY || race == IN_QUEUE) && !entered) {
        armed = race == IN_COPY;
        assert(!xiaotai_mqtt_host_message(guest, "device/guest/cmd", conflict, strlen(conflict), 1, 9, false,
                                          false, NULL, 0));
        if (race == IN_COPY)
            await_flag(&entered);
        else {
            assert(!xiaotai_mqtt_host_flush(guest, 500));
            entered = true;
        }
    }
    if (!strcmp(point, "marker"))
        marker = true;
    if (!strcmp(point, "wake"))
        wake_requested = true;
    if (!strcmp(point, "deferred") || !strcmp(point, "await_marker"))
        resume = true;
}
// A joined response is visible before the scheduler releases its request
// slot. Wait for the public gate to admit the next operation.
#define ADMIT(expr)                                                                                               \
    do {                                                                                                          \
        xiaotai_err_t result = XIAOTAI_ERR_BUSY;                                                                  \
        for (int k = 0; k < 600 && result == XIAOTAI_ERR_BUSY; k++) {                                             \
            result = (expr);                                                                                      \
            if (result == XIAOTAI_ERR_BUSY)                                                                       \
                xiaotai_delay_ms(1);                                                                              \
        }                                                                                                         \
        assert(!result);                                                                                          \
    } while (0)

static void signed_rebind(void)
{
    xiaotai_cloud_service_identity old = {"peer", "secret"}, got;
    xiaotai_cloud_service_report_fields fields = report;
    fields.identity = &old;
    Session *s = new_session();
    Reason why;
    Grant ref;
    Delivery delivery;
    bool replace;
    char code[17];
    xiaotai_cloud_service_expiry expiry;
    unsigned calls = http_calls;
    assert(xiaotai_cloud_service_rebind_report(s, &report, 7, 500) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_rebind_report(s, &fields, 0, 500) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_rebind_report(s, &fields, 7, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(calls == http_calls && !xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry));
    assert(!xiaotai_cloud_service_bind_close(s));
    check_signed_report = true;
    assert(!xiaotai_cloud_service_rebind_report(s, &fields, 7, 500));
    calls = http_calls;
    assert(xiaotai_cloud_service_bind_report(s, &fields, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(calls == http_calls);
    busy = true;
    assert(xiaotai_cloud_service_rebind_report(s, &fields, 7, 500) == XIAOTAI_ERR_BUSY);
    assert(!xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry));
    assert(xiaotai_cloud_service_rebind_report(s, &fields, 8, 500) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) == XIAOTAI_ERR_INVALID_STATE);
    busy = false;
    const char *frames[] = {"{\"type\":\"auth_grant\"}", "{\"type\":\"auth_grant\",\"payload\":null}",
                            "{\"type\":\"auth_grant\",\"payload\":\"\"}", "{\"type\":\"auth_grant\",\"payload\":{}}",
                            frame, conflict};
    for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; ++i) {
        assert(!xiaotai_cloud_service_rebind_report(s, &fields, 7, 500));
        assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
        feed(guest, frames[i]);
        assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &why));
        calls = http_calls;
        assert(xiaotai_cloud_service_rebind_report(s, &fields, 7, 500) == XIAOTAI_ERR_BUSY && calls == http_calls);
        assert(xiaotai_cloud_service_bind_read_identity(s, ref, &got) == XIAOTAI_ERR_INVALID_STATE);
        got = old;
        replace = true;
        assert(xiaotai_cloud_service_rebind_read_identity(s, ref, 0, &got, &replace) == XIAOTAI_ERR_INVALID_ARG);
        assert(!replace && !got.device_id[0] && !got.device_key[0]);
        assert(xiaotai_cloud_service_rebind_read_identity(s, ref, 8, &got, &replace) == XIAOTAI_ERR_INVALID_STATE);
        assert(!xiaotai_cloud_service_rebind_read_identity(s, ref, 7, &got, &replace));
        assert(replace == (frames[i] == conflict) && !strcmp(got.device_id, "peer") &&
               !strcmp(got.device_key, replace ? "secreT" : "secret"));
        feed(guest, replace ? conflict : frame);
        int sent = publishes;
        assert(!xiaotai_cloud_service_bind_confirm(s, ref, 500, &delivery, &why));
        assert(delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED && publishes == sent + 1);
        ADMIT(xiaotai_cloud_service_bind_close(s));
        assert(xiaotai_cloud_service_rebind_read_identity(s, ref, 7, &got, &replace) == XIAOTAI_ERR_INVALID_STATE);
    }
    int sent = publishes;
    assert(!xiaotai_cloud_service_rebind_report(s, &fields, 7, 500));
    assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
    feed(guest, conflict);
    assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &why));
    Grant cancelled = ref;
    ADMIT(xiaotai_cloud_service_bind_close(s));
    assert(!xiaotai_cloud_service_rebind_report(s, &fields, 7, 500));
    assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
    feed(guest, conflict);
    assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &why));
    assert(xiaotai_cloud_service_rebind_read_identity(s, cancelled, 7, &got, &replace) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_service_bind_confirm(s, cancelled, 500, &delivery, &why) == XIAOTAI_ERR_INVALID_STATE);
    assert(delivery == XIAOTAI_CLOUD_SERVICE_NOT_SENT && publishes == sent);
    assert(!xiaotai_cloud_service_rebind_read_identity(s, ref, 7, &got, &replace) && replace);
    assert(!xiaotai_mqtt_host_disconnect(guest));
    auto_grant = true; // Reconnect delivers the signed old identity, not the selected candidate.
    xiaotai_err_t retry = XIAOTAI_ERR_BUSY;
    for (int j = 0; j < 500 && retry == XIAOTAI_ERR_BUSY; ++j) {
        xiaotai_delay_ms(1);
        retry = xiaotai_cloud_service_bind_retry(s, ref, &got, XIAOTAI_CLOUD_SERVICE_SAVED, 500, &delivery, &why);
    }
    auto_grant = false;
    assert(retry == XIAOTAI_ERR_INVALID_RESPONSE && why == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
    assert(delivery == XIAOTAI_CLOUD_SERVICE_NOT_SENT && publishes == sent);
    ADMIT(xiaotai_cloud_service_bind_close(s));

    const char *late[] = {frames[0], frame, "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"x\"}}",
                          "{\"type\":\"auth_grant\",\"payload\":null,\"payload\":{}}"};
    for (unsigned i = 0; i < sizeof late / sizeof late[0]; ++i) {
        assert(!xiaotai_cloud_service_rebind_report(s, &fields, 7, 500));
        assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
        feed(guest, conflict);
        assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &why));
        feed(guest, late[i]);
        Reason fault = i < 2 ? XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH : XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT;
        Grant ignored;
        for (int j = 0; j < 500; ++j) {
            assert(xiaotai_cloud_service_bind_receive(s, 500, &ignored, &why) != XIAOTAI_OK);
            if (why) break;
            xiaotai_delay_ms(1);
        }
        assert(why == fault);
        got = old;
        replace = true;
        assert(xiaotai_cloud_service_rebind_read_identity(s, ref, 7, &got, &replace) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(!got.device_id[0] && !got.device_key[0] && !replace);
        assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &delivery, &why) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(why == fault && delivery == XIAOTAI_CLOUD_SERVICE_NOT_SENT && publishes == sent);
        ADMIT(xiaotai_cloud_service_bind_close(s));
    }
    for (int i = 0; i < 2; ++i) {
        assert(!xiaotai_cloud_service_bind_report(s, &fields, 500));
        assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
        feed(guest, i ? conflict : frames[0]);
        assert(xiaotai_cloud_service_bind_receive(s, 500, &ref, &why) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(why == (i ? XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH : XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT));
        ADMIT(xiaotai_cloud_service_bind_close(s));
    }
    check_signed_report = false;
    release(&s);
}

static void review(const char *name);
static void regression(const char *name)
{
    if (!strcmp(name, "refused") || !strcmp(name, "disconnected") || !strcmp(name, "cancelled") ||
        !strcmp(name, "cutoff") || !strcmp(name, "report") || !strcmp(name, "fields") || !strcmp(name, "slow")) {
        review(name);
        return;
    }
    Reason why;
    Delivery out;
    Grant ref;
    Session *s;
    int before = publishes;
    marker = entered = resume = armed = wake_requested = false;
    if (!strcmp(name, "room")) {
        xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
        assert(!xiaotai_cloud_service_session_create(&config, &s));
        assert(!xiaotai_cloud_service_session_login(s, &login, 500));
        xiaotai_cloud_service_link link = {.session_id = "0123456789abcdef0123456789abcdef"};
        xiaotai_cloud_service_access access;
        assert(!xiaotai_cloud_service_room_assignment(s, &link.room));
        assert(!xiaotai_cloud_service_room_connect(s, &link, &access));
        renewals = 0;
        assert(!xiaotai_cloud_service_room_presence(s, &link, XIAOTAI_CLOUD_SERVICE_JOINED));
        for (int i = 0; i < 2; i++) {
            if (i)
                ADMIT(xiaotai_cloud_service_room_connect(s, &link, &access));
            else
                assert(!xiaotai_cloud_service_call_info(s, "peer", "abc", &access));
            xiaotai_os_host_advance_us(31000000);
            for (int j = 0; j < 600 && renewals < i + 2; j++)
                xiaotai_delay_ms(1);
            assert(renewals == i + 2);
        }
        assert(!xiaotai_cloud_service_call_reject(s, "abc"));
        ADMIT(xiaotai_cloud_service_online_start(s, 500));
        for (int i = 0; i < 2; i++) {
            if (i) {
                ADMIT(xiaotai_cloud_service_room_presence(s, &link, XIAOTAI_CLOUD_SERVICE_JOINED));
                ADMIT(xiaotai_cloud_service_room_leave(s, &link.room));
            } else
                ADMIT(xiaotai_cloud_service_room_presence(s, &link, XIAOTAI_CLOUD_SERVICE_LEFT));
            // Two online heartbeats witness a complete scheduler iteration.
            int target = heartbeat + 2;
            for (int t = target - 1; t <= target; t++) {
                xiaotai_os_host_advance_us(31000000);
                for (int j = 0; j < 600 && heartbeat < t; j++)
                    xiaotai_delay_ms(1);
                assert(heartbeat == t);
            }
            assert(renewals == 3 + i);
        }
    } else if (!strcmp(name, "protocol")) {
        for (race = WRONG_ERROR; race <= MATCH_ERROR; race++) {
            s = new_session();
            xiaotai_err_t e = xiaotai_cloud_service_bind_open(s, 500, &why);
            if (race == WRONG_ERROR)
                assert(!e && !why);
            else
                assert(e == XIAOTAI_ERR_INVALID_RESPONSE &&
                       why == XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
            release(&s);
        }
        race = 0;
        return;
    } else {
        grant_ready = notified = rearmed = advanced = sealed = false;
        if (!strcmp(name, "marker"))
            race = NO_ACK;
        else if (!strcmp(name, "deadline"))
            race = ACK_PENDING;
        else if (!strcmp(name, "caller_first"))
            race = CALLER_FIRST;
        s = receive(&ref);
        if (!strcmp(name, "reference")) {
            feed(guest, conflict);
            assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &why) == XIAOTAI_ERR_INVALID_RESPONSE);
            Grant invalid = ref;
            invalid.opaque[0]++;
            assert(xiaotai_cloud_service_bind_confirm(s, invalid, 500, &out, &why) == XIAOTAI_ERR_INVALID_STATE &&
                   !why && out == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
            xiaotai_cloud_service_identity expected = {"peer", "secret"};
            assert(xiaotai_cloud_service_bind_retry(s, invalid, &expected, XIAOTAI_CLOUD_SERVICE_SAVED, 500, &out,
                                                    &why) == XIAOTAI_ERR_INVALID_STATE &&
                   !why && out == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
            assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &why) == XIAOTAI_ERR_INVALID_RESPONSE &&
                   why == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        } else {
            if (!race)
                race = !strcmp(name, "entry") ? IN_COPY : IN_QUEUE;
            xiaotai_err_t e = xiaotai_cloud_service_bind_confirm(s, ref, 1000, &out, &why);
            if (race == CALLER_FIRST)
                assert(e == XIAOTAI_ERR_TIMEOUT && sealed && !rearmed && !wake_requested && !marker &&
                       out == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
            else if (race == NO_ACK)
                assert(e == XIAOTAI_ERR_TIMEOUT && wake_requested && marker && !sealed &&
                       out == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
            else if (race == ACK_PENDING)
                assert(!e && wake_requested && !sealed && out == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
            else
                assert(publishes == before && e == XIAOTAI_ERR_INVALID_RESPONSE &&
                       why == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        }
    }
    release(&s);
    race = 0;
}

static void review(const char *name)
{
    Session *s;
    Reason why;
    Grant ref;
    Delivery out;
    if (!strcmp(name, "refused") || !strcmp(name, "disconnected")) {
        bool refused = !strcmp(name, "refused");
        s = new_session();
        sub = refused ? 128 : -1;
        paused = elapsed = resume = false;
        hold_sub = true;
        int64_t start = xiaotai_time_us();
        xiaotai_err_t e = xiaotai_cloud_service_bind_open(s, 100, &why);
        int64_t spent = xiaotai_time_us() - start;
        resume = true;
        assert(paused && elapsed && spent >= 100000 && spent < 1000000);
        if (refused)
            assert(e == XIAOTAI_ERR_INVALID_RESPONSE && why == XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
        else
            assert(e == XIAOTAI_FAIL && why == XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE);
        release(&s);
        hold_sub = false;
        sub = 1;
        return;
    }
    if (!strcmp(name, "cutoff")) {
        for (int i = 0; i < 4; i++) {
            scenario = i == 1 ? WRONG_ID : i == 2 ? DISCONNECT_FIRST : i == 3 ? CONFIRM_FIRST : NORMAL;
            s = receive(&ref);
            paused = elapsed = resume = false;
            hold_worker = true;
            int64_t start = xiaotai_time_us();
            xiaotai_err_t e = xiaotai_cloud_service_bind_confirm(s, ref, 80, &out, &why);
            int64_t spent = xiaotai_time_us() - start;
            resume = true;
            hold_worker = false;
            assert(paused && elapsed && spent >= 80000 && spent < 1000000);
            if (i == 1 || i == 2)
                assert(e == (i == 1 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL) && out == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
            else
                assert(!e && out == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
            release(&s);
        }
        scenario = NORMAL;
        return;
    }
    if (!strcmp(name, "report")) {
        s = new_session();
        sub = 0;
        assert(xiaotai_cloud_service_bind_open(s, 500, &why) == XIAOTAI_ERR_INVALID_RESPONSE);
        sub = 1;
        ADMIT(xiaotai_cloud_service_bind_report(s, &report, 500));
        assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
        assert(xiaotai_cloud_service_bind_report(s, &report, 500) == XIAOTAI_ERR_BUSY);
        failed_stop = false;
        xiaotai_mqtt_host_fail_stop(guest, false);
        assert(xiaotai_cloud_service_bind_receive(s, 40, &ref, &why) == XIAOTAI_ERR_TIMEOUT);
        await_flag(&failed_stop);
        assert(xiaotai_cloud_service_bind_report(s, &report, 500) == XIAOTAI_ERR_BUSY);
        xiaotai_mqtt_host_allow_retry(guest);
        ADMIT(xiaotai_cloud_service_bind_report(s, &report, 500));
        assert(!xiaotai_cloud_service_bind_open(s, 500, &why));
        feed(guest, frame);
        assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &why));
        feed(guest, conflict);
        assert(xiaotai_cloud_service_bind_confirm(s, ref, 500, &out, &why) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(xiaotai_cloud_service_bind_report(s, &report, 500) == XIAOTAI_ERR_BUSY);
        release(&s);
        return;
    }
    xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    xiaotai_cloud_service_link l = {.session_id = "0123456789abcdef0123456789abcdef"};
    xiaotai_cloud_service_access access;
    if (!strcmp(name, "fields")) {
        check_call_lock_response(s);
        reply = "{\"code\":200,\"data\":{\"desired_state\":\"left\",\"room_id\":\"\"}}";
        assert(!xiaotai_cloud_service_room_assignment(s, &l.room) && !l.room.assigned);
        FILE *log = tmpfile();
        int saved = dup(STDERR_FILENO);
        assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
        reply = "{\"code\":200,\"data\":{\"desired_state\":\"joined\",\"room_id\":\"\",\"token\":\"NEVER_PRINT_KEY\"}}";
        assert(xiaotai_cloud_service_room_assignment(s, &l.room) == XIAOTAI_ERR_INVALID_RESPONSE);
        reply = "{\"code\":403,\"data\":{\"token\":\"NEVER_PRINT_KEY\",\"key\":\"NEVER_PRINT_KEY\"}}";
        char failed_room[64];
        assert(xiaotai_cloud_service_profile(s, &sample));
        const char *prior = reply;
        reply = "{\"code\":40000,\"message\":\"invalid parameter\",\"room_id\":\"NEVER_PRINT_KEY\"}";
        assert(xiaotai_cloud_service_profile(s, &sample));
        reply = prior;
        assert(xiaotai_cloud_service_call_request(s, "peer", false, failed_room, sizeof failed_room));
        assert(xiaotai_cloud_service_room_create(s, "0123"));
        assert(xiaotai_cloud_service_room_join(s, "123456", "0123"));
        fflush(stderr);
        assert(dup2(saved, STDERR_FILENO) >= 0);
        close(saved);
        rewind(log);
        char line[512];
        assert(fgets(line, sizeof line, log));
        assert(strstr(line, "http_status=200") && strstr(line, "has_code=1") && strstr(line, "code=200") &&
               strstr(line, "transport=0") && strstr(line, "elapsed_ms=") && strstr(line, "field=data.room_id"));
        const char *paths[] = {"/assignment", "/device/profile", "/device/profile", "/call/request", "/device/create", "/device/join"};
        unsigned logs = 0;
        do {
            assert(logs < 6 && strstr(line, paths[logs]));
            if (logs == 2)
                assert(strstr(line, "http_status=400") && strstr(line, "code=40000") && strstr(line, "msg=invalid parameter"));
            else if (logs) assert(strstr(line, "code=403"));
            if (logs == 1) assert(strstr(line, "msg="));
            ++logs;
            assert(!strstr(line, "NEVER_PRINT_KEY") && !strstr(line, "Authorization") && !strstr(line, "token"));
        } while (fgets(line, sizeof line, log));
        assert(logs == 6);
        fclose(log);
        const char *bad[] = {"{\"code\":200}", "{\"code\":200,\"data\":1}", "{\"code\":200,\"data\":[]}"};
        for (unsigned i = 0; i < 3; i++) {
            reply = bad[i];
            assert(xiaotai_cloud_service_room_assignment(s, &l.room) == XIAOTAI_ERR_INVALID_RESPONSE &&
                   !l.room.assigned);
        }
        reply = "{\"code\":200,\"data\":null}";
        assert(!xiaotai_cloud_service_room_assignment(s, &l.room) && !l.room.assigned);
        reply = "{\"code\":200,\"data\":{\"room_id\":\"abc\",\"room_code\":null,\"assignment_version\":1}}";
        assert(!xiaotai_cloud_service_room_assignment(s, &l.room) && l.room.assigned && !l.room.code[0]);
        char body[2400], room[64];
        reply = body;
        for (int n = 0; n <= 1; n++) {
            snprintf(body, sizeof body, "{\"code\":200,\"data\":{\"room_id\":\"%0*d\",\"assignment_version\":1}}",
                     63 + n, 1);
            assert(xiaotai_cloud_service_room_assignment(s, &l.room) == (n ? XIAOTAI_ERR_INVALID_RESPONSE : 0));
            assert(xiaotai_cloud_service_call_request(s, "peer", true, room, sizeof room) ==
                   (n ? XIAOTAI_ERR_INVALID_RESPONSE : 0));
            if (!n)
                assert(xiaotai_cloud_service_call_request(s, "peer", true, room, 63) == XIAOTAI_ERR_INVALID_SIZE);
            snprintf(
                body, sizeof body,
                "{\"code\":200,\"data\":{\"room_id\":\"abc\",\"room_code\":\"%0*d\",\"assignment_version\":1}}",
                7 + n, 1);
            assert(xiaotai_cloud_service_room_assignment(s, &l.room) == (n ? XIAOTAI_ERR_INVALID_RESPONSE : 0));
        }
        l.room = (xiaotai_cloud_service_room){.assigned = true, .id = "abc", .version = 1};
        for (int i = 0; i < 3; i++) {
            snprintf(body, sizeof body, "{\"code\":200,\"data\":{\"peer_id\":\"%0*d\",\"token\":\"%0*d\"}}",
                     1023 + (i == 1), 1, 1023 + (i == 2), 1);
            assert(xiaotai_cloud_service_room_connect(s, &l, &access) == (i ? XIAOTAI_ERR_INVALID_RESPONSE : 0));
        }
        reply = NULL;
    } else {
        assert(!xiaotai_cloud_service_online_start(s, 500));
        assert(!xiaotai_cloud_service_room_assignment(s, &l.room));
        assert(!xiaotai_cloud_service_room_connect(s, &l, &access));
        renewals = 0;
        assert(!xiaotai_cloud_service_room_presence(s, &l, XIAOTAI_CLOUD_SERVICE_JOINED));
        if (!strcmp(name, "cancelled")) {
            paused = resume = renewed = false;
            hold_renew = true;
            xiaotai_os_host_advance_us(31000000);
            await_flag(&paused);
            assert(!xiaotai_cloud_service_room_presence(s, &l, XIAOTAI_CLOUD_SERVICE_LEFT));
            int sent = renewals;
            resume = true;
            await_flag(&renewed);
            assert(sent == 1 && renewals == sent);
            hold_renew = false;
            release(&s);
            return;
        }
        returned = stalled = false;
        hold_http = true;
        xiaotai_os_host_advance_us(31000000);
        await_flag(&stalled);
        assert(!xiaotai_cloud_service_room_leave(s, &l.room) && stalled);
        int target = heartbeat + 1;
        xiaotai_os_host_advance_us(31000000);
        for (int j = 0; j < 600 && heartbeat < target; j++)
            xiaotai_delay_ms(1);
        assert(heartbeat >= target && stalled);
        returned = true;
        for (int j = 0; j < 600 && stalled; j++)
            xiaotai_delay_ms(1);
        assert(!stalled);
        for (int i = 0; i < 2; i++) {
            target = heartbeat + 1;
            xiaotai_os_host_advance_us(31000000);
            for (int j = 0; j < 600 && heartbeat < target; j++)
                xiaotai_delay_ms(1);
            assert(heartbeat >= target && renewals == 2);
        }
        assert(!xiaotai_cloud_service_online_stop(s));
        assert(!xiaotai_cloud_service_room_presence(s, &l, XIAOTAI_CLOUD_SERVICE_JOINED));
        returned = false;
        hold_http = true;
        xiaotai_os_host_advance_us(31000000);
        await_flag(&stalled);
        assert(!xiaotai_cloud_service_session_login(s, &login, 500));
        assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_ERR_BUSY && s);
        returned = true;
    }
    release(&s);
}

/* Regression (#163): Session and Attempt must keep their small kernel-sync
 * control headers (mutex/signal/task) in XIAOTAI_MEM_INTERNAL while placing
 * large pure-data payloads (SessionData, AttemptData, Binding, request/book/
 * RTC buffers) in XIAOTAI_MEM_BULK so internal SRAM is preserved safely. */
static void bulk_heap_allocations(void)
{
    xiaotai_http_host_set_responder(respond, NULL, true);
    Session *s = NULL;
    Reason why = XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    size_t total_bulk_freed = 0U;
    size_t total_internal_headers = 0U;

    /* 0. OOM rollback for Session header (1st) and SessionData (2nd): 0 leaks */
    const int64_t live_before_session_oom = xiaotai_mem_host_outstanding();
    atomic_store(&mock_has_external, true);
    assert(!xiaotai_cloud_service_session_create(&config, &s) && s);
    release(&s);
    atomic_store(&mock_has_external, false);
    assert(xiaotai_mem_host_outstanding() == live_before_session_oom);
    for (unsigned nth = 1U; nth <= 2U; ++nth) {
        xiaotai_mem_host_fail_nth(nth);
        assert(xiaotai_cloud_service_session_create(&config, &s) == XIAOTAI_ERR_NO_MEM && !s);
        assert(!xiaotai_mem_host_fail_pending());
        assert(xiaotai_mem_host_outstanding() == live_before_session_oom);
    }

    /* 1. Session (cloud_service.c): small INTERNAL control header + large BULK SessionData */
    mem_audit_reset(true);
    assert(!xiaotai_cloud_service_session_create(&config, &s) && s);
    atomic_store(&mem_audit_active, false);
    assert(atomic_load(&mem_internal_calls) == 1U);
    assert(atomic_load(&mem_internal_max_bytes) > 0U && atomic_load(&mem_internal_max_bytes) < 1024U);
    assert(atomic_load(&mem_internal_large_calls) == 0U);
    assert(atomic_load(&mem_bulk_calls) == 1U);
    /* The two early WeChat signals must not be resident for idle sessions. */
    const size_t session_bytes = atomic_load(&mem_bulk_max_bytes);
    assert(session_bytes < 11U * 1024U);
    total_internal_headers += atomic_load(&mem_internal_bytes);
    total_bulk_freed += atomic_load(&mem_bulk_bytes);

    /* 2. Binding (cloud_binding.c, pure data) -> XIAOTAI_MEM_BULK */
    mem_audit_reset(true);
    assert(!xiaotai_cloud_service_bind_report(s, &report, 500));
    atomic_store(&mem_audit_active, false);
    assert(atomic_load(&mem_internal_large_calls) == 0U);
    assert(atomic_load(&mem_bulk_large_calls) >= 1U);
    assert(atomic_load(&mem_bulk_max_bytes) >= 1024U);
    total_bulk_freed += atomic_load(&mem_bulk_max_bytes);

    /* 3a. OOM rollback for Attempt header (1st) and AttemptData (2nd): 0 leaks */
    const int64_t live_before_attempt_oom = xiaotai_mem_host_outstanding();
    for (unsigned nth = 1U; nth <= 2U; ++nth) {
        xiaotai_mem_host_fail_nth(nth);
        assert(xiaotai_cloud_service_bind_open(s, 500, &why) == XIAOTAI_ERR_NO_MEM);
        assert(!xiaotai_mem_host_fail_pending());
        assert(xiaotai_mem_host_outstanding() == live_before_attempt_oom);
    }

    /* 3b. Attempt (cloud_binding.c): small INTERNAL control header + ~19 KiB BULK AttemptData */
    mem_audit_reset(true);
    assert(!xiaotai_cloud_service_bind_open(s, 500, &why) && why == XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE);
    atomic_store(&mem_audit_active, false);
    assert(atomic_load(&mem_internal_calls) == 1U);
    assert(atomic_load(&mem_internal_max_bytes) > 0U && atomic_load(&mem_internal_max_bytes) < 1024U);
    assert(atomic_load(&mem_internal_large_calls) == 0U);
    assert(atomic_load(&mem_bulk_calls) == 1U);
    assert(atomic_load(&mem_bulk_max_bytes) >= 16384U);
    total_internal_headers += atomic_load(&mem_internal_bytes);
    total_bulk_freed += atomic_load(&mem_bulk_bytes);

    assert(total_internal_headers < 1536U);

    release(&s);
    assert(xiaotai_mem_host_outstanding() == live_before_session_oom);

    /* 4. Outgoing WeChat call: reserve both early slots before sending, then release on HTTP failure. */
    assert(!xiaotai_cloud_service_session_create(&config, &s) && s);
    xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    services_document_override = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                                 "\"mqtt-srv\":\"mqtt://broker.test\",\"voip-srv\":\"http://voip.test\"}";
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    services_document_override = NULL;
    assert(!xiaotai_cloud_service_online_start(s, 500));
    const xiaotai_cloud_service_voip_contact target = {.wx_user_openid = "target"};
    const int64_t online = xiaotai_mem_host_outstanding();
    const unsigned calls = http_calls;
    xiaotai_mem_host_fail_nth(2);
    assert(xiaotai_cloud_service_voip_call(s, &target, 0, 1) == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_mem_host_fail_pending() && http_calls == calls);
    assert(xiaotai_mem_host_outstanding() == online);
    reply = "{";
    mem_audit_reset(true);
    assert(xiaotai_cloud_service_voip_call(s, &target, 0, 1) == XIAOTAI_ERR_INVALID_RESPONSE);
    atomic_store(&mem_audit_active, false);
    reply = NULL;
    assert(http_calls == calls + 1U && xiaotai_mem_host_outstanding() == online);
    assert(atomic_load(&mem_internal_large_calls) == 0U && atomic_load(&mem_bulk_calls) == 3U);
    /* The short fixture token needs one sub-KiB HTTP scratch block in addition to the two large blocks. */
    assert(atomic_load(&mem_bulk_large_calls) == 2U && atomic_load(&mem_bulk_small_bytes) > 0U);
    const size_t early_bytes = atomic_load(&mem_bulk_bytes) - atomic_load(&mem_bulk_max_bytes) -
                               atomic_load(&mem_bulk_small_bytes);
    assert(early_bytes >= 8192U && early_bytes < 8208U);
    /* Preserve the full three-invitation budget without charging it to idle sessions. */
    extern const size_t cloud_test_invite_bytes;
    const size_t deferred = early_bytes + 3 * cloud_test_invite_bytes;
    assert(session_bytes + deferred >= 24576U);
    assert(total_bulk_freed + deferred >= 47000U);
    assert(!xiaotai_cloud_service_online_stop(s));

    /* 5. Contacts + room_assignment + room_connect -> all large blocks in BULK */
    xiaotai_cloud_service_contact list[4];
    xiaotai_cloud_service_contact_stats stats;
    xiaotai_cloud_service_link link = {.session_id = "0123456789abcdef0123456789abcdef"};
    xiaotai_cloud_service_access acc;
    mem_audit_reset(true);
    reply = "{\"code\":200,\"data\":{\"contacts\":[]}}";
    assert(!xiaotai_cloud_service_contacts(s, list, 4, &stats));
    reply = NULL;
    assert(!xiaotai_cloud_service_room_assignment(s, &link.room));
    assert(!xiaotai_cloud_service_room_connect(s, &link, &acc));
    atomic_store(&mem_audit_active, false);
    assert(atomic_load(&mem_internal_large_calls) == 0U);
    assert(atomic_load(&mem_bulk_large_calls) >= 3U);

    release(&s);
}

/* Largest single block one contact refresh asks for. */
static size_t refresh_block(Session *s, const char *book, xiaotai_cloud_service_contact *list, size_t cap,
                            xiaotai_cloud_service_contact_stats *stats)
{
    reply = book;
    bulk_calloc_items = 0;
    mem_audit_reset(true);
    assert(!xiaotai_cloud_service_contacts(s, list, cap, stats));
    atomic_store(&mem_audit_active, false);
    reply = NULL;
    return atomic_load(&mem_bulk_max_bytes);
}

/* Regression (#161): dial data takes memory for the WeChat contacts there are,
 * not for the most there could be. A board without external memory has too
 * little left online to hold, and to refresh, 64 mostly empty entries. */
static void wechat_cache_follows_contacts(void)
{
    enum { REPLY_BUFFER = 4096, MANY = 65 };
    static const char empty[] = "{\"code\":200,\"data\":{\"contacts\":[]}}";
    static const char unusable[] = "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"voip\",\"name\":\"No id\"}]}}";
    static const char two[] = "{\"code\":200,\"data\":{\"contacts\":["
                              "{\"type\":\"voip\",\"device_id\":\"w1\",\"name\":\"Alice\"},"
                              "{\"type\":\"voip\",\"device_id\":\"w1\",\"name\":\"Duplicate\"},"
                              "{\"type\":\"device\",\"device_id\":\"d1\",\"name\":\"Desk\"},"
                              "{\"type\":\"voip\",\"device_id\":\"w2\",\"name\":\"Bob\"}]}}";
    static char many[8192];
    xiaotai_http_host_set_responder(respond, NULL, true);
    Session *s = NULL;
    const xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    xiaotai_cloud_service_contact list[4];
    xiaotai_cloud_service_contact_stats stats;
    xiaotai_cloud_service_wechat_entry entry;
    const int64_t before_session = xiaotai_mem_host_outstanding();
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    const int64_t idle = xiaotai_mem_host_outstanding();

    /* No usable WeChat contact: nothing is kept, and only the reply buffer is large. */
    assert(refresh_block(s, empty, list, 4, &stats) <= REPLY_BUFFER);
    assert(!bulk_calloc_items);
    assert(xiaotai_mem_host_outstanding() == idle);
    assert(refresh_block(s, unusable, list, 4, &stats) <= REPLY_BUFFER && stats.skipped == 1U);
    assert(!bulk_calloc_items);
    assert(xiaotai_mem_host_outstanding() == idle);
    assert(xiaotai_cloud_service_wechat_contact_get(s, 0, &entry) == XIAOTAI_ERR_NOT_FOUND);

    /* Two contacts: one small block, replaced and not added to by the next refresh. */
    for (unsigned i = 0; i < 2U; ++i) {
        assert(refresh_block(s, two, list, 4, &stats) <= REPLY_BUFFER && stats.count == 3U && stats.wechat == 2U);
        assert(stats.skipped == 1U && bulk_calloc_items == 2U);
        assert(xiaotai_mem_host_outstanding() == idle + 1);
        assert(!xiaotai_cloud_service_wechat_contact_get(s, 1, &entry) && !strcmp(entry.name, "Bob"));
        assert(xiaotai_cloud_service_wechat_contact_get(s, 2, &entry) == XIAOTAI_ERR_NOT_FOUND);
    }

    /* Whichever allocation fails, the caller gets no partial list, nothing
     * leaks and the previous contacts can still be dialled. */
    assert(!xiaotai_cloud_service_wechat_contact_get(s, 1, &entry));
    const xiaotai_cloud_service_wechat_ref bob = entry.ref;
    unsigned failed = 0U;
    for (uint32_t nth = 1U;; ++nth) {
        reply = two;
        xiaotai_mem_host_fail_nth(nth);
        const xiaotai_err_t e = xiaotai_cloud_service_contacts(s, list, 4, &stats);
        const bool untouched = xiaotai_mem_host_fail_pending();
        xiaotai_mem_host_fail_nth(0U);
        reply = NULL;
        if (untouched) {
            assert(!e);
            break;
        }
        ++failed;
        assert(e && !stats.count && !stats.wechat && !stats.has_first_wechat && !list[0].id[0]);
        assert(xiaotai_mem_host_outstanding() == idle + 1);
        assert(!xiaotai_cloud_service_wechat_contact_get(s, 1, &entry));
        assert(!strcmp(entry.name, "Bob") && !memcmp(&entry.ref, &bob, sizeof bob));
    }
    assert(failed >= 3U);

    /* Past the most it keeps, the rest are counted and not dialled. */
    size_t used = (size_t)snprintf(many, sizeof many, "{\"code\":200,\"data\":{\"contacts\":[");
    for (unsigned i = 0; i < MANY; ++i)
        used += (size_t)snprintf(many + used, sizeof many - used,
                                 "%s{\"type\":\"voip\",\"device_id\":\"w%u\",\"name\":\"n%u\"}", i ? "," : "", i, i);
    used += (size_t)snprintf(many + used, sizeof many - used, "]}}");
    assert(used < sizeof many);
    (void)refresh_block(s, many, list, 4, &stats);
    assert(bulk_calloc_items == 64U);
    assert(stats.wechat == MANY && stats.count == 4U && stats.dropped == MANY - 4U);
    assert(!xiaotai_cloud_service_wechat_contact_get(s, MANY - 2U, &entry) && !strcmp(entry.name, "n63"));
    assert(xiaotai_cloud_service_wechat_contact_get(s, MANY - 1U, &entry) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_mem_host_outstanding() == idle + 1);

    /* Empty refresh, login and end of session each release the previous cache. */
    assert(refresh_block(s, empty, list, 4, &stats) <= REPLY_BUFFER);
    assert(xiaotai_mem_host_outstanding() == idle);
    assert(xiaotai_cloud_service_wechat_contact_get(s, 0, &entry) == XIAOTAI_ERR_NOT_FOUND);
    assert(refresh_block(s, two, list, 4, &stats) <= REPLY_BUFFER);
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    assert(xiaotai_mem_host_outstanding() == idle);
    assert(xiaotai_cloud_service_wechat_contact_get(s, 0, &entry) == XIAOTAI_ERR_INVALID_STATE);
    assert(refresh_block(s, two, list, 4, &stats) <= REPLY_BUFFER);
    release(&s);
    assert(xiaotai_mem_host_outstanding() == before_session);
}
