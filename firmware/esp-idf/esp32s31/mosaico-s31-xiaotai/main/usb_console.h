// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/err.h"

/* Start once at app entry, before any checks or console users. */
xiaotai_err_t usb_console_start(void);
