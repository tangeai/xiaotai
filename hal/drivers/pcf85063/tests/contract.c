// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../pcf85063.h"

struct xiaotai_i2c {
    uint8_t reg[11];
};

static struct xiaotai_i2c bus;
static pcf85063_t dev;
static pcf85063_config_t cfg;
static xiaotai_chip_cap_t cap;
static xiaotai_i2c_ops_t ops;
static bool absent;
static bool force_ctrl1_corrupt_after_reset;
static unsigned calls, fail_at, soft_resets, cal_reads, cal_writes;
static int fail_code;

#define CHECK(expr, expected) do { int rc_ = (expr); assert(rc_ == (expected)); } while (0)
#define TIMEOUT_MS 23U

static int forbidden_open(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)controller;
    (void)hz;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int forbidden_close(xiaotai_i2c_t *handle)
{
    (void)handle;
    assert(false);
    return XIAOTAI_FAIL;
}

static const xiaotai_chip_cap_t *query(uint32_t id);

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == PCF85063_I2C_ADDR && ms == TIMEOUT_MS && tx && n >= 1U);
    assert(n + len <= cap.limit);
    assert(rx ? (n == 1U && len >= 1U) : (n >= 2U && len == 0U));
    const unsigned reg = tx[0];
    assert(reg + (n - 1U) + len <= sizeof(b->reg));

    /* Verify reentrancy guard on every bus call. */
    CHECK(pcf85063_driver.open(&dev, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_BUSY);
    CHECK(pcf85063_close(&dev), XIAOTAI_ERR_BUSY);
    pcf85063_time_t tmp = { 0 };
    CHECK(pcf85063_read(&dev, &tmp, TIMEOUT_MS), XIAOTAI_ERR_BUSY);

    ++calls;
    if (calls == fail_at)
        return fail_code;

    if (rx) {
        if (reg == 0x04U && len == 7U)
            ++cal_reads;
        memcpy(rx, b->reg + reg, len);
        return XIAOTAI_OK;
    }

    if (reg == 0x04U && n == 8U) {
        /* Calendar writes must happen with STOP=1 (datasheet section 7.2.1.1). */
        assert((b->reg[0] & 0x20U) != 0U);
        ++cal_writes;
    }
    for (unsigned i = 1U; i < n; ++i) {
        const unsigned idx = reg + i - 1U;
        if (idx == 0x00U && tx[i] == 0x58U) {
            ++soft_resets;
            b->reg[0x00] = force_ctrl1_corrupt_after_reset ? 0x08U : 0x00U;
            b->reg[0x01] = 0x00U;
            b->reg[0x02] = 0x00U;
            b->reg[0x04] |= 0x80U; /* OS set to 1 by software reset */
        } else if (idx == 0x00U) {
            b->reg[0x00] = (uint8_t)(tx[i] & (uint8_t)~0x58U);
        } else {
            b->reg[idx] = tx[i];
        }
    }
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return absent ? NULL : &cap;
}

static void reset_env(void)
{
    memset(&bus, 0, sizeof(bus));
    memset(&dev, 0, sizeof(dev));
    cfg = (pcf85063_config_t)PCF85063_CONFIG_DEFAULT;
    ops = (xiaotai_i2c_ops_t){ forbidden_open, transfer, forbidden_close };
    cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(cap),
        .id = XIAOTAI_CHIP_I2C,
        .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 8U,
        .ops_size = sizeof(ops),
        .ops = &ops
    };
    absent = false;
    force_ctrl1_corrupt_after_reset = false;
    calls = fail_at = soft_resets = cal_reads = cal_writes = 0U;
    fail_code = XIAOTAI_ERR_TIMEOUT;
}

static int start(void)
{
    return pcf85063_driver.open(&dev, query, &bus, &cfg, TIMEOUT_MS);
}

