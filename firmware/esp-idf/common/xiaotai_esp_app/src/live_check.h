// SPDX-License-Identifier: MIT
#pragma once
/* The live check (live_check.c): online with the service for real, only on a
 * device that stores its own environment; afterwards the device stays online
 * (resident). */
#include <stdbool.h>
#include <stdint.h>

#include "xiaotai/framework.h"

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

/* [any] True when id is a device (never a WeChat user) in the contact book
 * the check read: the only peers AT+CALL DIAL calls. */
bool live_contact_is_device(const char *id);

/* [glue] The module that hands the command topic's call signals to the call
 * service (live_ai.h); before the framework starts. */
const xiaotai_module_t *live_module(void);
