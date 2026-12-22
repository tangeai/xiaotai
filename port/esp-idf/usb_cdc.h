// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/err.h"

/* Only called by console_io_open during single-reader startup, before logs. */
xiaotai_err_t usb_cdc_start(void);
void usb_cdc_download(void);