static void test_args_and_caps(void)
{
    reset_env();
    assert(strcmp(pcf85063_driver.model, "PCF85063") == 0);

    CHECK(pcf85063_driver.open(NULL, query, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_driver.open(&dev, NULL, &bus, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_driver.open(&dev, query, NULL, &cfg, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_driver.open(&dev, query, &bus, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    cfg.address = 0x50U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0xA2U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0x151U;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = PCF85063_I2C_ADDR;
    cfg.cap_sel = (pcf85063_cap_t)2;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    cfg.cap_sel = PCF85063_CAP_7PF;
    cfg.clkout = (pcf85063_clkout_t)8;
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG);
    assert(calls == 0U);

    bool stopped = false;
    pcf85063_time_t t = { 2026, 12, 31, 4, 18, 30, 0 };
    int8_t off = 0;
    bool coarse = false;
    uint8_t ram = 0U;
    CHECK(pcf85063_oscillator_stopped(NULL, &stopped, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_oscillator_stopped(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_read(NULL, &t, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_read(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_write(NULL, &t, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_write(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_set_offset(NULL, 0, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_get_offset(NULL, &off, &coarse, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_get_offset(&dev, NULL, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_ram_read(NULL, &ram, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_ram_read(&dev, NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_ram_write(NULL, 0U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_soft_reset(NULL, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_close(NULL), XIAOTAI_ERR_INVALID_ARG);

    /* Closed state rejection. */
    CHECK(pcf85063_oscillator_stopped(&dev, &stopped, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_read(&dev, &t, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_write(&dev, &t, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_set_offset(&dev, 0, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_get_offset(&dev, &off, &coarse, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_ram_read(&dev, &ram, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_ram_write(&dev, 1U, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_soft_reset(&dev, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    CHECK(pcf85063_close(&dev), XIAOTAI_OK);
    assert(calls == 0U);

    /* Capability table checks. */
    reset_env();
    absent = true;
    CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    absent = false;
#define REJECT_CAP(field, val) do { \
    reset_env(); (field) = (val); CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED); \
    assert(calls == 0U && dev.state == PCF85063_CLOSED && dev.bus == NULL); \
} while (0)
    REJECT_CAP(cap.struct_size, sizeof(cap) - 1U);
    REJECT_CAP(cap.id, XIAOTAI_CHIP_SPI);
    REJECT_CAP(cap.major, 2U);
    REJECT_CAP(cap.limit, 7U);
    REJECT_CAP(cap.ops_size, sizeof(ops) - 1U);
    REJECT_CAP(cap.ops, NULL);
    REJECT_CAP(ops.open, NULL);
    REJECT_CAP(ops.transfer, NULL);
    REJECT_CAP(ops.close, NULL);
#undef REJECT_CAP
}

static void test_open_sanity_and_modes(void)
{
    /* Reserved bits in Control_1 (0x40, 0x10, 0x08, 0xFF) reject wrong device / stuck bus. */
    const uint8_t bad_ctrl1[] = { 0x40U, 0x10U, 0x08U, 0xFFU };
    for (size_t i = 0; i < sizeof(bad_ctrl1); ++i) {
        reset_env();
        bus.reg[0x00] = bad_ctrl1[i];
        CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
        assert(dev.state == PCF85063_CLOSED && dev.bus == NULL);
    }

    /* Warm boot with healthy running 24-hour clock preserves time and OS=0 without reset. */
    reset_env();
    const uint8_t warm[7] = { 0x45U, 0x30U, 0x14U, 0x15U, 0x03U, 0x08U, 0x26U };
    memcpy(bus.reg + 0x04, warm, sizeof(warm));
    cfg = (pcf85063_config_t){ 0 }; /* Zero-init config defaults to 0x51, 7 pF, CLKOUT OFF */
    CHECK(start(), XIAOTAI_OK);
    assert(soft_resets == 0U && bus.reg[0x00] == 0x00U && bus.reg[0x01] == 0x07U);
    /* Double open rejected. */
    CHECK(start(), XIAOTAI_ERR_INVALID_STATE);
    bool stopped = true;
    CHECK(pcf85063_oscillator_stopped(&dev, &stopped, TIMEOUT_MS), XIAOTAI_OK);
    assert(!stopped);
    pcf85063_time_t out = { 0 };
    CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_OK);
    assert(cal_reads == 1U && out.year == 2026U && out.month == 8U && out.day == 15U &&
           out.weekday == 3U && out.hour == 14U && out.minute == 30U && out.second == 45U);
    CHECK(pcf85063_close(&dev), XIAOTAI_OK);

    /* Abnormal prior modes (EXT_TEST, STOP, 12_24) force software reset and OS=1. */
    const uint8_t abnormal[] = { 0x80U, 0x20U, 0x02U };
    for (size_t i = 0; i < sizeof(abnormal); ++i) {
        reset_env();
        bus.reg[0x00] = abnormal[i];
        cfg.cap_sel = PCF85063_CAP_12_5PF;
        cfg.clkout = PCF85063_CLKOUT_1HZ;
        CHECK(start(), XIAOTAI_OK);
        assert(soft_resets == 1U && bus.reg[0x00] == 0x01U && bus.reg[0x01] == 0x06U);
        assert((bus.reg[0x04] & 0x80U) != 0U);
        CHECK(pcf85063_close(&dev), XIAOTAI_OK);
    }

    /* All 8 CLKOUT settings map to hardware COF[2:0] correctly. */
    const uint8_t expected_cof[8] = { 7U, 0U, 1U, 2U, 3U, 4U, 5U, 6U };
    for (unsigned i = 0; i < 8U; ++i) {
        reset_env();
        cfg.clkout = (pcf85063_clkout_t)i;
        CHECK(start(), XIAOTAI_OK);
        assert(bus.reg[0x01] == expected_cof[i]);
        CHECK(pcf85063_close(&dev), XIAOTAI_OK);
    }

    /* Open error injection at each step leaves device cleanly closed for retry. */
    for (unsigned step = 1U; step <= 4U; ++step) {
        reset_env();
        cfg.soft_reset = true;
        fail_at = step;
        fail_code = XIAOTAI_ERR_INVALID_RESPONSE;
        CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
        assert(dev.state == PCF85063_CLOSED && dev.bus == NULL);
    }
    /* Corrupt readback after software reset fails open cleanly. */
    reset_env();
    cfg.soft_reset = true;
    force_ctrl1_corrupt_after_reset = true;
    CHECK(start(), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == PCF85063_CLOSED && dev.bus == NULL);
}

static void test_calendar_and_fault_recovery(void)
{
    reset_env();
    bus.reg[0x04] = 0x80U; /* Cold POR: OS=1 */
    CHECK(start(), XIAOTAI_OK);

    bool stopped = false;
    CHECK(pcf85063_oscillator_stopped(&dev, &stopped, TIMEOUT_MS), XIAOTAI_OK);
    assert(stopped);

    pcf85063_time_t out = { 2021, 1, 1, 5, 1, 2, 3 };
    CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    assert(out.year == 2021U); /* Preserved on error */

    /* Invalid calendar writes rejected with zero bus traffic. */
    const pcf85063_time_t bad[] = {
        { 1999, 1, 1, 0, 0, 0, 0 }, { 2100, 1, 1, 0, 0, 0, 0 },
        { 2024, 0, 1, 0, 0, 0, 0 }, { 2024, 13, 1, 0, 0, 0, 0 },
        { 2024, 1, 0, 0, 0, 0, 0 }, { 2024, 4, 31, 0, 0, 0, 0 },
        { 2023, 2, 29, 0, 0, 0, 0 }, { 2024, 2, 30, 0, 0, 0, 0 },
        { 2024, 1, 1, 7, 0, 0, 0 }, { 2024, 1, 1, 0, 24, 0, 0 },
        { 2024, 1, 1, 0, 0, 60, 0 }, { 2024, 1, 1, 0, 0, 0, 60 }
    };
    const unsigned before = calls;
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i)
        CHECK(pcf85063_write(&dev, &bad[i], TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    assert(calls == before);

    /* Fault injection at each of the 3 write steps marks WRITE_INCOMPLETE and blocks read. */
    const pcf85063_time_t leap = { 2024, 2, 29, 4, 23, 59, 58 };
    for (unsigned step = 1U; step <= 3U; ++step) {
        fail_at = calls + step;
        fail_code = XIAOTAI_ERR_TIMEOUT;
        CHECK(pcf85063_write(&dev, &leap, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
        assert(dev.state == PCF85063_WRITE_INCOMPLETE);
        CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);
    }

    /* Full write recovers from WRITE_INCOMPLETE and clears OS. */
    fail_at = 0U;
    cal_writes = cal_reads = 0U;
    CHECK(pcf85063_write(&dev, &leap, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == PCF85063_READY && cal_writes == 1U && (bus.reg[0x00] & 0x20U) == 0U);
    const uint8_t expected_raw[7] = { 0x58U, 0x59U, 0x23U, 0x29U, 0x04U, 0x02U, 0x24U };
    assert(memcmp(bus.reg + 0x04, expected_raw, sizeof(expected_raw)) == 0);

    CHECK(pcf85063_oscillator_stopped(&dev, &stopped, TIMEOUT_MS), XIAOTAI_OK);
    assert(!stopped);
    CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_OK);
    assert(cal_reads == 1U && out.year == 2024U && out.month == 2U && out.day == 29U &&
           out.weekday == 4U && out.hour == 23U && out.minute == 59U && out.second == 58U);

    /* Unused high bits in Minutes..Months are masked per datasheet without failing. */
    bus.reg[0x05] |= 0x80U;
    bus.reg[0x06] |= 0xC0U;
    bus.reg[0x07] |= 0xC0U;
    bus.reg[0x08] |= 0xF8U;
    bus.reg[0x09] |= 0xE0U;
    CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_OK);
    assert(out.year == 2024U && out.month == 2U && out.day == 29U && out.weekday == 4U &&
           out.hour == 23U && out.minute == 59U && out.second == 58U);

    /* Boundary epochs: 2000-02-29 and 2099-12-31. */
    const pcf85063_time_t edges[] = {
        { 2000, 2, 29, 2, 0, 0, 0 },
        { 2099, 12, 31, 4, 23, 59, 59 }
    };
    for (size_t i = 0; i < sizeof(edges) / sizeof(*edges); ++i) {
        CHECK(pcf85063_write(&dev, &edges[i], TIMEOUT_MS), XIAOTAI_OK);
        CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_OK);
        assert(memcmp(&out, &edges[i], sizeof(out)) == 0);
    }

    /* Corrupted BCD and invalid calendar register combinations return INVALID_RESPONSE. */
    const uint8_t corrupt[][2] = {
        { 0x04U, 0x0AU }, { 0x04U, 0x60U }, { 0x05U, 0x7AU }, { 0x05U, 0x60U },
        { 0x06U, 0x24U }, { 0x06U, 0x0FU }, { 0x07U, 0x00U }, { 0x07U, 0x32U },
        { 0x08U, 0x07U }, { 0x09U, 0x00U }, { 0x09U, 0x13U }, { 0x0AU, 0xA0U },
        { 0x0AU, 0x23U } /* 2023-02-29 invalid non-leap year */
    };
    for (size_t i = 0; i < sizeof(corrupt) / sizeof(*corrupt); ++i) {
        memcpy(bus.reg + 0x04, expected_raw, sizeof(expected_raw));
        bus.reg[corrupt[i][0]] = corrupt[i][1];
        pcf85063_time_t keep = { 2025, 6, 15, 0, 12, 0, 0 };
        CHECK(pcf85063_read(&dev, &keep, TIMEOUT_MS), XIAOTAI_ERR_INVALID_RESPONSE);
        assert(keep.year == 2025U);
    }

    /* Read bus error preserves output. */
    memcpy(bus.reg + 0x04, expected_raw, sizeof(expected_raw));
    fail_at = calls + 1U;
    out.year = 2022U;
    CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(out.year == 2022U);
    fail_at = calls + 1U;
    stopped = true;
    CHECK(pcf85063_oscillator_stopped(&dev, &stopped, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(stopped);
}

static void test_offset_ram_and_soft_reset(void)
{
    reset_env();
    cfg.cap_sel = PCF85063_CAP_12_5PF;
    cfg.clkout = PCF85063_CLKOUT_1024HZ;
    CHECK(start(), XIAOTAI_OK);

    /* Offset bounds and signed two's complement round-trip. */
    CHECK(pcf85063_set_offset(&dev, -65, false, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);
    CHECK(pcf85063_set_offset(&dev, 64, true, TIMEOUT_MS), XIAOTAI_ERR_INVALID_ARG);

    const int8_t values[] = { -64, -1, 0, 1, 63 };
    for (size_t i = 0; i < sizeof(values); ++i) {
        for (int m = 0; m < 2; ++m) {
            const bool coarse_in = (m == 1);
            CHECK(pcf85063_set_offset(&dev, values[i], coarse_in, TIMEOUT_MS), XIAOTAI_OK);
            int8_t off_out = 99;
            bool coarse_out = !coarse_in;
            CHECK(pcf85063_get_offset(&dev, &off_out, &coarse_out, TIMEOUT_MS), XIAOTAI_OK);
            assert(off_out == values[i] && coarse_out == coarse_in);
        }
    }
    /* Partial output pointers in get_offset. */
    int8_t off_only = 0;
    bool mode_only = false;
    CHECK(pcf85063_get_offset(&dev, &off_only, NULL, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(pcf85063_get_offset(&dev, NULL, &mode_only, TIMEOUT_MS), XIAOTAI_OK);
    assert(off_only == 63 && mode_only);

    fail_at = calls + 1U;
    off_only = 12;
    CHECK(pcf85063_get_offset(&dev, &off_only, NULL, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(off_only == 12);

    /* RAM_byte read/write and error preservation. */
    const uint8_t patterns[] = { 0x00U, 0x5AU, 0xA5U, 0xFFU };
    for (size_t i = 0; i < sizeof(patterns); ++i) {
        uint8_t rb = (uint8_t)~patterns[i];
        CHECK(pcf85063_ram_write(&dev, patterns[i], TIMEOUT_MS), XIAOTAI_OK);
        CHECK(pcf85063_ram_read(&dev, &rb, TIMEOUT_MS), XIAOTAI_OK);
        assert(rb == patterns[i]);
    }
    fail_at = calls + 1U;
    uint8_t keep_ram = 0x33U;
    CHECK(pcf85063_ram_read(&dev, &keep_ram, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(keep_ram == 0x33U);

    /* Soft reset sets OS=1 and reapplies Control_1/Control_2. */
    const pcf85063_time_t valid = { 2026, 12, 31, 4, 18, 45, 0 };
    CHECK(pcf85063_write(&dev, &valid, TIMEOUT_MS), XIAOTAI_OK);
    CHECK(pcf85063_soft_reset(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(bus.reg[0x00] == 0x01U && bus.reg[0x01] == 0x05U && bus.reg[0x02] == 0x00U);
    bool stopped = false;
    CHECK(pcf85063_oscillator_stopped(&dev, &stopped, TIMEOUT_MS), XIAOTAI_OK);
    assert(stopped);
    pcf85063_time_t out = { 0 };
    CHECK(pcf85063_read(&dev, &out, TIMEOUT_MS), XIAOTAI_ERR_INVALID_STATE);

    /* Soft reset failure transitions to WRITE_INCOMPLETE, recoverable by retry. */
    fail_at = calls + 2U;
    CHECK(pcf85063_soft_reset(&dev, TIMEOUT_MS), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == PCF85063_WRITE_INCOMPLETE);
    fail_at = 0U;
    CHECK(pcf85063_soft_reset(&dev, TIMEOUT_MS), XIAOTAI_OK);
    assert(dev.state == PCF85063_READY);

    /* Close detaches without bus traffic and allows clean reopen. */
    const unsigned calls_before_close = calls;
    CHECK(pcf85063_close(&dev), XIAOTAI_OK);
    CHECK(pcf85063_close(&dev), XIAOTAI_OK);
    assert(calls == calls_before_close && dev.state == PCF85063_CLOSED && dev.bus == NULL);
    CHECK(start(), XIAOTAI_OK);
    CHECK(pcf85063_close(&dev), XIAOTAI_OK);
}

int main(void)
{
    test_args_and_caps();
    test_open_sanity_and_modes();
    test_calendar_and_fault_recovery();
    test_offset_ram_and_soft_reset();
    return 0;
}
