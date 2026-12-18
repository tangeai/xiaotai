// SPDX-License-Identifier: MIT
#pragma once
/* The live check (live_check.c): online with the service for real, only on a
 * device that stores its own environment. */

/* After the HTTP check, with the link up and the fingerprint of this device.
 * Prints its steps; returns the number of failed steps (0 when it is off). */
unsigned live_check(const char *fingerprint);
