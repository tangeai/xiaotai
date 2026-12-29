// SPDX-License-Identifier: MIT
#include "es8389.h"
#include "xiaotai/port/os.h"

typedef struct { uint8_t reg, value; } setting_t;

static int transfer(es8389_t *d, uint8_t reg, uint8_t value, uint8_t *rx)
{
    uint8_t tx[] = {reg, value};
    int e = d->i2c->transfer(d->bus, d->address, tx, rx ? 1 : 2, rx, rx ? 1 : 0, 100);
    if (e) d->fault = true;
    return e;
}

static int program(es8389_t *d, const setting_t *table, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        int e = transfer(d, table[i].reg, table[i].value, NULL);
        if (e) return e;
    }
    return 0;
}

static int start(es8389_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus, const es8389_config_t *c)
{
    if (!d || !query || !bus || !c || c->address != 0x10 || c->rate_hz != 16000 ||
        c->bclk_hz != 1024000 || c->gain_db != 24) return XIAOTAI_ERR_INVALID_ARG;
    if (d->bus) return XIAOTAI_ERR_BUSY;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 2 ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->transfer) return XIAOTAI_ERR_NOT_SUPPORTED;
    *d = (es8389_t){.bus = bus, .i2c = ops, .address = c->address};

    /* ES8389 slave, normal drive. Register values for the 64fs / 16 kHz
     * row of the esp_codec_dev 1.6.2 clock table, not the 32fs stereo row.
     * Hold DAC mute through bias startup. ADC order: L, DAC R, R, unused. */
    static const setting_t setup[] = {
        {0xf3,0}, {0,0x7e}, {0xf3,0x38}, {0x24,0x64}, {0x25,4}, {0x45,3},
        {0x60,0x2a}, {0x61,0xc9}, {0x62,0x4f}, {0x63,6}, {0x6b,0}, {0x6d,0x16},
        {0x6e,0xaa}, {0x6f,0x66}, {0x70,0x99}, {0x23,0}, {0x72,0x10}, {0x73,0x10},
        {0x10,0xc4}, {1,8}, {0xf1,0}, {0x12,1}, {0x13,1}, {0x14,1}, {0x15,1},
        {0x16,0x35}, {0x17,9}, {0x18,0x91}, {0x19,0x28}, {0x1a,1}, {0x1b,1},
        {0x1c,0x11}, {0x2a,0}, {0x20,0x60}, {0x40,0x63}, {0xf0,1},
        {2,0}, {4,0}, {5,0x10}, {6,0}, {7,0xc0}, {8,0}, {9,0xc0}, {10,0x80},
        {11,4}, {12,1}, {13,0}, {15,0x10}, {0x21,0x1f}, {0x22,0x7f}, {0x2f,0xc0},
        {0x30,0xf4}, {0x31,0}, {0x44,0}, {0x41,0x7f}, {0x42,0x7f}, {0x43,0x10},
        {0x49,0x0f}, {0x4c,0xc0}, {0,0}, {3,0xc1}, {0,1}, {0x4d,0},
        {0x26,0xbf}, {0x27,0xbf}, {0x28,0xbf}, {0x46,0xbf}, {0x47,0xbf}, {0x48,0xbe},
        /* Derive the internal clock from BCLK and route the reference. */
        {2,0x40}, {0x23,0x80}, {0xf0,0x1a}, {4,0}, {5,0x45}, {6,0x24}, {7,0xc0},
        {8,1}, {9,0xd1}, {10,0x90}, {0x11,0}, {0x41,0xff}, {0x16,0x12},
        {0x18,0x31}, {0x19,0x0e}, {0x4d,0},
    };
    static const setting_t run[] = {
        {0x61,0xd9}, {0x64,0x8f}, {0x10,0xe4}, {0,1}, {3,0xc3}, {0x24,0x6a}, {0x25,10},
        /* Both differential inputs, nominal 24 dB (PGA code 10: 24.5 dB). */
        {0x72,0x1a}, {0x73,0x1a},
    };
    int e = program(d, setup, sizeof(setup) / sizeof(*setup));
    uint8_t bias = 0;
    if (!e) e = transfer(d, 0x69, 0, &bias);
    if (!e) e = transfer(d, 0x69, bias | 0x20, NULL);
    if (!e) e = program(d, run, sizeof(run) / sizeof(*run));
    return e;
}

const es8389_driver_t es8389_driver = {"ES8389", start};

int es8389_dac_mute(es8389_t *d, bool mute)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->bus || d->fault) return XIAOTAI_ERR_INVALID_STATE;
    /* Serial DAC port only. Register 0x20 mutes capture, not playback. */
    return transfer(d, 0x40, mute ? 0x63 : 0x60, NULL);
}

int es8389_volume(es8389_t *d, int half_db)
{
    if (!d || half_db < -191 || half_db > 64) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->bus || d->fault) return XIAOTAI_ERR_INVALID_STATE;
    const uint8_t value = (uint8_t)(191 + half_db);
    int e = transfer(d, 0x46, value, NULL);
    return e ? e : transfer(d, 0x47, value, NULL);
}

int es8389_close(es8389_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->bus) return 0;
    static const setting_t standby[] = {{0x61,0x59}, {0x64,0}, {3,0}, {0,0x7e}};
    int e = transfer(d, 0x40, 0x63, NULL);
    if (!e) e = transfer(d, 0x10, 0xd4, NULL);
    if (e) return e;
    xiaotai_delay_ms(70);
    e = program(d, standby, sizeof(standby) / sizeof(*standby));
    if (!e) *d = (es8389_t){0};
    return e;
}
