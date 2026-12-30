// SPDX-License-Identifier: MIT
/* CoreS3-Lite K128-Lite: AXP2101 and AW9523B sequence from board_power.c.
 * Only these hooks write the two shared output registers. */
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/port/os.h"

enum {
    AXP = 0x34, LDO = 0x90, BASE_RAILS = 0x2b, CAMERA = 0x14, BACKLIGHT = 0x80,
    AW = 0x58, OUTPUT = 0x03, BASE_OUTPUT = 0x80, LCD_RST_N = 2, CAM_RST_N = 1
};

static xiaotai_mutex_t s_control;
static xiaotai_i2c_bus_t *s_bus;
static uint8_t s_rails;

static xiaotai_err_t write_reg(xiaotai_i2c_bus_t *bus, uint8_t address, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return xiaotai_i2c_bus_write(bus, address, data, sizeof data);
}

xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus)
{
    if (!bus) return XIAOTAI_ERR_INVALID_ARG;
    if (s_bus) return bus == s_bus ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = xiaotai_mutex_init(&s_control);
    if (err != XIAOTAI_OK) return err;

    /* Latch outputs before directions. USB_OTG_EN and BUS_OUT_EN stay low;
     * keep the camera in reset and the backlight off until requested. */
    static const uint8_t sequence[][3] = {
        {AW, 0x02, 0x05}, {AW, OUTPUT, BASE_OUTPUT | LCD_RST_N}, {AW, 0x04, 0x18},
        {AW, 0x05, 0x0c}, {AW, 0x11, 0x10}, {AW, 0x12, 0xff}, {AW, 0x13, 0xff},
        {AXP, 0x92, 13}, {AXP, 0x93, 28}, {AXP, 0x95, 28}, {AXP, 0x99, 23},
        {AXP, LDO, BASE_RAILS}, {AXP, 0x27, 0}, {AXP, 0x69, 0x11}, {AXP, 0x10, 0x30},
        {AXP, 0x30, 0x0f}, {AW, OUTPUT, BASE_OUTPUT},
    };
    bool output_touched = false, ldo_touched = false;
    for (size_t i = 0; i < sizeof sequence / sizeof sequence[0]; ++i) {
        const uint8_t *step = sequence[i];
        /* A timed-out write may already have enabled the rail. */
        if (step[0] == AW && step[1] == OUTPUT) output_touched = true;
        if (step[0] == AXP && step[1] == LDO) ldo_touched = true;
        err = write_reg(bus, step[0], step[1], step[2]);
        if (err != XIAOTAI_OK) goto rollback;
    }
    xiaotai_delay_ms(10);
    err = write_reg(bus, AW, OUTPUT, BASE_OUTPUT | LCD_RST_N);
    if (err != XIAOTAI_OK) goto rollback;
    xiaotai_delay_ms(120);
    s_rails = BASE_RAILS;
    s_bus = bus;
    return XIAOTAI_OK;

rollback:
    if (ldo_touched) (void)write_reg(bus, AXP, LDO, 0);
    if (output_touched) (void)write_reg(bus, AW, OUTPUT, 0);
    xiaotai_mutex_deinit(&s_control);
    return err;
}

/* Hold s_control across the entire sequence, not just each I2C transaction.
 * Publish a new output image only when the write succeeds. */
static xiaotai_err_t switch_rails(uint8_t mask, bool on)
{
    uint8_t next = on ? s_rails | mask : s_rails & ~mask;
    xiaotai_err_t err = write_reg(s_bus, AXP, LDO, next);
    if (err == XIAOTAI_OK) s_rails = next;
    return err;
}

xiaotai_err_t xiaotai_board_hook_backlight(void *ctx, bool on)
{
    if (!s_bus || ctx != s_bus) return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&s_control, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err = switch_rails(BACKLIGHT, on);
    xiaotai_mutex_unlock(&s_control);
    return err;
}

xiaotai_err_t xiaotai_board_hook_camera_power(void *ctx, bool on)
{
    if (!s_bus || ctx != s_bus) return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&s_control, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;
    const uint8_t reset = BASE_OUTPUT | LCD_RST_N;
    xiaotai_err_t err = write_reg(s_bus, AW, OUTPUT, reset);
    if (err == XIAOTAI_OK && on) err = write_reg(s_bus, AXP, 0x94, 28); /* ALDO3: 3.3 V */
    if (err == XIAOTAI_OK) err = switch_rails(CAMERA, on);
    if (err == XIAOTAI_OK && on) {
        xiaotai_delay_ms(10);
        err = write_reg(s_bus, AW, OUTPUT, reset | CAM_RST_N);
    }
    if (err != XIAOTAI_OK && on) {
        /* Even a timed-out write may have reached the device. */
        (void)write_reg(s_bus, AW, OUTPUT, reset);
        (void)switch_rails(CAMERA, false);
    }
    xiaotai_mutex_unlock(&s_control);
    return err;
}
