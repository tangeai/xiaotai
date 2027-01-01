// SPDX-License-Identifier: MIT
#pragma once
#include "../../internal/ai_sm.h"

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
