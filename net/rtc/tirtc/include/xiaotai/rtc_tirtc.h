// SPDX-License-Identifier: MIT
#pragma once
/* TiRTC backend of xiaotai/rtc_backend.h: the one place that calls the official
 * TiRTC package. Its headers and types stay in net/rtc/tirtc/src; this header
 * names none of them, so the board and the tests see the plain contract.
 *
 * Default network audio is G.711 A-law (PCMA), 8 kHz, mono, one format both ways:
 * every audio frame sent goes out as that, and a received audio frame in any
 * other format is dropped and counted unless Opus is explicitly enabled.
 *
 * Video goes out as TiRTC's H.264 or JPEG frames (key flag kept) through
 * TiRtcSendVideoStream(); the package wants the first frame of a stream to be
 * a key frame. Received VIDEO frames use the separate
 * video pool when configured. Without it the legacy small-frame limit
 * applies. Commands retain their own queue.
 *
 * TiRTC calls back from its own threads. The backend copies callbacks
 * into bounded storage (producers never block) and hands them to
 * the core only in xiaotai_rtc_tirtc_poll(), on the session's owner task, as
 * xiaotai/rtc_session.h requires. config.wake, if given, is called on the
 * TiRTC thread after something was queued, so the owner can schedule a poll.
 *
 * Services (caps.services): connect_service() is TiRtcWhipConnect() (an AI
 * agent by its descriptor and bearer token), command() TiRtcSendCommand(),
 * subscribe_audio() TiRtcSubscribeAudio() / TiRtcUnsubscribeAudio(); commands
 * that arrive come up through on_command after the events of the same poll.
 *
 * Start order, as deployed firmware: the connection count, TiRtcInit(),
 * TiRtcEnableAudioJitterBuffer(1) when the linked package has it, the entry,
 * the secret and the client id (strings with their terminator), TiRtcStart().
 * A package without the jitter-buffer call starts without it and says so in
 * the stats, or refuses to start when
 * config.require_jitter_buffer is set. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"
#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inline frame capacity: 40 ms of PCMA at 8 kHz. Negotiated Opus uses
 * separate bounded storage, never the inline or video buffer. */
#define XIAOTAI_RTC_TIRTC_FRAME_MAX 320U
/* Callbacks the ring holds before the owner polls; more are dropped. */
#define XIAOTAI_RTC_TIRTC_QUEUE 16U
/* Optional Opus receive payload, in encoded bytes per slot. Selected only
 * at init: QUEUE slots, valid through each on_frame call. Larger packets
 * are rejected as a whole. Never reserve these bytes for default builds. */
#define XIAOTAI_RTC_TIRTC_OPUS_MAX 1500U
/* Commands (an AI agent's JSON-RPC messages) have a ring of their own: the
 * longest command carried and how many wait; the bytes come from the bulk
 * heap at start (16 KB), a longer command is dropped and counted. */
#define XIAOTAI_RTC_TIRTC_COMMAND_MAX 2048U
#define XIAOTAI_RTC_TIRTC_COMMAND_QUEUE 8U

/* Optional downlink pool. Caller lends exclusive static storage of at
 * least slots * frame_bytes bytes until uninit. Both sizes must be positive
 * and within the limits below. All zero disables the pool. No video heap
 * allocation. Hold each slot through on_frame return. If full, oversized
 * or unable to queue a descriptor, drop the incoming whole frame once,
 * increment stats.dropped and release any acquired slot. Never truncate. */
#define XIAOTAI_RTC_TIRTC_VIDEO_SLOTS_MAX 4U
#define XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX 262144U
typedef struct {
    uint8_t *storage;
    uint32_t slots, frame_bytes;
} xiaotai_rtc_tirtc_video_pool_t;

typedef struct {
    void (*wake)(void *ctx); /* [TiRTC thread] something was queued */
    void *wake_ctx;
    bool require_jitter_buffer; /* refuse to start without the jitter-buffer call */
    /* Connections a peer opens come up through on_inbound (when given);
     * otherwise they are refused and released here. */
    bool accept_inbound;
    xiaotai_rtc_tirtc_video_pool_t video_pool;
    /* [owner] Opt into opus_16k_duplex before init. False by default.
     * Requires backend support. Unsupported configurations must fail
     * before joining a session. No effect on the video pool contract. */
    bool opus_16k;
} xiaotai_rtc_tirtc_config_t;

typedef enum {
    XIAOTAI_RTC_TIRTC_JITTER_UNKNOWN = 0, /* not started yet */
    XIAOTAI_RTC_TIRTC_JITTER_ON,          /* enabled before TiRtcStart() */
    XIAOTAI_RTC_TIRTC_JITTER_FAILED,      /* the call returned an error (jitter_detail) */
    XIAOTAI_RTC_TIRTC_JITTER_ABSENT,      /* the linked package has no such call */
} xiaotai_rtc_tirtc_jitter_t;

typedef struct {
    bool inited, started;
    xiaotai_rtc_tirtc_jitter_t jitter;
    int jitter_detail;
    uint32_t queued, delivered, dropped; /* callbacks into the ring, to the core, lost when full or too big */
    uint32_t audio_sent, audio_received, audio_rejected; /* unsupported codec or invalid metadata */
    uint32_t video_sent, video_received, video_rejected; /* rejected: neither H.264 nor JPEG */
    uint32_t inbound_refused; /* connections the peer opened; the contract only dials out */
    uint32_t key_requests_in, key_requests_out; /* key frames the peer asked of us, we asked of it */
    uint32_t commands_received, commands_dropped, commands_sent; /* the command channel */
    uint32_t subscribes; /* audio subscriptions asked of a peer */
} xiaotai_rtc_tirtc_stats_t;

/* What the linked package says about itself, read without starting it. */
typedef struct {
    const char *version; /* TiRtcGetVersion() */
    xiaotai_rtc_tirtc_jitter_t jitter;
    int jitter_detail;
    int init_detail; /* TiRtcInit() */
} xiaotai_rtc_tirtc_probe_t;

/* [owner] The backend over the one TiRTC instance of the program. config may
 * be NULL; it is copied. Calling it again while started returns the same
 * backend and keeps the old config. */
xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *config);

/* [owner] Hands every queued callback to the core, in order. Returns how many. */
unsigned xiaotai_rtc_tirtc_poll(void);

/* [any] */
void xiaotai_rtc_tirtc_stats(xiaotai_rtc_tirtc_stats_t *out);

/* [owner] TiRtcInit(), the version, the jitter-buffer call, TiRtcUninit():
 * no device id, no server, no connection. XIAOTAI_ERR_INVALID_STATE while the
 * backend is started; otherwise the TiRtcInit() result. */
xiaotai_err_t xiaotai_rtc_tirtc_probe(xiaotai_rtc_tirtc_probe_t *out);

/* [any] How a TiRTC code reads in the contract: a downcall's result and why a
 * connection ended. Public for the tests; 0 is XIAOTAI_OK / END_NONE. */
xiaotai_err_t xiaotai_rtc_tirtc_err(int code);
xiaotai_rtc_end_t xiaotai_rtc_tirtc_end(int code);

#ifdef __cplusplus
}
#endif
