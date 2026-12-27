// SPDX-License-Identifier: MIT
#pragma once
/* The isolated replays link a single worker without live_business.c or the
 * snapshot builder. Supply the same storage lifetime and local setters. */
#include "view_model.h"

static live_view_model_t s_view;
const live_view_model_t *live_view_locked(void) { return &s_view; }
const xiaotai_ui_snapshot_t *live_snap_locked(void) { return &s_view.snap; }

#include "view_model_local.inc"
