// SPDX-License-Identifier: MIT
#pragma once

#include "terminal_transport.h"
#include "xiaotai_terminal_config.h"
#include <stdarg.h>

/* Private wiring between the persistent connection owner and its SDK adapter.
 * Frame metadata and data are borrowed only until a callback returns. */
typedef struct {
    uint32_t event_seq, rtt_ms, unacked_segments, pending_frames, pending_head_wait_ms;
    uint32_t dropped_pending_frames, receive_bitrate_bps, loss_rate_ppm;
    uint8_t stream_id, event_type, reason;
    bool loss_available;
} xt_rtc_progress_t;

typedef struct {
    void (*on_event)(int event, const void *data, int length);
    void (*on_conn_accepted)(xt_rtc_link_t);
    void (*on_conn_error)(xt_rtc_link_t, int);
    void (*on_disconnected)(xt_rtc_link_t);
    void (*on_audio)(xt_rtc_link_t, const xt_rtc_frame_t *, void *);
    void (*on_video)(xt_rtc_link_t, const xt_rtc_frame_t *, void *);
    void (*on_message)(xt_rtc_link_t, const xt_rtc_frame_t *, void *);
    void (*on_command)(xt_rtc_link_t, uint32_t, const void *, uint32_t);
    void (*on_request_key_frame)(xt_rtc_link_t, uint8_t);
    int (*on_subscribe_video)(xt_rtc_link_t, uint8_t);
    void (*on_unsubscribe_video)(xt_rtc_link_t, uint8_t);
    int (*on_subscribe_audio)(xt_rtc_link_t, uint8_t);
    void (*on_unsubscribe_audio)(xt_rtc_link_t, uint8_t);
    void (*on_update_bitrate)(xt_rtc_link_t, uint8_t, uint32_t);
    xt_rtc_connected_t connected;
    void (*pending)(void *context);
#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
    void (*progress)(const xt_rtc_progress_t *, void *);
#endif
} xt_rtc_events_t;

extern const xt_rtc_events_t xt_rtc_events;
enum { XT_RTC_STARTED = 0, XT_RTC_STOPPED = 1, XT_RTC_LOG_STATS = 0x100 };

typedef struct {
    const char *iccid, *endpoint, *device_key, *client_id;
    int restricted;
} xt_rtc_settings_t;

void xt_rtc_logs(void (*log)(const char *, uint32_t), void (*trace)(const char *, va_list),
                 int level, int flags);
bool xt_rtc_needs_pending_link(bool verified_9088239c);
bool xt_rtc_retryable(int error);
const char *xt_rtc_version(void);
int xt_rtc_set_buffer(uint32_t bytes);
int xt_rtc_init(void);
int xt_rtc_configure(const xt_rtc_settings_t *settings, const char **option);
int xt_rtc_start(const char *id);
int xt_rtc_stop(void);
/* [owner] After failed start or STOPPED. Retry later if a callback is still exiting. */
bool xt_rtc_try_uninit(void);
int xt_rtc_connect(bool device, const char *remote, const char *token, void *context);
int xt_rtc_disconnect(xt_rtc_link_t link);
#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
int xt_rtc_monitor(xt_rtc_link_t link, uint8_t stream, void *context);
#endif
