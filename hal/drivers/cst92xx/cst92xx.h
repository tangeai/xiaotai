// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Hynitron CST92xx (CST9217 / CST9220) portable I2C capacitive touch driver.
 *
 * Ownership & concurrency contract:
 * - Private task-context API (never ISR); caller serializes multi-thread calls.
 * - Zero-initialize cst92xx_t once before first open.
 * - Borrowed bus ownership: open borrows an already-open xiaotai_i2c_t handle
 *   (<= 400 kHz, exclusive access to 7-bit address 0x5A) until cst92xx_close.
 *   The driver never owns, opens, or closes the external I2C bus handle.
 * - Board/assembly owns power sequencing. If a reset callback is supplied,
 *   open and wake invoke it (including post-reset boot settling) before
 *   entering command mode; without a callback, the caller must finish hardware
 *   reset and settling beforehand.
 * - If delay_ms is supplied, open/wake/sleep wait CST92XX_MODE_SETTLE_MS after
 *   command-mode transitions (0xD101 / 0xD109).
 * - All transfer_ms timeouts apply per individual I2C transaction or reset call.
 * - On any error from read or get_info, the caller's output struct is preserved.
 * - Transport failures move the instance into CST92XX_RECOVERY; recover via
 *   cst92xx_wake (with reset) or cst92xx_close + reopen. Frame-format errors
 *   keep CST92XX_ACTIVE (!cst92xx_needs_recovery) so the next read may proceed.
 * - cst92xx_close only detaches the borrowed bus without I2C traffic. */

enum {
    CST92XX_I2C_ADDR = 0x5AU,       /* Fixed 7-bit slave address */
    CST92XX_MAX_I2C_HZ = 400000U,   /* Fast-mode I2C clock ceiling */
    CST92XX_MAX_POINTS = 2U,        /* Maximum simultaneous contacts */
    CST92XX_MAX_COORD = 4095U,      /* 12-bit coordinate ceiling */
    CST92XX_MAX_DIM = 4096U,        /* Maximum native panel width or height */
    CST92XX_CHIP_ID_9217 = 0x9217U, /* Hynitron CST9217 chip type */
    CST92XX_CHIP_ID_9220 = 0x9220U, /* Hynitron CST9220 chip type */
    CST92XX_MODE_SETTLE_MS = 10U    /* Settling time after 0xD101 / 0xD109 */
};

typedef struct {
    uint32_t address;   /* 0 (default 0x5A) or CST92XX_I2C_ADDR (0x5A) */
    uint32_t width;     /* Native X span before mirror/swap (1..4096; 0 adopts chip res_x) */
    uint32_t height;    /* Native Y span before mirror/swap (1..4096; 0 adopts chip res_y) */
    uint8_t max_points; /* 0 (default 2), 1 (single-point 7-byte read), or 2 (12-byte read) */
    bool mirror_x;      /* Mirror X inside native [0, width - 1] before optional swap_xy */
    bool mirror_y;      /* Mirror Y inside native [0, height - 1] before optional swap_xy */
    bool swap_xy;       /* Swap X and Y after optional mirroring */
    bool clamp_bounds;  /* true: clamp out-of-range coordinates; false: filter them out */
    int (*reset)(void *ctx, uint32_t ms);
    void (*delay_ms)(void *ctx, uint32_t ms);
    void *ctx;
} cst92xx_config_t;

#define CST92XX_CONFIG_DEFAULT \
    { CST92XX_I2C_ADDR, 0U, 0U, 0U, false, false, false, false, NULL, NULL, NULL }

typedef enum {
    CST92XX_CLOSED = 0,
    CST92XX_ACTIVE = 1,
    CST92XX_SLEEP = 2,
    CST92XX_RECOVERY = 3,
    CST92XX_BUSY = 4
} cst92xx_state_t;

typedef enum {
    CST92XX_EVENT_RELEASED = 0,
    CST92XX_EVENT_PRESSED = 6
} cst92xx_event_t;

typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t id;
    uint8_t pressure;
    cst92xx_event_t event;
} cst92xx_point_t;

typedef struct {
    bool ready;   /* false when idle (echoed 0xAB or empty buffer); true on valid 0xAB frame */
    bool cover;   /* true when palm/cover gesture bit is set (count == 0) */
    uint32_t count;
    cst92xx_point_t points[CST92XX_MAX_POINTS];
} cst92xx_frame_t;

typedef struct {
    uint16_t chip_id;    /* CST92XX_CHIP_ID_9217 or CST92XX_CHIP_ID_9220 */
    uint16_t project_id; /* Project ID from 0xD204[0..1] */
    uint32_t fw_version; /* Firmware version from 0xD208[0..3] */
    uint32_t checkcode;  /* Checkcode from 0xD1FC[0..3] (upper 16 bits 0xCACA) */
    uint16_t res_x;      /* Native X resolution from 0xD1F8[0..1] */
    uint16_t res_y;      /* Native Y resolution from 0xD1F8[2..3] */
    uint32_t width;      /* Active logical native width in [1, 4096] */
    uint32_t height;     /* Active logical native height in [1, 4096] */
} cst92xx_info_t;

typedef struct {
    cst92xx_state_t state;
    cst92xx_config_t cfg;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint32_t address;
    uint32_t max_points;
    uint32_t report_len;
    cst92xx_info_t info;
} cst92xx_t;

typedef struct {
    const char *model;
    int (*open)(cst92xx_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const cst92xx_config_t *, uint32_t transfer_ms);
} cst92xx_driver_t;

/* Model-registered driver descriptor covering Hynitron CST9217 and CST9220. */
extern const cst92xx_driver_t cst92xx_driver;

/* Reads one touch report from 0xD000 and sends the 0xAB sync ACK.
 * On bus failure enters CST92XX_RECOVERY; on malformed report stays ACTIVE. */
int cst92xx_read(cst92xx_t *dev, cst92xx_frame_t *out, uint32_t transfer_ms);

/* Copies cached identification and resolution metadata read at open/wake. */
int cst92xx_get_info(const cst92xx_t *dev, cst92xx_info_t *out);

/* Maps chip_id to "CST9217", "CST9220", or "UNKNOWN". */
const char *cst92xx_model_name(uint16_t chip_id);

/* Returns true iff dev requires cst92xx_wake or close+reopen after a bus error. */
bool cst92xx_needs_recovery(const cst92xx_t *dev);

/* Enters command mode (0xD101) and issues sleep command (0xD105).
 * Waking from deep sleep requires hardware reset via cfg.reset or caller. */
int cst92xx_sleep(cst92xx_t *dev, uint32_t transfer_ms);

/* Recovers from CST92XX_SLEEP or CST92XX_RECOVERY via reset + re-identification. */
int cst92xx_wake(cst92xx_t *dev, uint32_t transfer_ms);

/* Detaches borrowed bus without I2C traffic. Idempotent once closed. */
int cst92xx_close(cst92xx_t *dev);

#ifdef __cplusplus
}
#endif
