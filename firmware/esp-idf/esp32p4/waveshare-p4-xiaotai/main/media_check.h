// SPDX-License-Identifier: MIT
#pragma once
/* Board check of the call media (media_check.c). */

/* After the call check: the real microphone through a talking loopback call
 * over PCMA 8 kHz and back, nothing played. Prints its steps; returns the
 * number of failed steps. */
unsigned media_check(void);
