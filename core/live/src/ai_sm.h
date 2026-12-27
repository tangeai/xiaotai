// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

/* Owner protocol gate. The session snapshot distinguishes idle from connecting.
 * A cut rejects trailing captions until BEGIN, even across ROUND_END. */
typedef enum { AI_CONNECTING, AI_WAIT_ACK, AI_LISTENING, AI_SPEAKING, AI_CUT, AI_PHASE_COUNT } ai_phase_t;
typedef enum {
    AI_SEND, AI_ACCEPT, AI_CAPTION, AI_INTERRUPT, AI_BEGIN, AI_END_ROUND, AI_RELEASE,
    AI_LOCAL_START, AI_LOCAL_FINISH, AI_EVENT_COUNT
} ai_event_t;

/* Unlisted edges reject stale input. Repeated captions and cuts are legal. */
static inline bool ai_step(ai_phase_t *phase, ai_event_t event)
{
    static const unsigned char next[AI_PHASE_COUNT][AI_EVENT_COUNT] = {
        [AI_CONNECTING] = {[AI_SEND] = AI_WAIT_ACK + 1, [AI_LOCAL_START] = AI_LISTENING + 1,
                           [AI_RELEASE] = AI_CONNECTING + 1},
        [AI_WAIT_ACK] = {[AI_ACCEPT] = AI_LISTENING + 1, [AI_RELEASE] = AI_CONNECTING + 1},
        [AI_LISTENING] = {[AI_CAPTION] = AI_SPEAKING + 1, [AI_INTERRUPT] = AI_CUT + 1,
                          [AI_BEGIN] = AI_LISTENING + 1, [AI_END_ROUND] = AI_LISTENING + 1,
                          [AI_RELEASE] = AI_CONNECTING + 1, [AI_LOCAL_FINISH] = AI_LISTENING + 1},
        [AI_SPEAKING] = {[AI_CAPTION] = AI_SPEAKING + 1, [AI_INTERRUPT] = AI_CUT + 1,
                         [AI_BEGIN] = AI_SPEAKING + 1, [AI_END_ROUND] = AI_LISTENING + 1,
                         [AI_RELEASE] = AI_CONNECTING + 1, [AI_LOCAL_FINISH] = AI_LISTENING + 1},
        [AI_CUT] = {[AI_INTERRUPT] = AI_CUT + 1, [AI_BEGIN] = AI_LISTENING + 1,
                    [AI_RELEASE] = AI_CONNECTING + 1, [AI_LOCAL_FINISH] = AI_LISTENING + 1},
    };
    if (!phase || (unsigned)*phase >= AI_PHASE_COUNT || (unsigned)event >= AI_EVENT_COUNT) return false;
    unsigned value = next[*phase][event];
    if (!value) return false;
    *phase = (ai_phase_t)(value - 1);
    return true;
}

static inline bool ai_handshake_complete(ai_phase_t phase)
{
    return phase == AI_LISTENING || phase == AI_SPEAKING || phase == AI_CUT;
}

static inline bool ai_timeout_due(ai_phase_t phase, ai_phase_t timer)
{
    return phase == timer && (timer == AI_CONNECTING || timer == AI_WAIT_ACK);
}

static inline bool ai_can_handoff(ai_phase_t phase, bool call_busy)
{
    return ai_handshake_complete(phase) && !call_busy;
}

typedef enum { AI_FAIL_NONE, AI_FAIL_LOCAL, AI_FAIL_STOP_RTC } ai_failure_t;
typedef enum { AI_FREE, AI_REPLY, AI_DRAIN } ai_handoff_phase_t;
/* A job can be consumed before the posting thread re-enters the lock.
 * Only an outstanding result may advance from READY to QUEUED. */
typedef enum { AI_EMPTY, AI_INFLIGHT, AI_READY, AI_QUEUED } ai_delivery_t;

static inline bool ai_result_pending(ai_delivery_t delivery)
{
    return delivery == AI_READY || delivery == AI_QUEUED;
}

/* A worker can exit before task_create returns. The creator still owns
 * admission until it observes that early exit or a creation failure. */
typedef enum { AI_STOPPED, AI_CREATING, AI_EXITED_EARLY, AI_RUNNING } ai_worker_t;

static inline bool worker_starting(ai_worker_t worker)
{
    return worker == AI_CREATING || worker == AI_EXITED_EARLY;
}

static inline bool worker_live(ai_worker_t worker)
{
    return worker == AI_CREATING || worker == AI_RUNNING;
}

static inline ai_worker_t worker_exit(ai_worker_t worker)
{
    return worker == AI_CREATING ? AI_EXITED_EARLY : AI_STOPPED;
}

static inline ai_worker_t worker_created(ai_worker_t worker)
{
    return worker == AI_CREATING ? AI_RUNNING : AI_STOPPED;
}
