// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../axp2101.h"
#include <assert.h>
#include <pthread.h>
#include <string.h>

static axp2101_t d;
static uint8_t regs[256], trace[32], reads[32];
static unsigned calls, writes, fail_at, corrupt;
static bool landed;
static int transfer(xiaotai_i2c_t *bus, uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx,
                    uint32_t m, uint32_t ms);
static const xiaotai_i2c_ops_t i2c_ops = {.transfer = transfer};
static xiaotai_chip_cap_t i2c_cap = {.struct_size = sizeof(i2c_cap),
                                     .id = XIAOTAI_CHIP_I2C,
                                     .major = 1,
                                     .limit = 3,
                                     .ops_size = sizeof(i2c_ops),
                                     .ops = &i2c_ops};
static int transfer(xiaotai_i2c_t *bus, uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx,
                    uint32_t m, uint32_t ms)
{
    assert(bus == (void *)regs && addr == 0x34 && ms == 50);
    assert(axp2101_close(&d) == XIAOTAI_ERR_BUSY);
    if ((!n && !m) || n + m > i2c_cap.limit)
        return XIAOTAI_ERR_INVALID_SIZE;
    unsigned r = tx[0];
    reads[calls % 32] = m ? r : 0;
    calls++;
    if (calls == fail_at && !landed)
        return XIAOTAI_FAIL;
    if (m) {
        assert(n == 1 && rx && (m == 1 || (m == 2 && r == 0x34)));
        memcpy(rx, regs + r, m);
        if (calls == corrupt)
            rx[0] ^= 1;
    } else {
        assert(n == 2 && !rx);
        trace[writes++ % 32] = r;
        regs[r] = tx[1];
    }
    return calls == fail_at ? XIAOTAI_FAIL : 0;
}
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    return id == i2c_cap.id ? &i2c_cap : NULL;
}
static axp2101_policy_t fixture = {.max_charge_ma = 1000, .dldo1_ldo_confirmed = true};
static int start(const axp2101_policy_t *p)
{
    return axp2101_driver.open(&d, query, (void *)regs, p, 50);
}
#define INVALID XIAOTAI_ERR_INVALID_ARG
static void lite_rail(void)
{
    regs[0x90] = 0x28;
    regs[0x92] = 0x1e;
    regs[0x93] = 0x1d;
    // Both enable samples must agree before any write.
    for (corrupt = 1; corrupt <= 2; corrupt++) {
        calls = writes = 0;
        assert(axp2101_rail(&d, AXP_ALDO2, 3300, true, 50) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(calls == 2 && !writes && regs[0x90] == 0x28 && regs[0x93] == 0x1d);
    }
    // The selector now comes third. A false match must still be programmed.
    corrupt = 3;
    calls = writes = 0;
    assert(!axp2101_rail(&d, AXP_ALDO2, 3300, true, 50));
    assert(reads[2] == 0x93 && writes == 2 && trace[0] == 0x93 && trace[1] == 0x90);
    assert(regs[0x90] == 0x2a && regs[0x92] == 0x1e && regs[0x93] == 0x1c);

    // Even a genuine match needs a verified write before enable.
    regs[0x90] = 0x28;
    calls = writes = 0;
    corrupt = 5;
    assert(axp2101_rail(&d, AXP_ALDO2, 3300, true, 50) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(calls == 5 && reads[4] == 0x93 && writes == 1 && trace[0] == 0x93 && regs[0x90] == 0x28);
    corrupt = 0;
    assert(!axp2101_close(&d));
    assert(!start(&axp2101_cores3_lite));
    calls = writes = 0;
    assert(!axp2101_rail(&d, AXP_ALDO2, 3300, true, 50));
    const uint8_t sequence[] = {0x90, 0x90, 0x93, 0, 0x93, 0, 0x90};
    assert(calls == sizeof(sequence) && !memcmp(reads, sequence, sizeof(sequence)));
    assert(writes == 2 && trace[0] == 0x93 && trace[1] == 0x90 && regs[0x90] == 0x2a);
}
static void rails(void)
{
    for (unsigned r = 0; r < AXP_RAILS; r++) {
        unsigned bit = 1u << (r == 6 ? 7 : r), reg = r == 6 ? 0x99 : 0x92 + r;
        unsigned max = r == 6 ? 3300 : 3500;
        unsigned bad[] = {0, 499, 501, max - 1, max + 100, 65536 + 500, UINT32_MAX};
        writes = 0;
        for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++)
            assert(axp2101_rail(&d, r, bad[i], true, 50) == INVALID);
        assert(axp2101_rail(&d, 256 + r, 500, true, 50) == INVALID);
        assert(axp2101_rail(&d, r, 500, false, 50) == INVALID);
        assert(!writes);
        regs[0x90] = 255 - bit;
        regs[reg] = 0xa5;
        assert(!axp2101_rail(&d, r, 500, true, 50));
        assert(writes == 2 && trace[0] == reg && trace[1] == 0x90 && regs[reg] == 0xa0 &&
               regs[0x90] == 255);
        assert(!axp2101_rail(&d, r, 500, true, 50));
        assert(axp2101_rail(&d, r, max, true, 50) == XIAOTAI_ERR_INVALID_STATE && writes == 2);
        assert(!axp2101_rail(&d, r, 0, false, 50) && regs[0x90] == 255 - bit);
        assert(!axp2101_rail(&d, r, max, true, 50) && regs[reg] == 0xa0 + (max - 500) / 100);
    }
}
static void faults(void)
{
    // enable reads (x2), selector read, selector write/verify, enable write/verify
    for (int apply = 0; apply < 2; apply++)
        for (unsigned i = 1; i <= 7; i++) {
            regs[0x90] = 2;
            regs[0x92] = 30;
            calls = writes = 0;
            fail_at = i;
            landed = apply;
            assert(axp2101_rail(&d, 0, 1800, true, 50) == XIAOTAI_FAIL);
            if (i <= 2)
                assert(calls == i && !writes);
            if (i < 6)
                assert(regs[0x90] == 2);
            fail_at = 0;
            assert(!axp2101_rail(&d, 0, 1800, true, 50));
            assert(regs[0x90] == 3 && regs[0x92] == 13);
        }
    regs[0x90] = 2;
    regs[0x92] = 30;
    calls = writes = 0;
    corrupt = 5;
    assert(axp2101_rail(&d, 0, 1800, true, 50) == XIAOTAI_ERR_INVALID_RESPONSE && writes == 1 &&
           regs[0x90] == 2);
    corrupt = 0;
    regs[0x92] = 29;
    assert(!axp2101_close(&d));
    assert(start(&fixture) != 0 && writes == 1);
    regs[0x92] = 13;
    assert(!start(&fixture));
}
static void telemetry(void)
{
    writes = 0;
    regs[0] = 40;
    regs[1] = 0x32;
    regs[0x68] = 1;
    regs[0x18] = 8;
    regs[0x30] = 1;
    regs[0xa4] = 93;
    regs[0x34] = 15;
    regs[0x35] = 160;
    uint32_t v = 0;
    assert(!axp2101_read(&d, AXP_PERCENT, &v, 50) && v == 93);
    assert(!axp2101_read(&d, AXP_VBAT_MV, &v, 50) && v == 4000);
    assert(!axp2101_read(&d, AXP_CHARGE_PHASE, &v, 50) && v == 2);
    assert(!axp2101_read(&d, AXP_VBUS_GOOD, &v, 50) && v == 1);
    regs[0x34] = 0x12; // 4768 mV exceeds the operating range
    assert(axp2101_read(&d, AXP_VBAT_MV, &v, 50) == XIAOTAI_ERR_INVALID_RESPONSE && v == 1);
    regs[0x34] = 15;
    for (unsigned i = 1; i <= 4; i++) {
        calls = 0;
        fail_at = i;
        assert(axp2101_read(&d, AXP_VBAT_MV, &v, 50) == XIAOTAI_FAIL && v == 1);
    }
    fail_at = 0;
    regs[0xa4] = 101;
    regs[1] = 7;
    regs[0x34] = 0xff;
    for (unsigned f = 1; f <= 3; f++)
        assert(axp2101_read(&d, f, &v, 50) && v == 1);
    regs[0] = 0;
    assert(axp2101_read(&d, AXP_PERCENT, &v, 50) && v == 1);
    assert(!axp2101_read(&d, AXP_VBUS_GOOD, &v, 50) && !v && !writes);
    regs[0] = 8;
}
static void *stress(void *p)
{
    (void)p;
    for (unsigned i = 0; i < 10000; i++) {
        int e = i % 3 == 0   ? start(&fixture)
                : i % 3 == 1 ? axp2101_rail(&d, 0, 1800, true, 50)
                             : axp2101_close(&d);
        assert(!e || e == XIAOTAI_ERR_BUSY || e == XIAOTAI_ERR_INVALID_STATE);
    }
    return NULL;
}
int main(void)
{
    assert(!strcmp(axp2101_driver.model, "AXP2101"));
    unsigned bad[] = {0, 255, 0x4b, 0x8a};
    for (unsigned i = 0; i < 4; i++) {
        regs[3] = bad[i];
        assert(start(&fixture) == XIAOTAI_ERR_NOT_FOUND);
    }
    for (unsigned i = 0; i < 4; i++) {
        regs[3] = 0x4a + i * 16;
        assert(!start(&fixture));
        assert(!axp2101_close(&d));
        assert(!axp2101_close(&d));
    }
    // AXP_VBAT_MV transfers 1 tx + 2 rx = 3 total bytes; cap.limit == 2 must be rejected.
    i2c_cap.limit = 2;
    calls = 0;
    assert(start(&fixture) == XIAOTAI_ERR_NOT_SUPPORTED && !calls && !d.bus);
    i2c_cap.limit = 3;
    assert(!start(&axp2101_cores3_lite));
    assert(axp2101_rail(&d, 0, 1900, true, 50) == INVALID);
    assert(axp2101_rail(&d, 0, 0, false, 50) == INVALID);
    assert(axp2101_rail(&d, AXP_DLDO1, 2800, true, 50) == INVALID);
    assert(axp2101_charge_limit(&d, 100, 50) == INVALID && !writes);
    lite_rail();
    assert(!axp2101_close(&d));
    for (unsigned i = 0; i < 7; i++)
        fixture.rails[i] = (axp2101_limit_t){500, i == 6 ? 3300 : 3500, true};
    fixture.dldo1_ldo_confirmed = false;
    assert(start(&fixture) == INVALID);
    fixture.dldo1_ldo_confirmed = true;
    assert(!start(&fixture));
    rails();
    faults();
    telemetry();
    for (unsigned i = 1; i <= 5; i++) {
        regs[0x62] = 4;
        calls = 0;
        fail_at = i;
        assert(axp2101_charge_limit(&d, 200, 50) == XIAOTAI_FAIL);
        fail_at = 0;
        assert(!axp2101_charge_limit(&d, 200, 50) && regs[0x62] == 8);
    }
    regs[0x62] = 0xe0;
    regs[0x18] = 10;
    assert(axp2101_charge_limit(&d, 100, 50) == XIAOTAI_ERR_INVALID_STATE);
    regs[0x18] = 8;
    for (unsigned i = 4; i <= 16; i++) {
        assert(!axp2101_charge_limit(&d, i <= 8 ? 25 * i : 200 + 100 * (i - 8), 50));
        assert(regs[0x62] == 0xe0 + i);
    }
    writes = 0;
    unsigned invalid[] = {25, 50, 75, 101, 225, 1001, 65536 + 100};
    for (unsigned i = 0; i < 7; i++)
        assert(axp2101_charge_limit(&d, invalid[i], 50) == INVALID && !writes);
    assert(!axp2101_charge_limit(&d, 0, 50));
    assert(!axp2101_close(&d));
    fixture.max_charge_ma = 200;
    assert(!start(&fixture));
    assert(axp2101_charge_limit(&d, 300, 50) == INVALID);
    pthread_t t[4];
    for (int i = 0; i < 4; i++)
        assert(!pthread_create(t + i, NULL, stress, NULL));
    for (int i = 0; i < 4; i++)
        assert(!pthread_join(t[i], NULL));
    assert(!axp2101_close(&d));
    assert(!start(&fixture));
    regs[16] = 0x32;
    writes = 0;
    assert(axp2101_power_off(&d, 50) && !writes);
    regs[16] = 0x30;
    assert(!axp2101_power_off(&d, 50) && regs[16] == 0x31 && writes == 1);
    assert(axp2101_power_off(&d, 50) && writes == 1);
    assert(!axp2101_close(&d) && writes == 1);
}
