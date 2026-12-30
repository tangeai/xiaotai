// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../es8374.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define EXPECT(call, code) do { int result = (call); assert(result == (code)); } while (0)

struct xiaotai_i2c { uint32_t address; };
static xiaotai_i2c_t bus = {0x10};
static es8374_t d;
static const es8374_config_t cfg = {0x10, 16000, 4096000, 16, ES8374_SLAVE, ES8374_I2S};
static uint16_t trace[128];
static size_t count, first, second;

static const uint16_t init[] = {
    0x003f, 0x0003, 0x017f, 0x0601, 0x0700, 0x0f04, 0x100c, 0x110c,
    0x2408, 0x3620, 0x1230, 0x1320, 0x2114, 0x2255, 0x2800, 0x2500,
    0x38c0, 0x0080, 0x148a, 0x1540, 0x1d12, 0x1e20, 0x1b19, 0x1aa0
};
static const uint16_t stop[] = {0x3620, 0x1a88, 0x1560, 0x21d4, 0x007f};

static unsigned delays;

void xiaotai_delay_ms(uint32_t ms)
{
    assert(count);
    assert((trace[count - 1] == 0x003f && ms >= 2) ||
           (trace[count - 1] == 0x1aa0 && ms >= 50));
    ++delays;
}

static int transfer(xiaotai_i2c_t *b, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t timeout)
{
    assert(b == &bus && address == bus.address && tx && n == 2 && !rx && !len);
    assert(timeout == 100 && count < COUNT(trace));
    trace[count++] = (uint16_t)((tx[0] << 8) | tx[1]);
    if (count == first) return XIAOTAI_ERR_TIMEOUT;
    return count == second ? XIAOTAI_FAIL : 0;
}

/* No bus acquisition or release is allowed. */
static const xiaotai_i2c_ops_t ops = {.open = NULL, .transfer = transfer, .close = NULL};
static const xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = XIAOTAI_I2C_API_VERSION_MAJOR,
    .limit = 2, .ops_size = sizeof(ops), .ops = &ops
};
static const xiaotai_chip_cap_t *offer;

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return offer;
}

