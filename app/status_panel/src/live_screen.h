// SPDX-License-Identifier: MIT
#pragma once
/* Private T1 monochrome renderer and key dispatch. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../ui_core/transient_notice.h"
#include "xiaotai/framework.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_contract.h"

/* Direct C11 builds have no generated product manifest. */
#ifndef XIAOTAI_FEATURE_CALL
#define XIAOTAI_FEATURE_CALL 1
#endif
#ifndef XIAOTAI_FEATURE_WECHAT
#define XIAOTAI_FEATURE_WECHAT 1
#endif
#ifndef XIAOTAI_FEATURE_AI_TALK
#define XIAOTAI_FEATURE_AI_TALK 1
#endif
#ifndef XIAOTAI_FEATURE_ROOM
#define XIAOTAI_FEATURE_ROOM 1
#endif
#ifndef XIAOTAI_FEATURE_LIVE_VIEW
#define XIAOTAI_FEATURE_LIVE_VIEW 1
#endif
#ifndef XIAOTAI_FEATURE_VIDEO_CALL
#define XIAOTAI_FEATURE_VIDEO_CALL 1
#endif

#define PANEL_DEVICE_CALL (XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL)
#define PANEL_PHONE (PANEL_DEVICE_CALL || XIAOTAI_FEATURE_WECHAT)
#define PANEL_VIDEO (XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_LIVE_VIEW)

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_LIVE_SCREEN_LINES 6U
#define XIAOTAI_LIVE_SCREEN_TEXT_MAX 21U

typedef struct {
    uint16_t x, y, width, height;
} xiaotai_live_screen_area_t;

typedef xiaotai_err_t (*xiaotai_live_screen_present_fn)(const xiaotai_live_screen_area_t *area,
                                                        const uint16_t *pixels, void *ctx);

typedef struct {
    uint16_t width, height; /* 61..128 x 64 */
    uint16_t *strip;        /* width * strip_rows RGB565 pixels, caller-owned */
    uint16_t strip_rows;    /* >= 1 */
    bool swap_bytes;
    xiaotai_live_screen_present_fn present;
    void *ctx;
    bool dual_eyes;
} xiaotai_live_screen_config_t;

typedef struct {
    char text[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
} xiaotai_live_screen_line_t;

typedef struct {
    char title[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
    xiaotai_live_screen_line_t lines[XIAOTAI_LIVE_SCREEN_LINES];
    bool call_visible, ai_visible;
    bool remote_unbind, binding_code;
} xiaotai_live_screen_view_t;

typedef struct {
    xiaotai_live_screen_config_t config;
    bool drawn;
    bool in_progress;
    uint16_t resume_y;
    xiaotai_live_screen_view_t shown;
    xiaotai_live_screen_view_t pending_view;
    xiaotai_ui_snapshot_t last_snapshot;
#if XIAOTAI_FEATURE_AI_TALK
    ui_transient_notice_t ai_notice;
#endif
    uint32_t draws, presents, failures;
} xiaotai_live_screen_t;

xiaotai_err_t xiaotai_live_screen_init(xiaotai_live_screen_t *screen, const xiaotai_live_screen_config_t *config);
xiaotai_err_t xiaotai_live_screen_draw(xiaotai_live_screen_t *screen, bool *painted);
xiaotai_err_t xiaotai_live_screen_draw_snapshot(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                                                bool *painted);
xiaotai_err_t xiaotai_live_screen_key(xiaotai_live_screen_t *screen);
void xiaotai_live_screen_invalidate(xiaotai_live_screen_t *screen);

/* Runtime helpers consuming the display/input injected via xiaotai_live_ui_install(). */
xiaotai_err_t xiaotai_live_ui_bind_screen(xiaotai_live_screen_t *screen, uint16_t *strip);
xiaotai_err_t xiaotai_live_ui_poll_input(xiaotai_live_screen_t *screen, xiaotai_live_input_t *out_sample, bool *acted);
xiaotai_err_t xiaotai_live_ui_step(xiaotai_live_screen_t *screen, bool *painted, bool *acted);

#ifdef __cplusplus
}
#endif
