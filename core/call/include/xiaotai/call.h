// SPDX-License-Identifier: MIT
#pragma once
/* Call (L2): one voice call at a time between this device and a peer, over
 * the RTC session core (xiaotai/rtc_session.h) and whatever backend the
 * product gives it (xiaotai/rtc_backend.h: the official RTC package, or the
 * loopback of xiaotai/rtc_loopback.h). Plain C11 on the framework; no vendor,
 * RTC package, RTOS or graphics type.
 *
 * Audio lease. A call holds the framework's foreground activity "call"
 * (xiaotai/framework.h) with audio in, audio out and the link while it rings
 * or runs: at most one session owns the audio at any time, and the framework
 * refuses (XIAOTAI_ERR_BUSY) whatever does not preempt it by the product's
 * priorities. Rank "call" above "ai" for the behaviour below.
 *
 * Incoming calls, like a phone (call waiting). An announced call:
 *   - when no activity is current, takes the audio and rings (RINGING,
 *     XIAOTAI_EVENT_CALL_RINGING);
 *   - when another activity is current (an AI conversation), is never
 *     dropped and never takes the audio by itself: it waits as a notice
 *     (WAITING, XIAOTAI_EVENT_CALL_WAITING) while the other session goes on.
 *     Accepting it begins "call", which preempts the other session; rejecting
 *     it leaves the other session untouched;
 *   - when a call already exists, is refused with XIAOTAI_ERR_BUSY (the
 *     caller of xiaotai_call_announce answers "busy" to its peer) and counted.
 * A ringing or waiting call that is neither accepted nor rejected ends as
 * MISSED after ring_timeout_ms. While a call has not been answered yet, the
 * device going offline (XIAOTAI_CALL_PRESENCE_EVENT with 0) ends it as
 * NETWORK; a running call goes on while its link lives.
 *
 * Generations. `session` names one call: never 0, new for every announced or
 * dialled call. Functions that act on a call name it; naming another than the
 * current one does nothing, returns XIAOTAI_ERR_INVALID_STATE and is counted
 * (stale_calls); 0 means "the current call". Results of an RTC call the
 * module already left (a late close after a local hang-up) never touch the
 * current call (stale_events).
 *
 * Events, in order, on the owner task. args.value is always the call's
 * session; args.text as listed. They leave through a fixed outbox of
 * XIAOTAI_CALL_OUTBOX entries owned by the module: nothing is allocated, and
 * an event the framework queue cannot take now is sent again a little later
 * (notices_retried), so no notice and no end is lost while the queue is
 * full. The end uses the framework's reserved terminal slot
 * (xiaotai_event_emit_owner_terminal) where the product reserves one.
 *
 * Tags as in xiaotai/framework.h: [glue], [init], [owner], [any]. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"
#include "xiaotai/media_control.h"
#include "xiaotai/port/err.h"
#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* args.text: the peer. The call rings and holds the audio. */
#define XIAOTAI_EVENT_CALL_RINGING "call.ringing"
/* args.text: the peer. Another session holds the audio: a notice to accept
 * (which ends that session) or reject (which keeps it). */
#define XIAOTAI_EVENT_CALL_WAITING "call.waiting"
/* args.text: the peer. An outgoing call is being made. */
#define XIAOTAI_EVENT_CALL_DIALING "call.dialing"
/* args.text: the peer. Both ends talk. */
#define XIAOTAI_EVENT_CALL_CONNECTED "call.connected"
/* args.text: xiaotai_call_end_name() of the reason. The call is over and its
 * audio released. Exactly one per announced or dialled call. */
#define XIAOTAI_EVENT_CALL_ENDED "call.ended"

/* The presence event this module follows: XIAOTAI_EVENT_PRESENCE_CHANGED of
 * xiaotai/presence.h (net/signaling), matched by name so that L2 does not
 * pull in the MQTT port; the host test checks the two agree. */
#define XIAOTAI_CALL_PRESENCE_EVENT "presence.changed"

