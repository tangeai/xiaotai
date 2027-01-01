// SPDX-License-Identifier: MIT
/* SDK callbacks and queue publication. Consumption stays on the owner. */
#include "rtc_tirtc_internal.h"

#include <string.h>
#include "xiaotai/port/log.h"
#if XIAOTAI_DEVICE_PLAYOUT == 1
#include "xiaotai/media_frame.h"
#endif

/* [TiRTC thread] Queues one callback; false (counted) when the ring is full. */
static bool enqueue(const event_t *event, size_t size)
{
    unsigned pos = 0;
    cell_t *cell = NULL;
    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    pos = rtc_tirtc_rx_state->head;
    cell = &rtc_tirtc_rx_state->cells[pos & (XIAOTAI_RTC_TIRTC_QUEUE - 1U)];
    if ((int)(cell->seq - pos) != 0) {
        ++rtc_tirtc_rx_state->dropped;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        return false;
    }
    rtc_tirtc_rx_state->head = pos + 1U;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);

    memcpy(&cell->event, event, offsetof(event_t, data) + size);

    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    cell->seq = pos + 1U;
    ++rtc_tirtc_rx_state->queued;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
    return true;
}

static void push(const event_t *event, size_t size)
{
    if (rtc_tirtc_enter_callback(false)) rtc_tirtc_leave_callback(enqueue(event, size));
}

static bool enqueue_subscription(uintptr_t conn, uint8_t stream, xiaotai_rtc_media_t media, bool on)
{
    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    const unsigned pos = rtc_tirtc_rx_state->sub_head;
    sub_cell_t *cell = &rtc_tirtc_rx_state->subs[pos & (TIRTC_SUBSCRIPTION_QUEUE - 1U)];
    if ((int)(cell->seq - pos) != 0) {
        ++rtc_tirtc_rx_state->dropped;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        return false;
    }
    rtc_tirtc_rx_state->sub_head = pos + 1U;
    cell->conn = conn;
    cell->media = media;
    cell->stream = stream;
    cell->on = on;
    cell->events_before = rtc_tirtc_rx_state->head;
    cell->seq = pos + 1U;
    ++rtc_tirtc_rx_state->queued;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
    return true;
}

/* [TiRTC thread] Queues one command; dropped (counted) when the ring is full,
 * the command too long or there is no buffer. */
static bool push_command(uintptr_t conn, uint32_t word, const void *data, uint32_t size)
{
    if (!rtc_tirtc_rx_state->command_bytes || size > XIAOTAI_RTC_TIRTC_COMMAND_MAX || (size && !data)) {
        xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
        ++rtc_tirtc_rx_state->commands_dropped;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        return false;
    }
    unsigned pos = 0;
    command_cell_t *cell = NULL;
    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    pos = rtc_tirtc_rx_state->command_head;
    cell = &rtc_tirtc_rx_state->commands[pos & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U)];
    if ((int)(cell->seq - pos) != 0) {
        ++rtc_tirtc_rx_state->commands_dropped;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        return false;
    }
#if TIRTC_OPUS_RX
    /* Pin the packet boundary at reservation, before either queue can advance. */
    cell->events_before = rtc_tirtc_rx_state->head;
#endif
    rtc_tirtc_rx_state->command_head = pos + 1U;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);

    const size_t index = pos & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U);
    cell->conn = conn;
    cell->word = word;
    cell->size = (uint16_t)size;
    if (size) memcpy(rtc_tirtc_rx_state->command_bytes + index * XIAOTAI_RTC_TIRTC_COMMAND_MAX, data, size);

    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    cell->seq = pos + 1U;
    ++rtc_tirtc_rx_state->commands_received;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
    return true;
}

/* ---- TiRTC callbacks: any TiRTC thread, queue only ---- */

