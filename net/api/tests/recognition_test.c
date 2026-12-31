// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "xiaotai/cloud_recognition.h"
#include "../src/cloud_internal.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_cloud_recognition_request Request;
typedef xiaotai_cloud_recognition_query Query;
static SessionData data;
static Session session = {.data = &data};
static const xiaotai_cloud_recognition_id key = {17, 45};
static const xiaotai_cloud_recognition_id stale = {16, 45};
static const xiaotai_cloud_recognition_id previous = {17, 44};
static const char config[] =
    "{\"code\":200,\"data\":{\"policy\":{\"enabled\":true,\"allowed\":true,"
    "\"revision\":7,\"monthly_limit\":17,\"schemes\":[{\"scheme_id\":\"door\",\"scheme_version\":2}]},"
    "\"schemes\":[{\"scheme_id\":\"door\",\"scheme_version\":2,\"name\":\"Bell\","
    "\"output_mode\":\"text_audio\",\"enabled\":true}],\"effective_enabled\":true,"
    "\"upload_limits\":{\"max_audio_seconds\":90,\"max_file_bytes\":1200044},"
    "\"usage\":{\"used\":5}}}";
#define ITEM(N, ID)                                                                                                 \
    "{\"item_id\":\"" ID "\",\"order\":" N ",\"scheme_id\":\"door\","                                               \
    "\"scheme_version\":2,\"output_mode\":\"text_audio\",\"status\":\"succeeded\","                                 \
    "\"speech\":{\"status\":\"ready\",\"bytes\":46,\"sample_rate\":16000,\"channels\":1},\"result\":{\"summary\":"  \
    "\"\\u6b38, hello\","                                                                                           \
    "\"alarm\":true,\"labels\":[\"x\",\"y\"],\"details\":{\"uncertainty\": 1}}}"
#define RESPONSE(ROWS)                                                                                              \
    "{\"code\":200,\"data\":{\"device_id\":\"dev\",\"request_id\":\"order_9\","                                     \
    "\"status\":\"succeeded\",\"status_revision\":8,\"results\":[" ROWS "]}}"
static const char task[] = RESPONSE(ITEM("2", "b") "," ITEM("1", "a"));
static const char duplicate[] = RESPONSE(ITEM("1", "a") "," ITEM("2", "a"));
static const uint8_t blob[] = {'R', 'I', 'F', 'F', 38,  0,   0,   0,   'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                               16,  0,   0,   0,   1,   0,   1,   0,   128, 62,  0,   0,   0,   125, 0,   0,
                               2,   0,   16,  0,   'd', 'a', 't', 'a', 2,   0,   0,   0,   5,   0};
static uint8_t pcm[32000];
static const char *body;
static atomic_bool arrived;
static bool block;
static unsigned posts;
static const char *expected;
static int http_status;
#if defined(REC_LINK_WRAP)
static atomic_bool hold_respond;
static xiaotai_signal_t respond_entered, respond_release, respond_left;
#endif

static void uploaded(void *ctx, const uint8_t *bytes, size_t count)
{
    (void)ctx;
    const uint8_t *pos = memchr(bytes, 0xff, count);
    assert(pos && (size_t)(pos - bytes) + sizeof(pcm) < count);
    assert(!memcmp(pos, pcm, sizeof(pcm)));
    ++posts;
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    assert(!strcmp(q->url, expected));
    assert(q->header_count >= 2 && !strcmp(q->headers[0].name, "Authorization"));
    assert(!strcmp(q->headers[0].value, "Bearer local-example"));
    if (q->method == XIAOTAI_HTTP_POST) {
        assert(q->streamed && q->body_size > sizeof(pcm));
        r->uploaded = uploaded;
    } else
        assert(q->method == XIAOTAI_HTTP_GET);
    r->body = body ? (const uint8_t *)body : blob;
    r->body_size = body ? strlen(body) : sizeof(blob);
    r->status = http_status;
    if (block) r->block_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    atomic_store(&arrived, true);
#if defined(REC_LINK_WRAP)
    if (atomic_exchange(&hold_respond, false)) {
        xiaotai_signal_give(&respond_entered);
        assert(xiaotai_signal_take(&respond_release, 3000));
        xiaotai_signal_give(&respond_left);
    }
#endif
}

