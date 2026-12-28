// SPDX-License-Identifier: MIT
#pragma once
#include "panel_state.h"
#include "companion_terminal.h"

int panel_peek(xiaotai_ui_snapshot_t *snapshot);
int panel_action(uint8_t action, uint64_t generation, uint16_t value);
int panel_sensors(const xiaotai_ui_snapshot_t *snapshot, const AppUiRead *read);
int panel_network(const xiaotai_ui_snapshot_t *snapshot, AppNetworkSnapshot *net);
