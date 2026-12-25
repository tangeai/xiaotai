// SPDX-License-Identifier: MIT
/* The TCA9554 at 0x20 drives three lines of this board: P4 panel reset and P5
 * touch reset (both low in reset), P7 the amplifier (high on). The other five
 * lines stay inputs. Reset timing follows the 2.x board package. */
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/port/os.h"

enum { ADDRESS = 0x20, OUTPUT = 1, CONFIG = 3 };
enum { PANEL = 1 << 4, TOUCH = 1 << 5, AMP = 1 << 7, RELEASED = PANEL | TOUCH };

static xiaotai_err_t write_reg(xiaotai_i2c_bus_t *bus, uint8_t reg, uint8_t value)
{
    const uint8_t bytes[] = {reg, value};
    return xiaotai_i2c_bus_write(bus, ADDRESS, bytes, sizeof bytes);
}

xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus)
{
    /* Latch the levels before the lines become outputs: the amplifier must not
     * click on, nor a reset glitch, when the chip restarts without power loss. */
    xiaotai_err_t err = write_reg(bus, OUTPUT, RELEASED);
    if (err == XIAOTAI_OK) err = write_reg(bus, CONFIG, (uint8_t)~(RELEASED | AMP));
    static const struct { uint8_t level, wait_ms; } steps[] = {
        {PANEL, 20}, {RELEASED, 120}, /* touch reset pulse */
        {TOUCH, 20}, {RELEASED, 150}, /* panel reset pulse */
    };
    for (size_t i = 0; err == XIAOTAI_OK && i < sizeof steps / sizeof steps[0]; ++i) {
        err = write_reg(bus, OUTPUT, steps[i].level);
        if (err == XIAOTAI_OK) xiaotai_delay_ms(steps[i].wait_ms);
    }
    return err;
}

/* Runs only after init, so both resets are known to be released. */
xiaotai_err_t xiaotai_board_hook_amp(void *ctx, bool on)
{
    return write_reg(ctx, OUTPUT, (uint8_t)(RELEASED | (on ? AMP : 0)));
}
