// SPDX-License-Identifier: MIT
#include "wm8960.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include <string.h>

enum {
    CONTROL = 5, RESET = 15, PWR1 = 25, PWR2 = 26, ANTIPOP = 28,
    PWR3 = 47, CLASS_D = 49, DAC_MUTE = 8, UPDATE = 0x100
};

/* WM8960 Production Data rev 4.2, p.67. Include reserved reset values;
 * the two-wire interface cannot read registers back. */
static const uint16_t defaults[56] = {
    0x097, 0x097, 0, 0, 0, 8, 0, 0x00a,
    0x1c0, 0, 0x0ff, 0x0ff, 0, 0, 0, 0,
    0, 0x07b, 0x100, 0x032, 0, 0x0c3, 0x0c3, 0x1c0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0x100, 0x100, 0x050, 0x050, 0x050, 0x050, 0, 0,
    0, 0, 0x040, 0, 0, 0x050, 0x050, 0,
    2, 0x037, 0x04d, 0x080, 8, 0x031, 0x026, 0x0e9
};

static int write_reg(wm8960_t *d, unsigned reg, unsigned value)
{
    uint8_t tx[] = {(uint8_t)((reg << 1) | ((value >> 8) & 1)), (uint8_t)value};
    int err = d->ops->transfer(d->bus, 0x1a, tx, 2, NULL, 0, 100);
    if (err) d->state = WM8960_CLOSE_ONLY;
    else if (reg == RESET) memcpy(d->shadow, defaults, sizeof(defaults));
    else d->shadow[reg] = (uint16_t)value;
    return err;
}

static int stereo(wm8960_t *d, unsigned left, unsigned value)
{
    int err = write_reg(d, left, value);
    return err ? err : write_reg(d, left + 1, value | UPDATE);
}

static int mute_dac(wm8960_t *d, bool mute)
{
    unsigned control = d->shadow[CONTROL] & ~DAC_MUTE;
    return write_reg(d, CONTROL, control | (mute ? DAC_MUTE : 0));
}

static int power_down(wm8960_t *d, bool standby)
{
    int first = mute_dac(d, true);
    xiaotai_delay_ms(70); /* Fast ramp: up to 512 frames at 8 kHz. */
    /* Attempt every shutdown step even after a failed transfer. */
    const unsigned steps[][2] = {
        {CLASS_D, 0x037}, {PWR2, 0}, {PWR3, 0},
        {PWR1, standby ? 0x140 : 0}, {ANTIPOP, standby ? 8 : 0}
    };
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        int err = write_reg(d, steps[i][0], steps[i][1]);
        if (!first) first = err;
    }
    return first;
}

static int enable_paths(wm8960_t *d)
{
    unsigned outputs = 0x180; /* Both DACs. */
    if (d->output & WM8960_HEADPHONES) outputs |= 0x060;
    if (d->output & WM8960_SPEAKERS) outputs |= 0x018;
    int err = write_reg(d, PWR1, 0x0fe); /* 50k VMID, VREF, inputs, ADCs, MICBIAS */
    if (!err) err = write_reg(d, PWR3, 0x03c); /* Input PGAs and output mixers */
    if (!err) err = write_reg(d, PWR2, outputs);
    if (!err && (d->output & WM8960_SPEAKERS)) err = write_reg(d, CLASS_D, 0x0f7);
    if (!err && !d->muted) err = mute_dac(d, false);
    return err;
}

