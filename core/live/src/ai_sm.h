// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

/* Owner protocol gate. The session snapshot distinguishes idle from connecting.
 * A cut rejects trailing captions until BEGIN, even across ROUND_END. */
typedef enum { AI_CONNECTING, AI_WAIT_ACK, AI_LISTENING, AI_SPEAKING, AI_CUT } ai_phase_t;
typedef enum {
    AI_SEND, AI_ACCEPT, AI_CAPTION, AI_INTERRUPT, AI_BEGIN, AI_END_ROUND, AI_RELEASE
} ai_event_t;

static inline ai_phase_t ai_next(ai_phase_t phase, ai_event_t event)
{
    static const ai_phase_t next[][AI_RELEASE + 1] = {
        /* SEND, ACCEPT, CAPTION, INTERRUPT, BEGIN, END_ROUND, RELEASE */
        [AI_CONNECTING] = {AI_WAIT_ACK, AI_CONNECTING, AI_CONNECTING, AI_CONNECTING,
                           AI_CONNECTING, AI_CONNECTING, AI_CONNECTING},
        [AI_WAIT_ACK] = {AI_WAIT_ACK, AI_LISTENING, AI_WAIT_ACK, AI_WAIT_ACK,
                         AI_WAIT_ACK, AI_WAIT_ACK, AI_CONNECTING},
        [AI_LISTENING] = {AI_LISTENING, AI_LISTENING, AI_SPEAKING, AI_CUT,
                          AI_LISTENING, AI_LISTENING, AI_CONNECTING},
        [AI_SPEAKING] = {AI_SPEAKING, AI_SPEAKING, AI_SPEAKING, AI_CUT,
                         AI_SPEAKING, AI_LISTENING, AI_CONNECTING},
        [AI_CUT] = {AI_CUT, AI_CUT, AI_CUT, AI_CUT, AI_LISTENING, AI_CUT, AI_CONNECTING},
    };
    return next[phase][event];
}

static inline bool ai_timeout_due(ai_phase_t phase, ai_phase_t timer)
{
    return phase == timer && (timer == AI_CONNECTING || timer == AI_WAIT_ACK);
}

static inline bool ai_can_handoff(ai_phase_t phase, bool call_busy)
{
    return phase >= AI_LISTENING && !call_busy;
}

typedef enum { AI_FAIL_NONE, AI_FAIL_LOCAL, AI_FAIL_STOP_RTC } ai_failure_t;
typedef enum { AI_FREE, AI_REPLY, AI_DRAIN } ai_handoff_phase_t;
/* A job can be consumed before the posting thread re-enters the lock.
 * Only an outstanding result may advance from READY to QUEUED. */
typedef enum { AI_EMPTY, AI_INFLIGHT, AI_READY, AI_QUEUED } ai_delivery_t;

/* Worker exit may precede task_create return. STARTING then remains
 * set alone to exclude a second creator until the first returns. */
enum { AI_STARTING = 1, AI_RUNNING = 2 };
