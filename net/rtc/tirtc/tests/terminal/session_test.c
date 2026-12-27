// SPDX-License-Identifier: MIT
/* Run with both profiles. No SDK library, modem, account or network. */
#include "terminal_session.h"
#include "terminal_command.h"
#include "tirtc/tiRTC.h"
#include "tirtc/tgtrp.h"
#if XT_TEST_VIDEO
#include "tirtc/tiRTC_stat.h"
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static int marker, requests, options, fail_at, uninit, deliveries, connections, starts, stops;
static const TIRTCCALLBACKS *table;
static tirtc_conn_t const handle = (tirtc_conn_t)(void *)&marker;
static const char *build;
static unsigned char data[] = {1, 2, 3};
static const TIRTCFRAMEINFO packet = {
    .stream_id = 4, .media = TIRTC_AUDIO_OPUS, .flags = 1, .ts = 0xFEDCBA98, .length = sizeof(data),
};

const char *TiRtcGetBuildInfo(void) { return build; }
const char *TiRtcGetVersion(void) { return "test"; }
const char *TiRtcGetErrorStr(int err) { assert(err == -7); return "error"; }
int TiRtcInit(void) { assert(options == 1); return 0; }
void TiRtcUninit(void) { ++uninit; }
int TiRtcStart(const char *id, const TIRTCCALLBACKS *cb)
{
    assert(!strcmp(id, "unit"));
    /* An unimplemented operation must stay NULL at the SDK boundary. */
    assert(!cb->on_request_key_frame && !cb->on_unsubscribe_video && !cb->on_command);
    assert((cb->on_video != NULL) == (XT_TEST_VIDEO != 0));
    table = cb;
    cb->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    return 0;
}
int TiRtcStop(void)
{
    table->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    return 0;
}

static int log_step;
void TiRtcLogSetCallback(void (*log)(const char *, uint32_t))
{
    assert(!log && log_step++ == 0);
}
void tgtrp_set_log_callback(void (*trace)(const char *, va_list))
{
    assert(!trace && log_step++ == 1);
}
void TiRtcLogSetLevel(int level) { assert(log_step++ == 2 && level == 2); }
void tgtrp_set_log_level(int flags) { assert(log_step++ == 3 && flags == 0x103); }

static bool custom;
int TiRtcSetOption(TIRTCOPTION key, const void *value, uint32_t n)
{
    static const TIRTCOPTION order[] = {
        TIRTC_OPT_MAX_SEND_BUFFER, TIRTC_OPT_MAX_CONNECTIONS, TIRTC_OPT_NETWORK_TYPE,
        TIRTC_OPT_ICCID, TIRTC_OPT_RESTRICTED_NETWORK, TIRTC_OPT_SERVICE_ENDPOINT,
        TIRTC_OPT_DEVICE_SECRET_KEY, TIRTC_OPT_CLIENT_ID,
    };
    int idx = options++;
    if (!custom && idx >= 5) ++idx;
    assert(idx < 8 && key == order[idx]);
    switch (key) {
    case TIRTC_OPT_MAX_SEND_BUFFER: assert(n == sizeof(uint32_t) && *(const uint32_t *)value == 1024); break;
    case TIRTC_OPT_MAX_CONNECTIONS: assert(n == sizeof(int) && *(const int *)value == 1); break;
    case TIRTC_OPT_NETWORK_TYPE: assert(n == sizeof(int) && *(const int *)value == TIRTC_NETCONN_4G); break;
    case TIRTC_OPT_RESTRICTED_NETWORK: assert(n == sizeof(int) && !*(const int *)value); break;
    default: assert(n == 1 && *(const char *)value == "01234567"[idx]); break;
    }
    return options == fail_at ? -7 : 0;
}

