/* SPDX-License-Identifier: MIT */
#ifndef TIRTC_RECORDER_H
#define TIRTC_RECORDER_H
#include <stdbool.h>
#include <stdint.h>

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

/* All actions return promptly. Only the recorder workers own audio and files. */
const char *rec_open(void);
void rec_hold(void);
typedef enum {
    REC_SEND, REC_BACK, REC_DISCARD, REC_DISCARD_YES, REC_DISCARD_NO,
    REC_PAUSE, REC_RESUME, REC_FINISH
} rec_action_t;
void rec_choose(rec_action_t action);
void rec_leave(void);
void rec_view(rec_view_t *out);
/* False keeps navigation pending until the recorder releases the audio path. */
bool rec_page_lost(void);
void rec_ui_render(void);
void rec_ui_update(uint32_t now);
#endif
