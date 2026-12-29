// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

typedef enum { VIEW_OPEN, VIEW_CLOSING, VIEW_DRAINING } view_close_t;
typedef enum { VIEW_FOREGROUND, VIEW_STANDBY, VIEW_CONTROL_CONNECTED } view_role_t;
typedef enum { VIEW_IO_IDLE, VIEW_SUBSCRIBE, VIEW_UNSUBSCRIBE } view_io_t;
typedef enum { VIEW_EMPTY, VIEW_RESULT, VIEW_REVERTED } view_result_t;

/* Only a playback session can subscribe. Capability changes apply
 * at the next start, independently of the current subscription. */
typedef enum { VIEW_SILENT, VIEW_PLAYBACK, VIEW_SUBSCRIBED } view_audio_t;

static inline view_close_t view_close(view_close_t phase)
{
    return phase == VIEW_DRAINING ? phase : VIEW_CLOSING;
}

/* Both passive roles hold only the link. An established control connection
 * must not be promoted to a media session. */
static inline bool view_is_standby(view_role_t role)
{
    return role == VIEW_STANDBY || role == VIEW_CONTROL_CONNECTED;
}

static inline bool view_can_promote(view_close_t phase, view_role_t role)
{
    return phase == VIEW_OPEN && role == VIEW_STANDBY;
}

static inline bool view_talkback(view_audio_t audio)
{
    return audio == VIEW_SUBSCRIBED;
}
