// SPDX-License-Identifier: MIT
#include "terminal_session.h"
#include "xiaotai/port/atomic.h"
#include "tirtc/tiRTC.h"
#include "tirtc/tgtrp.h"
#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
#include "tirtc/tiRTC_stat.h"
#endif
#include <string.h>

/* Keep the two vendor releases honest about values visible to the existing
 * session and packet queues. No SDK header is needed by their consumers. */
#define SAME(a, b) _Static_assert((int)(a) == (int)(b), #a " changed")
SAME(XT_RTC_STARTED, TIRTC_EVENT_SYS_STARTED);
SAME(XT_RTC_STOPPED, TIRTC_EVENT_SYS_STOPPED);
SAME(XT_RTC_LOG_STATS, TGTRP_LOG_FLAG_STAT);
SAME(XT_RTC_NOT_INITIALIZED, TIRTC_E_NOT_INITIALIZED);
SAME(XT_RTC_INVALID_HANDLE, TIRTC_E_INVALID_HANDLE);
SAME(XT_RTC_INVALID_PARAMETER, TIRTC_E_INVALID_PARAMETER);
SAME(XT_RTC_TIMEOUT, TIRTC_E_TIMEOUTED);
SAME(XT_RTC_BUSY, TIRTC_E_BUSY);
SAME(XT_RTC_REMOTE_CLOSE, TIRTC_E_CONN_REMOTECLOSE);
SAME(XT_RTC_NO_RESOURCE, TIRTC_E_LACK_OF_RESOURCE);
SAME(XT_RTC_INTERNAL, TIRTC_E_INTERNAL_ERROR);
SAME(XT_RTC_MONO_8K, TIRTC_AUDIOSAMPLE_8K16B1C);
SAME(XT_RTC_MONO_16K, TIRTC_AUDIOSAMPLE_16K16B1C);
SAME(XT_RTC_PCM, TIRTC_AUDIO_MIN);
SAME(XT_RTC_PCM, TIRTC_AUDIO_PCM);
SAME(XT_RTC_ALAW, TIRTC_AUDIO_ALAW);
SAME(XT_RTC_OPUS, TIRTC_AUDIO_OPUS);
SAME(XT_RTC_AUDIO_LAST, TIRTC_AUDIO_MAX);
SAME(XT_RTC_JPEG, TIRTC_VIDEO_JPEG);
SAME(XT_RTC_KEY_FRAME, TIRTC_FRAME_FLAG_KEY_FRAME);
#undef SAME
_Static_assert(sizeof(TIRTCFRAMEINFO) == 12 && sizeof(xt_rtc_frame_t) == 12, "frame header size");
#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(TIRTCCALLBACKS) == 60, "unexpected device callback ABI");
#endif

const char *xt_rtc_error(int error) { return TiRtcGetErrorStr(error); }
const char *xt_rtc_version(void) { return TiRtcGetVersion(); }

bool xt_rtc_needs_pending_link(bool verified_9088239c)
{
    /* Capture a pending registration only for archives with this ownership
     * convention. Never extend the workaround to a new SDK by version range. */
    const char *build = TiRtcGetBuildInfo();
    return build && ((strstr(build, "v2.4.0-7f41aae1") && strstr(build, "7750ab42")) ||
                     ((strstr(build, "v2.5.0-87c3c290") ||
                       (verified_9088239c && strstr(build, "v2.5.0-9088239c"))) &&
                      strstr(build, "f72f5d3c")));
}

/* Owner thread retires the callback table only after the stopped event.
 * The high bit prevents new borrowers while earlier callbacks finish.
 * Never wait in a callback or hold a lock over an SDK call. */
enum { RETIRED = 1u << 30 };
static atomic_uint callbacks_in_use = RETIRED;

static bool enter(void)
{
    unsigned state = atomic_load(&callbacks_in_use);
    while (!(state & RETIRED)) {
        if (atomic_compare_exchange_weak(&callbacks_in_use, &state, state + 1u)) return true;
    }
    return false;
}

static void leave(void)
{
    atomic_fetch_sub(&callbacks_in_use, 1u);
}

extern void __real_tgtrp_connection_set_on_error(
    tgtrp_connection connection, void (*callback)(tgtrp_connection, void *, int), void *context);

void __wrap_tgtrp_connection_set_on_error(
    tgtrp_connection connection, void (*callback)(tgtrp_connection, void *, int), void *context)
{
    if (connection && callback && context && enter()) {
        xt_rtc_events.pending(context);
        leave();
    }
    __real_tgtrp_connection_set_on_error(connection, callback, context);
}

bool xt_rtc_retryable(int error)
{
    switch (error) {
    case TIRTC_E_SERVER_ERROR:
    case TIRTC_E_TIMEOUTED:
    case TIRTC_E_HTTP_TIMEOUT:
    case TIRTC_E_HTTP_RESET:
    case TIRTC_E_HTTP_PEER_CLOSED:
    case TIRTC_E_HTTP_RESOLVE:
    case TIRTC_E_HTTP_CONNECT:
    case TIRTC_E_HTTP_SSL:
    case TIRTC_E_HTTP_GENERIC:
    case TIRTC_E_HTTP_SERVER_DOWN:
    case TIRTC_E_HTTP_SOCKET:
        return true;
    default:
        return false;
    }
}

