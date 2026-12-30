// SPDX-License-Identifier: MIT
#include "es8374.h"
#include "xiaotai/port/os.h"

typedef struct { uint8_t reg, value; } setting_t;

static int write_reg(es8374_t *d, uint8_t reg, uint8_t value)
{
    const uint8_t tx[] = {reg, value};
    return d->i2c->transfer(d->bus, d->config.address, tx, sizeof(tx), NULL, 0, 100);
}

/* Attempt every shutdown step, including reset/stop after a failed mute.
 * A stopped device needs full reprogramming, not just a DAC unmute. */
static int stop(es8374_t *d, es8374_state_t target)
{
    static const setting_t shutdown[] = {
        {0x36, 0x20}, {0x1a, 0x88}, {0x15, 0x60}, {0x21, 0xd4}, {0x00, 0x7f}
    };
    int first = 0;
    for (size_t i = 0; i < sizeof(shutdown) / sizeof(shutdown[0]); ++i) {
        int e = write_reg(d, shutdown[i].reg, shutdown[i].value);
        if (!first) first = e;
    }
    if (first) d->state = ES8374_CLOSE_ONLY;
    else if (target == ES8374_CLOSED) *d = (es8374_t){0};
    else d->state = target;
    return first;
}

static int activate(es8374_t *d)
{
    const es8374_config_t *c = &d->config;
    uint8_t serial = (c->bits == 16 ? 0x0c : 0) | (c->format == ES8374_LEFT_JUSTIFIED ? 1 : 0);
    /* ES8374 datasheet sections 4-6; register fields cross-checked with
     * Espressif esp_codec_dev/device/es8374. Standard MCLK, no PLL setup.
     * LRCK = MCLK/256, BCLK = MCLK/4. ADC and DAC share the same format. */
    const setting_t setup[] = {
        {0x00, 0x3f}, {0x00, 0x03}, {0x01, 0x7f}, {0x06, 0x01}, {0x07, 0x00},
        {0x0f, c->role == ES8374_MASTER ? 0x84 : 0x04}, {0x10, serial}, {0x11, serial},
        {0x24, 0x08}, {0x36, 0x20}, {0x12, 0x30}, {0x13, 0x20},
        /* LIN1, PGA +15 dB, ALC off, ADC unity, DAC still muted. */
        {0x21, 0x14}, {0x22, 0x55}, {0x28, 0x00}, {0x25, 0x00},
        {0x38, d->attenuation}, {0x00, 0x80}, {0x14, 0x8a}, {0x15, 0x40},
        /* Leave class D muted and disabled; route DAC to MonoOut only. */
        {0x1d, 0x12}, {0x1e, 0x20}, {0x1b, 0x19}, {0x1a, 0xa0}
    };
    int e = 0;
    for (size_t i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i) {
        e = write_reg(d, setup[i].reg, setup[i].value);
        if (e) break;
        if (i == 0) xiaotai_delay_ms(2);
    }
    if (!e) {
        xiaotai_delay_ms(50);
        if (!d->muted) e = write_reg(d, 0x36, 0);
    }
    if (e) {
        /* Restore CLOSED on open failure or STANDBY on wake failure. */
        stop(d, d->state);
        return e;
    }
    d->state = ES8374_ACTIVE;
    return 0;
}

static int start(es8374_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus, const es8374_config_t *c)
{
    if (!d || !query || !bus || !c || (c->address != 0x10 && c->address != 0x11) ||
        (c->rate_hz != 8000 && c->rate_hz != 16000 && c->rate_hz != 48000) ||
        c->mclk_hz != 256 * c->rate_hz || (c->bits != 16 && c->bits != 24) ||
        (c->role != ES8374_SLAVE && c->role != ES8374_MASTER) ||
        (c->format != ES8374_I2S && c->format != ES8374_LEFT_JUSTIFIED))
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8374_CLOSED) return XIAOTAI_ERR_BUSY;

    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 2 ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_i2c_ops_t))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->transfer) return XIAOTAI_ERR_NOT_SUPPORTED;
    *d = (es8374_t){.bus = bus, .i2c = ops, .config = *c, .attenuation = 192, .muted = true};
    return activate(d);
}

const es8374_driver_t es8374_driver = {"ES8374", start};

int es8374_volume(es8374_t *d, int percent)
{
    if (!d || percent < 0 || percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8374_ACTIVE) return XIAOTAI_ERR_INVALID_STATE;
    /* Nearest 0.5 dB attenuation step from -96 dB to unity. */
    uint8_t value = (uint8_t)(((100 - percent) * 192 + 50) / 100);
    int e = write_reg(d, 0x38, value);
    if (e) d->state = ES8374_CLOSE_ONLY;
    else d->attenuation = value;
    return e;
}

int es8374_dac_mute(es8374_t *d, bool mute)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8374_ACTIVE) return XIAOTAI_ERR_INVALID_STATE;
    int e = write_reg(d, 0x36, mute ? 0x20 : 0);
    if (e) d->state = ES8374_CLOSE_ONLY;
    else d->muted = mute;
    return e;
}

int es8374_standby(es8374_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8374_ACTIVE) return XIAOTAI_ERR_INVALID_STATE;
    return stop(d, ES8374_STANDBY);
}

int es8374_wake(es8374_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8374_STANDBY) return XIAOTAI_ERR_INVALID_STATE;
    return activate(d);
}

int es8374_close(es8374_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == ES8374_CLOSED) return 0;
    if (d->state == ES8374_STANDBY) {
        *d = (es8374_t){0};
        return 0;
    }
    return stop(d, ES8374_CLOSED);
}
