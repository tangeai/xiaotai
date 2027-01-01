// SPDX-License-Identifier: MIT
#pragma once
/* SSD1306 monochrome OLED (128x64 or 128x32) on the shared I2C bus
 * (i2c_bus.h), as one xiaotai_display_t (xiaotai/hal.h) for small T1 boards.
 *
 * The part takes RGB565 like the colour screens (desc.pixel RGB565, PARTIAL,
 * eight rows per transfer), so the renderers and the status panel need no
 * monochrome path: present() turns each pixel on when its luminance reaches
 * half scale, keeps the result in a width x height / 8 byte page buffer (1 KB
 * for 128x64, the only frame memory) and sends the pages the area touched.
 * No touch. The "backlight" is the panel itself: 0 turns the display off, any
 * other value turns it on with the contrast scaled to the percent.
 *
 * Every transfer goes through xiaotai_i2c_bus_write(): no platform types,
 * nothing else of the bus. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_display;

typedef struct {
    xiaotai_i2c_bus_t *bus;
    uint8_t address;          /* 7-bit; 0: 0x3c */
    uint16_t width, height;   /* 128 x 64 or 128 x 32 */
    /* Segment remap (columns right to left) and COM scan from the bottom: set
     * both for a module mounted the other way up. */
    bool mirror_x, mirror_y;
} xiaotai_display_ssd1306_config_t;

/* [board] Creates the part without touching the hardware; open() initializes
 * the controller with the display off. The configuration is copied. *out lives
 * for the whole run. One part per firmware. */
xiaotai_err_t xiaotai_display_ssd1306_create(const xiaotai_display_ssd1306_config_t *config,
                                             const struct xiaotai_display **out);
/* [any] Diagnostics: address, open state, presents, pages sent and errors. */
void xiaotai_display_ssd1306_report(const struct xiaotai_display *display,
                                    void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
