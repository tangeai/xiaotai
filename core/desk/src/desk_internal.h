// SPDX-License-Identifier: MIT
#pragma once
/* Between the desk module and its status snapshot (xiaotai/desk_status.h). */
#include "xiaotai/port/err.h"

/* [init] Resets the snapshot and subscribes its inputs; from the desk's init. */
xiaotai_err_t desk_status_init(void);