static void reject_inputs(void)
{
    int (*start)(es8374_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es8374_config_t *) =
        es8374_driver.open;
    assert(start && !strcmp(es8374_driver.model, "ES8374"));
    EXPECT(start(NULL, query, &bus, &cfg), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(start(&d, NULL, &bus, &cfg), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(start(&d, query, NULL, &cfg), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(start(&d, query, &bus, NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8374_close(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8374_wake(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8374_standby(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8374_volume(NULL, 1), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8374_dac_mute(NULL, true), XIAOTAI_ERR_INVALID_ARG);
    es8374_config_t bad[] = {cfg, cfg, cfg, cfg, cfg, cfg, cfg};
    bad[0].address = 0x0f;
    bad[1].address = 0x12;
    bad[2].rate_hz = 0;
    bad[3].mclk_hz++;
    bad[4].bits = 32;
    bad[5].role = (es8374_role_t)-1;
    bad[6].format = (es8374_format_t)2;
    for (size_t i = 0; i < COUNT(bad); ++i)
        EXPECT(start(&d, query, &bus, &bad[i]), XIAOTAI_ERR_INVALID_ARG);

    EXPECT(start(&d, query, &bus, &cfg), XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_chip_cap_t invalid[] = {cap, cap, cap, cap, cap, cap, cap};
    invalid[0].struct_size--;
    invalid[1].major++;
    invalid[2].id++;
    invalid[3].limit = 1;
    invalid[4].ops_size--;
    invalid[5].ops = NULL;
    xiaotai_i2c_ops_t missing = ops;
    missing.transfer = NULL;
    invalid[6].ops = &missing;
    for (size_t i = 0; i < COUNT(invalid); ++i) {
        offer = &invalid[i];
        EXPECT(start(&d, query, &bus, &cfg), XIAOTAI_ERR_NOT_SUPPORTED);
    }
    offer = &cap;
    assert(!count && !d.bus && d.state == ES8374_CLOSED);
}

static void inactive(void)
{
    size_t before = count;
    EXPECT(es8374_volume(&d, 10), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(es8374_dac_mute(&d, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(es8374_standby(&d), XIAOTAI_ERR_INVALID_STATE);
    if (d.state != ES8374_STANDBY) EXPECT(es8374_wake(&d), XIAOTAI_ERR_INVALID_STATE);
    if (d.state != ES8374_CLOSED)
        EXPECT(es8374_driver.open(&d, query, &bus, &cfg), XIAOTAI_ERR_BUSY);
    assert(count == before);
}

static void close_ok(void)
{
    count = first = second = 0;
    bool standby = d.state == ES8374_STANDBY;
    EXPECT(es8374_close(&d), 0);
    EXPECT(es8374_close(&d), 0);
    assert(!d.bus && !d.i2c && d.state == ES8374_CLOSED);
    assert(standby ? !count : count == COUNT(stop) && !memcmp(trace, stop, sizeof(stop)));
}

static void open_ok(void)
{
    count = first = second = 0;
    EXPECT(es8374_driver.open(&d, query, &bus, &cfg), 0);
    assert(count == COUNT(init) && !memcmp(trace, init, sizeof(init)));
    assert(d.state == ES8374_ACTIVE && d.muted && d.attenuation == 192);
    count = 0;
}

static void controls(void)
{
    inactive();
    open_ok();
    EXPECT(es8374_driver.open(&d, query, &bus, &cfg), XIAOTAI_ERR_BUSY);
    EXPECT(es8374_wake(&d), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(es8374_volume(&d, -1), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8374_volume(&d, 101), XIAOTAI_ERR_INVALID_ARG);
    assert(!count);
    EXPECT(es8374_volume(&d, 0), 0);
    EXPECT(es8374_volume(&d, 100), 0);
    EXPECT(es8374_volume(&d, 50), 0);
    EXPECT(es8374_dac_mute(&d, true), 0);
    EXPECT(es8374_dac_mute(&d, false), 0);
    const uint16_t changes[] = {0x38c0, 0x3800, 0x3860, 0x3620, 0x3600};
    assert(count == COUNT(changes) && !memcmp(trace, changes, sizeof(changes)));
    count = 0;
    EXPECT(es8374_standby(&d), 0);
    assert(d.state == ES8374_STANDBY && count == COUNT(stop) && !memcmp(trace, stop, sizeof(stop)));
    inactive();
    count = 0;
    EXPECT(es8374_wake(&d), 0);
    assert(count == COUNT(init)+1 && trace[16] == 0x3860 && trace[count-1] == 0x3600);
    assert(d.state == ES8374_ACTIVE && !d.muted);
    close_ok();

    es8374_config_t fast = cfg;
    fast.rate_hz = 48000;
    fast.mclk_hz = 12288000;
    count = delays = 0;
    EXPECT(es8374_driver.open(&d, query, &bus, &fast), 0);
    assert(delays == 2 && d.muted);
    EXPECT(es8374_standby(&d), 0);
    count = delays = 0;
    EXPECT(es8374_wake(&d), 0);
    assert(delays == 2 && d.state == ES8374_ACTIVE && d.muted);
    assert(count == COUNT(init) && !memcmp(trace, init, sizeof(init)));
    close_ok();

    bus.address = 0x11;
    for (int i = 0; i < 100; ++i) {
        es8374_config_t alt = {0x11, 8000, 2048000, 24, ES8374_MASTER, ES8374_LEFT_JUSTIFIED};
        count = 0;
        EXPECT(es8374_driver.open(&d, query, &bus, &alt), 0);
        assert(trace[5] == 0x0f84 && trace[6] == 0x1001 && trace[7] == 0x1101);
        EXPECT(es8374_standby(&d), 0);
        close_ok();
    }
    bus.address = cfg.address;
}

static void faults(void)
{
    for (size_t i = 1; i <= COUNT(init); ++i) {
        count = 0;
        first = i;
        second = i + 1;
        EXPECT(es8374_driver.open(&d, query, &bus, &cfg), XIAOTAI_ERR_TIMEOUT);
        assert(count == i + COUNT(stop) && !memcmp(trace+i, stop, sizeof(stop)));
        assert(d.state == ES8374_CLOSE_ONLY && d.bus == &bus);
        inactive();
        close_ok();
    }
    count = 0;
    first = 7;
    EXPECT(es8374_driver.open(&d, query, &bus, &cfg), XIAOTAI_ERR_TIMEOUT);
    assert(!d.bus && d.state == ES8374_CLOSED);
    for (size_t i = 1; i <= COUNT(stop); ++i) {
        open_ok();
        first = i;
        second = i+1;
        EXPECT(es8374_close(&d), XIAOTAI_ERR_TIMEOUT);
        assert(count == COUNT(stop) && d.state == ES8374_CLOSE_ONLY);
        inactive();
        count = 0;
        EXPECT(es8374_close(&d), XIAOTAI_ERR_TIMEOUT);
        close_ok();
    }
    open_ok();
    first = 1;
    EXPECT(es8374_volume(&d, 100), XIAOTAI_ERR_TIMEOUT);
    assert(d.attenuation == 192 && d.state == ES8374_CLOSE_ONLY);
    close_ok();
    open_ok();
    first = 1;
    EXPECT(es8374_dac_mute(&d, false), XIAOTAI_ERR_TIMEOUT);
    assert(d.muted && d.state == ES8374_CLOSE_ONLY);
    close_ok();
    open_ok();
    first = 2;
    EXPECT(es8374_standby(&d), XIAOTAI_ERR_TIMEOUT);
    assert(d.state == ES8374_CLOSE_ONLY);
    close_ok();
    open_ok();
    EXPECT(es8374_dac_mute(&d, false), 0);
    EXPECT(es8374_standby(&d), 0);
    count = 0;
    first = COUNT(init)+1;
    EXPECT(es8374_wake(&d), XIAOTAI_ERR_TIMEOUT);
    assert(d.state == ES8374_STANDBY);
    EXPECT(es8374_wake(&d), 0);
    close_ok();
}

int main(void)
{
    reject_inputs();
    controls();
    faults();
    return 0;
}