static void on_event(int event, const void *data, int len)
{
    (void)data;
    (void)len;
    if (event == TIRTC_EVENT_SYS_STOPPED) {
        if (rtc_tirtc_enter_callback(true)) {
            xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
            ++rtc_tirtc_rx_state->queued;
            xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
            rtc_tirtc_leave_callback(true);
        }
        return;
    }
    if (event != TIRTC_EVENT_SYS_STARTED) return;
    event_t e = {.kind = EV_SYSTEM, .event_or_detail = event};
    push(&e, 0);
}

static void on_conn_accepted(tirtc_conn_t hconn)
{
    event_t e = {.kind = EV_INBOUND, .conn = (uintptr_t)hconn};
    push(&e, 0);
}

static void on_conn_error(tirtc_conn_t hconn, int error)
{
    event_t e = {.kind = EV_ENDED, .conn = (uintptr_t)hconn, .event_or_detail = error};
    push(&e, 0);
}

static void on_disconnected(tirtc_conn_t hconn)
{
    event_t e = {.kind = EV_CLOSED, .conn = (uintptr_t)hconn};
    push(&e, 0);
}

static bool enqueue_frame(tirtc_conn_t hconn, xiaotai_rtc_media_t media, uint8_t codec, const TIRTCFRAMEINFO *fi,
                          const void *data)
{
    if (!fi || (fi->length && !data)) return false;
    const xiaotai_rtc_tirtc_video_pool_t *pool = &rtc_tirtc_rx_state->config.video_pool;
    const bool audio = AUDIO_SLOTS != 0 && media == XIAOTAI_RTC_MEDIA_AUDIO &&
                       codec == XIAOTAI_RTC_AUDIO_OPUS_16K && rtc_tirtc_opus_rx_enabled();
    const bool video = media == XIAOTAI_RTC_MEDIA_VIDEO && pool->slots;
    const unsigned slots = audio ? AUDIO_SLOTS : video ? pool->slots : 0U;
    const unsigned first = audio ? VIDEO_SLOTS : 0U;
    const size_t capacity = audio ? AUDIO_MAX : video ? pool->frame_bytes : XIAOTAI_RTC_TIRTC_FRAME_MAX;
    if (fi->length > capacity) {
        xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
        ++rtc_tirtc_rx_state->dropped;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        return false;
    }
    event_t e = {
        .kind = EV_FRAME,
        .conn = (uintptr_t)hconn,
        .frame = {.media = media,
                  .stream = fi->stream_id,
                  /* Audio flags describe the sample format, including bit 0. */
                  .key = media == XIAOTAI_RTC_MEDIA_VIDEO && TIRTC_IS_KEY_FRAME(fi->flags) != 0,
                  .timestamp_ms = fi->ts,
                  .codec = codec},
        .size = fi->length,
    };
    if (slots) {
        const unsigned limit = first + slots;
        unsigned slot = limit;
        xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
        for (unsigned i = first; i < limit; ++i) {
            if (!rtc_tirtc_rx_state->held[i]) {
                rtc_tirtc_rx_state->held[i] = true;
                slot = i;
                break;
            }
        }
        if (slot == limit) ++rtc_tirtc_rx_state->dropped;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        if (slot == limit) return false;
        e.slot = (uint8_t)(slot + 1U);
        if (fi->length) memcpy(rtc_tirtc_frame_bytes(slot), data, fi->length);
        if (enqueue(&e, 0)) return true;
        xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
        rtc_tirtc_rx_state->held[slot] = false;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        return false;
    }
    if (fi->length) memcpy(e.data, data, fi->length);
    return enqueue(&e, fi->length);
}

#if XIAOTAI_DEVICE_PLAYOUT == 1
_Static_assert(XIAOTAI_PCMA_DOWN_MAX == XIAOTAI_RTC_TIRTC_FRAME_MAX &&
               XIAOTAI_PCMA_DOWN_PACKET_MAX == TIRTC_AUDIO_ALAW_MAX_PACKET, "PCMA receive bounds");

typedef struct {
    tirtc_conn_t conn;
    TIRTCFRAMEINFO info;
    unsigned accepted;
} pcma_rx_t;

