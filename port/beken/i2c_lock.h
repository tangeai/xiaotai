// SPDX-License-Identifier: MIT
#pragma once
/* Shared physical I2C controller mutex and hardware init reference counter.
 *
 * On BK7258 boards (lckfb-bk7258, mgkfb-bk7258), GPIO42/43 (I2C controller 1 /
 * SIM_I2C1) is physically shared between FT6336 touch transactions (XIAOTAI_CHIP_I2C)
 * and DVP camera SCCB sensor probing/configuration inside bk_camera_open() /
 * bk_camera_close().
 *
 * Both subsystems MUST acquire the same physical controller mutex through this
 * module and coordinate bk_i2c_init/bk_i2c_deinit via the reference count so
 * camera startup never tears down or re-initializes an active touch bus. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#define BK_I2C_SHARED_CONTROLLERS 4U

xiaotai_err_t bk_i2c_shared_lock(uint32_t controller, uint32_t timeout_ms);
void bk_i2c_shared_unlock(uint32_t controller);

/* Coordinate physical bk_i2c_init/deinit while holding bk_i2c_shared_lock().
 * First acquirer initializes hardware; subsequent acquirers reuse the live
 * controller without resetting active transactions. Last releaser deinitializes. */
xiaotai_err_t bk_i2c_shared_acquire_hw(uint32_t controller, uint32_t hz);
xiaotai_err_t bk_i2c_shared_release_hw(uint32_t controller);

/* Diagnostic / test inspection helpers. */
uint32_t bk_i2c_shared_hw_refs(uint32_t controller);
#ifdef XIAOTAI_BEKEN_HOST_TEST
void bk_i2c_shared_test_reset(void);
#endif
