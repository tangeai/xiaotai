// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

typedef enum { VIEW_OPEN, VIEW_CLOSING, VIEW_DRAINING } view_close_t;
typedef enum { VIEW_FOREGROUND, VIEW_STANDBY } view_role_t;
typedef enum { VIEW_IO_IDLE, VIEW_SUBSCRIBE, VIEW_UNSUBSCRIBE } view_io_t;
typedef enum { VIEW_EMPTY, VIEW_RESULT, VIEW_REVERTED } view_result_t;

/* Audio intent survives asynchronous subscription and teardown.
 * Capability can change without changing the current session. */
enum { VIEW_DISABLED = 1, VIEW_PLAYBACK = 2, VIEW_SUBSCRIBED = 4 };
enum { VIEW_BACKOFF = 1, VIEW_RECONCILE = 2 };

static inline view_close_t view_close(view_close_t phase)
{
    return phase == VIEW_DRAINING ? phase : VIEW_CLOSING;
}

static inline bool view_can_promote(view_close_t phase, view_role_t role)
{
    return phase == VIEW_OPEN && role == VIEW_STANDBY;
}

static inline bool view_talkback(unsigned audio)
{
    return (audio & (VIEW_PLAYBACK | VIEW_SUBSCRIBED)) == (VIEW_PLAYBACK | VIEW_SUBSCRIBED);
}
