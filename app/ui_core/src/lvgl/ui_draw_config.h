// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/config.h"

/* Renderer-private option from app/ui_core/Kconfig. Off by default. */
#define XIAOTAI_UI_DRAW_GUARD XIAOTAI_CONFIG_BOOL(CONFIG_XIAOTAI_UI_DRAW_GUARD, 0)
