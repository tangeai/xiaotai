// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../qmi8658.h"

static qmi8658_t dev;
static uint8_t regs[256] = {5, 0x42};
static unsigned calls, fail_at, fail_again, delays, writes;
static uint8_t trace[16][2];

static void delay(uint32_t ms)
{
    assert(ms == 20 || ms == 1800 || ms == 50);
    delays++;
}

static qmi8658_config_t cfg = {
    .address = 0x6a, .accel = QMI8658_8G, .gyro = QMI8658_512DPS,
    .odr = 6, .delay_ms = delay, .check_revision = true, .expected_revision = 0x42
};

static int transfer(xiaotai_i2c_t *bus, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t m, uint32_t ms)
{
    assert(bus == (void *)regs && addr == cfg.address && ms == 25);
    int e = qmi8658_close(&dev, 25);
    assert(e == XIAOTAI_ERR_BUSY);
    calls++;
    if (rx) {
        assert(n == 1);
        assert((tx[0] <= 1 && m == 1) || (tx[0] == 0x33 && m == 2) ||
               (tx[0] == 0x35 && m == 12));
        memcpy(rx, regs + tx[0], m);
    } else {
        assert(n == 2 && !m && writes < 16);
        if (writes == 1) assert(delays == 1);
        memcpy(trace[writes], tx, 2);
        writes++;
        regs[tx[0]] = tx[1]; // A write can land even on timeout.
    }
    if (calls == fail_at) return XIAOTAI_ERR_TIMEOUT;
    return calls == fail_again ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 13, .ops_size = sizeof(ops), .ops = &ops
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    return id == cap.id ? &cap : NULL;
}

static int start(void)
{
    calls = delays = writes = 0;
    return qmi8658_driver.open(&dev, query, (void *)regs, &cfg, 25);
}

static void unsupported(xiaotai_chip_cap_t valid)
{
    int e = start();
    assert(e == XIAOTAI_ERR_NOT_SUPPORTED && !calls && !dev.bus);
    cap = valid;
}

static void invalid(void)
{
    int e = qmi8658_driver.open(NULL, query, (void *)regs, &cfg, 25);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = qmi8658_driver.open(&dev, query, (void *)regs, NULL, 25);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    qmi8658_config_t good = cfg;
    cfg.address = 0x16a;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg = good;
    cfg.accel = (qmi8658_accel_t)4;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg = good;
    cfg.gyro = (qmi8658_gyro_t)-1;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg = good;
    cfg.odr = 8;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg = good;
    const xiaotai_i2c_ops_t no_transfer = {0};
    const xiaotai_chip_cap_t valid = cap;
    cap.id = 0;
    unsupported(valid);
    cap.struct_size--;
    unsupported(valid);
    cap.major++;
    unsupported(valid);
    cap.limit = 12;
    unsupported(valid);
    cap.ops_size--;
    unsupported(valid);
    cap.ops = NULL;
    unsupported(valid);
    cap.ops = &no_transfer;
    unsupported(valid);
    regs[0] = 4;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_RESPONSE && !writes);
    regs[0] = 5;
    regs[1] = 0;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_RESPONSE && !writes);
    regs[1] = 0x42;
}

static void rollback(void)
{
    for (fail_at = 1; fail_at <= 7; ++fail_at) {
        int e = start();
        assert(e == XIAOTAI_ERR_TIMEOUT && !dev.bus);
        if (fail_at <= 2) assert(!writes);
        else assert(regs[8] == 0 && regs[3] == 0x0c && calls == fail_at + 2);
    }
    fail_at = 7;
    fail_again = 8;
    int e = start();
    assert(e == XIAOTAI_ERR_TIMEOUT && dev.bus && !dev.active);
    qmi8658_sample_t s;
    e = qmi8658_read(&dev, &s, 25);
    assert(e == XIAOTAI_ERR_INVALID_STATE && calls == 8);
    fail_at = fail_again = 0;
    e = qmi8658_close(&dev, 25);
    assert(!e && !dev.bus);
}

static void sample(void)
{
    const uint8_t expected[][2] = {{0x60, 0xb0}, {2, 0x40}, {3, 0x26}, {4, 0x56}, {8, 3}};
    int e = start();
    assert(!e && dev.revision == 0x42 && calls == 7 && writes == 5);
    assert(memcmp(trace, expected, sizeof(expected)) == 0);
    const uint8_t data[] = {0x80, 0xfe, 0, 0x80, 0xff, 0x7f, 0, 0,
                            0xff, 0xff, 0x34, 0x12, 0x01, 0x80};
    memcpy(regs + 0x33, data, sizeof(data));
    qmi8658_sample_t s;
    e = qmi8658_read(&dev, NULL, 25);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = qmi8658_read(&dev, &s, 25);
    assert(!e && calls == 8);
    assert(s.accel[0] == -32768 && s.accel[1] == 32767 && s.accel[2] == 0);
    assert(s.gyro[0] == -1 && s.gyro[1] == 0x1234 && s.gyro[2] == -32767);
    int16_t t;
    e = qmi8658_temperature(&dev, &t, 25);
    assert(!e && t == -384 && calls == 9);
    fail_at = 10;
    s.accel[0] = 7;
    e = qmi8658_read(&dev, &s, 25);
    assert(e == XIAOTAI_ERR_TIMEOUT && s.accel[0] == 7);
    fail_at = 12;
    e = qmi8658_close(&dev, 25);
    assert(e == XIAOTAI_ERR_TIMEOUT && dev.bus && !dev.active);
    fail_at = 0;
    e = qmi8658_close(&dev, 25);
    assert(!e && !dev.bus && !regs[8] && regs[3] == 0x0c);
    unsigned before = calls;
    e = qmi8658_close(&dev, 25);
    assert(!e && calls == before);
}

int main(void)
{
    invalid();
    rollback();
    sample();
    cfg.address = 0x6b;
    cfg.fast_boot_a = true;
    sample();
    return 0;
}
