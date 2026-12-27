// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include "xiaotai/ui_contract.h"

typedef enum {
    CALL_RING,
    CALL_DIAL,
    CALL_ACCEPT,
    CALL_CONNECT,
    CALL_RETRY_ACCESS,
    CALL_SUBSCRIBED,
    CALL_MEDIA_READY,
    CALL_END,
    CALL_EVENT_COUNT
} live_call_event_t;

/* The UI snapshot holds the sole lifecycle state. The owner checks generation,
 * deadlines and resource guards under live_lock before applying an event. */
static inline bool live_call_step(uint8_t *state, live_call_event_t event)
{
    const xiaotai_ui_call_state_t from = (xiaotai_ui_call_state_t)*state;
    switch (event) {
    case CALL_RING:
    case CALL_DIAL:
        if (from != XIAOTAI_UI_CALL_IDLE) return false;
        *state = event == CALL_RING ? XIAOTAI_UI_CALL_RINGING : XIAOTAI_UI_CALL_DIALING;
        break;
    case CALL_ACCEPT:
        if (from != XIAOTAI_UI_CALL_RINGING && from != XIAOTAI_UI_CALL_DIALING) return false;
        *state = XIAOTAI_UI_CALL_ANSWERING;
        break;
    case CALL_CONNECT:
        if (from != XIAOTAI_UI_CALL_ANSWERING) return false;
        *state = XIAOTAI_UI_CALL_CONNECTING;
        break;
    case CALL_RETRY_ACCESS:
        if (from != XIAOTAI_UI_CALL_CONNECTING) return false;
        *state = XIAOTAI_UI_CALL_ANSWERING;
        break;
    case CALL_SUBSCRIBED:
        /* Device callers stay in DIALING until the subscription completes.
         * Incoming and VoIP calls have already entered CONNECTING. */
        if (from != XIAOTAI_UI_CALL_DIALING && from != XIAOTAI_UI_CALL_CONNECTING) return false;
        *state = XIAOTAI_UI_CALL_CONNECTING;
        break;
    case CALL_MEDIA_READY:
        if (from != XIAOTAI_UI_CALL_CONNECTING) return false;
        *state = XIAOTAI_UI_CALL_TALKING;
        break;
    case CALL_END:
        if (from == XIAOTAI_UI_CALL_IDLE || from > XIAOTAI_UI_CALL_TALKING) return false;
        *state = XIAOTAI_UI_CALL_IDLE;
        break;
    default:
        return false;
    }
    return true;
}

typedef enum {
    CALL_PEER_WAITING,
    CALL_PEER_ANSWERED,
    CALL_PEER_CONFIRMED
} live_call_peer_t;

/* CONNECTING in the UI also covers access lookup and waiting for RTC readiness. */
typedef enum {
    CALL_ACCESS_NONE,
    CALL_ACCESS_READY,
    CALL_CONNECT_SUBMITTED
} live_call_access_t;

typedef enum {
    CALL_SUB_IDLE,
    CALL_SUB_PENDING,
    CALL_SUB_ACTIVE
} live_call_subscription_t;