static void basics(void)
{
    Query q = {.id = key, .op = XIAOTAI_RECOGNITION_CONFIG};
    Request *r = NULL;
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_STATE && !r);
    strcpy(data.token, "local-example");
    strcpy(data.device, "dev");
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_NOT_SUPPORTED);
    data.services.services[0] = (xiaotai_service_t){"recognition", "ftp://service.test"};
    data.services.count = 1;
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_RESPONSE);
    data.services.services[0] = (xiaotai_service_t){"recognition", "http://@service.test"};
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_RESPONSE && !r);
    const char discovery[] =
        "{\"recognition-srv\":\"https://service.test/\",\"device-srv\":\"https://device.test/\","
        "\"mqtt-srv\":\"mqtts://broker.test:8883\"}";
    assert(!xiaotai_discovery_parse(discovery, sizeof(discovery) - 1, NULL, 0, &data.services));
    assert(!strcmp(service(&session, "recognition"), "http://service.test"));
    assert(!strcmp(service(&session, "device"), "http://device.test"));
    assert(!strcmp(service(&session, "mqtt"), "mqtts://broker.test:8883"));
    atomic_store(&session.gate, DRAINING);
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_STATE && !r);
    atomic_store(&session.gate, EXCLUSIVE);
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_BUSY && !r);
    atomic_store(&session.gate, 0);
    strcpy(data.token, "local-example\n");
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_RESPONSE && !r);
    strcpy(data.token, "example\001token");
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_RESPONSE && !r);
    strcpy(data.token, "example\177token");
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_RESPONSE && !r);
    strcpy(data.token, "local-example");
    q.op = XIAOTAI_RECOGNITION_SPEECH;
    strcpy(q.request_id, "audio");
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_ARG && !r);
    q.op = XIAOTAI_RECOGNITION_SUBMIT;
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_ARG && !r);
    q.op = XIAOTAI_RECOGNITION_CONFIG;
    memset(q.request_id, 0, sizeof(q.request_id));
    q.id.epoch = 0;
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_ARG);
    q.id = key;
    memset(q.request_id, 'z', sizeof(q.request_id));
    assert(xiaotai_cloud_recognition_open(&session, &q, &r) == XIAOTAI_ERR_INVALID_SIZE);
    q.request_id[0] = 0;
    assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
    xiaotai_cloud_recognition_info info = {.result_count = 123};
    assert(xiaotai_cloud_recognition_read(r, &info) == XIAOTAI_ERR_INVALID_STATE && !info.result_count);
    assert(xiaotai_cloud_recognition_cancel(r, stale) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_cloud_recognition_cancel(r, previous) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_cloud_recognition_execute(r, pcm, sizeof(pcm), 1000) == XIAOTAI_ERR_INVALID_ARG);
    body = config;
    expected = "https://service.test/v1/recognition/config";
    assert(xiaotai_cloud_recognition_execute(r, NULL, 0, 600001) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_recognition_read(r, &info) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_recognition_execute(r, NULL, 0, 600000));
    assert(!xiaotai_cloud_recognition_cancel(r, key));
    assert(!xiaotai_cloud_recognition_read(r, &info));
    assert(info.id.epoch == key.epoch && info.id.serial == key.serial);
    assert(info.config_revision == 7 && info.effective_enabled && info.scheme_count == 1);
    assert(info.monthly_limit == 17 && info.used == 5 && info.text_capable && info.cap_samples == 600000);
    xiaotai_cloud_recognition_scheme s;
    assert(!xiaotai_cloud_recognition_scheme_at(r, 0, &s));
    assert(s.version == 2 && !strcmp(s.id, "door") && s.mode == XIAOTAI_RECOGNITION_TEXT_AUDIO);
    assert(xiaotai_cloud_recognition_scheme_at(r, 1, &s) == XIAOTAI_ERR_NOT_FOUND && !s.id[0]);
    assert(xiaotai_cloud_recognition_execute(r, NULL, 0, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_recognition_close(&r) && !r);
    assert(!xiaotai_cloud_recognition_close(&r));
    assert(!strcmp(service(&session, "recognition"), "http://service.test"));
    assert(!strcmp(service(&session, "device"), "http://device.test"));
    assert(!strcmp(service(&session, "mqtt"), "mqtts://broker.test:8883"));
}