#define XIAOTAI_CALL_PEER_MAX 48U    /* with the terminator */
#define XIAOTAI_CALL_TOKEN_MAX 128U  /* with the terminator */
#define XIAOTAI_CALL_OUTBOX 8U
/* While the RTC stack runs, a backend that queues its upcalls (the poll op of
 * xiaotai/rtc_backend.h) is polled on the owner task this often. */
#define XIAOTAI_CALL_POLL_MS 10U
/* Largest video frame xiaotai_call_send_video() takes (bytes). */
#define XIAOTAI_CALL_VIDEO_MAX (512U * 1024U)

/* One video frame of the call, out or in: a coded picture and how it is
 * coded (xiaotai/rtc_backend.h: H.264 Annex-B access unit or one JPEG). The
 * bytes are the caller's (out) or valid during the callback only (in). */
typedef struct {
    xiaotai_rtc_video_codec_t codec;
    bool key;                 /* H.264: SPS + PPS + IDR; MJPEG: always */
    uint32_t timestamp_ms;
    const uint8_t *data;
    size_t size;
} xiaotai_call_video_t;

typedef enum {
    XIAOTAI_CALL_IDLE = 0,
    XIAOTAI_CALL_RINGING,     /* incoming, holds the audio */
    XIAOTAI_CALL_WAITING,     /* incoming, another session holds the audio */
    XIAOTAI_CALL_DIALING,     /* outgoing, holds the audio, the peer is asked */
    XIAOTAI_CALL_CONNECTING,  /* accepted here, the link is being made */
    XIAOTAI_CALL_TALKING,
} xiaotai_call_state_t;

/* Appended, never renumbered. */
typedef enum {
    XIAOTAI_CALL_END_NONE = 0,
    XIAOTAI_CALL_END_LOCAL,        /* hung up here */
    XIAOTAI_CALL_END_REJECTED,     /* an incoming call rejected here */
    XIAOTAI_CALL_END_MISSED,       /* an incoming call nobody accepted in time */
    XIAOTAI_CALL_END_PEER_HANGUP,
    XIAOTAI_CALL_END_PEER_REJECT,  /* the peer refused the call */
    XIAOTAI_CALL_END_PEER_CANCEL,  /* the caller gave up before it was accepted here */
    XIAOTAI_CALL_END_NO_ANSWER,    /* outgoing: the peer did not answer in time */
    XIAOTAI_CALL_END_NETWORK,      /* offline, or the link failed or broke */
    XIAOTAI_CALL_END_FAILED,       /* the RTC stack was not ready or refused the request */
    XIAOTAI_CALL_END_PREEMPTED,    /* a higher-priority activity took the audio */
    XIAOTAI_CALL_END_SYSTEM,       /* the system was quiesced */
} xiaotai_call_end_t;

typedef struct {
    /* The RTC backend; the module owns its session. ops NULL: no media, every
     * accept and dial ends as FAILED. */
    xiaotai_rtc_backend_t backend;
    /* Passed to the RTC stack when the module starts; copied. */
    const char *device_id;       /* required with a backend */
    const char *device_secret;   /* may be NULL */
    const char *endpoint;        /* may be NULL */
    /* Default 45000. */
    uint32_t ring_timeout_ms;
    /* [owner] The call's audio as it arrives: board PCM, 16 kHz mono (two
     * samples per PCMA byte of the network frame). Only while TALKING; never
     * after the call ended. May be NULL. */
    void (*audio_out)(void *ctx, const int16_t *pcm, size_t samples);
    void *audio_ctx;
    /* [owner] The call's video as it arrives, only while TALKING. May be NULL. */
    void (*video_out)(void *ctx, const xiaotai_call_video_t *frame);
    void *video_ctx;
    /* [owner] The peer asked for a key frame while TALKING (it lost the
     * picture): make the next video frame a key frame (H.264: SPS + PPS +
     * IDR), at once. Until it is sent other frames are refused as at the
     * call's start. May be NULL. */
    void (*video_key)(void *ctx);
    void *video_key_ctx;
} xiaotai_call_config_t;

