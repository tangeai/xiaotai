// Exercise the shared cloud owner with a callback-only, process-local RTC backend.
// No vendor transport is linked into these callbacks.
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_tirtc.h"
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_cloud_service_session Session;
enum { GENERATION = 17, CONNECTION = 7 };
static xiaotai_rtc_upcalls_t up;
static xiaotai_signal_t changed;
static atomic_bool burst, stop_requested, permit_stop, released;
static atomic_uint attempts, accepted, notes, states;
static bool detail_seen;
static bool stopped, inline_batch, end_on_send;
static xiaotai_signal_t queued;
static unsigned sends;
static void send_batch(void);
static const char cut[] = "{\"method\":\"interrupt\"}";
static const char begin[] = "{\"method\":\"round_start\"}";
static const char end[] = "{\"method\":\"end_session\"}";

static void event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL)) {
        const xiaotai_cloud_service_rtc_ended_event *d = e->data;
        assert(!detail_seen && states == 2 && e->size == sizeof *d);
        assert(d->event.generation == GENERATION && d->event.state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED);
        assert(d->event.result == XIAOTAI_OK && d->reason == XIAOTAI_CLOUD_SERVICE_RTC_END_LOCAL);
        detail_seen = true;
    } else if (!strcmp(e->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC)) {
        const xiaotai_cloud_service_rtc_event *value = e->data;
        assert(e->size == sizeof *value && value->generation == GENERATION);
        const unsigned i = states;
        static const xiaotai_cloud_service_rtc_state sequence[] = {
            XIAOTAI_CLOUD_SERVICE_RTC_READY, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, XIAOTAI_CLOUD_SERVICE_RTC_ENDED,
            XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
        assert(i < sizeof sequence / sizeof *sequence && value->state == sequence[i]);
        if (i < 2) assert(value->result == XIAOTAI_OK);
        if (i == 2) assert(detail_seen);
        if (i == 3) assert(released);
        states = i + 1;
    } else {
        const xiaotai_cloud_service_rtc_command_event *value = e->data;
        assert(e->size == sizeof *value && value->generation == GENERATION && value->word == 0x2100);
        static const char *const expected[] = {cut, begin, end};
        const unsigned i = notes;
        assert(i < sizeof expected / sizeof *expected);
        assert(value->size == strlen(expected[i]) && !memcmp(value->data, expected[i], value->size));
        if (i == 2) assert(accepted == 2);
        notes = i + 1;
    }
    xiaotai_signal_give(&changed);
}

static xiaotai_err_t subscribe(void)
{
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, event, NULL));
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, event, NULL));
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, event, NULL);
}

static void restart(void)
{
    assert(0 && "unexpected restart");
}

static const xiaotai_rtc_caps_t *caps(void *ctx)
{
    (void)ctx;
    static const xiaotai_rtc_caps_t value = {.opus_16k_duplex = true};
    return &value;
}

static xiaotai_err_t start(void *ctx, const xiaotai_rtc_start_t *opts, const xiaotai_rtc_upcalls_t *callbacks,
                           int *detail)
{
    (void)ctx;
    (void)detail;
    assert(!strcmp(opts->device_id, "test-device") && !strcmp(opts->device_secret, "fixture-key"));
    assert(opts->endpoint && opts->links == 1);
    up = *callbacks;
    up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    return XIAOTAI_OK;
}
static xiaotai_err_t dial(void *ctx, const char *peer, const char *token, uint32_t request, int *detail)
{
    (void)ctx;
    (void)detail;
    assert(!strcmp(peer, "peer") && !strcmp(token, "t"));
    up.on_connected(up.ctx, request, CONNECTION, XIAOTAI_RTC_END_NONE, 0);
    if (inline_batch) send_batch();
    return XIAOTAI_OK;
}

static void note(const char *body)
{
    up.on_command(up.ctx, CONNECTION, 0x2100, (const uint8_t *)body, strlen(body));
}

static void packet(uint8_t stream, uint8_t sequence)
{
    const xiaotai_rtc_frame_t wire = {.stream = stream,
                                      .media = XIAOTAI_RTC_MEDIA_AUDIO,
                                      .codec = XIAOTAI_RTC_AUDIO_OPUS_16K,
                                      .key = sequence == 0,
                                      .timestamp_ms = sequence * 20U};
    uint8_t data[3] = {0x48, sequence, 0x10};
    up.on_frame(up.ctx, CONNECTION, &wire, data, sizeof data);
}

static void send_batch(void)
{
    packet(1, 1);
    note(cut);
    packet(1, 2);
    note(begin);
    packet(2, 3);
    packet(1, 0); /* invalid audio key flag */
    packet(1, 4);
    packet(1, 5);
    note(end);
    packet(1, 6);
}

static xiaotai_err_t send_audio(void *ctx, xiaotai_rtc_conn_t id, const xiaotai_rtc_frame_t *wire,
                                const uint8_t *data, size_t size, int *detail)
{
    (void)ctx;
    (void)detail;
    assert(end_on_send && id == CONNECTION && wire->stream == 1 && size == 3 && data[0] == 0x48);
    if (++sends == 1) {
        /* Keep the owner inside the first send until the rest of the batch is queued. */
        assert(xiaotai_signal_take(&queued, 3000));
        send_batch();
    }
    return XIAOTAI_OK;
}

static unsigned poll_backend(void *ctx)
{
    (void)ctx;
    if (atomic_exchange(&burst, false)) {
        // Simulate the old turn's queued tail, a late frame, a foreign stream, and a very short new reply.
        send_batch();
        return 1;
    }
    if (stop_requested && permit_stop && !stopped) {
        stopped = true;
        up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        return 1;
    }
    return 0;
}

