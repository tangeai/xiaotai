/* SPDX-License-Identifier: MIT */
#ifndef DEVICE_VISION_ALARM_ACTION_H
#define DEVICE_VISION_ALARM_ACTION_H

#include "device_adapter.h"

/* Both checks are bounded and perform no networking. CLAIM consumes the
 * permission to attempt this incident. CONTINUE rechecks after handoff. */
enum { DEVICE_VISION_ALARM_CLAIM, DEVICE_VISION_ALARM_CONTINUE };
int device_product_vision_alarm_check(const DeviceProductAction *action, int phase);
/* Validate the same incident when a platform receipt or ringback arrives. */
int device_product_vision_alarm_ring_allowed(const char *target, const char *ticket);
/* Zero confirms the outbound request, not remote answer. */
void device_product_vision_alarm_result(const DeviceProductAction *action, int result);

#endif
