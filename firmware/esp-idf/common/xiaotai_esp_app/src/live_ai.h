// SPDX-License-Identifier: MIT
#pragma once
/* The live AI conversations (live_ai.c): real conversations with the
 * service's AI agent over TiRTC, on demand while the device stays online. */
#include "xiaotai/api.h"

typedef struct {
    const xiaotai_api_t *api;       /* the HTTP API with its reply buffer; must outlive the service */
    const char *ai_base;            /* the service list's "ai" address */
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

/* Starts the service (its task) over in, whose strings must outlive it.
 * XIAOTAI_ERR_NOT_SUPPORTED without TiRTC in the build. */
xiaotai_err_t live_ai_serve(const live_ai_input_t *in);
/* [any] XIAOTAI_ERR_BUSY: start while one runs; XIAOTAI_ERR_INVALID_STATE:
 * stop or submit while none runs; XIAOTAI_ERR_NOT_SUPPORTED: no service. */
xiaotai_err_t live_ai_request(live_ai_request_t request);
/* [any] The state; rounds run so far and the failed steps of the last. */
live_ai_state_t live_ai_state(unsigned *rounds, unsigned *last_failures);
