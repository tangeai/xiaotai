// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "../ch422g.h"
#include "bus_host.h"

#define CHECK(call, expected) do { int result = (call); assert(result == (expected)); } while (0)
#define OK(call) CHECK(call, XIAOTAI_OK)
#define BAD(call) CHECK(call, XIAOTAI_ERR_INVALID_ARG)
#define STATE(call) CHECK(call, XIAOTAI_ERR_INVALID_STATE)

static xiaotai_i2c_t *bus;
static ch422g_t dev;
static const ch422g_config_t running = {0x11, 0xa5, 9}, input = {0, 0x33, 3};
static const ch422g_config_t scan = {5, 0xab, 0};
static unsigned trace[128], count, fail_at, second;
static bool nested, absent;

static void reset(unsigned first, unsigned next)
{
    count = 0;
    fail_at = first;
    second = next;
}

static void expect(unsigned index, unsigned command)
{
    assert(index < count && trace[index] == command);
}

static int transfer(xiaotai_i2c_t *handle, uint32_t addr, const uint8_t *tx,
                    uint32_t n, uint8_t *rx, uint32_t m, uint32_t timeout)
{
    assert(handle == bus && timeout == 37 && count < 128);
    if (nested) {
        nested = false;
        uint32_t pins;
        CHECK(ch422g_read(&dev, &pins, 37), XIAOTAI_ERR_BUSY);
        CHECK(ch422g_write(&dev, CH422G_OC, 1, 1, 37), XIAOTAI_ERR_BUSY);
        CHECK(ch422g_sleep(&dev, 37), XIAOTAI_ERR_BUSY);
        CHECK(ch422g_wake(&dev, 37), XIAOTAI_ERR_BUSY);
        CHECK(ch422g_close(&dev), XIAOTAI_ERR_BUSY);
        CHECK(ch422g_configure(&dev, &input, 37), XIAOTAI_ERR_BUSY);
    }
    if (addr == 0x26) {
        assert(!tx && !n && rx && m == 1);
        *rx = 0x96;
    } else {
        assert(tx && n == 1 && !rx && !m);
    }
    trace[count++] = (addr << 8) | (tx ? *tx : 0);
    if (count == fail_at) return XIAOTAI_ERR_TIMEOUT;
    return count == second ? XIAOTAI_FAIL : 0;
}

static xiaotai_i2c_ops_t ops = {.transfer = transfer};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 1, .ops_size = sizeof(ops), .ops = &ops
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return absent ? NULL : &cap;
}

#define OPEN(cfg) ch422g_driver.open(&dev, query, bus, cfg, 37)
#define MISSING(field, value) do { \
    field = value; \
    CHECK(OPEN(&running), XIAOTAI_ERR_NOT_SUPPORTED); \
    cap = original; ops = callbacks; absent = false; \
} while (0)

static void discovery(void)
{
    const xiaotai_chip_cap_t original = cap;
    const xiaotai_i2c_ops_t callbacks = ops;
    int cmp = strcmp(ch422g_driver.model, "CH422G");
    assert(!cmp);
    BAD(ch422g_driver.open(NULL, query, bus, &running, 37));
    BAD(ch422g_driver.open(&dev, NULL, bus, &running, 37));
    BAD(ch422g_driver.open(&dev, query, NULL, &running, 37));
    BAD(OPEN(NULL));
    BAD(OPEN((&(ch422g_config_t){2, 0, 0})));
    BAD(OPEN((&(ch422g_config_t){4, 0, 0})));
    BAD(OPEN((&(ch422g_config_t){128, 0, 0})));
    BAD(OPEN((&(ch422g_config_t){0, 256, 0})));
    BAD(OPEN((&(ch422g_config_t){0, 0, 16})));
    MISSING(absent, true);
    MISSING(cap.struct_size, sizeof(cap) - 1);
    MISSING(cap.id, XIAOTAI_CHIP_GPIO);
    MISSING(cap.major, 2);
    MISSING(cap.limit, 0);
    MISSING(cap.ops_size, sizeof(ops) - 1);
    MISSING(cap.ops, NULL);
    MISSING(ops.transfer, NULL);
    assert(!ops.open && !ops.close && !count);
    OK(ch422g_close(&dev));
}

static void rejected(void)
{
    uint32_t pins;
    STATE(ch422g_read(&dev, &pins, 37));
    STATE(ch422g_configure(&dev, &running, 37));
    STATE(ch422g_write(&dev, CH422G_OC, 1, 1, 37));
    STATE(ch422g_sleep(&dev, 37));
    STATE(ch422g_wake(&dev, 37));
}

static void finish(void)
{
    unsigned before = count;
    CHECK(OPEN(&running), XIAOTAI_ERR_BUSY);
    OK(ch422g_close(&dev));
    OK(ch422g_close(&dev));
    assert(dev.state == CH422G_CLOSED && count == before && !dev.bus && !dev.ops);
}