static void read_task(Request *r)
{
    xiaotai_cloud_recognition_info info;
    assert(!xiaotai_cloud_recognition_read(r, &info));
    assert(!info.error && info.started && info.uploaded == sizeof(pcm) && info.http_status == 200);
    assert(info.result_count == 2 && info.terminal && info.status_revision == 8);
    xiaotai_cloud_recognition_result item;
    assert(!xiaotai_cloud_recognition_result_at(r, 0, &item));
    assert(!strcmp(item.item_id, "a") && item.has_result && item.alarm && item.label_count == 2);
    assert(item.speech == XIAOTAI_RECOGNITION_SPEECH_READY);
    assert(item.speech_bytes == sizeof(blob) && item.speech_sample_rate == 16000 && item.speech_channels == 1);
    assert(xiaotai_cloud_recognition_result_at(r, 2, &item) == XIAOTAI_ERR_NOT_FOUND && !item.order);
    size_t n = 42;
    char buf[72] = "sentinel";
    assert(xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_SUMMARY, 1, 0, buf, sizeof(buf), NULL) ==
               XIAOTAI_ERR_INVALID_ARG &&
           !buf[0]);
    assert(xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_SUMMARY, 1, 0, NULL, 8, &n) ==
               XIAOTAI_ERR_INVALID_ARG &&
           !n);
    assert(xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_SUMMARY, 1, 1, buf, sizeof(buf), &n) ==
               XIAOTAI_ERR_INVALID_ARG &&
           !n);
    assert(xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_SUMMARY, 1, 0, NULL, 0, &n) ==
               XIAOTAI_ERR_INVALID_SIZE &&
           n == sizeof("欸, hello"));
    assert(xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_SUMMARY, 1, 0, buf, n - 1, &n) ==
               XIAOTAI_ERR_INVALID_SIZE &&
           buf[0] == 0);
    assert(!xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_SUMMARY, 1, 0, buf, n, &n));
    assert(!strcmp(buf, "欸, hello"));
    assert(!xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_LABEL, 0, 1, buf, sizeof(buf), &n));
    assert(!strcmp(buf, "y"));
    assert(!xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_DETAILS, 0, 0, buf, sizeof(buf), &n));
    assert(!strcmp(buf, "{\"uncertainty\":1}"));
}

static void *submit(void *request)
{
    assert(xiaotai_cloud_recognition_execute(request, pcm, sizeof(pcm), 5000) == XIAOTAI_ERR_INVALID_STATE);
    return NULL;
}

static void cancelling(void)
{
    Query q = {.id = key, .op = XIAOTAI_RECOGNITION_SUBMIT, .config_revision = 7, .request_id = "order_9"};
    expected = "https://service.test/v1/recognition/requests";
    body = task;
    Request *a = NULL, *b = NULL;
    assert(!xiaotai_cloud_recognition_open(&session, &q, &a));
    assert(!xiaotai_cloud_recognition_cancel(a, key));
    assert(!xiaotai_cloud_recognition_cancel(a, key));
    submit(a);
    assert(!xiaotai_cloud_recognition_close(&a));
    memset(pcm, 0xff, sizeof(pcm));
    assert(!xiaotai_cloud_recognition_open(&session, &q, &a));
    ++q.id.serial;
    assert(!xiaotai_cloud_recognition_open(&session, &q, &b));
    assert(xiaotai_cloud_recognition_execute(a, pcm, 31998, 500) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_cloud_recognition_execute(a, pcm, 32001, 500) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_cloud_recognition_execute(a, pcm, sizeof(pcm), UINT32_MAX) == XIAOTAI_ERR_INVALID_ARG);
    atomic_store(&arrived, false);
    block = true;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, submit, a));
    size_t n = 0;
    for (int i = 0; i < 2000 && (n < sizeof(pcm) || !atomic_load(&arrived)); ++i) {
        xiaotai_delay_ms(1);
        assert(!xiaotai_cloud_recognition_progress(a, key, &n));
    }
    assert(atomic_load(&arrived) && n == sizeof(pcm));
    assert(xiaotai_cloud_recognition_close(&a) == XIAOTAI_ERR_BUSY && a);
    assert(xiaotai_cloud_recognition_progress(a, q.id, &n) == XIAOTAI_ERR_NOT_FOUND && !n);
    assert(xiaotai_cloud_recognition_cancel(b, key) == XIAOTAI_ERR_NOT_FOUND);
    assert(!xiaotai_cloud_recognition_cancel(a, key));
    assert(!pthread_join(thread, NULL));
    assert(!xiaotai_cloud_recognition_close(&a));
    block = false;
    assert(!xiaotai_cloud_recognition_execute(b, pcm, sizeof(pcm), 500));
    assert(posts >= 1);
    read_task(b);
    assert(!xiaotai_cloud_recognition_close(&b));
}

