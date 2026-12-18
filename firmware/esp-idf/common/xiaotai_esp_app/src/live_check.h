// SPDX-License-Identifier: MIT
#pragma once
/* The live check (live_check.c): online with the service for real, only on a
 * device that stores its own environment; afterwards the device stays online
 * (resident). */
#include <stdbool.h>
#include <stdint.h>

/* After the HTTP check, with the link up and the fingerprint of this device.
 * Prints its steps; returns the number of failed steps (0 when it is off). */
unsigned live_check(const char *fingerprint);

/* [any] True once the check left the device resident online. */
bool live_resident(void);

typedef struct {
    bool resident, online;
    uint32_t online_changes, offline_changes, heartbeats, errors;
} live_status_t;

/* [any] The resident presence's counters (all 0 when not resident). */
void live_status(live_status_t *out);
