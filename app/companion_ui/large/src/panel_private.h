// SPDX-License-Identifier: MIT
#pragma once
#include "panel_state.h"

xiaotai_err_t panel_choices_init(void);
void panel_choices_start(void);
int panel_peek(xiaotai_ui_snapshot_t *snapshot);
int panel_action(uint8_t action, uint64_t generation, uint16_t value);
int panel_status(xiaotai_err_t err);
int panel_sensors(const xiaotai_ui_snapshot_t *snapshot, const AppUiRead *read);
int panel_video(const xiaotai_ui_snapshot_t *snapshot, AppUiVideo *frame);
int panel_network(const xiaotai_ui_snapshot_t *snapshot, AppNetworkSnapshot *net);

xiaotai_err_t xt_live_ui_begin(void);
unsigned xt_live_present(void);
bool xt_live_ui_exit_requested(void);