static void responses(void)
{
    Query q = {.id = key, .op = XIAOTAI_RECOGNITION_STATUS, .request_id = "order_9"};
    expected = "https://service.test/v1/recognition/requests/order_9";
    Request *r = NULL;
    body = duplicate;
    for (int test = 0; test < 4; ++test) {
        if (test == 1) body = "{\"code\":200,\"code\":403}";
        if (test == 2) body = "{\"code\":403,\"message\":\"no access\"}";
        if (test == 3) {
            body = task;
            strcpy(data.device, "other");
        }
        assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
        assert(xiaotai_cloud_recognition_execute(r, NULL, 0, 500) == XIAOTAI_ERR_INVALID_RESPONSE);
        xiaotai_cloud_recognition_info info;
        assert(!xiaotai_cloud_recognition_read(r, &info) && !info.result_count);
        if (test == 2) {
            char buf[40];
            size_t n;
            assert(info.service_code == 403 && info.http_status == 200);
            assert(xiaotai_cloud_recognition_classify(q.op, info.error, &info) ==
                   XIAOTAI_CLOUD_SERVICE_REQUEST_PERMANENT);
            assert(!xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_MESSAGE, 0, 0, buf, sizeof(buf), &n));
            assert(!strcmp(buf, "no access"));
        }
        assert(!xiaotai_cloud_recognition_close(&r));
    }
    strcpy(data.device, "dev");
    int64_t before = xiaotai_mem_host_outstanding();
    for (unsigned i = 1; i < 64; ++i) {
        xiaotai_mem_host_fail_nth(i);
        xiaotai_err_t rc = xiaotai_cloud_recognition_open(&session, &q, &r);
        if (!rc) rc = xiaotai_cloud_recognition_execute(r, NULL, 0, 500);
        bool done = xiaotai_mem_host_fail_pending();
        xiaotai_mem_host_fail_nth(0);
        assert(!xiaotai_cloud_recognition_close(&r));
        assert(xiaotai_mem_host_outstanding() == before);
        if (done) {
            assert(!rc && i > 10);
            break;
        }
        assert(rc == XIAOTAI_ERR_NO_MEM && i < 63);
    }
    q.op = XIAOTAI_RECOGNITION_SPEECH;
    strcpy(q.item_id, "a");
    expected = "https://service.test/v1/recognition/requests/order_9/audio/a";
    for (int test = 0; test < 3; ++test) {
        body = test == 0 ? "not a WAV" : NULL;
        assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
        xiaotai_err_t rc = xiaotai_cloud_recognition_execute(r, NULL, 0, 500);
        assert(rc == (test == 0 ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_OK));
        uint8_t *audio = NULL;
        size_t bytes = 111;
        if (test == 2) {
            assert(!xiaotai_cloud_recognition_take_audio(r, &audio, &bytes));
            assert(bytes == sizeof(blob));
            uint8_t *again = NULL;
            assert(xiaotai_cloud_recognition_take_audio(r, &again, &bytes) == XIAOTAI_ERR_INVALID_STATE);
            assert(!again && bytes == sizeof(blob));
        }
        assert(!xiaotai_cloud_recognition_close(&r));
        if (audio) {
            assert(!memcmp(audio, blob, bytes));
            xiaotai_mem_free(audio);
        }
        assert(xiaotai_mem_host_outstanding() == before);
    }
}

