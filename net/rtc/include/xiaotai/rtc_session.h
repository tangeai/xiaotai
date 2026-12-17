// SPDX-License-Identifier: MIT
#pragma once
/* RTC session core: the stack's life (start, stop) and one call at a time
 * (dial, talk, hang up) over any backend of xiaotai/rtc_backend.h. The business
 * layer drives a call through these functions and hears about it through one
 * observer; it never sees the backend or the package behind it.
 *
 *   IDLE --start--> STARTING --STARTED--> READY --dial--> DIALING
 *   DIALING --connected--> TALKING --hangup / peer ends--> HANGING_UP --closed--> READY
 *   DIALING --refused, timeout, failed or hangup--> READY
 *   READY --stop--> STOPPING --STOPPED--> IDLE
 *   any started state --unsolicited STOPPED--> IDLE (the call, if any, ends FAILED)
 *
 * All functions and every backend upcall run on one task, the session's owner;
 * the observer is called on it, inside the function or upcall that caused the
 * event, and must not call back into the session. Nothing here allocates. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"
#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    XIAOTAI_RTC_SESSION_IDLE = 0,
    XIAOTAI_RTC_SESSION_STARTING,
    XIAOTAI_RTC_SESSION_READY,
    XIAOTAI_RTC_SESSION_DIALING,
    XIAOTAI_RTC_SESSION_TALKING,
    XIAOTAI_RTC_SESSION_HANGING_UP,
    XIAOTAI_RTC_SESSION_STOPPING,
} xiaotai_rtc_session_state_t;

typedef enum {
    XIAOTAI_RTC_SESSION_EVENT_READY = 0, /* the stack started */
    XIAOTAI_RTC_SESSION_EVENT_STOPPED,   /* the stack stopped; detail: its code when unsolicited */
    XIAOTAI_RTC_SESSION_EVENT_CONNECTED, /* the call is up */
    XIAOTAI_RTC_SESSION_EVENT_ENDED,     /* the call is over (or never came up): reason, detail */
    XIAOTAI_RTC_SESSION_EVENT_FRAME,     /* a frame of the call: frame, data, size */
    XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST, /* the peer asks for a key frame on video stream `stream` */
} xiaotai_rtc_session_event_kind_t;

/* Valid during the observer call only. */
typedef struct {
    xiaotai_rtc_session_event_kind_t kind;
    xiaotai_rtc_session_state_t state; /* after the event */
    xiaotai_rtc_end_t reason;
    int detail;
    const xiaotai_rtc_frame_t *frame;
    const uint8_t *data;
    size_t size;
    uint8_t stream;                    /* KEY_REQUEST */
} xiaotai_rtc_session_event_t;

typedef void (*xiaotai_rtc_session_observer_t)(void *ctx, const xiaotai_rtc_session_event_t *event);

typedef struct {
    xiaotai_rtc_backend_t backend;
    xiaotai_rtc_session_observer_t observer; /* may be NULL */
    void *ctx;
} xiaotai_rtc_session_config_t;

typedef struct {
    uint32_t starts, stops, unsolicited_stops;
    uint32_t dials, connected, ended;
    uint32_t frames_in, frames_out, send_busy, send_failed;
    uint32_t stray; /* upcalls for a request or connection that is not the call's, ignored or released */
    uint32_t key_requests_in, key_requests_out; /* key-frame requests from the peer, and sent to it */
} xiaotai_rtc_session_stats_t;

/* The session's state; read it only through the functions below. */
typedef struct {
    xiaotai_rtc_session_config_t config;
    xiaotai_rtc_upcalls_t upcalls;
    xiaotai_rtc_session_state_t state;
    uint32_t request, next_request;
    xiaotai_rtc_conn_t conn;
    xiaotai_rtc_end_t end_reason;
    int end_detail;
    bool hangup_wanted;
    xiaotai_rtc_session_stats_t stats;
} xiaotai_rtc_session_t;

/* XIAOTAI_ERR_INVALID_ARG: NULL, or a backend without a mandatory op. */
xiaotai_err_t xiaotai_rtc_session_init(xiaotai_rtc_session_t *session, const xiaotai_rtc_session_config_t *config);
/* IDLE only. On failure the session stays IDLE; the result is the backend's. */
xiaotai_err_t xiaotai_rtc_session_start(xiaotai_rtc_session_t *session, const xiaotai_rtc_start_t *options);
/* READY only; peer must be a non-empty string, token may be NULL. */
xiaotai_err_t xiaotai_rtc_session_dial(xiaotai_rtc_session_t *session, const char *peer, const char *token);
/* TALKING only. XIAOTAI_ERR_BUSY: the backend's buffer is full, drop the frame. */
xiaotai_err_t xiaotai_rtc_session_send(xiaotai_rtc_session_t *session, const xiaotai_rtc_frame_t *frame,
                                       const uint8_t *data, size_t size);
/* TALKING only: asks the peer for a key frame on its video stream `stream`.
 * XIAOTAI_ERR_NOT_SUPPORTED when the backend carries no key-frame requests. */
xiaotai_err_t xiaotai_rtc_session_request_key(xiaotai_rtc_session_t *session, uint8_t stream);
/* DIALING or TALKING. ENDED(LOCAL) follows once the backend is done. */
xiaotai_err_t xiaotai_rtc_session_hangup(xiaotai_rtc_session_t *session);
/* READY only: hang up first. */
xiaotai_err_t xiaotai_rtc_session_stop(xiaotai_rtc_session_t *session);
/* Lets the backend deliver what it queued (its poll op); the observer runs
 * inside. Returns how many upcalls came; 0 without a poll op or when IDLE. */
unsigned xiaotai_rtc_session_poll(xiaotai_rtc_session_t *session);
/* True when the backend queues upcalls, so the owner must poll while started. */
bool xiaotai_rtc_session_needs_poll(const xiaotai_rtc_session_t *session);

xiaotai_rtc_session_state_t xiaotai_rtc_session_state(const xiaotai_rtc_session_t *session);
void xiaotai_rtc_session_stats(const xiaotai_rtc_session_t *session, xiaotai_rtc_session_stats_t *stats);
const char *xiaotai_rtc_session_state_name(xiaotai_rtc_session_state_t state);

#ifdef __cplusplus
}
#endif
