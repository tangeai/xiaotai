// SPDX-License-Identifier: MIT
#pragma once
/* The live AI conversations (live_ai.c): real conversations with the
 * service's AI agent over TiRTC, on demand while the device stays online. */
#include <stdbool.h>

#include "xiaotai/api.h"
#include "xiaotai/esp_app.h"

typedef struct {
    const xiaotai_api_t *api;       /* the HTTP API with its reply buffer; must outlive the service */
    const char *ai_base;            /* the service list's "ai" address */
    const char *call_base;          /* its "call" address: calls and rooms */
    const char *tirtc_endpoint;     /* its "tirtc" address; NULL: TiRTC's built-in entry */
    const char *bearer;             /* the session token of the login */
    const char *device_id;          /* the stored identity */
    const char *device_secret;
    const char *client_id;          /* the stored client id; "" none */
} live_ai_input_t;

typedef enum {
    LIVE_AI_OFF = 0,     /* no service (no TiRTC in the build, or not online) */
    LIVE_AI_IDLE,        /* ready for a conversation */
    LIVE_AI_CONNECTING,  /* asked for, token and connection on the way */
    LIVE_AI_TALKING,
    LIVE_AI_ENDING,
} live_ai_state_t;

typedef enum {
    LIVE_AI_START = 0,
    LIVE_AI_STOP,
    LIVE_AI_TOGGLE,      /* start when idle, otherwise stop */
    LIVE_AI_SUBMIT,      /* the user is done speaking: the agent answers now */
} live_ai_request_t;

/* What a session is: the AI, a talk room, a device call either way. */
typedef enum {
    LIVE_KIND_AI = 0,
    LIVE_KIND_ROOM,
    LIVE_KIND_CALL_IN,       /* answering a device that calls */
    LIVE_KIND_CALL_OUT,      /* calling a device */
    LIVE_KIND_CALL_REJECT,   /* declining a ringing call (no connection) */
    LIVE_KIND_VIEW,          /* being viewed: a viewer dials this device; the camera's H.264 (stream 11)
                                and the voice (stream 10) go up */
} live_kind_t;

typedef enum { LIVE_ROOM_START = 0, LIVE_ROOM_TALK, LIVE_ROOM_LISTEN, LIVE_ROOM_LEAVE } live_room_op_t;
typedef enum { LIVE_CALL_DIAL = 0, LIVE_CALL_ANSWER, LIVE_CALL_REJECT, LIVE_CALL_HANGUP, LIVE_CALL_VIDEO } live_call_op_t;

typedef struct {
    bool ringing;
    unsigned rings, cancels;
    char room_code[8];      /* the joined room's code, "" when none */
    char room_password[8];  /* the password this device made it with, "" when none */
    unsigned room_up, room_down, room_signal;
} live_call_status_t;

/* Starts the service (its task) over in, whose strings must outlive it.
 * XIAOTAI_ERR_NOT_SUPPORTED without TiRTC in the build. */
xiaotai_err_t live_ai_serve(const live_ai_input_t *in);
/* [any] XIAOTAI_ERR_BUSY: start while one runs; XIAOTAI_ERR_INVALID_STATE:
 * stop or submit while none runs; XIAOTAI_ERR_NOT_SUPPORTED: no service. */
xiaotai_err_t live_ai_request(live_ai_request_t request);
/* [any] The state; rounds run so far and the failed steps of the last. */
live_ai_state_t live_ai_state(unsigned *rounds, unsigned *last_failures);

/* The board's hooks (esp_app.c). */
const xiaotai_esp_app_board_t *esp_app_board(void);

typedef struct {
    live_kind_t kind;
    live_ai_state_t state;
    char peer[65];                                   /* a call's peer device */
    bool video, ptt;
    bool no_memory;                                  /* last failed start, while idle */
    uint32_t talking_s;                              /* since the session was accepted */
} live_session_info_t;

/* [any] What runs now, or the last start's memory warning while idle. */
void live_session_info(live_session_info_t *out);
/* [any] Declines the ringing call at once, even while another session runs
 * (its own request buffer). XIAOTAI_ERR_INVALID_STATE when nothing rings. */
xiaotai_err_t live_call_reject_now(void);

/* [any] The kind of the running (or last) session. One session at a time. */
live_kind_t live_session_kind(void);
/* [any] START joins the room this device is assigned to (a new one when it
 * has none), TALK / LISTEN hold and release the talk button, LEAVE leaves. */
xiaotai_err_t live_room_request(live_room_op_t op);
xiaotai_err_t live_room_join(const char *invite);
/* [any] DIAL calls a device (peer: its id; the caller checks it is a device
 * contact), VIDEO the same as a video call (the board's H.264 goes up), ANSWER / REJECT the ringing call, HANGUP ends the call. */
xiaotai_err_t live_call_request(live_call_op_t op, const char *peer);
/* [any] A call signal of the service (call_incoming, callee_answered,
 * call_cancel, call_reject, room_cancel) for room; caller for an incoming one. */
void live_call_signal(const char *type, const char *room, const char *caller);
/* [any] */
void live_call_status(live_call_status_t *out);
/* [any] Opens the live view (this device waits for a viewer to dial it, the
 * board's camera ready when it has one) or closes it. One session at a time:
 * XIAOTAI_ERR_BUSY while another runs; XIAOTAI_ERR_INVALID_STATE closing a
 * view that is not open. */
xiaotai_err_t live_view_request(bool open);
/* [any] The speaker's level (percent) and mute for every session; a running
 * session applies a change on its own task. Kept in RAM only. */
void live_volume_set(unsigned percent, bool muted);
void live_volume_get(unsigned *percent, bool *muted);
