// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/mqtt.h"

/* 1.1.0 returns -2 before make_publish only in the limited outbox
 * branches. Never infer rejection from other errors or from disconnect. */
static inline xiaotai_err_t mqtt_publish_result(int native_id, int qos, bool proven_capacity_path, int *id)
{
    *id = 0;
    if (native_id == -2 && proven_capacity_path) return XIAOTAI_ERR_NO_MEM;
    if (native_id < 0 || (qos && !native_id)) return XIAOTAI_FAIL;
    if (qos) *id = native_id;
    return XIAOTAI_OK;
}