static void sequence(unsigned start)
{
    expect(start, 0x2410);
    expect(start + 1, 0x38a5);
    expect(start + 2, 0x2309);
    expect(start + 3, 0x2411);
}

static void gpio(void)
{
    uint32_t pins = 1234;
    BAD(ch422g_close(NULL));
    BAD(ch422g_read(NULL, &pins, 37));
    BAD(ch422g_sleep(NULL, 37));
    BAD(ch422g_wake(NULL, 37));
    BAD(ch422g_configure(NULL, &input, 37));
    BAD(ch422g_write(NULL, CH422G_IO, 1, 0, 37));
    rejected();
    nested = true;
    OK(OPEN(&running));
    sequence(0);
    CHECK(OPEN(&input), XIAOTAI_ERR_BUSY);
    BAD(ch422g_configure(&dev, NULL, 37));
    BAD(ch422g_configure(&dev, (&(ch422g_config_t){0, 0, 16}), 37));
    BAD(ch422g_read(&dev, NULL, 37));
    BAD(ch422g_write(&dev, CH422G_IO, 0, 0, 37));
    BAD(ch422g_write(&dev, CH422G_IO, 256, 0, 37));
    BAD(ch422g_write(&dev, CH422G_OC, 16, 0, 37));
    BAD(ch422g_write(&dev, CH422G_IO, 1, 2, 37));
    BAD(ch422g_write(&dev, 2, 1, 0, 37));
    BAD(ch422g_write_pin(&dev, CH422G_IO, 8, 1, 37));
    BAD(ch422g_write_pin(&dev, CH422G_OC, 4, 0, 37));
    BAD(ch422g_write_pin(&dev, CH422G_IO, UINT32_MAX, 0, 37));
    BAD(ch422g_write_pin(&dev, CH422G_IO, 0, 2, 37));
    assert(count == 4);
    for (unsigned bank = 0; bank < 2; bank++) {
        unsigned width = bank ? 4 : 8;
        unsigned addr = bank ? 0x2300 : 0x3800;
        OK(ch422g_write(&dev, bank, (1u << width) - 1, 0, 37));
        for (unsigned pin = 0; pin < width; pin++) {
            OK(ch422g_write_pin(&dev, bank, pin, 1, 37));
            expect(count - 1, addr | (1u << pin));
            OK(ch422g_write_pin(&dev, bank, pin, 0, 37));
            expect(count - 1, addr);
        }
    }
    reset(0, 0);
    OK(ch422g_configure(&dev, &input, 37));
    expect(0, 0x2410);
    expect(1, 0x3833);
    expect(2, 0x2303);
    expect(3, 0x2400);
    STATE(ch422g_write_pin(&dev, CH422G_IO, 1, 1, 37));
    nested = true;
    OK(ch422g_write_pin(&dev, CH422G_OC, 3, 1, 37));
    assert(!nested);
    expect(4, 0x230b);
    reset(1, 0);
    CHECK(ch422g_read(&dev, &pins, 37), XIAOTAI_ERR_TIMEOUT);
    assert(pins == 1234);
    nested = true;
    OK(ch422g_read(&dev, &pins, 37));
    assert(!nested);
    expect(1, 0x2600);
    assert(pins == 0x96);
    reset(0, 0);
    OK(ch422g_configure(&dev, &running, 37));
    sequence(0);
    reset(0, 0);
    OK(ch422g_configure(&dev, &scan, 37));
    for (unsigned i = 0; i < 4; i++) expect(i + 1, 0x38ab + i * 256);
    expect(5, 0x2300);
    expect(6, 0x2405);
    const ch422g_config_t next = {0x15, 0xcd, 7};
    for (unsigned step = 3; step <= 5; step++) {
        reset(step, 0);
        CHECK(ch422g_configure(&dev, &next, 37), XIAOTAI_ERR_TIMEOUT);
        expect(step - 1, 0x39cd + (step - 3) * 256);
        assert(count == step + 7 && dev.state == CH422G_ACTIVE);
        expect(step, 0x2410);
        for (unsigned i = 0; i < 4; i++) expect(step + 1 + i, 0x38ab + i * 256);
        expect(step + 5, 0x2300);
        expect(step + 6, 0x2405);
    }
    STATE(ch422g_write_pin(&dev, CH422G_OC, 0, 1, 37));
    STATE(ch422g_read(&dev, &pins, 37));
    finish();
}

