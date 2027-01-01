// SPDX-License-Identifier: MIT
#pragma once
/* RTC backend contract: the boundary between the portable session core
 * (xiaotai/rtc_session.h) and the one piece of code that names an RTC package.
 *
 * A backend is an ops table plus its own state. The TiRTC backend of a chip is
 * the only place that includes the package's headers; a host test backend is
 * plain C. Nothing here names a vendor API or an RTOS, so the business layer
 * and the host tests see the same contract as the boards.
 *
 * Rules every backend keeps:
 *   - It translates and decides nothing: no session state beyond the stack's
 *     own handles, no retries, no policy. The core owns all of that.
 *   - Downcalls come from one task at a time (the session's owner). A backend
 *     whose stack calls back from its own threads hands the upcalls to the
 *     owner before calling them, or documents that the core may be called
 *     from that thread; the host test backend calls them inline.
 *   - Upcalls are given once at start() and stay valid until uninit().
 *   - Every downcall that fails leaves the backend as it was, so the core can
 *     simply repeat or abandon it; *detail (never NULL) is the stack's code. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/codec.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A connection of the RTC stack: an identity only the backend dereferences.
 * 0 is none. The core never passes one after disconnect() returned for it or
 * on_closed() reported it. */
typedef uintptr_t xiaotai_rtc_conn_t;

/* How a VIDEO frame's bytes are coded. Appended, never renumbered. */
typedef enum {
    XIAOTAI_RTC_VIDEO_NONE = 0,
    /* One H.264 access unit as an Annex-B byte stream (start codes 00 00 01 or
     * 00 00 00 01); a key frame carries SPS, PPS and an IDR slice. */
    XIAOTAI_RTC_VIDEO_H264,
    /* One complete JPEG image (FF D8 .. FF D9); every frame is a key frame. */
    XIAOTAI_RTC_VIDEO_MJPEG,
    /* Skip audio tags 3 (A-law) and 4 (Opus). H.265 carries one Annex B
     * access unit. Unsupported backends must return XIAOTAI_ERR_NOT_SUPPORTED. */
    XIAOTAI_RTC_VIDEO_H265 = 5,
} xiaotai_rtc_video_codec_t;

/* AUDIO metadata local to this interface. Never cast a media frame tag,
 * a stream number or a vendor ID to this enum. Zero preserves PCMA for
 * existing callers. Reserve 1 and 2 for the legacy video codecs. */
typedef enum {
    XIAOTAI_RTC_AUDIO_PCMA_8K = 0, /* both directions */
    XIAOTAI_RTC_AUDIO_ALAW_16K = 3, /* send only, 320 bytes per 20 ms */
    XIAOTAI_RTC_AUDIO_OPUS_16K = 4, /* send requires opus_16k_duplex and explicit uplink selection */
} xiaotai_rtc_audio_codec_t;

/* Bit of a codec in xiaotai_rtc_caps_t.video_codecs. */
#define XIAOTAI_RTC_VIDEO_BIT(codec) (1u << (unsigned)(codec))

/* What the linked package can do; constant for the life of the program. */
typedef struct {
    const char *name;    /* static, e.g. "tirtc 2.6.3" or "host fake" */
    /* Frames of kind VIDEO can be sent, in the codecs of video_codecs. Video
     * that arrives is handed up when it fits what the backend can carry to the
     * owner task (a queuing backend documents its frame size). */
    bool video;
    bool cancel_pending; /* a connect still waiting for its result can be withdrawn */
    uint32_t video_codecs; /* XIAOTAI_RTC_VIDEO_BIT() of each codec it sends; 0 without video */
    /* Key-frame requests travel both ways: request_key() asks the peer, and
     * on_key_request reports the peer asking. */
    bool key_requests;
    /* Services: connect_service() reaches a service (an AI agent) by its
     * descriptor with a bearer token, command() and on_command carry the
     * command channel, subscribe_audio() asks the peer for an audio stream. */
    bool services;
    /* Opt in only when both directions are supported and receive metadata
     * distinguishes Opus from PCMA. False disables this pair. */
    bool alaw_16k_up_opus_16k_down;
    /* Optional mono Opus in either direction at 16 kHz. This is a
     * transport capability, not a codec selection. A zero-initialized
     * backend cannot send Opus or opt into variable-duration packets.
     * Independent of the fixed-duration ALAW/OPUS capability above. */
    bool opus_16k_duplex;
} xiaotai_rtc_caps_t;