#if defined(REC_LINK_WRAP)
#include "../src/recognition_internal.h"
/* Stop in the old race window: parsing is done but execute has not yet
 * published the completed result. No sleeps or timing assumptions. */
static Request *late_cancel;
static unsigned late_calls;
int __real_rec_parse_response(const char *, size_t, const char *, const char *, RecReply *);
static void *cancel_late(void *r)
{
    assert(!xiaotai_cloud_recognition_cancel(r, key));
    return NULL;
}

int __wrap_rec_parse_response(const char *src, size_t len, const char *device, const char *id, RecReply *out)
{
    int rc = __real_rec_parse_response(src, len, device, id, out);
    if (late_cancel) {
        pthread_t thread;
        assert(!rc);
        assert(!pthread_create(&thread, NULL, cancel_late, late_cancel));
        assert(!pthread_join(thread, NULL));
        ++late_calls;
    }
    return rc;
}

static void cancel_after_transfer(void)
{
    int64_t before = xiaotai_mem_host_outstanding();
    Query q = {.id = key, .op = XIAOTAI_RECOGNITION_STATUS, .request_id = "order_9"};
    expected = "https://service.test/v1/recognition/requests/order_9";
    body = task;
    Request *r = NULL;
    assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
    late_cancel = r;
    xiaotai_err_t rc = xiaotai_cloud_recognition_execute(r, NULL, 0, 30000);
    late_cancel = NULL;
    assert(!rc && late_calls == 1);
    xiaotai_cloud_recognition_info info;
    assert(!xiaotai_cloud_recognition_read(r, &info) && !info.error && info.result_count == 2);
    xiaotai_cloud_recognition_result item;
    assert(!xiaotai_cloud_recognition_result_at(r, 0, &item) && !strcmp(item.item_id, "a"));
    assert(!xiaotai_cloud_recognition_close(&r));
    assert(xiaotai_mem_host_outstanding() == before);
}

static atomic_bool trap_http_cancel;
static atomic_uint http_cancel_calls;
static xiaotai_signal_t http_cancel_entered, http_cancel_release;
void __real_xiaotai_http_cancel(xiaotai_http_t *client);
void __wrap_xiaotai_http_cancel(xiaotai_http_t *client)
{
    atomic_fetch_add(&http_cancel_calls, 1U);
    if (atomic_exchange(&trap_http_cancel, false)) {
        xiaotai_signal_give(&http_cancel_entered);
        assert(xiaotai_signal_take(&http_cancel_release, 3000));
    }
    __real_xiaotai_http_cancel(client);
}

typedef struct {
    Request *r;
    atomic_bool done;
    atomic_int rc;
} ExecStatusArg;

static void *exec_status(void *arg)
{
    ExecStatusArg *a = arg;
    xiaotai_err_t rc = xiaotai_cloud_recognition_execute(a->r, NULL, 0, 5000);
    atomic_store(&a->rc, (int)rc);
    atomic_store(&a->done, true);
    return NULL;
}

