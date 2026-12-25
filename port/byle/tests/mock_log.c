// SPDX-License-Identifier: MIT
#include "mock_log.h"

_Thread_local int OSRunning, mock_isr, mock_masked, irq_lock_cnt[2], cpu_lock_cnt[2];
_Thread_local int mock_format_failure;
int mock_threshold;
