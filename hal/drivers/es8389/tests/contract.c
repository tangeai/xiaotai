// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../es8389.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <string.h>

/* Capture bus attempts (including the failing one) and delay on one timeline. */
enum { DELAY = 0x10000, READ = 0x20000 };
static unsigned events[256], used;

static void record(unsigned event)
{
    assert(used < sizeof(events) / sizeof(events[0]));
    events[used++] = event;
}

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms == 70);
    record(DELAY | ms);
}

struct xiaotai_i2c {
    uint8_t regs[256];
    unsigned calls, fail;
};

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t count, uint32_t ms)
{
    assert(addr == 0x10 && tx && ms && ms <= 100);
    assert(n == (rx ? 1U : 2U));
    record(rx ? READ | tx[0] : ((unsigned)tx[0] << 8) | tx[1]);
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

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
static const xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = XIAOTAI_I2C_API_VERSION_MAJOR,
    .limit = 2, .ops_size = sizeof(ops), .ops = &ops,
};
static const xiaotai_chip_cap_t *offered = &cap;

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return offered;
}

static void check_unavailable(es8389_t *d)
{
    assert(es8389_dac_mute(d, false) == XIAOTAI_ERR_INVALID_STATE);
    assert(es8389_volume(d, 0) == XIAOTAI_ERR_INVALID_STATE);
}

static void check_capabilities(es8389_t *d, xiaotai_i2c_t *b, const es8389_config_t *cfg)
{
    const xiaotai_i2c_ops_t missing = {0};
    xiaotai_chip_cap_t bad[7] = {cap, cap, cap, cap, cap, cap, cap};
    bad[0].struct_size--;
    bad[1].id = XIAOTAI_CHIP_PWM;
    bad[2].major++;
    bad[3].limit = 1;
    bad[4].ops_size--;
    bad[5].ops = NULL;
    bad[6].ops = &missing;
    offered = NULL;
    assert(es8389_driver.open(d, query, b, cfg) == XIAOTAI_ERR_NOT_SUPPORTED);
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        offered = &bad[i];
        assert(es8389_driver.open(d, query, b, cfg) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(!d->bus && !b->calls);
    }
    offered = &cap;
}

static void check_startup(void)
{
    /* Initial reset (0x007e) is not CSM power-up. Check the first occurrence
     * of each power transition so a late mute cannot hide an early write. */
    const unsigned order[] = {0x4063, 0x0000, 0x0001, 0x648f, 0x10e4};
    unsigned next = 0;
    for (unsigned i = 0; i < used; ++i) {
        for (unsigned j = next; j < sizeof(order) / sizeof(order[0]); ++j) {
            if (events[i] != order[j]) continue;
            assert(j == next);
            ++next;
            break;
        }
    }
    assert(next == sizeof(order) / sizeof(order[0]));
}

static void check_shutdown(es8389_t *d, xiaotai_i2c_t *b, unsigned fail_at)
{
    const unsigned expected[] = {0x4063, 0x10d4, DELAY | 70, 0x6159, 0x6400, 0x0300, 0x007e};
    used = 0;
    b->fail = fail_at ? b->calls + fail_at : 0;
    assert(es8389_close(d) == (fail_at ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK));
    assert(used == (fail_at ? fail_at + (fail_at > 2) : sizeof(expected) / sizeof(expected[0])));
    assert(!memcmp(events, expected, used * sizeof(*events)));
    if (fail_at) {
        assert(d->bus == b && d->fault);
        check_unavailable(d);
    } else {
        assert(!d->bus && !d->fault);
        check_unavailable(d);
    }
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
    assert(open_codec(NULL, query, &b, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    assert(open_codec(&d, NULL, &b, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    assert(open_codec(&d, query, NULL, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    assert(open_codec(&d, query, &b, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(es8389_dac_mute(NULL, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(es8389_volume(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(es8389_close(NULL) == XIAOTAI_ERR_INVALID_ARG);
    check_unavailable(&d);
    check_capabilities(&d, &b, &cfg);
    b.regs[0x69] = 4;
    assert(!open_codec(&d, query, &b, &cfg));
    check_startup();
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
    check_shutdown(&d, &b, 1);
    check_shutdown(&d, &b, 0);
    assert(b.regs[0] == 0x7e && !b.regs[0x64]);
    assert(!es8389_close(&d));
    b.fail = b.calls + 10;
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_TIMEOUT && b.calls == b.fail);
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_BUSY);
    check_unavailable(&d);
    check_shutdown(&d, &b, 2);
    assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_BUSY);
    check_shutdown(&d, &b, 0);
    for (unsigned fail_at = 1; fail_at <= 6; ++fail_at) {
        used = 0;
        assert(!open_codec(&d, query, &b, &cfg));
        check_shutdown(&d, &b, fail_at);
        assert(open_codec(&d, query, &b, &cfg) == XIAOTAI_ERR_BUSY);
        check_shutdown(&d, &b, 0);
    }
    for (unsigned i = 0; i < 100; i++) {
        used = 0;
        assert(!open_codec(&d, query, &b, &cfg) && b.regs[0x40] == 0x63);
        check_startup();
        assert(!es8389_dac_mute(&d, false));
        check_shutdown(&d, &b, 0);
        assert(b.regs[0x40] == 0x63);
    }
    return 0;
}