void xt_rtc_logs(void (*log)(const char *, uint32_t), void (*trace)(const char *, va_list),
                 int level, int flags)
{
    TiRtcLogSetCallback(log);
    tgtrp_set_log_callback(trace);
    TiRtcLogSetLevel(level);
    tgtrp_set_log_level(flags);
}

int xt_rtc_set_buffer(uint32_t bytes)
{
    /* The SDK only accepts this option before initialization. */
    return TiRtcSetOption(TIRTC_OPT_MAX_SEND_BUFFER, &bytes, sizeof(bytes));
}

int xt_rtc_init(void) { return TiRtcInit(); }

int xt_rtc_configure(const xt_rtc_settings_t *settings, const char **option)
{
    const int limit = 1, network = TIRTC_NETCONN_4G;
    *option = "max-connections";
    int err = TiRtcSetOption(TIRTC_OPT_MAX_CONNECTIONS, &limit, sizeof(limit));
    if (err) return err;
    *option = "network-type";
    err = TiRtcSetOption(TIRTC_OPT_NETWORK_TYPE, &network, sizeof(network));
    if (err) return err;
    *option = "iccid";
    err = TiRtcSetOption(TIRTC_OPT_ICCID, settings->iccid, (uint32_t)strlen(settings->iccid));
    if (err) return err;
    *option = "restricted-network";
    err = TiRtcSetOption(TIRTC_OPT_RESTRICTED_NETWORK, &settings->restricted, sizeof(settings->restricted));
    if (err) return err;
    if (settings->endpoint) {
        *option = "endpoint";
        err = TiRtcSetOption(TIRTC_OPT_SERVICE_ENDPOINT, settings->endpoint, (uint32_t)strlen(settings->endpoint));
        if (err) return err;
    }
    *option = "device-secret";
    err = TiRtcSetOption(TIRTC_OPT_DEVICE_SECRET_KEY, settings->device_key, (uint32_t)strlen(settings->device_key));
    if (err) return err;
    *option = "client-id";
    return TiRtcSetOption(TIRTC_OPT_CLIENT_ID, settings->client_id, (uint32_t)strlen(settings->client_id));
}

static void accepted(tirtc_conn_t h)
{
    if (!enter()) return;
    xt_rtc_events.on_conn_accepted(h);
    leave();
}

static void failed(tirtc_conn_t h, int err)
{
    if (!enter()) return;
    xt_rtc_events.on_conn_error(h, err);
    leave();
}

static void disconnected(tirtc_conn_t h)
{
    if (!enter()) return;
    xt_rtc_events.on_disconnected(h);
    leave();
}

static void receive(void (*deliver)(xt_rtc_link_t, const xt_rtc_frame_t *, void *),
                    tirtc_conn_t h, const TIRTCFRAMEINFO *src, void *payload)
{
    if (!enter()) return;
    if (src) {
        const xt_rtc_frame_t f = {src->stream_id, src->media, src->flags, src->reserved, src->ts, src->length};
        deliver(h, &f, payload);
    } else {
        deliver(h, NULL, payload);
    }
    leave();
}

static void audio(tirtc_conn_t h, const TIRTCFRAMEINFO *f, void *p)
{
    receive(xt_rtc_events.on_audio, h, f, p);
}

static void video(tirtc_conn_t h, const TIRTCFRAMEINFO *f, void *p)
{
    receive(xt_rtc_events.on_video, h, f, p);
}

static void message(tirtc_conn_t h, const TIRTCFRAMEINFO *f, void *p)
{
    receive(xt_rtc_events.on_message, h, f, p);
}

static void command(tirtc_conn_t h, uint32_t cmd, const void *p, uint32_t len)
{
    if (!enter()) return;
    xt_rtc_events.on_command(h, cmd, p, len);
    leave();
}

static void key_frame(tirtc_conn_t h, uint8_t id)
{
    if (!enter()) return;
    xt_rtc_events.on_request_key_frame(h, id);
    leave();
}

static int sub_video(tirtc_conn_t h, uint8_t id)
{
    if (!enter()) return XT_RTC_NOT_INITIALIZED;
    int ret = xt_rtc_events.on_subscribe_video(h, id);
    leave();
    return ret;
}

static void unsub_video(tirtc_conn_t h, uint8_t id)
{
    if (!enter()) return;
    xt_rtc_events.on_unsubscribe_video(h, id);
    leave();
}

static int sub_audio(tirtc_conn_t h, uint8_t id)
{
    if (!enter()) return XT_RTC_NOT_INITIALIZED;
    int ret = xt_rtc_events.on_subscribe_audio(h, id);
    leave();
    return ret;
}

