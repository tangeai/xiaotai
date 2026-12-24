// SPDX-License-Identifier: MIT
#pragma once
#include "capture.h"
void xt_wake_configure(unsigned level,xt_wake_status_t *view);
void xt_wake_feed(const SensePcmFrame *frame,xt_wake_status_t *view);
void xt_wake_suspend(void);
