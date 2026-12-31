// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "xiaotai/cloud_ota.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/sys.h"
#include "xiaotai_clock_host.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mem_host.h"
#include "xiaotai_os_host.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_ota_candidate Candidate;
typedef xiaotai_cloud_ota_result Result;
static const xiaotai_cloud_service_login_fields login_fields = {
    .identity = {"fixture", "fixture-key"}, .fingerprint = "fixture"};
static const xiaotai_cloud_ota_query_fields local = {
    .board_model = "demo-board", .chip_model = "demo-chip", .firmware_family = "demo",
    .firmware_version = "3.0.9", .build_number = 7, .max_image_bytes = 8192};
static const char check_url[] = "https://device.test/v1/device/ota/check";
static const char image_url[] = "https://download.test/image.bin";
static uint8_t image[4099], digest[32];
static char offer[512];
static unsigned checks, get_count;
static bool logging_in, untrusted_device;
static const char *discovery;
static unsigned error_status, renewals;
static enum { GOOD, CURRENT, SHORT_BODY, LONG_BODY, WRONG_LENGTH, CORRUPT, LATE_ERROR, REDIRECT } mode;
enum { BUDGET = 10000 };

#ifdef OTA_WRAP_CREATE
static bool expire_during_setup;
xiaotai_err_t __real_xiaotai_http_create(const xiaotai_http_options_t *, xiaotai_http_t **);
xiaotai_err_t __wrap_xiaotai_http_create(const xiaotai_http_options_t *options, xiaotai_http_t **out)
{
    const xiaotai_err_t err = __real_xiaotai_http_create(options, out);
    if (expire_during_setup) xiaotai_os_host_advance_us(1000000LL);
    return err;
}
#endif

static void make_offer(void)
{
    char hex[65];
    for (size_t i = 0; i < sizeof image; ++i) image[i] = (uint8_t)(i * 37);
    assert(!xiaotai_sha256(image, sizeof image, digest));
    for (size_t i = 0; i < sizeof digest; ++i)
        snprintf(hex + 2 * i, 3, "%02x", (unsigned)digest[i]);
    int n = snprintf(offer, sizeof offer,
                     "{\"code\":200,\"data\":{\"has_update\":true,\"board_model\":\"demo-board\","
                     "\"chip_model\":\"demo-chip\",\"firmware_family\":\"demo\","
                     "\"firmware_version\":\"3.0.10\",\"build_number\":8,\"size\":%zu,"
                     "\"sha256\":\"%s\",\"url\":\"%s\"}}", sizeof image, hex, image_url);
    assert(n > 0 && (size_t)n < sizeof offer);
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *json;
    r->status = 200;
    if (logging_in && strstr(q->url, "/services"))
        json = discovery ? discovery : untrusted_device ? "{\"device-srv\":\"http://device.test\"}" :
                                  "{\"device-srv\":\"https://device.test\"}";
    else if (logging_in && strstr(q->url, "/device/token"))
        json = "{\"code\":200,\"data\":{\"mqtt_token\":\"fixture-token\"}}";
    else if (!strcmp(q->url, "https://device.test/v1/device/token")) {
        ++renewals;
        r->status = 410;
        json = "{\"code\":6006}";
    } else if (!strcmp(q->url, check_url)) {
        ++checks;
        assert(q->method == XIAOTAI_HTTP_POST && q->body_size && q->header_count);
        bool authorised = false;
        for (size_t i = 0; i < q->header_count; ++i)
            if (!strcasecmp(q->headers[i].name, "Authorization"))
                authorised = !strcmp(q->headers[i].value, "Bearer fixture-token");
        assert(authorised);
        if (error_status == 410 || error_status == 401) {
            r->status = error_status;
            json = "{\"code\":6006}";
            r->body = (const uint8_t *)json;
            r->body_size = strlen(json);
            return;
        }
        if (error_status) {
            static const uint8_t large[5000] = {0};
            r->status = error_status;
            r->body = large;
            r->body_size = sizeof large;
            return;
        }
        json = mode == CURRENT ? "{\"code\":200,\"data\":{\"has_update\":false}}" : offer;
    } else {
        static uint8_t extended[sizeof image + 1];
        ++get_count;
        assert(q->method == XIAOTAI_HTTP_GET && !strcmp(q->url, image_url) && !q->body_size);
        for (size_t i = 0; i < q->header_count; ++i) {
            const char *name = q->headers[i].name;
            assert(!strcasecmp(name, "Accept") || !strcasecmp(name, "Accept-Encoding") ||
                   !strcasecmp(name, "User-Agent") || !strcasecmp(name, "Connection") ||
                   !strcasecmp(name, "Content-Type"));
            assert(!strstr(q->headers[i].value, login_fields.identity.device_key));
            assert(!strstr(q->headers[i].value, "fixture-token"));
        }
        r->body = image;
        r->body_size = sizeof image;
        r->read_chunk_bytes = 137;
        r->content_length = sizeof image;
        if (mode == SHORT_BODY || mode == LONG_BODY) {
            r->content_length = -1;
            memcpy(extended, image, sizeof image);
            r->body = extended;
            r->body_size = mode == SHORT_BODY ? sizeof image - 1 : sizeof extended;
        } else if (mode == WRONG_LENGTH) {
            r->content_length = sizeof image - 1;
            --r->body_size;
        } else if (mode == LATE_ERROR) {
            r->fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
            r->fail_after_bytes = sizeof image;
            r->error = XIAOTAI_FAIL;
        } else if (mode == REDIRECT) {
            r->status = 302;
        }
        return;
    }
    r->body = (const uint8_t *)json;
    r->body_size = strlen(json);
}