static int configure(wm8960_t *d, const wm8960_config_t *c)
{
    /* Tables 39-40: direct MCLK, matched ADC/DAC dividers, DCLK = 768 kHz. */
    unsigned div = c->rate_hz == 8000 ? 6 : c->rate_hz == 16000 ? 3 : 0;
    unsigned wl = c->bits == 32 ? 3 : (c->bits - 16) / 4;
    int err = write_reg(d, RESET, 0);
    if (!err) err = write_reg(d, 4, (div << 6) | (div << 3));
    if (!err) err = write_reg(d, 8, 0x1c0);
    if (!err) err = write_reg(d, 7, (wl << 2) | 2); /* I2S slave */
    if (!err) err = write_reg(d, 6, 8); /* Ramp on unmute. */
    if (!err) err = write_reg(d, ANTIPOP, 0x09c);
    if (!err) err = write_reg(d, PWR1, 0x180); /* Fast VMID charge */
    if (err) return err;
    xiaotai_delay_ms(100);
    err = write_reg(d, PWR1, 0x1c0);
    if (err) return err;
    xiaotai_delay_ms(100);
    err = write_reg(d, PWR1, 0x0c0);
    if (!err) err = write_reg(d, ANTIPOP, 8);
    /* INPUT1 -> PGA -> boost mixer; DAC -> corresponding output mixer. */
    if (!err) err = write_reg(d, 32, 0x108);
    if (!err) err = write_reg(d, 33, 0x108);
    if (!err) err = stereo(d, 0, 0x017);
    if (!err) err = write_reg(d, 34, 0x150);
    if (!err) err = write_reg(d, 37, 0x150);
    if (!err && (d->output & WM8960_HEADPHONES)) err = stereo(d, 2, 0x079);
    if (!err && (d->output & WM8960_SPEAKERS)) err = stereo(d, 40, 0x079);
    return err ? err : enable_paths(d);
}

static int enter(wm8960_t *d, wm8960_state_t required)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->state == required) return 0;
    atomic_store(&d->busy, false);
    return required == WM8960_CLOSED ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
}

static int leave(wm8960_t *d, int err)
{
    atomic_store(&d->busy, false);
    return err;
}

static int start(wm8960_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                 const wm8960_config_t *c)
{
    if (!query || !bus || !c || c->address != 0x1a || c->mclk_hz != 12288000 ||
        (c->rate_hz != 8000 && c->rate_hz != 16000 && c->rate_hz != 48000) ||
        (c->bits != 16 && c->bits != 20 && c->bits != 24 && c->bits != 32) ||
        c->output < WM8960_HEADPHONES || c->output > WM8960_BOTH)
        return XIAOTAI_ERR_INVALID_ARG;
    int err = enter(d, WM8960_CLOSED);
    if (err) return err;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 2 ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || !cap->ops)
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = ops;
    d->bus = bus;
    d->output = c->output;
    d->muted = true;
    err = configure(d, c);
    if (err) (void)power_down(d, false);
    else d->state = WM8960_ACTIVE;
    return leave(d, err);
}

const wm8960_driver_t wm8960_driver = {"WM8960", start};

int wm8960_volume(wm8960_t *d, int percent)
{
    if (percent < 0 || percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    int err = enter(d, WM8960_ACTIVE);
    if (err) return err;
    return leave(d, stereo(d, 10, (255 * percent + 50) / 100));
}

int wm8960_mute(wm8960_t *d, bool mute)
{
    int err = enter(d, WM8960_ACTIVE);
    if (err) return err;
    err = mute_dac(d, mute);
    if (!err) d->muted = mute;
    return leave(d, err);
}

int wm8960_standby(wm8960_t *d)
{
    int err = enter(d, WM8960_ACTIVE);
    if (err) return err;
    err = power_down(d, true);
    if (!err) d->state = WM8960_STANDBY;
    return leave(d, err);
}

int wm8960_wake(wm8960_t *d)
{
    int err = enter(d, WM8960_STANDBY);
    if (err) return err;
    err = write_reg(d, PWR1, 0x0c0);
    if (!err) err = enable_paths(d);
    if (err) (void)power_down(d, false);
    else d->state = WM8960_ACTIVE;
    return leave(d, err);
}

int wm8960_close(wm8960_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->state == WM8960_CLOSED) return leave(d, 0);
    int err = power_down(d, false);
    if (!err) {
        d->state = WM8960_CLOSED;
        d->bus = NULL;
        d->ops = NULL;
    }
    return leave(d, err);
}
