// SPDX-License-Identifier: MIT
#include "es8388.h"
#include "xiaotai/port/os.h"

typedef struct { uint8_t reg, value; } setting_t;

static int put(es8388_t *d, uint8_t reg, uint8_t value)
{
    uint8_t tx[] = {reg, value};
    return d->i2c->transfer(d->bus, d->cfg.address, tx, sizeof(tx), NULL, 0, 100);
}

/* All steps are repeatable. Even a failed mute must not skip power-down. */
static int shutdown_codec(es8388_t *d)
{
    static const setting_t off[] = {
        {4, 0xc0}, {3, 0xfc}, {2, 0xff}, {1, 0x1c}, {0, 0}
    };
    d->state = ES8388_CLOSE_ONLY;
    int first = put(d, 0x19, 0x36);
    /* 20 ms allows 320 sample periods at 16 kHz; verify pop suppression on hardware. */
    xiaotai_delay_ms(20);
    for (size_t i = 0; i < sizeof(off) / sizeof(*off); ++i) {
        int e = put(d, off[i].reg, off[i].value);
        if (!first) first = e;
    }
    return first;
}

static int recover(es8388_t *d, int error)
{
    if (error) (void)shutdown_codec(d);
    return error;
}

static int power_up(es8388_t *d)
{
    /* ES8388 table 1, sections 6.1-6.3. Slave clocks are external;
     * mirror their ratio in both Fs fields. DAC fields sit one bit higher. */
    const es8388_config_t *c = &d->cfg;
    uint8_t serial = (c->bits == 16 ? 0x0c : 0) |
                     (c->format == ES8388_LEFT_JUSTIFIED ? 1 : 0);
    uint8_t ratio = c->mclk_hz == c->rate_hz * 256 ? 2 : 6;
    const setting_t setup[] = {
        /* Same Fs, fast VMID charge, converters off, soft ramp and mute. */
        {0, 0x17}, {1, 0}, {2, 0xf3}, {3, 0xfc}, {4, 0xc0}, {0x19, 0x36},
        /* Stereo input pair 1, drive ASDOUT, unity ADC digital gain. */
        {8, 0}, {0x0a, 0}, {0x0b, 2}, {0x0c, serial}, {0x0d, ratio},
        {0x10, 0}, {0x11, 0}, {0x17, serial << 1}, {0x18, ratio},
        {0x1a, d->attenuation}, {0x1b, d->attenuation},
        /* DAC-only mixers, shared LRCK, both output pairs at unity. */
        {0x27, 0xb8}, {0x2a, 0xb8}, {0x2b, 0x80},
        {0x2e, 30}, {0x2f, 30}, {0x30, 30}, {0x31, 30},
        {2, 0}, {3, 0x08} /* line inputs: leave mic bias off */
    };
    int e = put(d, 0, 0x80);
    if (e) return recover(d, e);
    xiaotai_delay_ms(1);
    for (size_t i = 0; i < sizeof(setup) / sizeof(*setup); ++i) {
        e = put(d, setup[i].reg, setup[i].value);
        if (e) return recover(d, e);
    }
    xiaotai_delay_ms(100);
    e = put(d, 0, 0x15); /* VMID 50 kOhm before enabling outputs */
    if (!e) e = put(d, 4, 0x3c);
    if (!e) d->state = ES8388_ACTIVE;
    return recover(d, e);
}

static int start(es8388_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                 const es8388_config_t *c)
{
    if (!d || !query || !bus || !c || (c->address != 0x10 && c->address != 0x11) ||
        (c->format != ES8388_PHILIPS && c->format != ES8388_LEFT_JUSTIFIED) ||
        (c->bits != 16 && c->bits != 24) ||
        (c->rate_hz != 16000 && c->rate_hz != 44100 && c->rate_hz != 48000) ||
        (c->mclk_hz != c->rate_hz * 256 && !(c->rate_hz == 16000 && c->mclk_hz == 12288000)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8388_CLOSED) return XIAOTAI_ERR_BUSY;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 2 ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->transfer) return XIAOTAI_ERR_NOT_SUPPORTED;
    *d = (es8388_t){.bus = bus, .i2c = ops, .cfg = *c, .attenuation = 96};
    return power_up(d);
}

const es8388_driver_t es8388_driver = {"ES8388", start};

int es8388_volume(es8388_t *d, int percent)
{
    if (!d || percent < 0 || percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8388_ACTIVE) return XIAOTAI_ERR_INVALID_STATE;
    uint8_t value = (uint8_t)(((100 - percent) * 192 + 50) / 100);
    int e = put(d, 0x1a, value);
    if (!e) e = put(d, 0x1b, value);
    if (!e) d->attenuation = value;
    return recover(d, e);
}

int es8388_dac_mute(es8388_t *d, bool mute)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8388_ACTIVE) return XIAOTAI_ERR_INVALID_STATE;
    return recover(d, put(d, 0x19, mute ? 0x36 : 0x32));
}

int es8388_standby(es8388_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8388_ACTIVE) return XIAOTAI_ERR_INVALID_STATE;
    int e = shutdown_codec(d);
    if (!e) d->state = ES8388_STANDBY;
    return e;
}

int es8388_wake(es8388_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != ES8388_STANDBY) return XIAOTAI_ERR_INVALID_STATE;
    return power_up(d);
}

int es8388_close(es8388_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == ES8388_CLOSED) return 0;
    int e = shutdown_codec(d);
    if (!e) *d = (es8388_t){0};
    return e;
}