static void login(Session *s)
{
    logging_in = true;
    assert(!xiaotai_cloud_service_session_login(s, &login_fields, BUDGET));
    logging_in = false;
}

static Session *open_session(void)
{
    const xiaotai_cloud_service_session_options options = {
        .override_base = "https://base.test", .bind_budget_ms = BUDGET, .cleanup_margin_ms = 1000};
    Session *s = NULL;
    assert(!xiaotai_cloud_service_session_create(&options, &s) && s);
    login(s);
    return s;
}

static Candidate query(Session *s, uint64_t gen)
{
    Candidate c;
    unsigned before = checks;
    assert(xiaotai_cloud_ota_query(s, gen, &local, BUDGET, &c) == XIAOTAI_CLOUD_OTA_AVAILABLE);
    assert(checks == before + 1 && c.generation == gen && c.image_bytes == sizeof image);
    assert(!strcmp(c.firmware_version, "3.0.10") && c.build_number == 8 && !memcmp(c.sha256, digest, 32));
    return c;
}

static void empty_query(Session *s, uint64_t gen, Result expected)
{
    Candidate c;
    const uint8_t zero[sizeof c] = {0};
    unsigned before = checks;
    memset(&c, 0xa5, sizeof c);
    assert(xiaotai_cloud_ota_query(s, gen, &local, BUDGET, &c) == expected);
    assert(!memcmp(&c, zero, sizeof c));
    assert(checks == before + (expected == XIAOTAI_CLOUD_OTA_NO_UPDATE ||
                              expected == XIAOTAI_CLOUD_OTA_MISMATCH ||
                              expected == XIAOTAI_CLOUD_OTA_TRANSFER_FAILED ||
                              expected == (Result)XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND));
}

static void pause_ms(long ms)
{
    struct timespec delay = {.tv_nsec = ms * 1000000L};
    nanosleep(&delay, NULL);
}

static void await(atomic_bool *flag)
{
    for (unsigned i = 0; i < 3000 && !atomic_load(flag); ++i) pause_ms(1);
    assert(atomic_load(flag));
}

typedef struct {
    Session *s;
    Candidate c;
    pthread_t owner;
    unsigned calls, bytes;
    bool hold, reject, overrun;
    atomic_bool entered, release, left, cancelling, cancelled;
    Result result;
} Transfer;