static void cancel_in_flight_pins_http(void)
{
    int64_t before = xiaotai_mem_host_outstanding();
    assert(!xiaotai_signal_init(&respond_entered));
    assert(!xiaotai_signal_init(&respond_release));
    assert(!xiaotai_signal_init(&respond_left));
    assert(!xiaotai_signal_init(&http_cancel_entered));
    assert(!xiaotai_signal_init(&http_cancel_release));

    Query q = {.id = key, .op = XIAOTAI_RECOGNITION_STATUS, .request_id = "order_9"};
    expected = "https://service.test/v1/recognition/requests/order_9";
    body = task;
    block = false;
    Request *r = NULL;
    assert(!xiaotai_cloud_recognition_open(&session, &q, &r));

    ExecStatusArg exec_arg = {.r = r};
    atomic_store(&hold_respond, true);
    pthread_t exec_th, cancel_th;
    assert(!pthread_create(&exec_th, NULL, exec_status, &exec_arg));
    assert(xiaotai_signal_take(&respond_entered, 3000));

    atomic_store(&http_cancel_calls, 0U);
    atomic_store(&trap_http_cancel, true);
    assert(!pthread_create(&cancel_th, NULL, cancel_late, r));
    assert(xiaotai_signal_take(&http_cancel_entered, 3000));

    /* A duplicate cancel while the first is in flight must stay idempotent and
     * must not invoke xiaotai_http_cancel() a second time. */
    assert(!xiaotai_cloud_recognition_cancel(r, key));
    assert(atomic_load(&http_cancel_calls) == 1U);

    /* Let xiaotai_http_perform() return while xiaotai_http_cancel() is still
     * paused in flight. finish_transfer() must wait for cancel to unwind so
     * execute() cannot complete and close() cannot destroy r->http early. */
    xiaotai_signal_give(&respond_release);
    assert(xiaotai_signal_take(&respond_left, 3000));
    for (int i = 0; i < 30 && !atomic_load(&exec_arg.done); ++i) xiaotai_delay_ms(1);
    const bool finished_early = atomic_load(&exec_arg.done);
    const xiaotai_err_t close_rc = xiaotai_cloud_recognition_close(&r);

    xiaotai_signal_give(&http_cancel_release);
    assert(!pthread_join(cancel_th, NULL));
    assert(!pthread_join(exec_th, NULL));

    assert(!finished_early);
    assert(close_rc == XIAOTAI_ERR_BUSY && r != NULL);
    assert(atomic_load(&exec_arg.done));
    assert(atomic_load(&exec_arg.rc) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&http_cancel_calls) == 1U);
    xiaotai_cloud_recognition_info info;
    assert(!xiaotai_cloud_recognition_read(r, &info) && info.error == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_recognition_close(&r) && !r);

    xiaotai_signal_deinit(&http_cancel_release);
    xiaotai_signal_deinit(&http_cancel_entered);
    xiaotai_signal_deinit(&respond_left);
    xiaotai_signal_deinit(&respond_release);
    xiaotai_signal_deinit(&respond_entered);
    assert(xiaotai_mem_host_outstanding() == before);
}
#endif

typedef struct {
    Request *r;
    xiaotai_cloud_recognition_id id;
    atomic_int rc;
} StressExecArg;

static void *stress_exec(void *arg)
{
    StressExecArg *a = arg;
    atomic_store(&a->rc, (int)xiaotai_cloud_recognition_execute(a->r, NULL, 0, 5000));
    return NULL;
}

static void *stress_cancel(void *arg)
{
    StressExecArg *a = arg;
    assert(!xiaotai_cloud_recognition_cancel(a->r, a->id));
    return NULL;
}

static void cancel_execute_stress(void)
{
    int64_t before = xiaotai_mem_host_outstanding();
    expected = "https://service.test/v1/recognition/requests/order_9";
    body = task;
    block = false;
    for (unsigned round = 0; round < 100U; ++round) {
        Query q = {.id = {key.epoch, key.serial + 100U + round},
                   .op = XIAOTAI_RECOGNITION_STATUS,
                   .request_id = "order_9"};
        Request *r = NULL;
        assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
        StressExecArg arg = {.r = r, .id = q.id, .rc = XIAOTAI_FAIL};
        pthread_t exec_th, cancel1_th, cancel2_th;
        assert(!pthread_create(&exec_th, NULL, stress_exec, &arg));
        assert(!pthread_create(&cancel1_th, NULL, stress_cancel, &arg));
        assert(!pthread_create(&cancel2_th, NULL, stress_cancel, &arg));
        assert(!pthread_join(exec_th, NULL));
        assert(!pthread_join(cancel1_th, NULL));
        assert(!pthread_join(cancel2_th, NULL));
        const xiaotai_err_t rc = (xiaotai_err_t)atomic_load(&arg.rc);
        assert(rc == XIAOTAI_OK || rc == XIAOTAI_ERR_INVALID_STATE);
        xiaotai_cloud_recognition_info info;
        assert(!xiaotai_cloud_recognition_read(r, &info) && info.error == rc);
        if (rc == XIAOTAI_OK) {
            xiaotai_cloud_recognition_result item;
            assert(info.result_count == 2 && !xiaotai_cloud_recognition_result_at(r, 0, &item));
            assert(!strcmp(item.item_id, "a"));
        }
        assert(!xiaotai_cloud_recognition_close(&r) && !r);
    }
    assert(xiaotai_mem_host_outstanding() == before);
}

