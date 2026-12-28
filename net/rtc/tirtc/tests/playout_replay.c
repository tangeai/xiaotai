// SPDX-License-Identifier: MIT
#include "fake_tirtc.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/rtc_tirtc.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static xiaotai_rtc_backend_t backend;
static unsigned generation, splits;

size_t TiRtcGetSendBufferUsed(tirtc_conn_t conn)
{
    (void)conn;
    return 0;
}

xiaotai_frame_result_t __real_xiaotai_media_split_pcma_downlink(const uint8_t *, size_t, uint32_t,
                                                                xiaotai_pcma_slice_sink_t, void *);
xiaotai_frame_result_t __wrap_xiaotai_media_split_pcma_downlink(const uint8_t *data, size_t size, uint32_t ts,
                                                                xiaotai_pcma_slice_sink_t sink, void *ctx)
{
    ++splits;
    return __real_xiaotai_media_split_pcma_downlink(data, size, ts, sink, ctx);
}

static void receive(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                    const uint8_t *bytes, size_t size)
{
    (void)ctx;
    assert(conn == 42 && frame->media == XIAOTAI_RTC_MEDIA_AUDIO && frame->stream == 10);
    assert(frame->codec == XIAOTAI_RTC_AUDIO_PCMA_8K && !frame->key);
    const xiaotai_media_frame_t f = {.format = XIAOTAI_FRAME_PCMA, .data = bytes,
                                     .size = size, .timestamp_ms = frame->timestamp_ms};
    assert(xiaotai_media_submit(generation, &f) == XIAOTAI_FRAME_OK);
}

void replay_start(void)
{
    fake_tirtc_reset();
    backend = xiaotai_rtc_tirtc(NULL);
    const xiaotai_rtc_start_t options = {
        .device_id = "device", .device_secret = "secret", .endpoint = "http://entry.invalid", .links = 2};
    static const xiaotai_rtc_upcalls_t up = {.on_frame = receive};
    int detail = 0;
    assert(!backend.ops->start(backend.self, &options, &up, &detail));
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    assert(xiaotai_rtc_tirtc_poll() == 1 && fake_tirtc.jitter_arg == 0);
}

void replay_packet(unsigned gen, uint8_t *data, unsigned bytes, uint32_t timestamp)
{
    generation = gen;
    unsigned before = splits;
    TIRTCFRAMEINFO fi = {.stream_id = 10, .media = TIRTC_AUDIO_ALAW, .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                         .ts = timestamp, .length = bytes};
    fake_tirtc.cbs->on_audio((tirtc_conn_t)(uintptr_t)42, &fi, data);
    memset(data, 0, bytes);
    assert(splits == before + 1);
    assert(xiaotai_rtc_tirtc_poll() == (bytes + 319) / 320);
}

void replay_stop(void)
{
    int detail = 0;
    assert(!backend.ops->stop(backend.self, &detail));
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    assert(xiaotai_rtc_tirtc_poll() == 1);
}