/* Everything a start needs. Strings are valid during the call only. */
typedef struct {
    const char *device_id;
    const char *device_secret;
    const char *endpoint; /* NULL or "": the stack's built-in entry */
    uint8_t links;        /* most connections at once, 1..XIAOTAI_RTC_LINKS_MAX */
    /* The device's client id the service registered with its id (guards
     * against duplicated ids); NULL or "": none. */
    const char *client_id;
} xiaotai_rtc_start_t;

#define XIAOTAI_RTC_LINKS_MAX 4U

typedef enum {
    XIAOTAI_RTC_SYSTEM_STARTED = 0,
    /* Also unsolicited while started: every connection is then gone. */
    XIAOTAI_RTC_SYSTEM_STOPPED,
} xiaotai_rtc_system_t;

/* Why a connection ended or could not be made. */
typedef enum {
    XIAOTAI_RTC_END_NONE = 0,
    XIAOTAI_RTC_END_LOCAL,   /* this side hung up */
    XIAOTAI_RTC_END_REMOTE,  /* the peer hung up */
    XIAOTAI_RTC_END_TIMEOUT, /* no answer in time */
    XIAOTAI_RTC_END_REFUSED, /* the peer or the service refused */
    XIAOTAI_RTC_END_FAILED,  /* the network or the stack failed */
} xiaotai_rtc_end_t;

typedef enum {
    XIAOTAI_RTC_MEDIA_AUDIO = 0,
    XIAOTAI_RTC_MEDIA_VIDEO,
    XIAOTAI_RTC_MEDIA_DATA,
} xiaotai_rtc_media_t;

/* One frame; the bytes travel beside it. AUDIO is mono, key=false.
 * Non-default audio requires its capability. For alaw_16k_up_opus_16k_down send
 * ALAW_16K and only receive OPUS_16K in that pair. With opus_16k_duplex,
 * the owner may instead negotiate a 20 ms Opus uplink and/or a packet
 * downlink of up to 120 ms. Keep PCMA for a direction that did not opt in.
 * Reject an unsupported send with XIAOTAI_ERR_NOT_SUPPORTED. On receive, translate
 * verified transport metadata, dropping unknown or inconsistent audio
 * before on_frame. Never guess a codec from size or transcode here. */
typedef struct {
    xiaotai_rtc_media_t media;
    uint8_t stream;
    bool key;              /* VIDEO: a key frame */
    uint32_t timestamp_ms;
    uint8_t codec;         /* AUDIO: xiaotai_rtc_audio_codec_t, VIDEO: xiaotai_rtc_video_codec_t, DATA: 0 */
} xiaotai_rtc_frame_t;

/* Upcalls from the backend into the core. ctx is the core's; data is valid
 * during the call only. None of them may be called after uninit(). */
typedef struct {
    void *ctx;
    void (*on_system)(void *ctx, xiaotai_rtc_system_t event, int detail);
    /* Result of connect(): conn 0 means it failed and reason says why. Called
     * exactly once for every connect() that returned XIAOTAI_OK, never for one
     * that failed or was cancelled. */
    void (*on_connected)(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason,
                         int detail);
    /* A live connection broke or the peer hung up; the core still releases it
     * with disconnect(). */
    void (*on_ended)(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail);
    /* The stack finished releasing a connection after disconnect(). */
    void (*on_closed)(void *ctx, xiaotai_rtc_conn_t conn);
    void (*on_frame)(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame, const uint8_t *data,
                     size_t size);
    /* The peer lost the picture of video stream `stream` and asks for a key
     * frame there now (H.264: an IDR with SPS and PPS). Only from a backend
     * with caps.key_requests. */
    void (*on_key_request)(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream);
    /* The peer sent word on the command channel. Only from a backend with
     * caps.services; NULL: commands are dropped. */
    void (*on_command)(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size);
    /* A peer opened a connection to this device (a callee answering a call
     * this device placed). Only from a backend configured to accept them;
     * the core owns conn like one from on_connected and releases it with
     * disconnect(). */
    void (*on_inbound)(void *ctx, xiaotai_rtc_conn_t conn);
    /* Optional, owner task. remote=true: peer subscribes to our stream,
     * false: local subscription to peer. NULL ignores changes. */
    void (*on_subscription)(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media,
                            uint8_t stream, bool remote, bool on);
} xiaotai_rtc_upcalls_t;

