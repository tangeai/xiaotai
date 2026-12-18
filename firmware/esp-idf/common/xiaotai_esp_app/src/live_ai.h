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
} live_kind_t;

typedef enum { LIVE_ROOM_START = 0, LIVE_ROOM_TALK, LIVE_ROOM_LISTEN, LIVE_ROOM_LEAVE } live_room_op_t;
typedef enum { LIVE_CALL_DIAL = 0, LIVE_CALL_ANSWER, LIVE_CALL_REJECT, LIVE_CALL_HANGUP, LIVE_CALL_VIDEO } live_call_op_t;

typedef struct {
    bool ringing;
    unsigned rings, cancels;
    char room_code[8];      /* the joined room's code, "" when none */
    char room_password[8];  /* the password this device made it with, "" when none */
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

/* [any] The kind of the running (or last) session. One session at a time. */
live_kind_t live_session_kind(void);
/* [any] START joins the room this device is assigned to (a new one when it
 * has none), TALK / LISTEN hold and release the talk button, LEAVE leaves. */
xiaotai_err_t live_room_request(live_room_op_t op);
/* [any] DIAL calls a device (peer: its id; the caller checks it is a device
 * contact), VIDEO the same as a video call (the board's H.264 goes up), ANSWER / REJECT the ringing call, HANGUP ends the call. */
xiaotai_err_t live_call_request(live_call_op_t op, const char *peer);
/* [any] A call signal of the service (call_incoming, callee_answered,
 * call_cancel, call_reject, room_cancel) for room; caller for an incoming one. */
void live_call_signal(const char *type, const char *room, const char *caller);
/* [any] */
void live_call_status(live_call_status_t *out);
