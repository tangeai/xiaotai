// SPDX-License-Identifier: MIT
#pragma once
/* Layer-1 live status screen: renders purely from ui_contract.h read-only
 * snapshots through an RGB565 strip callback and maps inputs to ui_contract.h
 * actions. Depends ONLY on common/framework/include/xiaotai/ui_contract.h and
 * standard C headers. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_LIVE_SCREEN_TEXT_MAX 112U
#define XIAOTAI_LIVE_SCREEN_LABEL_MAX 24U
#define XIAOTAI_LIVE_SCREEN_LINES 6U
#define XIAOTAI_LIVE_SCREEN_BUTTONS 4U
#define XIAOTAI_LIVE_SCREEN_TABS 4U

typedef enum {
    XIAOTAI_LIVE_INK_PLAIN = 0,
    XIAOTAI_LIVE_INK_GOOD,
    XIAOTAI_LIVE_INK_BAD,
    XIAOTAI_LIVE_INK_QUIET
} xiaotai_live_screen_ink_t;

typedef struct {
    uint16_t x, y, width, height;
} xiaotai_live_screen_area_t;

typedef xiaotai_err_t (*xiaotai_live_screen_present_fn)(const xiaotai_live_screen_area_t *area,
                                                        const uint16_t *pixels, void *ctx);

typedef struct {
    uint16_t width, height; /* 128 x 64 text panel, or >= 240 x 160 */
    uint16_t *strip;        /* width * strip_rows RGB565 pixels, caller-owned */
    uint16_t strip_rows;    /* >= 1 */
    bool swap_bytes;
    xiaotai_live_screen_present_fn present;
    void *ctx;
    bool dual_eyes;
} xiaotai_live_screen_config_t;

typedef struct {
    char text[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
    uint8_t ink;
    bool big;
} xiaotai_live_screen_line_t;

typedef struct {
    char label[XIAOTAI_LIVE_SCREEN_LABEL_MAX];
    uint16_t action;
    bool primary;
    bool disabled;
} xiaotai_live_screen_button_t;

typedef struct {
    char title[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
    xiaotai_live_screen_line_t lines[XIAOTAI_LIVE_SCREEN_LINES];
    xiaotai_live_screen_button_t buttons[XIAOTAI_LIVE_SCREEN_BUTTONS];
    char tabs[XIAOTAI_LIVE_SCREEN_TABS][XIAOTAI_LIVE_SCREEN_LABEL_MAX];
    uint8_t tab;
    uint8_t device_dial; /* Exact audio/video intent of the displayed contact rows. */
    bool ota_entry;
    uint8_t ota_action;
    uint64_t ota_generation; /* travels with the strips, not the latest business snapshot */
    uint64_t room_generation;
    uint8_t eye;
    bool overlay;
    char overlay_text[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
    char overlay_yes[XIAOTAI_LIVE_SCREEN_LABEL_MAX]; /* empty once answered: overlay_no then hangs up */
    char overlay_no[XIAOTAI_LIVE_SCREEN_LABEL_MAX];
} xiaotai_live_screen_view_t;

typedef struct {
    xiaotai_live_screen_config_t config;
    uint8_t scale;
    uint16_t line_height;
    xiaotai_live_screen_area_t title_rect, lines_rect, row_rect, tabbar_rect, overlay_rect;
    uint8_t page;
    bool settings_touched, about;
    uint64_t ota_sent, ota_error_generation;
    xiaotai_err_t ota_error;
    uint16_t contacts_from;
    bool video_mode;
    bool dial_failed;
    uint16_t held_dial;
    bool room_mic_latched;
    bool room_mic_saw_ptt;
    uint64_t room_mic_latched_gen;
    uint32_t ai_ack_failures;
    bool drawn;
    bool dirty;
    bool in_progress;
    uint16_t resume_y;
    uint32_t pending_cjk, pending_missing;
    xiaotai_live_screen_view_t shown;
    xiaotai_live_screen_view_t pending_view;
    xiaotai_ui_snapshot_t last_snapshot;
    uint32_t draws, presents, failures;
    uint32_t cjk_drawn, missing_drawn;
    uint16_t cjk_shown, missing_shown;
    bool video_active;
    uint32_t video_last_seq;
    uint8_t video_last_rotation;
} xiaotai_live_screen_t;

xiaotai_err_t xiaotai_live_screen_init(xiaotai_live_screen_t *screen, const xiaotai_live_screen_config_t *config);
xiaotai_err_t xiaotai_live_screen_draw(xiaotai_live_screen_t *screen, bool *painted);
xiaotai_err_t xiaotai_live_screen_draw_snapshot(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                                                bool *painted);
xiaotai_err_t xiaotai_live_screen_touch(xiaotai_live_screen_t *screen, uint16_t x, uint16_t y, bool *hit);
xiaotai_err_t xiaotai_live_screen_key(xiaotai_live_screen_t *screen);
void xiaotai_live_screen_invalidate(xiaotai_live_screen_t *screen);
void xiaotai_live_screen_set_page(xiaotai_live_screen_t *screen, uint8_t page);
const xiaotai_live_screen_view_t *xiaotai_live_screen_view(const xiaotai_live_screen_t *screen);

/* Runtime helpers consuming the display/input injected via xiaotai_live_ui_install(). */
void xiaotai_live_ui_reset(void);
bool xiaotai_live_ui_installed(xiaotai_live_display_t *out);
bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *out);
xiaotai_err_t xiaotai_live_ui_bind_screen(xiaotai_live_screen_t *screen, uint16_t *strip);
xiaotai_err_t xiaotai_live_ui_poll_input(xiaotai_live_screen_t *screen, xiaotai_live_input_t *out_sample, bool *acted);
xiaotai_err_t xiaotai_live_ui_step(xiaotai_live_screen_t *screen, bool *painted, bool *acted);
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out);

#ifdef __cplusplus
}
#endif