static xiaotai_frame_result_t enqueue_pcma(void *context, const xiaotai_media_frame_t *slice)
{
    pcma_rx_t *rx = context;
    rx->info.length = (uint32_t)slice->size;
    rx->info.ts = slice->timestamp_ms;
    if (!enqueue_frame(rx->conn, XIAOTAI_RTC_MEDIA_AUDIO, XIAOTAI_RTC_AUDIO_PCMA_8K, &rx->info, slice->data))
        return XIAOTAI_FRAME_AGAIN;
    ++rx->accepted;
    return XIAOTAI_FRAME_OK;
}
#endif

static void on_audio(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data)
{
    if (!rtc_tirtc_enter_callback(false)) return;
    uint8_t codec = XIAOTAI_RTC_AUDIO_PCMA_8K;
#if TIRTC_OPUS_RX
    if (fi && rtc_tirtc_opus_rx_enabled() && fi->media == TIRTC_AUDIO_OPUS && fi->flags == TIRTC_AUDIOSAMPLE_16K16B1C)
        codec = XIAOTAI_RTC_AUDIO_OPUS_16K;
#endif
    const bool opus = codec == XIAOTAI_RTC_AUDIO_OPUS_16K;
    const bool alaw = fi && fi->media == TIRTC_AUDIO_ALAW && fi->flags == TIRTC_AUDIOSAMPLE_8K16B1C;
    if (!fi || !data || fi->length == 0U || (!opus && !alaw) ||
        fi->length > (opus ? (uint32_t)AUDIO_MAX : (uint32_t)TIRTC_AUDIO_ALAW_MAX_PACKET)) {
        xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
        const unsigned rej = ++rtc_tirtc_rx_state->audio_rejected;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        if (rej <= 3U || (rej % 100U) == 0U) {
            XIAOTAI_LOGW("tirtc", "audio rx reject count=%u stream=%u media=%u flags=%u len=%u",
                         rej, fi ? (unsigned)fi->stream_id : 0U, fi ? (unsigned)fi->media : 0U,
                         fi ? (unsigned)fi->flags : 0U, fi ? (unsigned)fi->length : 0U);
        }
        rtc_tirtc_leave_callback(false);
        return;
    }
    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    ++rtc_tirtc_rx_state->audio_received;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
#if XIAOTAI_DEVICE_PLAYOUT == 1
    if (opus) {
        rtc_tirtc_leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_AUDIO, codec, fi, data));
        return;
    }
    pcma_rx_t rx = {.conn = hconn, .info = *fi};
    /* enqueue_frame accounts for a full ring. Wake once even on partial delivery. */
    (void)xiaotai_media_split_pcma_downlink(data, fi->length, fi->ts, enqueue_pcma, &rx);
    rtc_tirtc_leave_callback(rx.accepted != 0);
#else
    /* Keep each Opus packet intact in the optional audio pool. Only PCMA
     * can be split at a sample boundary into the shared 40 ms slots. */
    const uint32_t max_chunk = XIAOTAI_RTC_TIRTC_FRAME_MAX;
    if (opus || fi->length <= max_chunk) {
        rtc_tirtc_leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_AUDIO, codec, fi, data));
        return;
    }
    /* 8 kHz mono G.711 A-law is stateless (1 byte = 1 sample = 0.125 ms); split oversize
     * browser/H5 packets into bounded chunks and abort on the first enqueue failure so
     * trailing chunks are never delivered out of order. */
    const uint8_t *bytes = (const uint8_t *)data;
    bool any_queued = false;
    for (uint32_t offset = 0U; offset < fi->length;) {
        const uint32_t remain = fi->length - offset;
        const uint32_t chunk = remain > max_chunk ? max_chunk : remain;
        TIRTCFRAMEINFO sub = *fi;
        sub.length = chunk;
        sub.ts = fi->ts + (offset / 8U);
        if (!enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_AUDIO, codec, &sub, bytes + offset)) {
            break;
        }
        any_queued = true;
        offset += chunk;
    }
    rtc_tirtc_leave_callback(any_queued);
#endif
}

