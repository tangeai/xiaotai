// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/framework.h"

/* A terminal has a home, a communications view and optionally a local capture
 * view. Only the owner calls present(). The renderer does not own a session. */
typedef enum {
    XT_IDLE, XT_AI, XT_WECHAT, XT_CALL, XT_LIVE, XT_ROOM, XT_RECORDER
} xiaotai_terminal_actor_t;

typedef struct {
    const xiaotai_application_t *const *apps;
    size_t count;
    void (*present)(xiaotai_terminal_actor_t actor);
} xiaotai_terminal_views_t;

extern const xiaotai_terminal_views_t xiaotai_terminal_views;

/* Entry of the existing product workers. Called on the original startup task
 * only after the framework owner and the application registry are ready. */
void xiaotai_terminal_run_services(void);
