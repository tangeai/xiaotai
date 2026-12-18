// SPDX-License-Identifier: MIT
#pragma once
/* Live 3.0 status on the board's screen: the desk's status snapshot (L2,
 * xiaotai/desk_status.h) drawn by the status panel (L1,
 * xiaotai/status_panel.h) through display 0's present() (L4). One task polls
 * the main key every XIAOTAI_INPUT_POLL_MS and the touch every third poll,
 * reports presses and touches as desk events, and redraws when the snapshot
 * changed. On a resident device the title carries a button for the AI
 * conversation, and the main key starts or ends it too. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

typedef struct {
    uint32_t draws, bands, draw_errors;
    uint32_t slow_draws;          /* took longer than STATUS_SCREEN_SLOW_MS */
    uint32_t max_draw_ms;
    uint32_t network_redraws;     /* draws that changed the Wi-Fi line */
    uint32_t drawn_revision;
    uint32_t key_polls, key_presses, touch_polls, touch_errors, touches;
    uint32_t report_errors;       /* desk events that could not be queued */
} status_screen_stats_t;

#define STATUS_SCREEN_SLOW_MS 200U
/* Rows of the strip the panel fills and presents at a time (internal DMA memory). */
#define STATUS_SCREEN_STRIP_ROWS 24U

/* Before xiaotai_framework_start(): hooks the redraw to the snapshot. */
xiaotai_err_t status_screen_prepare(void);

/* After the start and after the checks opened the display and the key: takes
 * the screen over (the first draw paints all of it) and starts the task. */
xiaotai_err_t status_screen_start(void);

void status_screen_stats(status_screen_stats_t *out);

/* The main key's action on a resident device (live_check.h): answers a
 * ringing call; in an AI conversation it says "done" (submit_speech, the agent
 * answers now); otherwise starts the AI conversation (live_ai.h).
 * XIAOTAI_ERR_NOT_SUPPORTED when not resident. The polled key and AT+KEY both
 * come here. */
xiaotai_err_t status_screen_key(void);
/* A touch at (x, y) in the screen's frame: *hit when it lies on the title's
 * button ("AI TALK" / "HANG UP", shown on a resident device), which then
 * starts or ends the AI conversation. The polled touch and AT+TOUCH both come
 * here. */
xiaotai_err_t status_screen_touch(uint16_t x, uint16_t y, bool *hit);

/* On a resident device, after the checks: the screen becomes the touch UI
 * (xiaotai/touch_ui.h): an AI page (start, done, end), a calls page (device
 * contacts only, voice or video, hang up), a room page (join, talk, leave)
 * and an incoming call overlay (answer ends the running session first, reject
 * leaves the page as it was). Touches and AT+TOUCH go to it from then on. */
xiaotai_err_t status_screen_ui_start(void);
/* [any] The touch UI's draws, slowest draw, touches that meant an action and
 * touches that hit nothing. */
void status_screen_ui_stats(uint32_t *draws, uint32_t *max_ms, uint32_t *actions, uint32_t *misses);
/* Characters the touch UI drew from its Chinese glyphs and as '?' for want of
 * one, over all draws and on the screen shown now; whether the build has the
 * glyphs. */
void status_screen_ui_text(uint32_t *cjk, uint32_t *missing, uint32_t *cjk_shown, uint32_t *missing_shown,
                           bool *glyphs);
/* Screen row y of the touch UI as shown, one character a pixel ('#' light,
 * '.' dark) into out (more than the screen's width): a read-only look at the
 * frame. False outside the UI or for a row off the screen. */
bool status_screen_ui_shot_row(uint16_t y, char *out, size_t size);

/* The setup pages of a blank board on the touch UI, in place of its pages:
 * connect to Wi-Fi (the setup access point's name, large, and the setup
 * page's address), then bind (the binding code, large, and the wait). While
 * the network engine's portal is open the Wi-Fi page shows by itself, from
 * its own status. drill marks a page shown by AT+SETUP on a set-up device:
 * nothing is opened, sent or stored, and an "end drill" button leaves it. */
typedef enum { STATUS_SETUP_OFF = 0, STATUS_SETUP_WIFI, STATUS_SETUP_BIND } status_setup_page_t;
typedef enum { STATUS_BIND_WAITING = 0, STATUS_BIND_DONE, STATUS_BIND_FAILED } status_bind_state_t;
typedef struct {
    uint8_t page; /* status_setup_page_t */
    bool drill;
    char ap_ssid[33];
    char url[48];
    char code[17];
    uint8_t bind; /* status_bind_state_t */
} status_setup_t;
/* [any] Shows (or, page OFF, leaves) a setup page; XIAOTAI_ERR_INVALID_STATE
 * before the touch UI runs. */
xiaotai_err_t status_screen_setup(const status_setup_t *setup);
/* [any] The page shown now (STATUS_SETUP_OFF for the device's own pages). */
status_setup_page_t status_screen_setup_page(void);