static int connected_via;
int TiRtcConnect(const char *s, const char *token, TIRTCCONNECTCALLBACK cb, void *user)
{
    assert(!strcmp(s, "peer") && !token);
    connected_via = 1;
    cb(-1, handle, user);
    return -2;
}
int TiRtcWhipConnect(const char *s, const char *token, TIRTCCONNECTCALLBACK cb, void *user)
{
    assert(!strcmp(s, "service") && token && !strcmp(token, "unit"));
    connected_via = 2;
    cb(0, handle, user);
    return 0;
}
int TiRtcDisconnect(tirtc_conn_t h) { assert(h == handle); return -3; }
int TiRtcServiceRequest(const char *path, const char *body, const char *token,
                        void (*cb)(const char *, void *), void *user)
{
    assert(!strcmp(path, "trial") && !strcmp(body, "{}") && !token);
    if (cb) cb("ok", user);
    ++requests;
    return -4;
}

static void event(int kind, const void *bytes, int len)
{
    assert(!bytes && !len);
    if (kind == XT_RTC_STARTED) ++starts;
    if (kind == XT_RTC_STOPPED) {
        ++stops;
        /* The owner may be woken before this callback returns. */
        assert(!xt_rtc_try_uninit() && uninit == stops - 1);
    }
}
static void got(xt_rtc_link_t link, const xt_rtc_frame_t *f, void *bytes)
{
    assert(link == handle && bytes == data);
    if (f) {
        assert(f->media == XT_RTC_OPUS && f->stream_id == 4 && f->flags == 1 && !f->reserved);
        assert(f->length == sizeof(data) && f->ts == packet.ts);
    } else {
        assert(deliveries == 2 + XT_TEST_VIDEO);
    }
    ++deliveries;
}
static void connected(int err, xt_rtc_link_t link, void *user)
{
    assert(user == data && link == handle && err == connected_via - 2);
    ++connections;
}
static void response(const char *body, void *user)
{
    assert(user == data && !strcmp(body, "ok"));
}
static void incoming(xt_rtc_link_t link) { assert(link == handle); ++connections; }

static int forwarded, registrations;
extern void __wrap_tgtrp_connection_set_on_error(
    tgtrp_connection, void (*)(tgtrp_connection, void *, int), void *);
void __real_tgtrp_connection_set_on_error(
    tgtrp_connection connection, void (*cb)(tgtrp_connection, void *, int), void *context)
{
    assert(connection && cb);
    ++forwarded;
    (void)context;
}
static void pending(void *ctx) { assert(ctx == data); ++registrations; }
static void error_handler(tgtrp_connection h, void *user, int err) { (void)h; (void)user; (void)err; }

#if XT_TEST_VIDEO
static TIRTCVIDEOSENDMONITOR monitor_cb;
static int reports;
int TiRtcSetVideoSendMonitor(tirtc_conn_t h, uint8_t stream, TIRTCVIDEOSENDMONITOR cb, void *user)
{
    assert(h == handle && stream == 1 && user == data);
    monitor_cb = cb;
    return 0;
}
static void progress(const xt_rtc_progress_t *e, void *user)
{
    assert(user == data && e->stream_id == 1 && e->event_seq == 17 && e->pending_frames == 2);
    if (!reports) assert(!e->loss_available && !e->receive_bitrate_bps && !e->loss_rate_ppm);
    else assert(e->loss_available && e->loss_rate_ppm == 5 && e->receive_bitrate_bps == 1234);
    ++reports;
}
#endif

const xt_rtc_events_t xt_rtc_events = {
    .on_event = event, .on_audio = got, .on_message = got,
    .connected = connected, .on_conn_accepted = incoming, .pending = pending,
#if XT_TEST_VIDEO
    .progress = progress, .on_video = got,
#endif
};

