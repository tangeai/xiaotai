// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

/* BR28 startup only. One caller after SDK timer setup, before timed work.
 * Failure leaves the sampling timer unregistered. The caller may retry. */
bool byle_time_init(void);
