// SPDX-License-Identifier: MIT
/* Public bridge replay, with a synchronous backend on the real RTC owner. */
#define _POSIX_C_SOURCE 200809L
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai_http_host.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { printf("failed line %d: %s\n", __LINE__, #expr); fflush(stdout); abort(); } } while (0)
#define CS(x) xiaotai_cloud_service_##x
#define RTC(x) XIAOTAI_CLOUD_SERVICE_RTC_##x
static xiaotai_rtc_upcalls_t callbacks;
static atomic_uint state = UINT32_MAX, sends, receives, up, down;
static xiaotai_signal_t changed;
static const uint64_t generation = UINT64_C(0x100000007);
static bool room;
static unsigned batch;
enum { ROOM_ROUNDS = 3, AI_ROUNDS = 2 };
static int64_t first_ok[ROOM_ROUNDS], first_rx[ROOM_ROUNDS];
static bool rejected;

xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    /* Backpressure on the very last update must not lose silent totals. */
    if (!strcmp(name, "cloud.service.room_audio") && !rejected && strstr(args->text, " 9 9")) {
        rejected = true;
        return XIAOTAI_ERR_BUSY;
    }
    return __real_xiaotai_event_emit(name, args, data, size);
}

bool __wrap_xiaotai_clock_synced(void) { return true; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1700000000000LL; }
uint32_t __wrap_xiaotai_random(void) { return 12345678; }

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"code\":200,\"data\":{\"peer_id\":\"peer\",\"token\":\"t\"}}";
    if (strstr(q->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
               "\"ai-srv\":\"http://ai.test\",\"tirtc-srv\":\"http://rtc.test\",\"mqtt-srv\":\"mqtt://broker.test\"}";
    else if (strstr(q->url, "/device/token"))
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

static void event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC)) {
        const CS(rtc_event) *ev = e->data;
        CHECK(ev->generation == generation);
        state = ev->state;
    } else {
        unsigned long long gen;
        unsigned tx, rx;
        CHECK(room && !e->size && sscanf(e->args.text, "%llu %u %u", &gen, &tx, &rx) == 3);
        CHECK(gen == generation && tx >= up && rx >= down);
        up = tx;
        down = rx;
    }
    xiaotai_signal_give(&changed);
}

static xiaotai_err_t subscribe(void)
{
    CHECK(!xiaotai_event_subscribe("cloud.service.room_audio", event, NULL));
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, event, NULL);
}

static const xiaotai_rtc_caps_t *caps(void *ctx)
{
    (void)ctx;
    static const xiaotai_rtc_caps_t value = {.services = true, .opus_16k_duplex = true};
    return &value;
}

static xiaotai_err_t start(void *ctx, const xiaotai_rtc_start_t *opts, const xiaotai_rtc_upcalls_t *cb, int *detail)
{
    (void)ctx; (void)opts; (void)detail;
    callbacks = *cb;
    cb->on_system(cb->ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    return XIAOTAI_OK;
}

static xiaotai_err_t dial(void *ctx, const char *peer, const char *token, uint32_t id, int *detail)
{
    (void)ctx; (void)peer; (void)token; (void)detail;
    callbacks.on_connected(callbacks.ctx, id, 7, XIAOTAI_RTC_END_NONE, 0);
    return XIAOTAI_OK;
}

static void note(const char *body)
{
    callbacks.on_command(callbacks.ctx, 7, room ? 0x2200 : 0x2100, (const uint8_t *)body, strlen(body));
}

static void audio_batch(void)
{
    const char *snapshot = NULL;
    if (room) {
        snapshot = batch % 2 == 0
            ? "{\"method\":\"room_snapshot\",\"params\":{\"participants\":[{\"participant_id\":\"a\",\"mic_state\":\"speaking\"}]}}"
            : "{\"method\":\"room_snapshot\",\"params\":{\"participants\":[{\"participant_id\":\"b\",\"mic_state\":\"speaking\"}]}}";
        note(snapshot);
    } else {
        note("{\"method\":\"round_start\"}");
    }
    const uint8_t packet[] = {0x48, 1, 2};
    xiaotai_rtc_frame_t frame = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .codec = XIAOTAI_RTC_AUDIO_OPUS_16K};
    for (unsigned i = 0; i < 5; ++i) {
        frame.stream = i ? 1 : 2;
        frame.key = i == 1;
        if (i == 2) first_rx[batch] = xiaotai_time_us();
        if (i == 3 && room) note(snapshot);
        callbacks.on_frame(callbacks.ctx, 7, &frame, packet, sizeof packet);
    }
    ++batch;
    if (!room) note("{\"method\":\"round_end\"}");
}