static xiaotai_err_t chunk(void *ctx, uint32_t offset, const uint8_t *data, uint32_t bytes)
{
    Transfer *t = ctx;
    assert(pthread_equal(t->owner, pthread_self()) && !atomic_load(&t->cancelled));
    assert(offset == t->bytes && bytes && bytes <= sizeof image - t->bytes);
    assert(data && !memcmp(data, image + offset, bytes));
    t->bytes += bytes;
    ++t->calls;
    if (t->overrun) xiaotai_os_host_advance_us((BUDGET + 1LL) * 1000LL);
    if (t->hold) {
        assert(t->calls == 1 && t->bytes < sizeof image);
        atomic_store(&t->entered, true);
        await(&t->release);
        atomic_store(&t->left, true);
    }
    return t->reject ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static void *download(void *arg)
{
    Transfer *t = arg;
    t->owner = pthread_self();
    t->result = xiaotai_cloud_ota_download(t->s, &t->c, chunk, t, BUDGET);
    return NULL;
}

static void refused(Session *s, Candidate c, Result expected)
{
    unsigned before = get_count;
    Transfer t = {.s = s, .c = c};
    download(&t);
    assert(t.result == expected && !t.calls && get_count == before);
}

static void ownership(Session *s)
{
    Candidate old = query(s, 1);
    assert(xiaotai_cloud_ota_cancel(s, 2) == XIAOTAI_CLOUD_OTA_OK);
    refused(s, old, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    empty_query(s, 2, XIAOTAI_CLOUD_OTA_CANCELLED);
    empty_query(s, 1, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    old = query(s, 3);
    mode = CURRENT;
    empty_query(s, 4, XIAOTAI_CLOUD_OTA_NO_UPDATE);
    refused(s, old, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    mode = GOOD;
    Candidate c = query(s, 5);
    Candidate forged = old;
    forged.generation = c.generation;
    refused(s, forged, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    Session *other = open_session();
    Candidate foreign = query(other, 5);
    refused(s, foreign, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    assert(xiaotai_cloud_ota_cancel(other, 5) == XIAOTAI_CLOUD_OTA_OK);
    refused(other, foreign, XIAOTAI_CLOUD_OTA_CANCELLED);
    refused(other, c, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    refused(other, forged, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    assert(!xiaotai_cloud_service_session_destroy(&other));
    Candidate bad = c;
    --bad.generation;
    refused(s, bad, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    bad = c;
    bad.ref.opaque[0] ^= 1;
    refused(s, bad, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    for (int i = 0; i < 4; ++i) {
        bad = c;
        if (i == 0) ++bad.build_number;
        if (i == 1) ++bad.image_bytes;
        if (i == 2) ++bad.firmware_version[5];
        if (i == 3) bad.sha256[0] ^= 1;
        refused(s, bad, XIAOTAI_CLOUD_OTA_MISMATCH);
    }
    Transfer t = {.s = s, .c = c};
    unsigned before = get_count;
    download(&t);
    assert(t.result == XIAOTAI_CLOUD_OTA_OK && t.calls > 1 && t.bytes == sizeof image && get_count == before + 1);
    refused(s, c, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    c = query(s, 6);
    login(s);
    refused(s, c, XIAOTAI_CLOUD_OTA_INVALID_STATE);
}

static void failures(Session *s)
{
    for (mode = SHORT_BODY; mode <= REDIRECT; ++mode) {
        Transfer t = {.s = s, .c = query(s, 10 + mode)};
        unsigned before = get_count;
        if (mode == CORRUPT) image[100] ^= 1;
        download(&t);
        if (mode == CORRUPT) image[100] ^= 1;
        assert(get_count == before + 1);
        Result expected = mode == LATE_ERROR ? XIAOTAI_CLOUD_OTA_TRANSFER_FAILED :
                          mode == REDIRECT ? XIAOTAI_CLOUD_OTA_NOT_ALLOWED : XIAOTAI_CLOUD_OTA_MISMATCH;
        assert(t.result == expected);
        if (mode == WRONG_LENGTH || mode == REDIRECT) assert(!t.calls);
        if (mode == LATE_ERROR || mode == CORRUPT) assert(t.bytes == sizeof image);
        refused(s, t.c, XIAOTAI_CLOUD_OTA_INVALID_STATE);
    }
    mode = GOOD;
    Transfer slow = {.s = s, .c = query(s, 18), .overrun = true};
    download(&slow);
    assert(slow.result == XIAOTAI_CLOUD_OTA_TIMEOUT && slow.calls == 1);
    Transfer t = {.s = s, .c = query(s, 20), .reject = true};
    download(&t);
    assert(t.result == XIAOTAI_CLOUD_OTA_SINK_FAILED && t.calls == 1);
}

#ifdef TEST_CANCEL_WAIT
static _Thread_local bool cancelling;
void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    /* Neither the chunk fence nor the second concurrent cancellation
     * may poll while the callback is pinned. */
    assert(!cancelling);
    __real_xiaotai_delay_ms(ms);
}
#endif

static void *cancel(void *arg)
{
    Transfer *t = arg;
#ifdef TEST_CANCEL_WAIT
    cancelling = true;
#endif
    atomic_store(&t->cancelling, true);
    assert(xiaotai_cloud_ota_cancel(t->s, t->c.generation) == XIAOTAI_CLOUD_OTA_OK);
    assert(atomic_load(&t->left));
    atomic_store(&t->cancelled, true);
    return NULL;
}

static void interrupt_transfer(Session **s, bool destroy)
{
    Transfer t = {.s = *s, .c = query(*s, destroy ? 22 : 21), .hold = true};
    pthread_t worker, control, repeated;
    assert(!pthread_create(&worker, NULL, download, &t));
    await(&t.entered);
    assert(xiaotai_cloud_service_session_login(*s, &login_fields, BUDGET) == XIAOTAI_ERR_BUSY);
    empty_query(*s, 99, XIAOTAI_CLOUD_OTA_BUSY);
    assert(xiaotai_cloud_ota_cancel(*s, 99) == XIAOTAI_CLOUD_OTA_INVALID_STATE);
    if (destroy) {
        assert(xiaotai_cloud_service_session_destroy(s) == XIAOTAI_ERR_BUSY && *s == t.s);
        empty_query(*s, 99, XIAOTAI_CLOUD_OTA_BUSY);
    } else {
        assert(!pthread_create(&control, NULL, cancel, &t));
        await(&t.cancelling);
        assert(!pthread_create(&repeated, NULL, cancel, &t));
        pause_ms(50);
        assert(!atomic_load(&t.cancelled));
    }
    atomic_store(&t.release, true);
    if (!destroy) {
        assert(!pthread_join(control, NULL));
        assert(!pthread_join(repeated, NULL));
    }
    assert(!pthread_join(worker, NULL));
    assert(t.result == XIAOTAI_CLOUD_OTA_CANCELLED && t.calls == 1);
    if (destroy) {
        /* Even after the last transfer leaves, admission must stay closed. */
        assert(xiaotai_cloud_service_session_login(*s, &login_fields, BUDGET) == XIAOTAI_ERR_INVALID_STATE);
        assert(!xiaotai_cloud_service_session_destroy(s) && !*s);
    } else {
        refused(*s, t.c, XIAOTAI_CLOUD_OTA_CANCELLED);
    }
}

int main(void)
{
    static const char *const servers[] = {"clock.test"};
    const xiaotai_clock_config_t clock_config = {.servers = servers, .server_count = 1};
    xiaotai_clock_host_reset();
    xiaotai_clock_host_set_wall_ms(1800000000000LL);
    assert(!xiaotai_clock_init(&clock_config));
    assert(!xiaotai_clock_set_unix_ms(1800000000000LL) && xiaotai_clock_synced());
    xiaotai_http_host_set_responder(respond, NULL, true);
    make_offer();
    int64_t before = xiaotai_mem_host_outstanding();
#ifdef TEST_OTA_NO_CONFIG
    Session *disabled = open_session();
    empty_query(disabled, 1, XIAOTAI_CLOUD_OTA_NOT_SUPPORTED);
    assert(!checks && !get_count);
    assert(!xiaotai_cloud_service_session_destroy(&disabled));
    untrusted_device = true;
    Session *disabled_http = open_session();
    empty_query(disabled_http, 1, XIAOTAI_CLOUD_OTA_NOT_SUPPORTED);
    assert(!checks && !get_count);
    assert(!xiaotai_cloud_service_session_destroy(&disabled_http));
    untrusted_device = false;
    assert(xiaotai_mem_host_outstanding() == before);
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_clock_host_reset();
    return 0;
#endif
    untrusted_device = true;
    Session *untrusted = open_session();
    empty_query(untrusted, 1, XIAOTAI_CLOUD_OTA_NOT_ALLOWED);
    assert(!xiaotai_cloud_service_session_destroy(&untrusted));
    untrusted_device = false;
    Session *gateway = open_session();
    error_status = 502;
    empty_query(gateway, 1, XIAOTAI_CLOUD_OTA_TRANSFER_FAILED);
    error_status = 200;
    empty_query(gateway, 2, XIAOTAI_CLOUD_OTA_MISMATCH);
    error_status = 410;
    empty_query(gateway, 3, (Result)XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND);
    error_status = 401;
    empty_query(gateway, 4, (Result)XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND);
    assert(renewals == 1);
    error_status = 0;
    assert(!xiaotai_cloud_service_session_destroy(&gateway));
    char extended[1024] = "\xEF\xBB\xBF{\"extra\":[";
    for (unsigned i = 0; i < 130; ++i) strcat(extended, "0,");
    strcat(extended, "1],\"device-srv\":\"https://device.test\"}");
    discovery = extended;
    Session *large = open_session();
    (void)query(large, 1);
    assert(!xiaotai_cloud_service_session_destroy(&large));
    discovery = NULL;
    Session *s = open_session();
    xiaotai_http_host_set_responder(respond, NULL, false);
    empty_query(s, 1, XIAOTAI_CLOUD_OTA_NOT_SUPPORTED);
    xiaotai_http_host_set_responder(respond, NULL, true);
    char *end = strstr(offer, "}}");
    assert(end && (size_t)(end - offer) < sizeof offer - 48);
    strcpy(end, ",\"expires_at\":1799999999}}");
    empty_query(s, 2, XIAOTAI_CLOUD_OTA_MISMATCH);
    strcpy(end, ",\"expires_in\":1}}");
    Candidate expiring = query(s, 3);
    xiaotai_os_host_advance_us(1000000LL);
    refused(s, expiring, XIAOTAI_CLOUD_OTA_MISMATCH);
#ifdef OTA_WRAP_CREATE
    expiring = query(s, 4);
    expire_during_setup = true;
    refused(s, expiring, XIAOTAI_CLOUD_OTA_MISMATCH);
    expire_during_setup = false;
#endif
    make_offer();
    assert(!xiaotai_cloud_service_session_destroy(&s));
    s = open_session();
    ownership(s);
    failures(s);
    interrupt_transfer(&s, false);
    interrupt_transfer(&s, true);
    assert(xiaotai_mem_host_outstanding() == before);
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_clock_host_reset();
    return 0;
}
