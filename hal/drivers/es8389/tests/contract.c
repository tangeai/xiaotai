// SPDX-License-Identifier: MIT
#include "../es8389.h"
#include <assert.h>
#include <string.h>

struct xiaotai_i2c {
    uint8_t regs[256];
    unsigned calls, fail;
};

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t count, uint32_t ms)
{
    assert(addr == 0x10 && tx && ms && ms <= 100);
    if (++b->calls == b->fail) return XIAOTAI_ERR_TIMEOUT;
    if (rx) {
        assert(n == 1 && count == 1);
        *rx = b->regs[tx[0]];
    } else {
        assert(n == 2 && !count);
        b->regs[tx[0]] = tx[1];
    }
    return 0;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 2, .ops_size = sizeof(ops), .ops = &ops,
    };
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

int main(void)
{
    es8389_t d = {0};
    xiaotai_i2c_t b = {0};
    es8389_config_t cfg = {0x10, 16000, 512000, 24};
    int (*open_codec)(es8389_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es8389_config_t *) =
        es8389_driver.open;
    assert(!strcmp(es8389_driver.model, "ES8389"));
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    cfg.bclk_hz = 1024000;
    cfg.address = 0x20;
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_INVALID_ARG && !b.calls);
    cfg.address = 0x10;
    cfg.rate_hz = 8000;
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_INVALID_ARG && !b.calls);
    cfg.rate_hz = 16000;
    cfg.gain_db = 30;
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_INVALID_ARG && !b.calls);
    cfg.gain_db = 24;
    b.regs[0x69] = 4;
    assert(!open_codec(&d, query, &b, &cfg));
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_BUSY);
    assert(b.regs[2] == 0x40 && b.regs[5] == 0x45 && b.regs[6] == 0x24 && b.regs[9] == 0xd1);
    assert(b.regs[0x23] == 0x80 && b.regs[0xf0] == 0x1a && b.regs[0x69] == 0x24);
    assert(b.regs[0x72] == 0x1a && b.regs[0x73] == 0x1a);
    assert(b.regs[0x40] == 0x63 && b.regs[0x20] == 0x60);
    assert(!es8389_dac_mute(&d, false) && b.regs[0x40] == 0x60);
    assert(!es8389_dac_mute(&d, true) && b.regs[0x40] == 0x63 && b.regs[0x20] == 0x60);
    assert(es8389_volume(&d, 65) == XIAOTAI_ERR_INVALID_ARG);
    assert(es8389_volume(&d, -192) == XIAOTAI_ERR_INVALID_ARG);
    assert(!es8389_volume(&d, -191) && !b.regs[0x46] && !b.regs[0x47]);
    assert(!es8389_volume(&d, 64) && b.regs[0x46] == 255 && b.regs[0x47] == 255);
    b.fail = b.calls + 2;
    assert(es8389_volume(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(es8389_dac_mute(&d, false) == XIAOTAI_ERR_INVALID_STATE);
    b.fail = b.calls + 1;
    assert(es8389_close(&d) == XIAOTAI_ERR_TIMEOUT && d.bus);
    assert(!es8389_close(&d) && !d.bus && b.regs[0] == 0x7e && !b.regs[0x64]);
    assert(!es8389_close(&d));
    b.fail = b.calls + 10;
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_TIMEOUT && b.calls == b.fail);
    assert(!es8389_close(&d));
    for (unsigned i = 0; i < 100; i++) {
        assert(!open_codec(&d, query, &b, &cfg) && b.regs[0x40] == 0x63);
        assert(!es8389_dac_mute(&d, false));
        assert(!es8389_close(&d) && !d.bus && b.regs[0x40] == 0x63);
    }
    return 0;
}