/* [glue] Before xiaotai_framework_start(); copied. NULL: no backend and the
 * defaults. XIAOTAI_ERR_INVALID_ARG: a backend without a mandatory op, a
 * missing device_id with a backend or a string beyond its limit;
 * XIAOTAI_ERR_INVALID_STATE while the module runs. */
xiaotai_err_t xiaotai_call_configure(const xiaotai_call_config_t *config);

struct xiaotai_cloud_service_session;
struct xiaotai_cloud_service_access_ref;

/* [glue] Configure once before framework start, in place of call_configure.
 * Copy the options and borrow the session until module shutdown. A null
 * config or session, or an unknown mode, returns XIAOTAI_ERR_INVALID_ARG.
 * Mixing configurations or configuring while running returns XIAOTAI_ERR_INVALID_STATE. */
typedef struct {
    struct xiaotai_cloud_service_session *session;
    xiaotai_video_mode_t video_mode; /* OFF for voice only */
    uint32_t ring_timeout_ms; /* zero selects 45000 */
} xiaotai_call_cloud_config_t;
xiaotai_err_t xiaotai_call_configure_cloud(const xiaotai_call_cloud_config_t *config);

/* [owner] Same admission, session output and BUSY rules as announce and dial.
 * Copy the call_info reference before returning. A null reference on dial
 * selects LISTEN. Announce requires a reference for DIAL upon acceptance.
 * Missing required input returns XIAOTAI_ERR_INVALID_ARG, missing cloud
 * configuration XIAOTAI_ERR_INVALID_STATE. The serial worker connects once
 * after READY. Admission does not imply connection or extend reference validity. */
xiaotai_err_t xiaotai_call_announce_ref(const char *peer, const struct xiaotai_cloud_service_access_ref *ref,
                                        uint32_t *session);
xiaotai_err_t xiaotai_call_dial_ref(const char *peer, const struct xiaotai_cloud_service_access_ref *ref,
                                    uint32_t *session);

/* [glue] The module, named "call", ranked 3 (an "ai" module ranks 1). */
const xiaotai_module_t *xiaotai_call_module(void);

/* [owner] An incoming call from peer; token goes to the RTC stack on accept
 * (may be NULL). *session receives the new call. XIAOTAI_ERR_BUSY: a call
 * exists (refused and counted). */
xiaotai_err_t xiaotai_call_announce(const char *peer, const char *token, uint32_t *session);
/* [owner] An outgoing call: takes the audio (preempting what ranks below).
 * XIAOTAI_ERR_BUSY: a call exists or the audio is not given. */
xiaotai_err_t xiaotai_call_dial(const char *peer, const char *token, uint32_t *session);
/* [owner] Accepts a RINGING or WAITING call. From WAITING it takes the audio
 * first; XIAOTAI_ERR_BUSY when that is refused, and the call keeps waiting. */
xiaotai_err_t xiaotai_call_accept(uint32_t session);
/* [owner] Rejects a RINGING or WAITING call (END_REJECTED). */
xiaotai_err_t xiaotai_call_reject(uint32_t session);
/* [owner] Ends the call in any state (END_LOCAL; a ringing or waiting one as
 * END_REJECTED). */
xiaotai_err_t xiaotai_call_hangup(uint32_t session);
/* [owner] The caller of a RINGING or WAITING call gave up (END_PEER_CANCEL). */
xiaotai_err_t xiaotai_call_peer_cancel(uint32_t session);
/* [owner] One board frame of the microphone (XIAOTAI_MEDIA_BOARD_FRAME
 * samples, 16 kHz mono) for the TALKING call: encoded to one PCMA 8 kHz frame
 * (xiaotai/media.h) and sent. XIAOTAI_ERR_INVALID_STATE when no call talks;
 * XIAOTAI_ERR_INVALID_SIZE for another length; XIAOTAI_ERR_BUSY when the RTC
 * stack's buffer is full (the frame is dropped and counted). */
