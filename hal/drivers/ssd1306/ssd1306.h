// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Solomon Systech SSD1306 (Rev. 1.1) portable I2C monochrome OLED driver.
 *
 * Ownership & concurrency contract:
 * - Private task-context API (never ISR); caller serializes multi-thread calls.
 * - Zero-initialize ssd1306_t once before first open.
 * - Borrowed bus ownership: open borrows an already-open xiaotai_i2c_t handle
 *   (<= 400 kHz, exclusive access to 7-bit address 0x3C or 0x3D) until
 *   ssd1306_close succeeds. The driver never opens or closes the I2C handle.
 * - Board/assembly owns power sequencing and hardware reset timing before open.
 * - transfer_ms applies per individual I2C transaction.
 * - Reentrant calls on an in-flight instance (e.g. from bus or flush callback)
 *   return XIAOTAI_ERR_BUSY without altering device state.
 * - Command-phase bus failures fence the instance to SSD1306_CLOSE_ONLY so a
 *   truncated multi-byte command cannot desynchronize subsequent writes; retry
 *   ssd1306_close (which sends a 2-NOP + Display OFF recovery sequence) until
 *   it succeeds before reusing the instance.
 * - GDDRAM data-phase bus failures (0x40 control byte) preserve SSD1306_ACTIVE
 *   so callers may immediately retry the refresh; partial RAM updates may be
 *   visible until the affected region is resent. */

enum {
    SSD1306_I2C_ADDR_PRIMARY = 0x3CU,   /* 7-bit address with SA0=0 (datasheet section 8.1.5.2) */
    SSD1306_I2C_ADDR_SECONDARY = 0x3DU, /* 7-bit address with SA0=1 (datasheet section 8.1.5.2) */
    SSD1306_MAX_I2C_HZ = 400000U,       /* Fast-mode I2C clock ceiling (Table 13-6) */
    SSD1306_WIDTH = 128U,               /* Fixed horizontal segment count (SEG0..SEG127) */
    SSD1306_HEIGHT_32 = 32U,            /* 4-page panel height (512-byte GDDRAM) */
    SSD1306_HEIGHT_64 = 64U,            /* 8-page panel height (1024-byte GDDRAM) */
    SSD1306_PAGE_ROWS = 8U,             /* Vertical pixels per page (bit 0 = topmost row) */
    SSD1306_MAX_PAGES = 8U,
    SSD1306_MAX_FRAME_BYTES = 1024U,
    SSD1306_DEFAULT_CONTRAST = 0x7FU    /* Datasheet Table 9-1 reset contrast */
};

typedef enum {
    SSD1306_CHARGE_PUMP_INTERNAL = 0, /* 0x8D 0x14 (internal DC-DC), pre-charge 0xF1 */
    SSD1306_CHARGE_PUMP_EXTERNAL = 1  /* 0x8D 0x10 (external VCC), pre-charge 0x22 */
} ssd1306_charge_pump_t;

typedef enum {
    SSD1306_COM_PINS_AUTO = 0,      /* 0x12 for 128x64, 0x02 for 128x32 */
    SSD1306_COM_PINS_SEQ = 1,       /* 0x02: sequential, no L/R remap */
    SSD1306_COM_PINS_ALT = 2,       /* 0x12: alternative, no L/R remap */
    SSD1306_COM_PINS_SEQ_REMAP = 3, /* 0x22: sequential, L/R remap enabled */
    SSD1306_COM_PINS_ALT_REMAP = 4  /* 0x32: alternative, L/R remap enabled */
} ssd1306_com_pins_t;

typedef enum {
    SSD1306_CLOSED = 0,
    SSD1306_ACTIVE = 1,
    SSD1306_SLEEP = 2,
    SSD1306_CLOSE_ONLY = 3,
    SSD1306_BUSY = 4
} ssd1306_state_t;

typedef struct {
    uint32_t address; /* 0 (default 0x3C), 0x3C, or 0x3D */
    uint32_t width;   /* Must be SSD1306_WIDTH (128) */
    uint32_t height;  /* Must be SSD1306_HEIGHT_64 (64) or SSD1306_HEIGHT_32 (32) */
    ssd1306_charge_pump_t charge_pump;
    ssd1306_com_pins_t com_pins;
    uint8_t contrast; /* 0..255 */
    bool mirror_x;    /* Segment remap: true -> 0xA1, false -> 0xA0 */
    bool mirror_y;    /* COM scan direction: true -> 0xC8, false -> 0xC0 */
    bool invert;      /* Display inversion: true -> 0xA7, false -> 0xA6 */
} ssd1306_config_t;

