// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/terminal/terminal_assembly.h"

typedef enum { XT_AUDIO, XT_VIDEO, XT_CAPTURE, XT_PATH_COUNT } xiaotai_terminal_path_t;

typedef struct {
    xiaotai_terminal_actor_t actor;
    uint32_t paths;
} xiaotai_terminal_state_t;

/* [startup] Exactly one launch per boot. */
xiaotai_err_t xiaotai_terminal_launch(void);
/* [owner] Immutable copy. A capture page remains active while audio is paused. */
xiaotai_terminal_state_t xiaotai_terminal_state(void);

/* [worker] Call only on session boundaries, outside driver locks and critical
 * sections. Never from a transport callback, the UI owner, ISR or frame path.
 * Returns a nonzero ticket, or zero on conflict, timeout or unsupported use. */
uint32_t xiaotai_terminal_open(xiaotai_terminal_path_t path, xiaotai_terminal_actor_t actor);
/* [worker] After actual stop, including deferred driver cleanup. Never waits
 * for an owner acknowledgment. A stale ticket cannot close a new generation. */
bool xiaotai_terminal_close(xiaotai_terminal_path_t path, uint32_t ticket);