static void unsub_audio(tirtc_conn_t h, uint8_t id)
{
    if (!enter()) return;
    xt_rtc_events.on_unsubscribe_audio(h, id);
    leave();
}

static void rate(tirtc_conn_t h, uint8_t id, uint32_t bps)
{
    if (!enter()) return;
    xt_rtc_events.on_update_bitrate(h, id, bps);
    leave();
}

static void event(int kind, const void *data, int len)
{
    if (!enter()) return;
    xt_rtc_events.on_event(kind, data, len);
    leave();
}

int xt_rtc_start(const char *id)
{
    /* Start may call back immediately and retains this table until Uninit.
     * Do not advertise a callback the selected product did not register. */
    static TIRTCCALLBACKS callbacks;
    unsigned expected = RETIRED;
    if (!atomic_compare_exchange_strong(&callbacks_in_use, &expected, 0u)) return XT_RTC_BUSY;
    callbacks = (TIRTCCALLBACKS){
        .on_event = xt_rtc_events.on_event ? event : NULL,
        .on_conn_accepted = xt_rtc_events.on_conn_accepted ? accepted : NULL,
        .on_conn_error = xt_rtc_events.on_conn_error ? failed : NULL,
        .on_disconnected = xt_rtc_events.on_disconnected ? disconnected : NULL,
        .on_audio = xt_rtc_events.on_audio ? audio : NULL,
        .on_video = xt_rtc_events.on_video ? video : NULL,
        .on_message = xt_rtc_events.on_message ? message : NULL,
        .on_command = xt_rtc_events.on_command ? command : NULL,
        .on_request_key_frame = xt_rtc_events.on_request_key_frame ? key_frame : NULL,
        .on_subscribe_video = xt_rtc_events.on_subscribe_video ? sub_video : NULL,
        .on_unsubscribe_video = xt_rtc_events.on_unsubscribe_video ? unsub_video : NULL,
        .on_subscribe_audio = xt_rtc_events.on_subscribe_audio ? sub_audio : NULL,
        .on_unsubscribe_audio = xt_rtc_events.on_unsubscribe_audio ? unsub_audio : NULL,
        .on_update_bitrate = xt_rtc_events.on_update_bitrate ? rate : NULL,
    };
    return TiRtcStart(id, &callbacks);
}

int xt_rtc_stop(void) { return TiRtcStop(); }

bool xt_rtc_try_uninit(void)
{
    unsigned active = atomic_fetch_or(&callbacks_in_use, RETIRED);
    if (active & ~RETIRED) return false;
    TiRtcUninit();
    return true;
}

static void connected(int error, tirtc_conn_t h, void *context)
{
    if (!enter()) return;
    xt_rtc_events.connected(error, h, context);
    leave();
}

int xt_rtc_connect(bool device, const char *remote, const char *token, void *context)
{
    return device ? TiRtcConnect(remote, token, connected, context)
                  : TiRtcWhipConnect(remote, token, connected, context);
}

int xt_rtc_disconnect(xt_rtc_link_t link) { return TiRtcDisconnect(link); }

int xt_rtc_request(const char *path, const char *body, xt_rtc_response_t response, void *context)
{
    /* Service requests are synchronous and do not own a connection ticket.
     * Keep the SDK alive through the inline response, including on Lite. */
    if (!enter()) return XT_RTC_NOT_INITIALIZED;
    int result = TiRtcServiceRequest(path, body, NULL, response, context);
    leave();
    return result;
}

#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
static void progress(const tgtrp_video_send_event_t *e, void *context)
{
    if (!e || !context || e->struct_size < offsetof(tgtrp_video_send_event_t, target_bitrate_bps)) return;
    if (!enter()) return;
    xt_rtc_progress_t out = {
        .event_seq = e->event_seq, .rtt_ms = e->rtt_ms, .unacked_segments = e->unacked_segments,
        .pending_frames = e->pending_frames, .pending_head_wait_ms = e->pending_head_wait_ms,
        .dropped_pending_frames = e->dropped_pending_frames, .stream_id = e->stream_id,
        .event_type = e->event_type, .reason = e->reason,
    };
    if (e->struct_size >= offsetof(tgtrp_video_send_event_t, bwe_state)) {
        out.receive_bitrate_bps = e->receive_bitrate_bps;
        out.loss_rate_ppm = e->loss_rate_ppm;
        out.loss_available = e->loss_rate_ppm <= 1000000U &&
            (e->reason == TGTRP_VIDEO_SEND_EVENT_REASON_RECEIVER_BWE ||
             e->reason == TGTRP_VIDEO_SEND_EVENT_REASON_RECEIVER_BWE_RECOVERY);
    }
    xt_rtc_events.progress(&out, context);
    leave();
}

int xt_rtc_monitor(xt_rtc_link_t link, uint8_t stream, void *context)
{
    return TiRtcSetVideoSendMonitor(link, stream, progress, context);
}
#endif
