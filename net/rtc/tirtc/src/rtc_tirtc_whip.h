// SPDX-License-Identifier: MIT
#pragma once

/* TiRTC 2.6.3 prints e=N directly. Its transport reports the transition
 * before dispatch. Reject unknown formats before reading any arguments. */
static void on_transition(const char *format, va_list args)
{
    if (!format || strcmp(format, "(%s:%d) peerconnection_changestate ice=%p  %d->%d")) return;
    va_list values;
    va_copy(values, args);
    (void)va_arg(values, const char *);
    (void)va_arg(values, int);
    (void)va_arg(values, void *);
    const int from = va_arg(values, int);
    const int to = va_arg(values, int);
    va_end(values);
    if (from < 0 || from >= to || to > 7) return;
    const int64_t now = to == 4 ? xiaotai_time_us() : 0;
    xiaotai_critical_enter(&s.lock);
    if (s.whip.request && to > s.whip.last_event) {
        s.whip.last_event = to;
        if (to == 4) s.whip.four_us = now;
        s.whip.saw_four |= to == 4;
    }
    xiaotai_critical_exit(&s.lock);
}

/* Older log callbacks may supply extra diagnostics. Never forward SDK bytes. */
static void on_sdk_log(const char *log, uint32_t length)
{
    static const char state[] = "peer_connection state change e=";
    static const char udp[] = "ice_udp";
    for (; log && length >= sizeof udp - 1; ++log, --length) {
        const bool ice = !memcmp(log, udp, sizeof udp - 1);
        if (!ice && (length < sizeof state || memcmp(log, state, sizeof state - 1))) continue;
        const int event = ice ? -1 : log[sizeof state - 1] - '0';
        xiaotai_critical_enter(&s.lock);
        if (s.whip.request) {
            if (ice) s.whip.ice_udp = true;
            if (event == 4) s.whip.log_four = true;
            if (event >= 0 && event <= 7) s.whip.log_event = event;
        }
        xiaotai_critical_exit(&s.lock);
    }
}

/* Owner consumes each attempt once, before local stop can generate e=7.
 * Counts are adapter media/command progress, not ICE datagrams. The SDK
 * exposes no independent HTTP status or SDP completion callback. */
static void whip_finish(uint32_t request, const char *result, int detail)
{
    xiaotai_critical_enter(&s.lock);
    if (!s.whip.request || (request && request != s.whip.request)) {
        xiaotai_critical_exit(&s.lock);
        return;
    }
    s.whip.request = 0;
    const unsigned rx = s.audio_received + s.video_received + s.commands_received - s.whip.rx;
    const unsigned tx = s.audio_sent + s.video_sent + s.commands_sent - s.whip.tx;
    const bool legacy = s.whip.last_event < 0;
    const int event = legacy ? s.whip.log_event : s.whip.last_event;
    const int four = legacy ? s.whip.log_four : s.whip.saw_four, ice = s.whip.ice_udp;
    const int64_t four_us = s.whip.four_us;
    xiaotai_critical_exit(&s.lock);
    tgtrp_set_log_level(0);
    if (detail == TIRTC_E_HTTP_TIMEOUT) result = "http_timeout";
    if (detail == TIRTC_E_HTTP_NOMEM) result = "http_no_memory";
    if (result)
        XIAOTAI_LOGW("tirtc", "WHIP result=%s detail=%d last_e=%d saw_e4=%d ice_udp_seen=%d rx=%u tx=%u "
                     "sdp=unknown e4_at_us=%lld", result, detail, event, four, ice, rx, tx, (long long)four_us);
}

static void whip_begin(uint32_t request)
{
    xiaotai_critical_enter(&s.lock);
    s.whip.request = request;
    s.whip.rx = s.audio_received + s.video_received + s.commands_received;
    s.whip.tx = s.audio_sent + s.video_sent + s.commands_sent;
    s.whip.last_event = s.whip.log_event = -1;
    s.whip.four_us = 0;
    s.whip.saw_four = s.whip.log_four = s.whip.ice_udp = false;
    xiaotai_critical_exit(&s.lock);
    tgtrp_set_log_callback(on_transition);
    tgtrp_set_log_level(6); /* transport INFO, only while pending; TiRTC stays at WARN */
}