typedef struct {
    const xiaotai_rtc_caps_t *(*caps)(void *self);
    /* Starts the stack. XIAOTAI_OK means accepted: on_system(STARTED) follows,
     * possibly before this returns. */
    xiaotai_err_t (*start)(void *self, const xiaotai_rtc_start_t *options, const xiaotai_rtc_upcalls_t *upcalls,
                           int *detail);
    /* Asks the stack to stop; on_system(STOPPED) follows, possibly before this
     * returns. XIAOTAI_ERR_INVALID_STATE when it is not started. */
    xiaotai_err_t (*stop)(void *self, int *detail);
    /* Releases the stack after STOPPED. Never fails. */
    void (*uninit)(void *self);
    /* Asks for a connection to peer with token; request (never 0) comes back
     * in on_connected. */
    xiaotai_err_t (*connect)(void *self, const char *peer, const char *token, uint32_t request, int *detail);
    /* Withdraws a connect still waiting for its result. NULL or
     * XIAOTAI_ERR_NOT_SUPPORTED without caps.cancel_pending. */
    xiaotai_err_t (*cancel)(void *self, uint32_t request);
    /* Releases a connection; on_closed follows. After it returns the handle is
     * dead for the core whatever the result. */
    xiaotai_err_t (*disconnect)(void *self, xiaotai_rtc_conn_t conn, int *detail);
    /* Sends one frame. XIAOTAI_ERR_BUSY: the stack's buffer is full, try the
     * next frame (for video: the next key frame). XIAOTAI_ERR_INVALID_STATE:
     * conn is not a connection. XIAOTAI_ERR_NOT_SUPPORTED: a medium or
     * codec the backend does not carry, including OPUS_16K without
     * opus_16k_duplex even when the fixed downlink is supported. Never
     * send unsupported audio as PCMA. Invalid direction for a supported
     * codec, key or length: XIAOTAI_ERR_INVALID_ARG. */
    xiaotai_err_t (*send)(void *self, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                          const uint8_t *data, size_t size, int *detail);
    /* Optional. Hands the upcalls the stack queued (from its own threads, or
     * held back on purpose) to the core, on the owner task, in order; returns
     * how many. The core calls it often while started (xiaotai_rtc_session_poll).
     * NULL: every upcall comes inline. */
    unsigned (*poll)(void *self);
    /* Optional. Asks the peer for a key frame on its video stream `stream`
     * (this side lost the picture). NULL or XIAOTAI_ERR_NOT_SUPPORTED without
     * caps.key_requests; XIAOTAI_ERR_INVALID_STATE: conn is not a connection. */
    xiaotai_err_t (*request_key)(void *self, xiaotai_rtc_conn_t conn, uint8_t stream, int *detail);
    /* Optional, caps.services. Like connect(), to a service by its descriptor
     * (not a device id) with the bearer token its platform issued; the result
     * comes in on_connected. */
    xiaotai_err_t (*connect_service)(void *self, const char *service, const char *token, uint32_t request,
                                     int *detail);
    /* Optional, caps.services. Sends size bytes as word on the command
     * channel. XIAOTAI_ERR_INVALID_STATE: conn is not a connection. */
    xiaotai_err_t (*command)(void *self, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size,
                             int *detail);
    /* Optional, caps.services. Asks the peer to send (on) or stop sending its
     * audio stream `stream`. */
    xiaotai_err_t (*subscribe_audio)(void *self, xiaotai_rtc_conn_t conn, uint8_t stream, bool on, int *detail);
    /* Both optional, NULL means NOT_SUPPORTED. Like subscribe_audio for video. */
    xiaotai_err_t (*subscribe_video)(void *self, xiaotai_rtc_conn_t conn, uint8_t stream, bool on, int *detail);
    /* Internal to ④a only. Reject the specified service invitation without
     * opening a connection. Borrow strings until return, never log them.
     * Retained for v1.0 compatibility. Prefer service_request for new uses. */
    xiaotai_err_t (*reject_service)(void *self, const char *service, const char *token, uint8_t reason, int *detail);
    xiaotai_ops_version_t ops_version;
} xiaotai_rtc_backend_ops_t;

