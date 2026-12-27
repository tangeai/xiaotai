// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai/port/os.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mem_host.h"
#include "xiaotai_mqtt_host.h"
#include "xiaotai_os_host.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_service_bind_pcm Pcm;
enum { LIMIT = XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES };
static uint8_t audio[LIMIT + 2], buffer[LIMIT + 2];
static xiaotai_http_header_t types[] = {{"Content-Type", "audio/pcm"}, {"Content-Type", "audio/pcm"}};
static xiaotai_http_host_reply_t reply;
static atomic_bool requested;
static atomic_bool hold;
static bool advance;
static xiaotai_mqtt_t *guest;

xiaotai_err_t __real_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *c, const xiaotai_mqtt_topic_t *topics,
                                            size_t count, int32_t *id)
{
    guest = c;
    return __real_xiaotai_mqtt_subscribe(c, topics, count, id);
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body;
    if (strstr(q->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"mqtt-srv\":\"mqtt://broker.test\"}";
    else if (strstr(q->url, "/report"))
        body = "{\"code\":200,\"data\":{\"code\":\"001234\",\"temp_client_id\":\"guest\",\"temp_token\":\"temp\"}}";
    else {
        assert(!strcmp(q->url, "http://dev.test/v1/device/tts?code=001234"));
        assert(q->method == XIAOTAI_HTTP_GET && !q->body_size);
        assert(q->header_count == 1 && !strcmp(q->headers[0].name, "Authorization"));
        assert(!strcmp(q->headers[0].value, "Bearer temp"));
        *r = reply;
        if (advance)
            xiaotai_os_host_advance_us(600000);
        requested = true;
        while (hold)
            xiaotai_delay_ms(1);
        return;
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
}

static void expect(Session *s, size_t size, size_t capacity, xiaotai_err_t expected)
{
    Pcm out = {buffer, capacity, 99};
    reply.body_size = size;
    memset(buffer, 0, sizeof buffer);
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 500, &out) == expected);
    if (!expected) {
        assert(out.size == size && !memcmp(buffer, audio, size));
    } else {
        assert(!out.size);
        for (size_t i = 0; i < sizeof buffer; ++i)
            assert(!buffer[i]);
    }
}

static void invalid(Session *s)
{
    expect(NULL, 4, LIMIT, XIAOTAI_ERR_INVALID_ARG);
    Pcm out = {buffer, sizeof buffer, 99};
    const char *bad[] = {NULL, "", "12345", "1234567", "00123a", "+12345"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        out.size = 99;
        assert(xiaotai_cloud_service_bind_fetch_tts(s, bad[i], 500, &out) == XIAOTAI_ERR_INVALID_ARG);
        assert(!out.size);
    }
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 0, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 500, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001235", 500, &out) == XIAOTAI_ERR_INVALID_STATE);
    out.data = NULL;
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 500, &out) == XIAOTAI_ERR_INVALID_ARG);
    expect(s, 4, 0, XIAOTAI_ERR_INVALID_ARG);
    assert(!requested);
}

