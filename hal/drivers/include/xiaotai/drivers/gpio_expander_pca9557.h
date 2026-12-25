// SPDX-License-Identifier: MIT
#pragma once
/* PCA9557 I/O expander on the shared I2C bus, as the owner of the board's
 * slow switches: a panel's chip select, an amplifier enable, a supply enable.
 * One owner per chip: nothing else may write its registers. Plain C, no
 * platform types. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_gpio_expander_pca9557 xiaotai_gpio_expander_pca9557_t;

typedef struct {
    xiaotai_i2c_bus_t *bus;   /* borrowed for the whole run; at most 400 kHz */
    uint8_t address;          /* 7-bit, 0x18..0x1F */
    uint8_t outputs;          /* bit n: line n is an output; the others stay inputs */
    uint8_t levels;           /* first level of each output, a subset of outputs */
} xiaotai_gpio_expander_pca9557_config_t;

/* [board] Sets the levels before the directions, so no output passes through
 * the wrong level when it starts to drive. Line 0 is an open drain: high only
 * releases it, the board needs a pull-up there. The configuration is copied;
 * *out lives for the whole run and is written on success only. INVALID_ARG
 * for a missing bus, an address or speed out of range, no outputs, or levels
 * outside outputs; NO_MEM when the expanders the platform keeps are in use;
 * otherwise the bus error, after which the call may be repeated. */
xiaotai_err_t xiaotai_gpio_expander_pca9557_open(const xiaotai_gpio_expander_pca9557_config_t *config,
                                                 xiaotai_gpio_expander_pca9557_t **out);

/* [any] Drives one output and leaves the others alone; calls from several
 * tasks take turns. Waits for the bus: not from a real-time task. INVALID_ARG
 * for a line that is not an output. After a bus error the level of this line
 * is unknown until a later write succeeds. */
xiaotai_err_t xiaotai_gpio_expander_pca9557_write(xiaotai_gpio_expander_pca9557_t *expander, uint8_t line,
                                                  bool high);

#ifdef __cplusplus
}
#endif
