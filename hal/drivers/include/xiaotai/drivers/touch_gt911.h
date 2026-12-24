// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_touch;

typedef struct {
    xiaotai_i2c_bus_t *bus;       /* borrowed shared bus, at its configured speed */
    uint8_t address;              /* primary 7-bit address: 0x5D or 0x14 */
    uint8_t alternate_address;    /* 0: none, otherwise the other address */
    bool pins_explicit;           /* false: both disconnected, ignore pin fields */
    int reset_pin, int_pin;       /* when explicit: -1 disconnected, 0 is a valid pin */
    bool use_interrupt;           /* false: poll; true requires a connected INT */

    /* Mirror native coordinates, then swap axes, then rotate clockwise.
     * The touch descriptor reports the resulting logical dimensions. */
    uint16_t native_width, native_height;
    bool mirror_x, mirror_y, swap_xy;
    uint16_t rotation;            /* 0, 90, 180 or 270 degrees */
} xiaotai_touch_gt911_config_t;

/* [board] Copy config without hardware I/O. The bus and returned touch device
 * live for the whole run. INVALID_ARG for invalid configuration (including
 * missing bus or zero dimensions), NOT_SUPPORTED for missing capabilities.
 * open() probes primary then alternate. */
xiaotai_err_t xiaotai_touch_gt911_create(const xiaotai_touch_gt911_config_t *config,
                                         const struct xiaotai_touch **out);

#ifdef __cplusplus
}
#endif
