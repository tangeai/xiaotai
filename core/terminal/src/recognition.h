// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/listener.h"
#include "xiaotai/monitor_view.h"
void recognition_init(void);
void recognition_wipe(void);
void recognition_reset(void);
bool recognition_pending(void);
void recognition_command(const AppUiRequest *q);
void recognition_refresh(void);
void recognition_tick(uint32_t active,const xt_listener_status_t *s);
const AppRecognitionSnapshot *recognition_view(void);
