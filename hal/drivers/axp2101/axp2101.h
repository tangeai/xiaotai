// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private constructor. One stationary zeroed instance per physical PMIC,
// exclusive access, task context. Lend bus until close. Timeout per transfer.
// Only board assembly supplies policy. Zero denies control. Authorize only
// independently sequenced loads. Keep the same policy across retries.
enum { AXP_ALDO1, AXP_ALDO2, AXP_ALDO3, AXP_ALDO4, AXP_BLDO1, AXP_BLDO2, AXP_DLDO1, AXP_RAILS };
typedef struct {
    uint32_t min_mv, max_mv;
    bool may_disable;
} axp2101_limit_t;
typedef struct {
    axp2101_limit_t rails[AXP_RAILS];
    bool dldo1_ldo_confirmed;
    uint32_t max_charge_ma;
} axp2101_policy_t;
typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    axp2101_policy_t policy;
    uint8_t pending, before, after;
    bool shutdown;
} axp2101_t;
typedef struct {
    const char *model;
    int (*open)(axp2101_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const axp2101_policy_t *,
                uint32_t ms);
} axp2101_driver_t;
extern const axp2101_driver_t axp2101_driver;
extern const axp2101_policy_t axp2101_cores3_lite;
int axp2101_close(axp2101_t *);
// Disable requires mv=0. Enabled outputs cannot be retuned.
int axp2101_rail(axp2101_t *, uint32_t rail, uint32_t mv, bool enable, uint32_t ms);
int axp2101_charge_limit(axp2101_t *, uint32_t ma, uint32_t ms);
enum { AXP_VBUS_GOOD, AXP_PERCENT, AXP_VBAT_MV, AXP_CHARGE_PHASE };
int axp2101_read(axp2101_t *, uint32_t field, uint32_t *out, uint32_t ms);
// Terminal once the command is attempted, including lost ACK.
int axp2101_power_off(axp2101_t *, uint32_t ms);
