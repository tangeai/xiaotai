// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/framework.h"

typedef enum {
    XT_IDLE, XT_AI, XT_WECHAT, XT_CALL, XT_LIVE, XT_ROOM, XT_RECORDER
} xiaotai_terminal_actor_t;

typedef enum { XT_AUDIO, XT_VIDEO, XT_CAPTURE, XT_PATH_COUNT } xiaotai_terminal_path_t;

typedef struct {
    xiaotai_terminal_actor_t actor;
    uint32_t paths;
} xiaotai_terminal_state_t;

/* Entry of the existing product workers. Called on the original startup task
 * only after the framework owner and the application registry are ready. */
void xiaotai_terminal_run_services(void);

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

/* Target assembly supplies the native video control operations. The business
 * task does not see camera handles, stream identifiers or frame buffers. */
typedef struct {
    xiaotai_terminal_actor_t (*next)(void *job);
    void (*process)(void *job, bool granted);
    void (*retire)(void *job);
} xt_video_ops_t;
void xiaotai_terminal_video_run(const xt_video_ops_t *ops, void *job);
bool xiaotai_terminal_capture_claim(bool (*reserve)(uint32_t));
void xiaotai_terminal_capture_return(uint32_t (*release)(void));