xiaotai_err_t xiaotai_call_send_audio(const int16_t *pcm, size_t samples);
/* [owner] One coded video frame for the TALKING call, sent as is (the board's
 * encoder made it; this layer neither decodes nor copies it). A call's video
 * starts with a key frame, and after a frame the stack could not take (BUSY)
 * it waits for the next key frame: until then other frames are refused with
 * XIAOTAI_ERR_INVALID_STATE and counted (video_waiting_key).
 * XIAOTAI_ERR_INVALID_STATE also when no call talks; XIAOTAI_ERR_NOT_SUPPORTED
 * for a codec the RTC backend does not carry; XIAOTAI_ERR_INVALID_SIZE for 0
 * or more than XIAOTAI_CALL_VIDEO_MAX bytes; XIAOTAI_ERR_INVALID_ARG for an
 * MJPEG frame that is not a whole JPEG (xiaotai/mjpeg.h: SOI first, EOI last;
 * counted, video_rejected); XIAOTAI_ERR_BUSY when the stack's buffer is full
 * (dropped and counted). Such a broken MJPEG frame that arrives is dropped
 * too, before video_out, and counted the same way. */
xiaotai_err_t xiaotai_call_send_video(const xiaotai_call_video_t *frame);
/* [owner] Asks the peer of the TALKING call for a key frame of its video (to
 * recover a broken picture). XIAOTAI_ERR_INVALID_STATE when no call talks;
 * XIAOTAI_ERR_NOT_SUPPORTED when the RTC backend carries no such request;
 * otherwise the stack's answer. */
xiaotai_err_t xiaotai_call_request_key(void);

typedef struct {
    xiaotai_call_state_t state;
    uint32_t session;               /* the current call; 0 when idle */
    bool outgoing;                  /* of the current or the last call */
    char peer[XIAOTAI_CALL_PEER_MAX];
    uint32_t last_session;          /* the last call that ended */
    xiaotai_call_end_t last_end;
    /* Counters since the module started. */
    uint32_t announced, waiting_notices, dialled, connected, ended;
    uint32_t busy_refused;          /* announces and dials refused because a call existed */
    uint32_t stale_calls, stale_events;
    uint32_t notices_retried;       /* outbox sends the queue refused, sent again later */
    uint32_t notices_lost;          /* the outbox itself was full (should stay 0) */
    /* The media of the calls: the bridge opens when a call connects and
     * closes when it ends (once each). */
    uint32_t media_opens, media_closes;
    uint32_t frames_sent, frames_received; /* PCMA frames */
    uint32_t frames_dropped;  /* not sent (stack busy or failed), or arrived for no talking call */
    uint32_t polled;          /* RTC upcalls delivered by the poll timer */
    /* Video of the calls. */
    uint32_t video_sent, video_keys_sent, video_received, video_keys_received;
    uint32_t video_dropped;      /* not sent (stack busy or failed), or arrived for no talking call */
    uint32_t video_waiting_key;  /* refused: the call's video waits for a key frame */
    uint64_t video_bytes_sent, video_bytes_received;
    uint32_t video_key_requests;      /* the peer asked us for a key frame (talking call) */
    uint32_t video_key_requests_sent; /* we asked the peer for one */
    uint32_t video_rejected;          /* MJPEG frames that were not a whole JPEG, out or in */
} xiaotai_call_status_t;

/* [owner] A snapshot. */
void xiaotai_call_status(xiaotai_call_status_t *status);
/* [any] "idle", "ringing", ... */
const char *xiaotai_call_state_name(xiaotai_call_state_t state);
/* [any] "local", "rejected", "missed", ... */
const char *xiaotai_call_end_name(xiaotai_call_end_t reason);

#ifdef __cplusplus
}
#endif
