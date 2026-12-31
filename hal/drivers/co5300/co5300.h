// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/spi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Chipone CO5300 AMOLED display controller over QSPI/SPI command framing.
 *
 * Ownership & concurrency contract:
 * - Private task-context API (never ISR); caller serializes multi-thread calls.
 * - Zero-initialize co5300_t once before first open.
 * - Borrowed bus & GPIO ownership: open borrows an already-open xiaotai_spi_t
 *   handle (mode 0, MSB-first, native active-low CS) and an optional already-open
 *   active-low RESX xiaotai_gpio_t output handle until co5300_close. The driver
 *   never opens, owns, or closes the external SPI bus or reset GPIO handle.
 * - Board/assembly supplies stable power rails before open; when cfg->reset is
 *   NULL the driver issues MIPI-DCS SWRESET (0x01) instead of a RESX pulse.
 * - cfg->init_cmds (if supplied) is borrowed only for the duration of open.
 * - QSPI framed wire protocol (no D/C pin): every command and RAM write uses the
 *   4-byte header { 0x02, 0x00, cmd, 0x00 } followed by parameter/pixel bytes
 *   under one CS assertion; multi-chunk pixel writes continue with RAMWRC (0x3C).
 * - Even-pixel window constraint: width, height, col_offset, row_offset, and
 *   every co5300_write (x, y, w, h) must be even.
 * - Timeout budget (timeout_ms) covers the full operation including hardware
 *   waits: 0 polls without blocking (any call requiring a wait returns
 *   XIAOTAI_ERR_TIMEOUT with zero delay), XIAOTAI_WAIT_FOREVER waits without
 *   limit. On runtime I/O error the driver latches CO5300_FAULT until close.
 * - High-speed 4-lane QSPI DMA scanout belongs to the L7 SPI panel port;
 *   co5300_write provides a synchronous RGB565 (big-endian) diagnostic path. */

enum {
    CO5300_QSPI_OPCODE_WRITE_CMD = 0x02U,
    CO5300_QSPI_HEADER_BYTES = 4U,
    CO5300_MIN_SPI_LIMIT = 8U,   /* 4-byte QSPI header + 4-byte CASET/RASET payload */
    CO5300_MAX_COORD = 65536U,   /* 16-bit MIPI-DCS CASET/RASET address space */
    CO5300_MAX_INIT_CMDS = 65535U,
    CO5300_MAX_BRIGHTNESS_PERCENT = 100U,
    CO5300_PAGE_USER = 0x00U,    /* Command page 0 (User Command Set / MIPI-DCS) */
    CO5300_RESET_HOLD_MS = 10U,
    CO5300_HW_RESET_SETTLE_MS = 150U,
    CO5300_SW_RESET_SETTLE_MS = 120U,
    CO5300_SLEEP_SETTLE_MS = 120U
};

typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint16_t delay_ms;
    const uint8_t *params;
} co5300_init_cmd_t;

typedef struct {
    xiaotai_gpio_t *reset;       /* Optional borrowed active-low RESX output (NULL = SWRESET) */
    uint32_t width;              /* Native visible width before rotation (even, 2..65536) */
    uint32_t height;             /* Native visible height before rotation (even, 2..65536) */
    uint32_t col_offset;         /* Calibrated column origin after rotation (even) */
    uint32_t row_offset;         /* Calibrated row origin after rotation (even) */
    uint32_t rotation;           /* Clockwise degrees: 0, 90, 180, or 270 (MADCTL.MV behavior varies by glass module; check module datasheet) */
    uint8_t brightness_percent;  /* Initial WRDISBV (0x51) brightness: 0..100% */
    bool bgr;                    /* MADCTL.BGR: false = RGB, true = BGR */
    bool invert;                 /* Color inversion: INVON (0x21) vs INVOFF (0x20) */
    bool mirror_x;               /* Toggle MADCTL.MX after rotation */
    bool mirror_y;               /* Toggle MADCTL.MY after rotation */
    bool tearing_effect;         /* true = TEON (0x35 mode 0x00), false = TEOFF (0x34) */
    bool start_blank;            /* true = leave DISPOFF after open until co5300_display(true) */
    const co5300_init_cmd_t *init_cmds; /* Optional vendor init table, borrowed during open only */
    size_t init_cmds_count;      /* Number of entries in init_cmds */
} co5300_config_t;

