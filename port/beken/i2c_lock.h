// SPDX-License-Identifier: MIT
#pragma once
/* Shared physical I2C controller mutex and hardware init reference counter.
 *
 * On BK7258 boards (lckfb-bk7258, mgkfb-bk7258), Armino DVP defaults to
 * controller id=2 (I2C_ID_2 / SIM_I2C1, GPIO42/43), which is physically shared
 * between FT6336 touch transactions (XIAOTAI_CHIP_I2C) and DVP camera SCCB
 * probing/configuration inside bk_camera_open() / bk_camera_close().
 *
 * Because Armino's bk_dvp.c internally calls bk_i2c_init() on open and
 * unconditionally calls bk_i2c_deinit() on close, both subsystems acquire the
 * same physical controller mutex through this module and track bus_refs vs
 * cam_refs separately so camera teardown immediately re-initializes the bus
 * whenever an I2C bus client (touch) is still open. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#define BK_I2C_SHARED_CONTROLLERS 4U
#define BK_I2C_SIM_CONTROLLER_DEFAULT 2U /* I2C_ID_2 / SIM_I2C1 (GPIO42/43) */

xiaotai_err_t bk_i2c_shared_lock(uint32_t controller, uint32_t timeout_ms);
void bk_i2c_shared_unlock(uint32_t controller);

/* Coordinate physical bk_i2c_init/deinit for XIAOTAI_CHIP_I2C bus clients
 * while holding bk_i2c_shared_lock(). */
xiaotai_err_t bk_i2c_shared_acquire_hw(uint32_t controller, uint32_t hz);
xiaotai_err_t bk_i2c_shared_release_hw(uint32_t controller);

/* Coordinate DVP camera SCCB ownership while holding bk_i2c_shared_lock().
 * - camera_acquired: called ONLY after bk_camera_open() succeeds (SDK called bk_i2c_init).
 * - camera_released: called ONLY after bk_camera_close() succeeds (SDK called bk_i2c_deinit);
 *   automatically restores bk_i2c_init() if any I2C bus client still holds bus_refs > 0.
 * - restore_hw: called after a failed bk_camera_open() if bus_refs > 0, in case SDK tore down I2C. */
xiaotai_err_t bk_i2c_shared_camera_acquired(uint32_t controller);
xiaotai_err_t bk_i2c_shared_camera_released(uint32_t controller);
xiaotai_err_t bk_i2c_shared_restore_hw(uint32_t controller);

/* Diagnostic / test inspection helpers. */
uint32_t bk_i2c_shared_hw_refs(uint32_t controller);
#ifdef XIAOTAI_BEKEN_HOST_TEST
void bk_i2c_shared_test_reset(void);
#endif
