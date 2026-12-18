// SPDX-License-Identifier: MIT
#pragma once
/* The live AI rounds (live_ai.c): real conversations with the service's AI
 * agent over TiRTC, from the live check while the device is online. */
#include "xiaotai/api.h"

typedef struct {
    const xiaotai_api_t *api;       /* the HTTP API with its reply buffer */
    const char *ai_base;            /* the service list's "ai" address */
    const char *tirtc_endpoint;     /* its "tirtc" address; NULL: TiRTC's built-in entry */
    const char *bearer;             /* the session token of the login */
    const char *device_id;          /* the stored identity */
    const char *device_secret;
    const char *client_id;          /* the stored client id; "" none */
} live_ai_input_t;

/* Prints its steps; returns the number of failed steps (0 when the build
 * has no TiRTC). */
unsigned live_ai(const live_ai_input_t *in);
