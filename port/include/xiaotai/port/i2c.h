// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_I2C_API_VERSION_MAJOR 1U
#define XIAOTAI_I2C_API_VERSION_MINOR 1U
#define XIAOTAI_I2C_API_VERSION_PATCH 0U

typedef struct xiaotai_i2c xiaotai_i2c_t;

/* [task, never ISR] open uses the assembled route. Each open gets its own
 * speed ceiling. Zero Hz is INVALID_ARG, unsupported rates NOT_SUPPORTED.
 * transfer: unshifted 7-bit 0x08..0x77. Write, read or write/repeated START/
 * read, then STOP. Invalid address or missing required pointer: INVALID_ARG.
 * Empty phases may use NULL. Total bytes outside 1..cap.limit: INVALID_SIZE.
 * Slave NACK: INVALID_RESPONSE. Buffers borrowed only until return.
 * Timeouts include serialization and I/O: 0 polls, UINT32_MAX waits forever.
 * Only successful close consumes a handle. See chip-interface.md. */
typedef struct {
    xiaotai_err_t (*open)(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out);
    xiaotai_err_t (*transfer)(xiaotai_i2c_t *, uint32_t address,
                              const uint8_t *tx, uint32_t tx_bytes,
                              uint8_t *rx, uint32_t rx_bytes, uint32_t timeout_ms);
    xiaotai_err_t (*close)(xiaotai_i2c_t *);
} xiaotai_i2c_ops_t;

/* Optional v1.1. Require major 1, minor >= 1, SHARED, positive limit, full
 * ops_size and all eight callbacks. A base-only provider keeps features=0. */
#define XIAOTAI_I2C_SHARED 1U
#define XIAOTAI_I2C_MIN_HZ 10000U
#define XIAOTAI_I2C_MAX_HZ 1000000U

/* Reject struct_size < 24 with INVALID_SIZE. Copy only the 24-byte prefix.
 * Controller and distinct native pins start at 0.
 * pullup: 0 off, 1 on. On either open, share matching controller/pins/pullup
 * with independent Hz ceilings in [MIN_HZ, MAX_HZ]. Route or pin conflicts
 * with any peripheral return BUSY. No open modifies *out on failure. */
typedef struct {
    uint32_t struct_size, controller, sda, scl, hz, pullup;
} xiaotai_i2c_config_t;

/* [task, never ISR, non-recursive] Serialize operations per physical bus.
 * Buses progress independently. Same-chip peripherals pin the private controller
 * entry by logical ID and take the same lock. No native handle crosses layers.
 * Only base.transfer and base.close accept device handles (otherwise
 * INVALID_STATE). A missing required pointer returns INVALID_ARG.
 *
 * Serialize close against use of the same handle. XIAOTAI_ERR_BUSY is only
 * allowed before an attempt starts teardown and preserves the entry state.
 * A usable handle stays usable. Once teardown starts,
 * map hardware busy to XIAOTAI_FAIL and never return BUSY for a failed step.
 * On failure retain the handle and outstanding resources for close retry only.
 * A later lock conflict (BUSY) cannot restore usability. All other operations
 * on that handle return INVALID_STATE. Skip completed steps on retry.
 * Failed last close blocks new opens and borrows with BUSY until closed. */
typedef struct {
    xiaotai_i2c_ops_t base;
    xiaotai_err_t (*open_config)(const xiaotai_i2c_config_t *, xiaotai_i2c_t **out);
    /* Probe at or below the bus handle's Hz ceiling. If impossible return
     * XIAOTAI_ERR_NOT_SUPPORTED without clocking. Address + write direction
     * only. NACK: NOT_FOUND. Do not evict or reset other devices.
     * TIMEOUT and hardware failure never imply absence. */
    xiaotai_err_t (*probe)(xiaotai_i2c_t *bus, uint32_t address, uint32_t timeout_ms);
    /* Pin a device on bus until base.close(device). Zero inherits bus Hz,
     * otherwise replace the ceiling. Transfer only to the bound address.
     * Close duplicate opens separately. Parent close returns BUSY while
     * children live. */
    xiaotai_err_t (*open_device)(xiaotai_i2c_t *bus, uint32_t address, uint32_t hz,
                                 xiaotai_i2c_t **out);
    /* Drain idle and deferred private devices keyed by address and speed.
     * Retain failures for retry. Never consume caller-owned handles.
     * A transfer error takes precedence over a simultaneous cleanup error. */
    xiaotai_err_t (*release_cached)(xiaotai_i2c_t *bus);
    /* While stuck, before final teardown, only recover and close are allowed.
     * Both bus opens, open_device, release_cached, probe and all transfers
     * return INVALID_STATE.
     * Recheck under the bus lock: healthy (including already recovered) returns
     * XIAOTAI_OK without reset. Preserve live references and never replay writes.
     * Failed recovery keeps the bus isolated. Arbitration loss or hardware
     * failure: XIAOTAI_FAIL. Resource allocation failure: NO_MEM. */
    xiaotai_err_t (*recover)(xiaotai_i2c_t *bus, uint32_t timeout_ms);
} xiaotai_i2c_shared_ops_t;

#ifdef __cplusplus
}
#endif