static void responses(Session *s)
{
    assert(!xiaotai_mqtt_host_flush(guest, 500));
    const int64_t before = xiaotai_mem_host_outstanding();
    xiaotai_mem_host_fail_nth(1);
    expect(s, 4, LIMIT, XIAOTAI_ERR_NO_MEM);
    expect(s, LIMIT, LIMIT, XIAOTAI_OK);
    expect(s, 0, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    expect(s, 3, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    expect(s, LIMIT + 2, sizeof buffer, XIAOTAI_ERR_INVALID_SIZE);
    reply.content_length = LIMIT + 2;
    expect(s, 4, sizeof buffer, XIAOTAI_ERR_INVALID_SIZE);
    reply.content_length = -1;
    expect(s, 4, 2, XIAOTAI_ERR_INVALID_SIZE);
    reply.status = 403;
    expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    reply.status = 500;
    expect(s, LIMIT + 2, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    types[0].value = "text/html";
    expect(s, LIMIT + 2, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    reply.status = 200;
    expect(s, LIMIT + 2, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    types[0].value = "application/json";
    expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    types[0].value = "audio/pcmu";
    expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    const char *valid[] = {"AUDIO/PCM", "audio/pcm; rate=8000", " audio/pcm ", "\tAudio/PCM \t; rate=8000"};
    for (size_t i = 0; i < sizeof valid / sizeof *valid; ++i) {
        types[0].value = valid[i];
        expect(s, 4, LIMIT, XIAOTAI_OK);
    }
    types[0].value = "audio/pcm";
    reply.header_count = 2;
    expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    types[1] = (xiaotai_http_header_t){"Location", "https://other.test/"};
    expect(s, LIMIT + 2, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    reply.header_count = 0;
    expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_RESPONSE);
    reply.header_count = 1;
    reply.fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    reply.fail_after_bytes = 2;
    reply.error = XIAOTAI_FAIL;
    expect(s, 4, LIMIT, XIAOTAI_FAIL);
    reply.fail_stage = XIAOTAI_HTTP_STAGE_NONE;
    reply.timing.wait_ms = 501;
    expect(s, 4, LIMIT, XIAOTAI_ERR_TIMEOUT);
    reply.timing.wait_ms = 0;
    advance = true;
    expect(s, 4, LIMIT, XIAOTAI_ERR_TIMEOUT);
    advance = false;
    expect(s, 4, LIMIT, XIAOTAI_OK);
    assert(xiaotai_mem_host_outstanding() == before);
}

static void *download(void *ctx)
{
    expect(ctx, 4, LIMIT, XIAOTAI_ERR_INVALID_STATE);
    return NULL;
}

static void drain(Session *s)
{
    requested = false;
    hold = true;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, download, s));
    while (!requested)
        xiaotai_delay_ms(1);
    Session *owner = s;
    assert(xiaotai_cloud_service_session_destroy(&owner) == XIAOTAI_ERR_BUSY && owner == s);
    uint8_t other[4];
    Pcm out = {other, sizeof other, 99};
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 500, &out) == XIAOTAI_ERR_INVALID_STATE);
    assert(!out.size);
    assert(xiaotai_cloud_service_session_destroy(&owner) == XIAOTAI_ERR_BUSY && owner == s);
    hold = false;
    assert(!pthread_join(thread, NULL));
}

static void cancel(Session *s, bool grant)
{
    requested = false;
    reply.block_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, download, s));
    while (!requested)
        xiaotai_delay_ms(1);
    uint8_t other[4];
    Pcm out = {other, sizeof other, 99};
    assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 500, &out) == XIAOTAI_ERR_BUSY && !out.size);
    if (grant) {
        const char msg[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"peer\",\"device_key\":\"secret\"}}";
        assert(!xiaotai_mqtt_host_message(guest, "device/guest/cmd", msg, sizeof msg - 1, 1, 5, false, false, NULL, 0));
        xiaotai_cloud_service_grant_ref ref;
        xiaotai_cloud_service_bind_reason reason;
        assert(!xiaotai_cloud_service_bind_receive(s, 500, &ref, &reason));
    } else {
        xiaotai_err_t e = xiaotai_cloud_service_bind_close(s);
        assert(!e || e == XIAOTAI_ERR_BUSY);
    }
    assert(!pthread_join(thread, NULL));
    expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_STATE);
}

int main(void)
{
    memset(audio, 0xab, sizeof audio);
    xiaotai_http_host_set_responder(respond, NULL, true);
    xiaotai_cloud_service_session_options opts = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
    xiaotai_cloud_service_report_fields report = {.fingerprint = "fixture"};
    int64_t idle = 0;
    for (int i = 0; i < 4; ++i) {
        Session *s = NULL;
        reply = (xiaotai_http_host_reply_t){.status = 200, .content_length = -1, .headers = types,
                                            .header_count = 1, .body = audio};
        assert(!xiaotai_cloud_service_session_create(&opts, &s));
        expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_STATE);
        assert(!xiaotai_cloud_service_bind_report(s, &report, 500));
        expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_STATE);
        xiaotai_cloud_service_bind_reason reason;
        assert(!xiaotai_cloud_service_bind_open(s, 500, &reason));
        if (!i) {
            invalid(s);
            responses(s);
            cancel(s, false);
        } else if (i == 1) {
            cancel(s, true);
        } else if (i == 2) {
            Pcm out = {buffer, sizeof buffer, 99};
            reply.body_size = 4;
            reply.timing.wait_ms = opts.bind_budget_ms + 1;
            assert(xiaotai_cloud_service_bind_fetch_tts(s, "001234", 20000, &out) == XIAOTAI_ERR_TIMEOUT);
            assert(!out.size);
            xiaotai_os_host_advance_us(11000000);
            expect(s, 4, LIMIT, XIAOTAI_ERR_INVALID_STATE);
        } else {
            drain(s);
        }
        while (xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_ERR_BUSY)
            xiaotai_delay_ms(1);
        assert(!s);
        /* The first stop starts the process-wide MQTT cleanup queue. */
        if (!i)
            idle = xiaotai_mem_host_outstanding();
        else
            assert(xiaotai_mem_host_outstanding() == idle);
    }
    xiaotai_http_stats_t stats;
    xiaotai_http_stats(&stats);
    assert(stats.cancelled == 3);
    return 0;
}
