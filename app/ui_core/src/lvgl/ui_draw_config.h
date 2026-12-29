// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/config.h"

/* Private to the LVGL renderer. Other backends have no draw scratch guard. */
#define XIAOTAI_UI_DRAW_GUARD XIAOTAI_CONFIG_BOOL(CONFIG_XIAOTAI_UI_DRAW_GUARD, 0)