static xiaotai_err_t disconnect_peer(void *ctx, xiaotai_rtc_conn_t id, int *detail)
{
    (void)ctx;
    (void)detail;
    assert(id == CONNECTION);
    return XIAOTAI_OK;
}

static xiaotai_err_t stop(void *ctx, int *detail)
{
    (void)ctx;
    (void)detail;
    assert(!atomic_exchange(&stop_requested, true));
    xiaotai_signal_give(&changed);
    return XIAOTAI_OK;
}

static void uninit(void *ctx)
{
    (void)ctx;
    assert(stopped && !atomic_exchange(&released, true));
    memset(&up, 0, sizeof up);
}

xiaotai_rtc_end_t xiaotai_rtc_tirtc_end(int detail)
{
    (void)detail;
    return XIAOTAI_RTC_END_FAILED;
}

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *cfg)
{
    static const xiaotai_rtc_backend_ops_t ops = {.caps = caps,
                                                  .start = start,
                                                  .connect_service = dial,
                                                  .disconnect = disconnect_peer,
                                                  .poll = poll_backend,
                                                  .send = send_audio,
                                                  .stop = stop,
                                                  .uninit = uninit};
    assert(cfg && cfg->opus_16k && cfg->wake && cfg->wake_ctx);
    return (xiaotai_rtc_backend_t){.ops = &ops};
}

static xiaotai_frame_result_t down(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    assert(generation == GENERATION && frame->format == XIAOTAI_FRAME_OPUS_16K && notes == 2);
    const unsigned sequence = 4 + accepted;
    assert(sequence <= 5 && frame->timestamp_ms == 20U * sequence && frame->size == 3 && frame->data[1] == sequence);
    if (!atomic_fetch_add(&attempts, 1)) return XIAOTAI_FRAME_AGAIN;
    ++accepted;
    return XIAOTAI_FRAME_OK;
}

void cloud_packet_end_on_send(void)
{
    end_on_send = true;
}

void cloud_packet_replay(Session *s, xiaotai_cloud_service_access_ref stale, bool inline_delivery)
{
    inline_batch = inline_delivery;
    static const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    static const xiaotai_module_t *const modules[] = {&module};
    static const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1, .restart = restart};
    assert(!xiaotai_signal_init(&changed));
    assert(!xiaotai_framework_start(&config));
    xiaotai_cloud_service_access current;
    assert(!xiaotai_cloud_service_ai_access(s, &current));
    assert(!xiaotai_cloud_service_rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, GENERATION));
    while (!states) assert(xiaotai_signal_take(&changed, 6000));
    const xiaotai_cloud_media_bridge_options options = {.audio_stream = 1, .downlink = down};
    const xiaotai_media_audio_pair_t formats = {.up = XIAOTAI_AUDIO_UP_OPUS_16K,
                                                .down = XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    xiaotai_frame_sink_t send = NULL;
    if (!inline_batch)
        assert(!xiaotai_cloud_media_bridge_bind_audio_profile(s, GENERATION, &options, formats, &send) && send);
    assert(xiaotai_cloud_service_rtc_connect(s, GENERATION, stale) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_service_rtc_connect(s, GENERATION, current.ref));
    while (states < 2) assert(xiaotai_signal_take(&changed, 6000));
    if (inline_batch) {
        /* The first round was delivered from connect_service(), before
         * CONNECTED was published and before the media bridge was bound. */
        assert(!xiaotai_cloud_media_bridge_bind_audio_profile(s, GENERATION, &options, formats, &send) && send);
    } else if (end_on_send) {
        assert(!xiaotai_signal_init(&queued));
        const uint8_t data[] = {0x48, 1, 0x10};
        xiaotai_media_frame_t frame = {.format = XIAOTAI_FRAME_OPUS_16K, .data = data, .size = sizeof data};
        for (unsigned i = 0; i < 8; ++i) {
            frame.timestamp_ms = i * 20U;
            assert(send(GENERATION, &frame) == XIAOTAI_FRAME_OK);
        }
        xiaotai_signal_give(&queued);
    } else {
        burst = true;
    }
    while (notes < 3) assert(xiaotai_signal_take(&changed, 6000));
    assert(attempts == 3 && accepted == 2);
    uint64_t ticket = 42;
    assert(xiaotai_cloud_service_rtc_hold_audio(GENERATION, &ticket) == XIAOTAI_ERR_INVALID_STATE);
    assert(ticket == 42);
    assert(xiaotai_cloud_service_rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, GENERATION) == XIAOTAI_ERR_BUSY);
    while (!stop_requested || states < 3) assert(xiaotai_signal_take(&changed, 6000));
    assert(!released && states == 3);
    assert(xiaotai_cloud_service_rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, GENERATION) == XIAOTAI_ERR_BUSY);
    permit_stop = true;
    while (states < 4) assert(xiaotai_signal_take(&changed, 6000));
    assert(released);
    if (end_on_send) {
        assert(sends == 1);
        xiaotai_signal_deinit(&queued);
    }
    xiaotai_err_t status;
    unsigned retries = 0;
    while ((status = xiaotai_cloud_service_rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, GENERATION)) ==
           XIAOTAI_ERR_BUSY) {
        assert(++retries < 3000);
        xiaotai_delay_ms(1);
    }
    assert(!status);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&changed);
    puts("PASS: RTC turn ordering and delayed stop");
}
