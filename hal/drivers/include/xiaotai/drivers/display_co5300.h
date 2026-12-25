// SPDX-License-Identifier: MIT
#pragma once
/* CO5300 AMOLED controller on a quad SPI bus, with an optional CST9217/CST9220
 * touch controller on an I2C bus, as one xiaotai_display_t (xiaotai/hal.h).
 * The panel has no backlight: set_backlight() is the controller's brightness
 * register (0 turns the picture off, then on again at the next non-zero
 * value). The controller's frame memory takes areas that start on an even
 * column and row and end on an odd one: the descriptor carries
 * XIAOTAI_DISPLAY_EVEN_AREAS and XIAOTAI_DISPLAY_EVEN_ROWS, and present()
 * refuses other areas. open() paints the whole frame black before it turns
 * the panel on, so no noise shows. RGB565 goes out high byte first: the
 * renderer swaps (XIAOTAI_DISPLAY_SWAP_BYTES). */
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One command of the panel's initialization sequence: command byte, its
 * parameters, then a pause. */
typedef struct {
    uint8_t command;
    const uint8_t *data;   /* static storage */
    uint8_t size;
    uint16_t delay_ms;
} xiaotai_display_co5300_command_t;

typedef struct {
    /* Panel */
    int spi_host;                      /* the platform's SPI host index */
    int sclk_pin, cs_pin;
    int data_pins[4];                  /* D0 (MOSI) .. D3 */
    int reset_pin;                     /* -1: none; active low */
    uint32_t hz;
    uint16_t width, height;            /* the panel's native frame */
    uint32_t transfer_pixels;          /* largest area sent at once (even rows); bigger ones are split by rows */
    /* The glass maker's sequence (static storage), run after the reset; NULL:
     * the controller driver's own. */
    const xiaotai_display_co5300_command_t *init;
    size_t init_count;
    /* Touch (default CST92xx report at register 0xD000); touch_bus NULL: no touch */
    xiaotai_i2c_bus_t *touch_bus;
    uint8_t touch_address;             /* 0 defaults to 0x5a for CST92xx only */
    uint32_t touch_hz;                 /* 0: the bus speed */
    bool touch_mirror_x, touch_mirror_y, touch_swap_xy;
    /* Future contract only. The current driver neither checks nor applies
     * these fields; direct C callers must leave all three zero.
     * Once supported, an odd gap, gap + width > 65536 or CST820 without
     * its bus and explicit address shall return XIAOTAI_ERR_INVALID_ARG.
     * switch_only shall suppress both brightness writes and DIMMABLE. */
    uint16_t gap_x;                    /* even column offset of visible glass */
    bool touch_cst820;                 /* requires touch_bus and explicit 0x15; report at 0x02 */
    bool switch_only;                  /* no brightness writes; zero off, nonzero on */
} xiaotai_display_co5300_config_t;

/* [board] Creates the part without touching the hardware; open() powers it.
 * The configuration is copied. *out lives for the whole run. */
xiaotai_err_t xiaotai_display_co5300_create(const xiaotai_display_co5300_config_t *config,
                                            const xiaotai_display_t **out);
/* [any] Diagnostics: open state, bus speed, transfers, touch reads. */
void xiaotai_display_co5300_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx);

#ifdef __cplusplus
}
#endif