static void faults(void)
{
    reset(4, 5);
    CHECK(OPEN(&running), XIAOTAI_ERR_TIMEOUT);
    assert(count == 5 && dev.state == CH422G_CLOSED && !dev.bus);
    for (unsigned i = 1; i <= 4; i++) {
        reset(i, 0);
        CHECK(OPEN(&running), XIAOTAI_ERR_TIMEOUT);
        expect(i, 0x2410);
        expect(i + 1, 0x230f);
        assert(dev.state == CH422G_CLOSED && !dev.bus && !dev.ops);
        OK(ch422g_close(&dev));
        reset(0, 0);
        OK(OPEN(&running));
        reset(i, 0);
        CHECK(ch422g_configure(&dev, &input, 37), XIAOTAI_ERR_TIMEOUT);
        sequence(i);
        assert(count == i + 4 && dev.state == CH422G_ACTIVE);
        OK(ch422g_write(&dev, CH422G_IO, 3, 2, 37));
        expect(count - 1, 0x38a6);
        reset(4, 4 + i);
        CHECK(ch422g_configure(&dev, &running, 37), XIAOTAI_ERR_TIMEOUT);
        assert(count == 4 + i && dev.state == CH422G_CLOSE_ONLY);
        rejected();
        finish();
    }
    reset(0, 0);
    OK(OPEN(&running));
    for (unsigned bank = 0; bank < 2; bank++) {
        reset(1, 0);
        CHECK(ch422g_write(&dev, bank, 1, 0, 37), XIAOTAI_ERR_TIMEOUT);
        expect(1, bank ? 0x2309 : 0x38a5);
        OK(ch422g_write(&dev, bank, 2, 2, 37));
        expect(2, bank ? 0x230b : 0x38a7);
    }
    reset(1, 2);
    CHECK(ch422g_write(&dev, CH422G_OC, 1, 0, 37), XIAOTAI_ERR_TIMEOUT);
    rejected();
    finish();
}

static void power(void)
{
    reset(0, 0);
    OK(OPEN(&running));
    STATE(ch422g_wake(&dev, 37));
    reset(1, 0);
    CHECK(ch422g_sleep(&dev, 37), XIAOTAI_ERR_TIMEOUT);
    expect(0, 0x2491);
    expect(1, 0x2411);
    nested = true;
    OK(ch422g_sleep(&dev, 37));
    assert(!nested && dev.state == CH422G_SLEEP);
    STATE(ch422g_sleep(&dev, 37));
    STATE(ch422g_configure(&dev, &input, 37));
    STATE(ch422g_write(&dev, CH422G_IO, 1, 0, 37));
    uint32_t pins;
    STATE(ch422g_read(&dev, &pins, 37));
    reset(1, 0);
    CHECK(ch422g_wake(&dev, 37), XIAOTAI_ERR_TIMEOUT);
    expect(1, 0x2491);
    nested = true;
    OK(ch422g_wake(&dev, 37));
    assert(!nested);
    expect(2, 0x2411);
    OK(ch422g_sleep(&dev, 37));
    finish();
    reset(0, 0);
    OK(OPEN(&running));
    assert(count == 4 && dev.state == CH422G_ACTIVE);
    sequence(0);
    reset(1, 2);
    CHECK(ch422g_sleep(&dev, 37), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CH422G_CLOSE_ONLY);
    finish();
    reset(0, 0);
    OK(OPEN(&running));
    OK(ch422g_sleep(&dev, 37));
    reset(1, 2);
    CHECK(ch422g_wake(&dev, 37), XIAOTAI_ERR_TIMEOUT);
    expect(0, 0x2411);
    expect(1, 0x2491);
    assert(count == 2 && dev.state == CH422G_CLOSE_ONLY);
    rejected();
    finish();
}

static int respond(uint32_t addr, const uint8_t *tx, uint32_t n,
                   uint8_t *rx, uint32_t m, uint32_t ms)
{
    assert(ms == 63 && count < 128);
    if (addr == 0x26) {
        assert(!tx && !n && rx && m == 1);
        *rx = 0x42;
    } else {
        assert(tx && n == 1 && !rx && !m);
    }
    trace[count++] = (addr << 8) | (tx ? *tx : 0);
    return 0;
}

static void shared(void)
{
    reset(0, 0);
    bus_host_i2c(0, respond);
    OK(ch422g_driver.open(&dev, xiaotai_chip_query, bus, &scan, 63));
    expect(0, 0x2410);
    for (unsigned i = 0; i < 4; i++) expect(i + 1, 0x38ab + i * 256);
    expect(5, 0x2300);
    expect(6, 0x2405);
    OK(ch422g_configure(&dev, &input, 63));
    uint32_t pins = 0;
    OK(ch422g_read(&dev, &pins, 63));
    expect(11, 0x2600);
    assert(count == 12 && pins == 0x42);
    finish();
    bus_host_i2c(0, NULL);
}

int main(void)
{
    const xiaotai_chip_cap_t *real = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    assert(real && (real->features & XIAOTAI_I2C_SHARED));
    const xiaotai_i2c_shared_ops_t *shared_ops = real->ops;
    OK(shared_ops->base.open(0, 400000, &bus));
    discovery();
    gpio();
    faults();
    power();
    shared();
    OK(shared_ops->base.close(bus));
    return 0;
}
