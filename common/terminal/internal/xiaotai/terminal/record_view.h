// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* A value snapshot, copied under the recorder lock. Only the worker
 * controls capture, local files and transfer. */
#define REC_VISIBLE_BARS 44U
#define REC_BARS (REC_VISIBLE_BARS + 4U) /* brief LCD playout history */
typedef enum {
    REC_IDLE, REC_PREPARE, REC_CAPTURING, REC_SAVING, REC_CONNECT,
    REC_SENDING, REC_ACCEPTED, REC_PENDING, REC_FAILED, REC_REMOVING, REC_PAUSED,
    REC_SAVE_FAILED, REC_DAMAGED
} rec_state_t;

typedef struct {
    rec_state_t state;
    uint32_t seconds, kept_seconds, wave_tick; /* seconds are playable audio */
    uint32_t elapsed_ms; /* time with microphone open, excluding pauses */
    uint8_t percent, wave[REC_BARS];
    bool retry, rolled, confirm, lagging;
    const char *detail; /* constant UI string, never server content */
} rec_view_t;

typedef enum {
    REC_SEND, REC_BACK, REC_DISCARD, REC_DISCARD_YES, REC_DISCARD_NO,
    REC_PAUSE, REC_RESUME, REC_FINISH
} rec_action_t;