#define SSD1306_CONFIG_DEFAULT                                                      \
    { SSD1306_I2C_ADDR_PRIMARY, SSD1306_WIDTH, SSD1306_HEIGHT_64,                   \
      SSD1306_CHARGE_PUMP_INTERNAL, SSD1306_COM_PINS_AUTO,                          \
      SSD1306_DEFAULT_CONTRAST, false, false, false }

#define SSD1306_CONFIG_128X32_DEFAULT                                               \
    { SSD1306_I2C_ADDR_PRIMARY, SSD1306_WIDTH, SSD1306_HEIGHT_32,                   \
      SSD1306_CHARGE_PUMP_INTERNAL, SSD1306_COM_PINS_AUTO,                          \
      SSD1306_DEFAULT_CONTRAST, false, false, false }

typedef struct {
    ssd1306_state_t state;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint32_t address;
    uint32_t width;
    uint32_t height;
    uint8_t pages;
    uint8_t max_data;
} ssd1306_t;

typedef struct {
    const char *model;
    int (*open)(ssd1306_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const ssd1306_config_t *, uint32_t transfer_ms);
} ssd1306_driver_t;

/* Portable SSD1306 controller driver (Horizontal Addressing Mode, 128x64 and 128x32).
 * Open programs display registers, clears GDDRAM to black, and turns the panel on. */
extern const ssd1306_driver_t ssd1306_driver;

/* Producer callback for ssd1306_flush_window: writes `len` (1..width) contiguous
 * 1-bpp column bytes starting at (col, page) into `dst`. Return XIAOTAI_OK to
 * continue, or a non-zero error code to abort cleanly (propagated to caller). */
typedef int (*ssd1306_fill_fn_t)(void *ctx, uint32_t col, uint32_t page,
                                 uint8_t *dst, size_t len);

/* Active only. Writes a full 1-bpp page-major framebuffer (1024 bytes for 128x64,
 * 512 bytes for 128x32; bit 0 is the topmost row of each 8-pixel page). */
int ssd1306_write_frame(ssd1306_t *dev, const uint8_t *frame, size_t bytes, uint32_t transfer_ms);

/* Active only. Writes consecutive full-width 128-byte pages starting at first_page.
 * bytes must be a non-zero multiple of 128 fitting within the opened panel's pages. */
int ssd1306_write_pages(ssd1306_t *dev, uint32_t first_page, const uint8_t *data, size_t bytes,
                        uint32_t transfer_ms);

/* Active only. Writes a page-aligned rectangular window covering columns
 * [col, col + width - 1] and pages [page, page + page_count - 1].
 * data must hold tightly packed page-major bytes of length width * page_count. */
int ssd1306_write_window(ssd1306_t *dev, uint32_t col, uint32_t page,
                         uint32_t width, uint32_t page_count,
                         const uint8_t *data, size_t bytes, uint32_t transfer_ms);

/* Active only. Fills a page-aligned window with a constant 8-pixel vertical pattern
 * (e.g. 0x00 to clear, 0xFF to light all pixels) without requiring a framebuffer. */
int ssd1306_fill_window(ssd1306_t *dev, uint32_t col, uint32_t page,
                        uint32_t width, uint32_t page_count,
                        uint8_t pattern, uint32_t transfer_ms);

/* Active only. Streams a page-aligned window through caller callback `fill` in
 * chunks bounded by the I2C capability limit (no full framebuffer required).
 * ctx may be NULL. Callback errors stop streaming immediately and keep ACTIVE. */
int ssd1306_flush_window(ssd1306_t *dev, uint32_t col, uint32_t page,
                         uint32_t width, uint32_t page_count,
                         ssd1306_fill_fn_t fill, void *ctx, uint32_t transfer_ms);

/* Active only. Updates panel contrast (0..255). Bus errors fence to CLOSE_ONLY. */
int ssd1306_contrast(ssd1306_t *dev, uint8_t contrast, uint32_t transfer_ms);

/* Active only. Selects normal (false, 0xA6) or inverse (true, 0xA7) display. */
int ssd1306_invert(ssd1306_t *dev, bool invert, uint32_t transfer_ms);

/* Active only. Updates horizontal segment remap (0xA0/0xA1, applies to subsequent
 * GDDRAM writes) and vertical COM scan direction (0xC0/0xC8, immediate). */
int ssd1306_mirror(ssd1306_t *dev, bool mirror_x, bool mirror_y, uint32_t transfer_ms);

/* Active or sleep. Turns panel on (0xAF) or off/sleep (0xAE); idempotent in target
 * state. Bus errors fence to CLOSE_ONLY. */
int ssd1306_power(ssd1306_t *dev, bool on, uint32_t transfer_ms);

/* Turns the panel off if active/fenced and detaches the borrowed bus without
 * closing it. Idempotent once closed. Retry on error until XIAOTAI_OK. */
int ssd1306_close(ssd1306_t *dev, uint32_t transfer_ms);

#ifdef __cplusplus
}
#endif