int main(void)
{
    for (uint32_t i = 0; i <= UINT16_MAX; ++i) {
        uint32_t word = xt_rtc_command_word((uint16_t)i, (uint16_t)(UINT16_MAX - i));
        assert(xt_rtc_command_id(word | XT_RTC_RESPONSE_BIT) == (i & 0x7fffu));
        assert(xt_rtc_sequence(word) == UINT16_MAX - i);
#ifdef MAKE_CMDW
        assert(word == MAKE_CMDW(i, UINT16_MAX - i));
        assert(GET_CMD(word) == xt_rtc_command_id(word) && GET_SN(word) == xt_rtc_sequence(word));
        assert((word | XT_RTC_RESPONSE_BIT) == (word | RESPONSE_BIT));
#endif
    }
    assert(xt_rtc_request("trial", "{}", NULL, NULL) == XT_RTC_NOT_INITIALIZED);
    assert(!xt_rtc_needs_pending_link(true));
    build = "v2.5.0-9088239c f72f5d3c";
    assert(!xt_rtc_needs_pending_link(false) && xt_rtc_needs_pending_link(true));
    build = "v2.5.0-87c3c290 f72f5d3c";
    assert(xt_rtc_needs_pending_link(false));
    build = "v2.5.0-87c3c290";
    assert(!xt_rtc_needs_pending_link(true));
    assert(xt_rtc_retryable(TIRTC_E_HTTP_RESET) && !xt_rtc_retryable(TIRTC_E_BUSY));
    assert(!strcmp(xt_rtc_error(-7), "error") && !strcmp(xt_rtc_version(), "test"));
    xt_rtc_logs(NULL, NULL, 2, 3 | XT_RTC_LOG_STATS);
    assert(log_step == 4);
    const char *option = NULL;
    for (int endpoint = 0; endpoint <= 1; ++endpoint) {
        custom = endpoint != 0;
        xt_rtc_settings_t config = {"3", custom ? "5" : NULL, "6", "7", 0};
        for (int n = 2; n <= 7 + endpoint; ++n) {
            options = 1;
            fail_at = n;
            assert(xt_rtc_configure(&config, &option) == -7 && options == n && option && *option);
        }
        options = fail_at = 0;
        assert(!xt_rtc_set_buffer(1024) && !xt_rtc_init() && !xt_rtc_configure(&config, &option));
        assert(options == 7 + endpoint && !xt_rtc_start("unit") && starts == endpoint + 1);
        assert(xt_rtc_start("unit") == XT_RTC_BUSY);
        __wrap_tgtrp_connection_set_on_error((tgtrp_connection)&marker, error_handler, NULL);
        __wrap_tgtrp_connection_set_on_error((tgtrp_connection)&marker, error_handler, data);
        assert(registrations == starts && forwarded == 2 * starts);
        connections = deliveries = 0;
        assert(xt_rtc_connect(true, "peer", NULL, data) == -2);
        assert(!xt_rtc_connect(false, "service", "unit", data));
        table->on_conn_accepted(handle);
        assert(connections == 3 && xt_rtc_disconnect(handle) == -3);
        assert(xt_rtc_request("trial", "{}", response, data) == -4);
        assert(xt_rtc_request("trial", "{}", NULL, NULL) == -4);
        assert(requests == 2 * starts);
        table->on_audio(handle, &packet, data);
        if (table->on_video) table->on_video(handle, &packet, data);
        table->on_message(handle, &packet, data);
        table->on_message(handle, NULL, data);
        assert(deliveries == 3 + XT_TEST_VIDEO);
#if XT_TEST_VIDEO
        reports = 0;
        assert(!xt_rtc_monitor(handle, 1, data));
        tgtrp_video_send_event_t stats = {
            .stream_id = 1, .event_seq = 17, .pending_frames = 2, .receive_bitrate_bps = 1234,
            .loss_rate_ppm = 5, .reason = TGTRP_VIDEO_SEND_EVENT_REASON_RECEIVER_BWE,
        };
        monitor_cb(&stats, data);
        assert(!reports);
        stats.struct_size = offsetof(tgtrp_video_send_event_t, target_bitrate_bps);
        monitor_cb(&stats, data);
        stats.struct_size = sizeof(stats);
        monitor_cb(&stats, data);
        assert(reports == 2);
#endif
        assert(!xt_rtc_stop() && xt_rtc_try_uninit() && stops == uninit);
        if (table->on_video) table->on_video(handle, &packet, data);
        table->on_conn_accepted(handle);
        assert(deliveries == 3 + XT_TEST_VIDEO && connections == 3);
        assert(xt_rtc_request("trial", "{}", NULL, NULL) == XT_RTC_NOT_INITIALIZED);
        assert(requests == 2 * starts);
    }
    return 0;
}