static xiaotai_err_t command(void *ctx, xiaotai_rtc_conn_t id, uint32_t word, const uint8_t *data, size_t size, int *detail)
{
    (void)ctx; (void)id; (void)word; (void)data; (void)detail;
    if (size == 1) audio_batch();
    if (size == 2) note("{\"method\":\"round_end\"}");
    return XIAOTAI_OK;
}

static xiaotai_err_t send_audio(void *ctx, xiaotai_rtc_conn_t id, const xiaotai_rtc_frame_t *f,
                                const uint8_t *data, size_t size, int *detail)
{
    (void)ctx; (void)id; (void)data; (void)size; (void)detail;
    CHECK(f->media == XIAOTAI_RTC_MEDIA_AUDIO);
    const unsigned attempt = ++sends;
    if (attempt % 4 == 2) first_ok[attempt / 4] = xiaotai_time_us();
    xiaotai_signal_give(&changed);
    return attempt % 4 == 1 ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t stop(void *ctx, int *detail)
{
    (void)ctx; (void)detail;
    callbacks.on_system(callbacks.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void uninit(void *ctx) { (void)ctx; }

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *cfg)
{
    (void)cfg;
    static const xiaotai_rtc_backend_ops_t ops = {
        .caps = caps, .start = start, .connect_service = dial, .command = command, .send = send_audio, .stop = stop, .uninit = uninit};
    return (xiaotai_rtc_backend_t){.ops = &ops};
}

static xiaotai_frame_result_t receive_audio(uint64_t gen, const xiaotai_media_frame_t *f)
{
    CHECK(gen == generation && f->format == XIAOTAI_FRAME_OPUS_16K);
    ++receives;
    xiaotai_signal_give(&changed);
    return XIAOTAI_FRAME_OK;
}

static void replay(CS(session) *s)
{
    CS(access) access;
    const CS(link) link = {.room = {.id = "r", .version = 1, .assigned = true},
                           .session_id = "0123456789abcdef0123456789abcdef"};
    CHECK(!(room ? CS(room_connect)(s, &link, &access) : CS(ai_access)(s, &access)));
    CHECK(!CS(rtc_start)(s, RTC(DIAL), generation));
    while (state != RTC(READY)) CHECK(xiaotai_signal_take(&changed, 3000));
    CHECK(!CS(rtc_connect)(s, generation, access.ref));
    while (state != RTC(CONNECTED)) CHECK(xiaotai_signal_take(&changed, 3000));
    if (room) CHECK(!CS(room_rtc_join)(s, generation));
    const xiaotai_cloud_media_bridge_options opt = {.audio_stream = 1, .downlink = receive_audio};
    const xiaotai_media_audio_pair_t formats = {.up = XIAOTAI_AUDIO_UP_PCMA_8K,
                                                .down = XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    xiaotai_frame_sink_t send;
    CHECK(!xiaotai_cloud_media_bridge_bind_audio_profile(s, generation, &opt, formats, &send));
    const uint8_t data[XIAOTAI_PCMA_UP_BYTES] = {1};
    const xiaotai_media_frame_t frame = {.data = data, .size = sizeof data, .format = XIAOTAI_FRAME_PCMA};
    const unsigned rounds = room ? ROOM_ROUNDS : AI_ROUNDS;
    for (unsigned round = 1; round <= rounds; ++round) {
        /* A quick tap opens capture, but the queued mic request samples
         * the released key. Only SET_MIC(false) reaches the RTC owner. */
        const bool quick_tap = room && round == 1;
        if (room && !quick_tap) CHECK(!CS(room_rtc_mic)(s, generation, true));
        for (unsigned i = 0; i < 4; ++i) {
            if (!room && round == 2 && i == 2) {
                while (sends != 6) CHECK(xiaotai_signal_take(&changed, 3000));
                CHECK(!CS(rtc_send_command)(s, generation, 17, data, 2)); /* duplicate end */
            }
            CHECK(send(generation, &frame) == XIAOTAI_FRAME_OK);
        }
        while (sends != round * 4) CHECK(xiaotai_signal_take(&changed, 3000));
        if (quick_tap) {
            const CS(rtc_request) release = {
                .generation = generation, .request_id = 2, .action = RTC(SET_MIC), .speaking = false};
            CHECK(!CS(rtc_send)(s, &release));
        } else if (room) {
            CHECK(!CS(room_rtc_mic)(s, generation, false));
        }
        CHECK(!CS(rtc_send_command)(s, generation, 17, data, 1));
        while (receives != 3 * round) CHECK(xiaotai_signal_take(&changed, 3000));
        if (room) {
            while (up < 3 * round || down < 3 * round) CHECK(xiaotai_signal_take(&changed, 1000));
            CHECK(up == 3 * round && down == 3 * round);
        }
    }
    if (room) CHECK(!CS(room_rtc_leave)(s, generation));
    xiaotai_err_t err = CS(rtc_start)(s, RTC(IDLE), generation);
    if (err == XIAOTAI_ERR_BUSY) {
        while (state != RTC(CLOSED)) CHECK(xiaotai_signal_take(&changed, 3000));
        err = CS(rtc_start)(s, RTC(IDLE), generation);
    }
    CHECK(!err);
}

int main(int argc, char **argv)
{
    unsetenv("XIAOTAI_HOST_LOG_QUIET");
    room = argc == 2 && !strcmp(argv[1], "room");
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    CHECK(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    static const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    static const xiaotai_module_t *const modules[] = {&module};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    CHECK(!xiaotai_signal_init(&changed));
    CHECK(!xiaotai_framework_start(&config));
    xiaotai_http_host_set_responder(respond, NULL, true);
    const CS(session_options) opts = {.builtin_url = "http://srv.test/services", .http_ms = 2000,
                                      .bind_budget_ms = 5000, .cleanup_margin_ms = 1000};
    CS(session) *s = NULL;
    CHECK(!CS(session_create)(&opts, &s));
    const CS(login_fields) login = {.identity = {.device_id = "test-device", .device_key = "fixture-key"},
                                    .fingerprint = "fp00112233445566"};
    CHECK(!CS(session_login)(s, &login, 1000));
    replay(s);
    CHECK(!CS(session_destroy)(&s));
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&changed);
    fflush(stderr);
    CHECK(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    char line[512];
    const unsigned rounds = room ? ROOM_ROUNDS : AI_ROUNDS;
    unsigned tx = 0, rx = 0;
    while (fgets(line, sizeof line, log)) {
        fputs(line, stderr);
        const char *sent = strstr(line, "t_first_audio_tx_ok=");
        const char *received = strstr(line, room ? "t_peer_first_audio_rx=" : "t_first_tts_rx=");
        if (sent) {
            const long long stamp = strtoll(strchr(sent, '=') + 1, NULL, 10);
            CHECK(tx < rounds && first_ok[tx] && stamp >= first_ok[tx] && stamp <= first_rx[tx]);
            ++tx;
        }
        if (received) {
            CHECK(rx < rounds && first_rx[rx] && strtoll(strchr(received, '=') + 1, NULL, 10) >= first_rx[rx]);
            ++rx;
        }
        CHECK(!strstr(line, room ? "t_first_tts_rx=" : "t_peer_first_audio_rx="));
    }
    fclose(log);
    CHECK(tx == rounds && rx == rounds && rejected == room);
    return 0;
}