/* Completion, including remote errors known inline. XIAOTAI_OK with
 * detail 0 means transport success. The caller interprets application data.
 * Non-2xx HTTP status or a platform error reported by the stack yields
 * XIAOTAI_ERR_INVALID_RESPONSE with the original status or code in detail.
 * Transport failures use a mapped error (XIAOTAI_FAIL if unknown) and the
 * stack code, or 0 if unavailable. An absent or empty body is NULL even on
 * success. Otherwise response is NUL-terminated and borrowed only during
 * this callback. Never log the response. */
typedef void (*xiaotai_rtc_service_callback_t)(void *ctx, xiaotai_err_t result, int detail,
                                               const char *response);

/* Owner task after on_system(STARTED), with or without a media connection.
 * Reject new work before readiness, once stop is accepted or STOPPED is
 * latched, and during teardown with XIAOTAI_ERR_INVALID_STATE.
 * NULL json_body selects GET, otherwise POST. NULL token uses the device
 * identity supplied at start. An empty token, missing or empty path, or
 * missing callback yields XIAOTAI_ERR_INVALID_ARG. Borrow NUL-terminated
 * strings until return only. Never log their contents.
 *
 * Return value and *detail (detail must be non-NULL) report local admission
 * only. Failure sets the local stack code or 0 and never calls back.
 * XIAOTAI_OK sets *detail to 0 and guarantees exactly one completion,
 * possibly inline or on a backend thread. Keep ctx valid through completion.
 * The callback may only post the result. It must not block, reenter any
 * backend operation or release backend state.
 *
 * On accepted stop, unexpected STOPPED or uninit, cancel outstanding work
 * with XIAOTAI_ERR_INVALID_STATE, detail 0 and NULL response. Complete once
 * even if a reply races cancellation. Drain callbacks before uninit returns. */
typedef xiaotai_err_t (*xiaotai_rtc_service_request_t)(
    void *self, const char *path, const char *json_body, const char *token,
    xiaotai_rtc_service_callback_t callback, void *ctx, int *detail);

/* Publish &base with ops_version = {1, 1, sizeof(xiaotai_rtc_backend_v1_1_t)}.
 * Keep the entire object alive. The original table retains its size and
 * version offset. Later minor versions must embed the
 * actual xiaotai_rtc_backend_v1_1_t as their first member (recursively
 * through prior versions) and retain standard layout in C++. Repeating
 * the fields alone does not permit conversion from the base pointer. */
typedef struct {
    xiaotai_rtc_backend_ops_t base;
    xiaotai_rtc_service_request_t service_request;
} xiaotai_rtc_backend_v1_1_t;

/* NULL means NOT_SUPPORTED. Never read past a legacy or unversioned table. */
static inline xiaotai_rtc_service_request_t xiaotai_rtc_service_request_op(const xiaotai_rtc_backend_ops_t *ops)
{
    if (!ops || ops->ops_version.major != 1 || ops->ops_version.minor < 1 ||
        ops->ops_version.struct_size < sizeof(xiaotai_rtc_backend_v1_1_t))
        return NULL;
    return ((const xiaotai_rtc_backend_v1_1_t *)ops)->service_request;
}

/* A backend: its ops and its state. */
typedef struct {
    const xiaotai_rtc_backend_ops_t *ops;
    void *self;
} xiaotai_rtc_backend_t;

/* [any] True when every mandatory op is present (cancel, poll, request_key and the services are optional). */
bool xiaotai_rtc_backend_valid(const xiaotai_rtc_backend_t *backend);

#ifdef __cplusplus
}
#endif