static void replace_field(char *dst, size_t bytes, const char *source, const char *match, const char *value)
{
    const char *pos = strstr(source, match);
    assert(pos && source != dst);
    int n = snprintf(dst, bytes, "%.*s%s%s", (int)(pos - source), source, value, pos + strlen(match));
    assert(n > 0 && (size_t)n < bytes);
}

static void names_and_policy(void)
{
    char json[2048], other[2048];
    const char long_name[] = "\"0123456789012345678901234567890123456789012345678901234567890123"
                             "0123456789012345678901234567890123456789012345678901234567890123\"";
    const char *const names[] = {"null", "42", "{}", "[]", "false", long_name};
    Query q = {.id = key, .op = XIAOTAI_RECOGNITION_STATUS, .request_id = "order_9"};
    expected = "https://service.test/v1/recognition/requests/order_9";
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        int n = snprintf(other, sizeof(other), "\"scheme_name\":%s,\"scheme_id\"", names[i]);
        assert(n > 0 && (size_t)n < sizeof(other));
        replace_field(json, sizeof(json), task, "\"scheme_id\"", other);
        Request *r = NULL;
        body = json;
        assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
        xiaotai_err_t expected_rc = !i ? XIAOTAI_OK : names[i] == long_name ? XIAOTAI_ERR_INVALID_SIZE :
                                                                               XIAOTAI_ERR_INVALID_RESPONSE;
        assert(xiaotai_cloud_recognition_execute(r, NULL, 0, 5000) == expected_rc);
        xiaotai_cloud_recognition_info info;
        assert(!xiaotai_cloud_recognition_read(r, &info) && info.error == expected_rc);
        if (expected_rc) assert(!info.terminal && !info.result_count && !info.status_revision && !info.state);
        assert(!xiaotai_cloud_recognition_close(&r));
    }
    q = (Query){.id = key, .op = XIAOTAI_RECOGNITION_CONFIG};
    expected = "https://service.test/v1/recognition/config";
    const struct {
        const char *match, *value, *reason;
    } rows[] = {
        {"\"enabled\":true,", "\"enabled\":false,", "disabled"},
        {"\"allowed\":true", "\"allowed\":false", "denied"},
        {"\"enabled\":true}", "\"enabled\":false}", "scheme_disabled"},
        {"\"used\":5", "\"used\":17", "quota"},
        {"\"used\":5", "\"used\":5", "unavailable"},
        {"\"Bell\"", long_name, NULL},
    };
    replace_field(other, sizeof(other), config, "\"effective_enabled\":true", "\"effective_enabled\":false");
    for (size_t i = 0; i < sizeof(rows) / sizeof(*rows); ++i) {
        Request *r = NULL;
        replace_field(json, sizeof(json), other, rows[i].match, rows[i].value);
        body = json;
        assert(!xiaotai_cloud_recognition_open(&session, &q, &r));
        xiaotai_err_t rc = xiaotai_cloud_recognition_execute(r, NULL, 0, 5000);
        if (rows[i].reason) {
            char why[64];
            size_t n;
            assert(!rc && !xiaotai_cloud_recognition_read_text(r, XIAOTAI_RECOGNITION_REASON, 0, 0, why,
                                                               sizeof(why), &n));
            assert(!strcmp(why, rows[i].reason));
        } else assert(rc == XIAOTAI_ERR_INVALID_SIZE);
        assert(!xiaotai_cloud_recognition_close(&r));
    }
    body = NULL;
}

