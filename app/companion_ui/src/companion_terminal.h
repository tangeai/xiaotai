// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"
#include "xiaotai/ui_contract.h"

typedef struct {
    xiaotai_ui_surface_buffer_t buffer;
    uint64_t generation, sequence;
    bool viewing, visible;
} terminal_video_t;

int panel_video(const xiaotai_ui_snapshot_t *snapshot, terminal_video_t *frame);
unsigned panel_expression_id(void);
xiaotai_err_t panel_choices_init(void);
void panel_choices_start(void);
const char *panel_expression_key(unsigned id);
int panel_status(xiaotai_err_t err);

xiaotai_err_t terminal_prepare(xiaotai_application_t *app, const xiaotai_ui_surface_t *surface,
                               const xiaotai_live_display_t *input, bool video);
xiaotai_err_t terminal_start(void);
unsigned terminal_tick(void);
bool terminal_stop(void);
