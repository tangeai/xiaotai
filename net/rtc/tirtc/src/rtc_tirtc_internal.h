// SPDX-License-Identifier: MIT
#pragma once

/* Private layout shared by the SDK producers and the session owner. */
#include "xiaotai/rtc_tirtc.h"
#include "tirtc/tiRTC.h"
#include "xiaotai/port/os.h"

#ifndef XIAOTAI_DEVICE_PLAYOUT
#define XIAOTAI_DEVICE_PLAYOUT 0
#endif

#ifndef XIAOTAI_RTC_EXTENDED_SDK
#define XIAOTAI_RTC_EXTENDED_SDK 0
#endif

/* A fixed A-law/Opus pair needs the same bounded, ordered receive path
 * as duplex Opus. It never opts a caller into an Opus uplink. */
#ifndef XIAOTAI_TIRTC_FIXED_AUDIO
#define XIAOTAI_TIRTC_FIXED_AUDIO 0
#endif
#if XIAOTAI_TIRTC_FIXED_AUDIO != 0 && XIAOTAI_TIRTC_FIXED_AUDIO != 1
#error "XIAOTAI_TIRTC_FIXED_AUDIO must be 0 or 1"
#endif
#define TIRTC_OPUS_RX (XIAOTAI_RTC_EXTENDED_SDK || XIAOTAI_TIRTC_FIXED_AUDIO)

_Static_assert((XIAOTAI_RTC_TIRTC_QUEUE & (XIAOTAI_RTC_TIRTC_QUEUE - 1U)) == 0, "queue is a power of two");
_Static_assert((XIAOTAI_RTC_TIRTC_COMMAND_QUEUE & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U)) == 0,
               "command queue is a power of two");

/* Only payload bytes go to BULK. Keep sequence numbers and slot pins
 * with the other callback state. Standard SDK builds reserve no extra slots. */
enum {
    VIDEO_SLOTS = XIAOTAI_RTC_TIRTC_VIDEO_SLOTS_MAX,
#if TIRTC_OPUS_RX
    AUDIO_SLOTS = XIAOTAI_RTC_TIRTC_QUEUE,
#else
    AUDIO_SLOTS = 0,
#endif
    AUDIO_MAX = XIAOTAI_RTC_TIRTC_OPUS_MAX
};
_Static_assert(AUDIO_SLOTS + VIDEO_SLOTS <= UINT8_MAX, "frame slot index");
#define COMMAND_BYTES ((size_t)XIAOTAI_RTC_TIRTC_COMMAND_QUEUE * XIAOTAI_RTC_TIRTC_COMMAND_MAX)

enum {
    TIRTC_SUBSCRIPTION_QUEUE = 16U,
};
_Static_assert((TIRTC_SUBSCRIPTION_QUEUE & (TIRTC_SUBSCRIPTION_QUEUE - 1U)) == 0,
               "subscription queue is a power of two");

typedef enum {
    EV_SYSTEM = 0,
    EV_CONNECTED,
    EV_ENDED,
    EV_CLOSED,
    EV_FRAME,
    EV_INBOUND,
    EV_KEY_REQUEST,
} event_kind_t;

typedef struct {
    event_kind_t kind;
    int event_or_detail;
    uint32_t request;
    uintptr_t conn;
    xiaotai_rtc_frame_t frame;
    uint32_t size;
    uint8_t slot; /* one-based, zero selects inline data */
    uint8_t data[XIAOTAI_RTC_TIRTC_FRAME_MAX];
} event_t;

/* Bounded multi-producer, single-consumer ring: each cell's sequence says
 * whose turn it is; slot reservation and publication run under s.lock while
 * payload copies execute outside the critical section. */
typedef struct {
    unsigned seq;
    event_t event;
} cell_t;

/* Subscriptions ride a small dedicated ring so bursts of split downlink audio
 * frames saturating s.cells[] never drop peer subscribe/unsubscribe events. */
typedef struct {
    unsigned seq;
    uintptr_t conn;
    xiaotai_rtc_media_t media;
    uint8_t stream;
    bool on;
    unsigned events_before;
} sub_cell_t;

/* Commands ride a ring of their own: they are larger than media frames
 * (XIAOTAI_RTC_TIRTC_COMMAND_MAX), so their bytes live in one buffer taken
 * from the bulk heap at start. */
typedef struct {
    unsigned seq;
    uintptr_t conn;
    uint32_t word;
    uint16_t size;
#if TIRTC_OPUS_RX
    unsigned events_before;
#endif
} command_cell_t;

enum { TIRTC_AUDIO_ALAW_MAX_PACKET = 8192U };

typedef struct {
    xiaotai_critical_t lock;
    bool lock_ready;
    /* Process lifetime: the last producer may still be returning from give
     * when the owner observes zero pins. Never put this on the bulk stack. */
    xiaotai_signal_t drained;
    bool drain_ready, quarantined;
    xiaotai_rtc_tirtc_config_t config;
#if XIAOTAI_RTC_EXTENDED_SDK
    xiaotai_rtc_caps_t terminal_caps;
#endif
    xiaotai_rtc_upcalls_t upcalls;
    struct {
        uint32_t request;
        unsigned rx, tx;
        int64_t four_us;
        int last_event, log_event;
        bool saw_four, log_four, ice_udp;
    } whip;
    unsigned admission; /* GATE_OPEN or GATE_STOPPED, plus producer pins for both rings */
    bool polling;
    unsigned run; /* owner only: a STOPPED upcall may release and restart inline */
    bool inited, started, ready, stopping;
    size_t send_buffer_limit;
    xiaotai_rtc_tirtc_jitter_t jitter;
    int jitter_detail;
    bool held[VIDEO_SLOTS + AUDIO_SLOTS];
    cell_t cells[XIAOTAI_RTC_TIRTC_QUEUE];
    unsigned head;
    unsigned tail;
    sub_cell_t subs[TIRTC_SUBSCRIPTION_QUEUE];
    unsigned sub_head;
    unsigned sub_tail;
    uintptr_t refused[XIAOTAI_RTC_LINKS_MAX]; /* inbound connections released, closes swallowed */
    command_cell_t commands[XIAOTAI_RTC_TIRTC_COMMAND_QUEUE];
    uint8_t *command_bytes; /* command payloads, then optional Opus slots, in bulk memory */
    unsigned command_head;
    unsigned command_tail;
    unsigned commands_received, commands_dropped;
    uint32_t commands_sent, subscribes;
    unsigned queued, dropped, audio_received, audio_rejected, video_received, video_rejected;
    xiaotai_rtc_conn_t audio_conn;
    uint32_t delivered, audio_sent, video_sent, inbound_refused, key_requests_in, key_requests_out;
} rtc_tirtc_state_t;

/* The owner retains the single process-lifetime instance and admission gate. */
extern rtc_tirtc_state_t *const rtc_tirtc_rx_state;
bool rtc_tirtc_enter_callback(bool stop);
void rtc_tirtc_leave_callback(bool queued);
bool rtc_tirtc_opus_rx_enabled(void);
uint8_t *rtc_tirtc_frame_bytes(unsigned index);

extern const TIRTCCALLBACKS rtc_tirtc_callbacks;
void rtc_tirtc_on_connect_result(int error, tirtc_conn_t hconn, void *user_data);