static void classification(void)
{
#define OUT(name) XIAOTAI_CLOUD_SERVICE_REQUEST_##name
#define REC(name) XIAOTAI_RECOGNITION_##name
#define CLASS(op, rc, info) xiaotai_cloud_recognition_classify(op, rc, info)
    xiaotai_cloud_recognition_info i = {.op = REC(SUBMIT)};
    assert(CLASS(99, XIAOTAI_FAIL, NULL) == OUT(UNKNOWN));
    assert(CLASS(REC(STATUS), XIAOTAI_FAIL, &i) == OUT(UNKNOWN));
    assert(CLASS(i.op, XIAOTAI_OK, NULL) == OUT(UNKNOWN));
    assert(CLASS(i.op, XIAOTAI_OK, &i) == OUT(OK));
    assert(CLASS(i.op, XIAOTAI_ERR_BUSY, NULL) == OUT(RETRYABLE));
    assert(CLASS(i.op, XIAOTAI_ERR_NO_MEM, &i) == OUT(PERMANENT));
    i.started = true;
    i.http_status = 403;
    assert(CLASS(i.op, XIAOTAI_FAIL, &i) == OUT(UNCONFIRMED));
    i.error = XIAOTAI_ERR_INVALID_RESPONSE;
    assert(CLASS(i.op, XIAOTAI_OK, &i) == OUT(UNKNOWN));
    assert(CLASS(i.op, i.error, &i) == OUT(PERMANENT));
    i.http_status = 200;
    i.service_code = 403;
    assert(CLASS(i.op, i.error, &i) == OUT(PERMANENT));
    i.service_code = 0;
    i.http_status = 503;
    assert(CLASS(i.op, i.error, &i) == OUT(PERMANENT));
    i.http_status = 408;
    assert(CLASS(i.op, i.error, &i) == OUT(UNCONFIRMED));
    i.http_status = 500;
    assert(CLASS(i.op, i.error, &i) == OUT(UNCONFIRMED));
    const xiaotai_err_t transient[] = {XIAOTAI_ERR_BUSY, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_NO_MEM, XIAOTAI_FAIL};
    for (unsigned n = 0; n < sizeof transient / sizeof *transient; ++n)
        assert(CLASS(REC(CONFIG), transient[n], NULL) == OUT(RETRYABLE));
    assert(CLASS(REC(STATUS), XIAOTAI_ERR_NOT_FOUND, NULL) == OUT(PERMANENT));
    i.op = REC(STATUS);
    assert(CLASS(i.op, i.error, &i) == OUT(RETRYABLE));
    i.http_status = 0;
    assert(CLASS(i.op, XIAOTAI_ERR_TIMEOUT, &i) == OUT(RETRYABLE));
    assert(CLASS(i.op, XIAOTAI_ERR_NOT_FOUND, &i) == OUT(NOT_FOUND));
    i.http_status = 404;
    assert(CLASS(i.op, i.error, &i) == OUT(NOT_FOUND));
    assert(CLASS(i.op, XIAOTAI_FAIL, &i) == OUT(NOT_FOUND));
    i.op = REC(SPEECH);
    assert(CLASS(i.op, i.error, &i) == OUT(NOT_FOUND));
    i.op = REC(CONFIG);
    assert(CLASS(i.op, i.error, &i) == OUT(PERMANENT));
    i.http_status = 429;
    assert(CLASS(i.op, i.error, &i) == OUT(RETRYABLE));
    i.http_status = 200;
    assert(CLASS(i.op, i.error, &i) == OUT(PERMANENT));
#undef CLASS
#undef REC
#undef OUT
}

int main(void)
{
    classification();
    int64_t before = xiaotai_mem_host_outstanding();
    xiaotai_http_host_set_responder(respond, NULL, true);
    http_status = 200;
    assert(!xiaotai_mutex_init(&session.gate_mutex));
    assert(!xiaotai_mutex_init(&session.ticket.mutex));
    basics();
    cancelling();
#if defined(REC_LINK_WRAP)
    cancel_after_transfer();
    cancel_in_flight_pins_http();
#endif
    cancel_execute_stress();
    names_and_policy();
    responses();
    xiaotai_mutex_deinit(&session.ticket.mutex);
    xiaotai_mutex_deinit(&session.gate_mutex);
    xiaotai_http_host_set_responder(NULL, NULL, false);
    assert(xiaotai_mem_host_outstanding() == before);
    puts("recognition ownership, cancellation and parsing OK");
    return 0;
}