#define CO5300_CONFIG_INIT(w, h)                                                        \
    {                                                                                   \
        NULL, (w), (h), 0U, 0U, 0U, CO5300_MAX_BRIGHTNESS_PERCENT,                      \
        false, false, false, false, true, false, NULL, 0U                               \
    }

typedef enum {
    CO5300_CLOSED = 0,
    CO5300_ACTIVE = 1,
    CO5300_SLEEP = 2,
    CO5300_FAULT = 3,
    CO5300_BUSY = 4
} co5300_state_t;

typedef struct {
    co5300_state_t state;
    xiaotai_spi_t *bus;
    const xiaotai_spi_ops_t *spi;
    const xiaotai_gpio_ops_t *gpio;
    co5300_config_t cfg;
    uint32_t spi_limit;
    uint32_t pixel_chunk;
    uint8_t madctl;
    uint8_t brightness_percent;
    uint8_t page;
    bool display_on;
} co5300_t;

typedef struct {
    const char *model;
    int (*open)(co5300_t *dev, xiaotai_chip_query_t query, xiaotai_spi_t *bus,
                const co5300_config_t *cfg, uint32_t timeout_ms);
} co5300_driver_t;

extern const co5300_driver_t co5300_driver;

/* Returns logical visible dimensions after rotation (90/270 swaps width and height).
 * Valid in ACTIVE or SLEEP state. Error preserves *width and *height. */
int co5300_logical_size(const co5300_t *dev, uint32_t *width, uint32_t *height);

/* Controls display emission via DISPON (0x29) / DISPOFF (0x28) in ACTIVE state.
 * GRAM remains writable while blanked. Idempotent when state already matches. */
int co5300_display(co5300_t *dev, bool on, uint32_t timeout_ms);

/* Sets AMOLED brightness via WRDISBV (0x51), mapping percent 0..100 linearly to
 * 0x00..0xFF as ((percent * 255 + 50) / 100). Valid in ACTIVE state. */
int co5300_set_brightness(co5300_t *dev, uint8_t percent, uint32_t timeout_ms);

/* Controls color inversion via INVON (0x21) / INVOFF (0x20) in ACTIVE state. */
int co5300_invert(co5300_t *dev, bool invert, uint32_t timeout_ms);

/* Updates MADCTL (0x36) rotation (0/90/180/270), mirror flags, and even-aligned
 * calibrated offsets in ACTIVE state. Note: MADCTL.MV (90/270) behavior may vary
 * across CO5300 glass modules; verify against the target module datasheet.
 * Error leaves configuration latched in FAULT. */
int co5300_set_rotation(co5300_t *dev, uint32_t rotation, uint32_t col_offset,
                        uint32_t row_offset, bool mirror_x, bool mirror_y, uint32_t timeout_ms);

/* Selects CO5300 command page via SETCMD (0xFE) in ACTIVE state. Subsequent
 * standard DCS operations automatically restore CO5300_PAGE_USER (0x00). */
int co5300_select_page(co5300_t *dev, uint8_t page, uint32_t timeout_ms);

/* Standard MIPI-DCS sleep transition preserving panel configuration:
 * - awake=false: DISPOFF (0x28) + SLPIN (0x10) + 120 ms settle.
 * - awake=true:  Page 0 + SLPOUT (0x11) + 120 ms settle + register restore +
 *                DISPON (0x29) if display was on before sleep. */
int co5300_power(co5300_t *dev, bool awake, uint32_t timeout_ms);

/* Synchronous diagnostic window write in big-endian RGB565.
 * x, y, w, h must all be even, non-zero, and within logical bounds; bytes must
 * equal 2 * w * h. Multi-chunk writes use RAMWR (0x2C) then RAMWRC (0x3C). */
int co5300_write(co5300_t *dev, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const uint8_t *be565, size_t bytes, uint32_t timeout_ms);

/* Shuts down an active panel (DISPOFF + SLPIN + 120 ms) or recovers a faulted
 * panel via reset, then detaches borrowed bus/reset handles without closing them.
 * On real SPI ports, timeout_ms == 0 is a non-blocking poll attempt only; pass
 * > 120 ms for a complete active blank/sleep shutdown, and > 280 ms (HW RESX) or
 * > 240 ms (SWRESET) for fault recovery.
 * Idempotent when already CLOSED; returns any shutdown/timeout error. */
int co5300_close(co5300_t *dev, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
