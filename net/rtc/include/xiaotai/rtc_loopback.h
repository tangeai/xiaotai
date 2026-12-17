// SPDX-License-Identifier: MIT
#pragma once
/* A loopback RTC backend (xiaotai/rtc_backend.h) with no network: every
 * connect is answered by a peer inside the device, and every frame sent comes
 * back as received. For products without an RTC package (the desk sample on
 * Windows and the boards' self-test) and for tests.
 *
 * By default it answers every downcall inline, on the caller's task. Tests
 * can hold the answer to a connect or the close of a connection and release
 * it later, and can make the peer hang up, to reach the states a real stack
 * reaches asynchronously. With defer_frames the frames sent come back only
 * when the owner polls (the backend's poll op), as from a real stack's
 * threads; a connection that goes away drops what it still had queued, and a
 * deferred frame holds at most XIAOTAI_RTC_LOOPBACK_FRAME_MAX bytes (a larger
 * one, such as most video, is refused with XIAOTAI_ERR_INVALID_SIZE; inline,
 * frames of any size come back). Video in H.264 and MJPEG. A key-frame
 * request goes to the peer, which is this device, so it comes straight back
 * as the peer asking for one.
 * Call everything on the session's owner task. */
#include <stdbool.h>
#include <stdint.h>

#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_RTC_LOOPBACK_QUEUE 4U       /* deferred frames held at once */
#define XIAOTAI_RTC_LOOPBACK_FRAME_MAX 320U /* bytes of a deferred frame */

typedef struct {
    /* Behaviour; change any time between calls. */
    bool hold_answer;          /* connect waits for xiaotai_rtc_loopback_answer() */
    bool hold_close;           /* disconnect waits for xiaotai_rtc_loopback_close() */
    xiaotai_rtc_end_t refuse;  /* NONE: answer; otherwise refuse with this reason */
    bool defer_frames;         /* echoed frames wait for the poll op */
    /* State; read only. */
    const xiaotai_rtc_upcalls_t *up;
    bool started;
    uint32_t pending_request;  /* a held connect */
    xiaotai_rtc_conn_t live;   /* the connection, 0 when none */
    xiaotai_rtc_conn_t closing;/* a held close */
    uint32_t next_conn;
    uint32_t connects, frames, closes;
    uint32_t polled, dropped; /* deferred frames delivered by poll, dropped with their connection */
    uint32_t video_frames;    /* VIDEO frames taken (H.264 or MJPEG; others NOT_SUPPORTED) */
    uint32_t key_requests;    /* key-frame requests taken (each reflected back) */
    struct {
        xiaotai_rtc_frame_t frame;
        uint16_t size;
        uint8_t data[XIAOTAI_RTC_LOOPBACK_FRAME_MAX];
    } queue[XIAOTAI_RTC_LOOPBACK_QUEUE];
    uint8_t queued;
} xiaotai_rtc_loopback_t;

/* Zeroes the loopback and returns the backend that drives it. */
xiaotai_rtc_backend_t xiaotai_rtc_loopback(xiaotai_rtc_loopback_t *loopback);
/* Answers a held connect (refuse as configured). false when none is held. */
bool xiaotai_rtc_loopback_answer(xiaotai_rtc_loopback_t *loopback);
/* Finishes a held close. false when none is held. */
bool xiaotai_rtc_loopback_close(xiaotai_rtc_loopback_t *loopback);
/* The peer hangs up the live connection. false when there is none. */
bool xiaotai_rtc_loopback_peer_hangup(xiaotai_rtc_loopback_t *loopback);
/* The peer asks for a key frame on the live connection. false when there is none. */
bool xiaotai_rtc_loopback_peer_request_key(xiaotai_rtc_loopback_t *loopback, uint8_t stream);

#ifdef __cplusplus
}
#endif