static void on_video(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data)
{
    if (!rtc_tirtc_enter_callback(false)) return;
    const uint8_t codec = !fi ? XIAOTAI_RTC_VIDEO_NONE
                          : fi->media == TIRTC_VIDEO_H264 ? XIAOTAI_RTC_VIDEO_H264
                          : fi->media == TIRTC_VIDEO_JPEG ? XIAOTAI_RTC_VIDEO_MJPEG
                                                           : XIAOTAI_RTC_VIDEO_NONE;
    if (codec == XIAOTAI_RTC_VIDEO_NONE) {
        xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
        ++rtc_tirtc_rx_state->video_rejected;
        xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
        rtc_tirtc_leave_callback(false);
        return;
    }
    xiaotai_critical_enter(&rtc_tirtc_rx_state->lock);
    ++rtc_tirtc_rx_state->video_received;
    xiaotai_critical_exit(&rtc_tirtc_rx_state->lock);
    rtc_tirtc_leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_VIDEO, codec, fi, data));
}

static void on_message(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data)
{
    if (!rtc_tirtc_enter_callback(false)) return;
    rtc_tirtc_leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_DATA, XIAOTAI_RTC_VIDEO_NONE, fi, data));
}

static void on_command(tirtc_conn_t hconn, uint32_t cmdw, const void *data, uint32_t len)
{
    if (rtc_tirtc_enter_callback(false)) rtc_tirtc_leave_callback(push_command((uintptr_t)hconn, cmdw, data, len));
}

/* The peer asks for a key frame on one of our streams. */
static void on_request_key_frame(tirtc_conn_t hconn, uint8_t stream_id)
{
    event_t e = {.kind = EV_KEY_REQUEST, .conn = (uintptr_t)hconn, .frame = {.stream = stream_id}};
    push(&e, 0);
}

void rtc_tirtc_on_connect_result(int error, tirtc_conn_t hconn, void *user_data)
{
    event_t e = {
        .kind = EV_CONNECTED,
        .request = (uint32_t)(uintptr_t)user_data,
        .conn = error == 0 ? (uintptr_t)hconn : 0U,
        .event_or_detail = error,
    };
    if (error == 0 && !hconn) e.event_or_detail = TIRTC_E_INTERNAL_ERROR;
    push(&e, 0);
}

static int subscription(tirtc_conn_t c, uint8_t stream, xiaotai_rtc_media_t media, bool on)
{
    if (!rtc_tirtc_enter_callback(false)) return TIRTC_E_BUSY;
    const bool queued = enqueue_subscription((uintptr_t)c, stream, media, on);
    rtc_tirtc_leave_callback(queued);
    return queued ? 0 : TIRTC_E_BUSY;
}
static int sub_video(tirtc_conn_t c, uint8_t id) { return subscription(c, id, XIAOTAI_RTC_MEDIA_VIDEO, true); }
static int sub_audio(tirtc_conn_t c, uint8_t id) { return subscription(c, id, XIAOTAI_RTC_MEDIA_AUDIO, true); }
static void unsub_video(tirtc_conn_t c, uint8_t id) { subscription(c, id, XIAOTAI_RTC_MEDIA_VIDEO, false); }
static void unsub_audio(tirtc_conn_t c, uint8_t id) { subscription(c, id, XIAOTAI_RTC_MEDIA_AUDIO, false); }

/* Must outlive the SDK run: TiRtcStart() keeps the pointer. */
const TIRTCCALLBACKS rtc_tirtc_callbacks = {
    .on_event = on_event,
    .on_conn_accepted = on_conn_accepted,
    .on_conn_error = on_conn_error,
    .on_disconnected = on_disconnected,
    .on_audio = on_audio,
    .on_video = on_video,
    .on_message = on_message,
    .on_command = on_command,
    .on_subscribe_video = sub_video,
    .on_unsubscribe_video = unsub_video,
    .on_subscribe_audio = sub_audio,
    .on_unsubscribe_audio = unsub_audio,
    .on_request_key_frame = on_request_key_frame,
};
