// SPDX-License-Identifier: MIT
#include "../../pca9557/pca9557.h"
#include "../ft6336.h"
#include "bus_host.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

static ft6336_t dev;
static ft6336_config_t cfg = {.address = 0x38,
                              .span_x = 240,
                              .span_y = 320,
                              .width = 240,
                              .height = 320,
                              .mirror_x = true,
                              .swap_xy = true};
static xiaotai_i2c_t *bus;
static uint8_t chip = 0x64, firmware = 0x03, vendor = 0x20, mode, raw[13];
static unsigned step, calls;
static uint8_t regs[4];
static int64_t low, high;
static bool virtual_reset, timing, inject, slow, fail_pin, fail_sub;
static int fail_reg = -1;
static const xiaotai_gpio_ops_t *gpio;
static atomic_bool hold, entered, stop;
static xiaotai_gpio_irq_t handler;

static void delayed(void *ctx, uint32_t level, uint64_t stamp)
{
    atomic_store(&entered, true);
    while (atomic_load(&hold))
        xiaotai_delay_ms(1);
    handler(ctx, level, stamp);
}
static int subscribe(xiaotai_gpio_t *p, uint32_t edges, uint32_t dispatch, xiaotai_gpio_irq_t fn,
                     void *ctx)
{
    assert(p == cfg.irq && edges == XIAOTAI_GPIO_FALLING && dispatch == XIAOTAI_GPIO_TASK);
    if (fail_sub)
        return XIAOTAI_FAIL;
    handler = fn;
    return gpio->subscribe(p, edges, dispatch, delayed, ctx);
}
static int write_pin(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    assert(p == cfg.reset && level <= 1);
    if (level) {
        assert(low && xiaotai_time_us() - low >= 10000 && ms <= 990);
        if (fail_pin) {
            fail_pin = false;
            return XIAOTAI_FAIL;
        }
        high = xiaotai_time_us();
    } else {
        low = xiaotai_time_us();
        high = 0;
    }
    int e = gpio->write(p, level, ms);
    if (!e && timing) {
        if (virtual_reset)
            assert(((regs[1] >> 1) & 1) == level);
        else
            assert(bus_host_level(3) == level);
    }
    return e;
}
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static xiaotai_chip_cap_t cap;
    static xiaotai_gpio_ops_t ops;
    if (id != XIAOTAI_CHIP_GPIO)
        return xiaotai_chip_query(id);
    cap = *xiaotai_chip_query(id);
    ops = *gpio;
    ops.subscribe = subscribe;
    ops.write = write_pin;
    cap.ops = &ops;
    return &cap;
}
static void pulse(void)
{
    bus_host_edge(2, 1);
    bus_host_edge(2, 0);
}
static void wait_for(const atomic_bool *flag)
{
    for (unsigned i = 0; i < 1000 && !atomic_load(flag); i++)
        xiaotai_delay_ms(1);
    assert(atomic_load(flag));
}
static int respond(uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t len, uint32_t ms)
{
    if (addr == 0x19) {
        assert(*tx < 4);
        if (len) {
            assert(n == 1 && len == 1);
            *rx = regs[*tx];
        } else {
            assert(n == 2);
            regs[*tx] = tx[1];
        }
        return 0;
    }
    if (timing)
        assert(high && xiaotai_time_us() - high >= 300000 && ms <= 690);
    if (inject) {
        assert(!ft6336_pending(&dev));
        pulse();
        wait_for(&dev.pending);
    }
    if (slow)
        xiaotai_delay_ms(5);
    assert(addr == 0x38 && n == 1 && ms <= 1000);
    calls++;
    assert(ft6336_close(&dev, 0) == XIAOTAI_ERR_BUSY);
    ft6336_frame_t nested;
    assert(ft6336_read(&dev, &nested, 0) == XIAOTAI_ERR_BUSY);
    assert(ft6336_driver.open(&dev, query, bus, &cfg, 0) == XIAOTAI_ERR_BUSY);
    if (step < 4) {
        const uint8_t regs[] = {0xa3, 0xa6, 0xa8, 0x00}, values[] = {chip, firmware, vendor, mode};
        assert(*tx == regs[step] && len == 1);
        if (*tx == fail_reg)
            return XIAOTAI_FAIL;
        *rx = values[step++];
    } else {
        assert(*tx == 2 && len == 13);
        if (*tx == fail_reg)
            return XIAOTAI_FAIL;
        memcpy(rx, raw, len);
    }
    return 0;
}
static int start(void)
{
    step = 0;
    return ft6336_driver.open(&dev, query, bus, &cfg, 1000);
}
static ft6336_frame_t f;
static void reject(int e)
{
    unsigned char before[sizeof f];
    memcpy(before, &f, sizeof f);
    assert(ft6336_read(&dev, &f, slow ? 2 : 100) == e);
    assert(!memcmp(before, &f, sizeof f));
    assert(ft6336_pending(&dev));
}
static void frames(void)
{
    assert(!start() && ft6336_pending(&dev));
    assert(ft6336_driver.open(&dev, query, bus, &cfg, 0) == XIAOTAI_ERR_INVALID_STATE);
    memset(raw, 255, sizeof raw);
    raw[0] = 0;
    assert(!ft6336_read(&dev, &f, 100) && !f.count && !f.active && !ft6336_pending(&dev));
    unsigned before = calls;
    pulse();
    wait_for(&dev.pending);
    assert(calls == before);
    memset(raw + 1, 0, 6);
    raw[0] = 1;
    inject = true;
    assert(!ft6336_read(&dev, &f, 100) && ft6336_pending(&dev));
    inject = false;
    assert(f.count == 1 && f.active == 1 && f.points[0].event == FT6336_DOWN && f.points[0].x == 0 &&
           f.points[0].y == 239);
    raw[0] = 2;
    raw[1] = 0x40;
    raw[7] = 0x80;
    raw[8] = 239;
    raw[9] = 0x11;
    raw[10] = 63;
    assert(!ft6336_read(&dev, &f, 100) && !ft6336_pending(&dev));
    assert(f.active == 1 && f.count == 2 && f.points[0].event == FT6336_UP &&
           f.points[1].event == FT6336_CONTACT);
    assert(f.points[1].id == 1 && f.points[1].x == 319 && !f.points[1].y);
    raw[2] = 55;
    const uint8_t bad[][2] = {{0, 3}, {0, 0x10}, {7, 0xc0}, {7, 0x10}, {8, 240},
                              {9, 1}, {9, 0x21}, {9, 0xf1}, {10, 64}};
    for (unsigned j = 0; j < sizeof bad / sizeof bad[0]; j++) {
        uint8_t *p = raw + bad[j][0], v = *p;
        *p = bad[j][1];
        reject(XIAOTAI_ERR_INVALID_RESPONSE);
        *p = v;
    }
    fail_reg = 2;
    reject(XIAOTAI_FAIL);
    fail_reg = -1;
    slow = true;
    reject(XIAOTAI_ERR_TIMEOUT);
    slow = false;
    raw[0] = 1;
    assert(!ft6336_read(&dev, &f, 100) && f.count == 1 && !f.active && !f.points[1].id);
    assert(!ft6336_pending(&dev));
}
static void *edges(void *unused)
{
    (void)unused;
    while (!atomic_load(&stop))
        pulse();
    return NULL;
}
static void drain(void)
{
    atomic_store(&entered, false);
    atomic_store(&hold, true);
    pulse();
    wait_for(&entered);
    assert(ft6336_close(&dev, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(start() == XIAOTAI_ERR_INVALID_STATE);
    assert(ft6336_read(&dev, &f, 100) == XIAOTAI_ERR_INVALID_STATE);
    atomic_store(&hold, false);
    assert(!ft6336_close(&dev, 1000) && !ft6336_pending(&dev));
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, edges, NULL));
    for (unsigned i = 0; i < 1000; i++) {
        assert(!start());
        assert(!ft6336_read(&dev, &f, 1000));
        assert(!ft6336_close(&dev, 1000) && !ft6336_pending(&dev));
    }
    atomic_store(&stop, true);
    assert(!pthread_join(thread, NULL));
}
static void resets(void)
{
    assert(!gpio->open(3, XIAOTAI_GPIO_OUTPUT, 1, 100, &cfg.reset));
    assert(ft6336_driver.open(&dev, query, bus, &cfg, 300) == XIAOTAI_ERR_TIMEOUT && !low);
    fail_pin = true;
    assert(start() == XIAOTAI_FAIL && bus_host_level(3));
    timing = true;
    assert(!start() && bus_host_level(3));
    assert(!ft6336_close(&dev, 100) && !gpio->close(cfg.reset));
    pca9557_t ext = {0};
    pca9557_config_t c = {0x19, 2, 2, 0};
    assert(!pca9557_driver.open(&ext, xiaotai_chip_query, bus, &c, 100));
    assert(!pca9557_bind(&ext, 0x80000000));
    assert(!gpio->open(0x80000001, XIAOTAI_GPIO_OUTPUT, 1, 100, &cfg.reset));
    virtual_reset = true;
    assert(!start() && (regs[1] & 2));
    assert(!ft6336_close(&dev, 100) && !gpio->close(cfg.reset));
    assert(!pca9557_unbind(&ext, 100) && !pca9557_close(&ext));
    cfg.reset = NULL;
    timing = false;
}
int main(void)
{
    const xiaotai_i2c_ops_t *i = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    gpio = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    assert(!i->open(0, 100000, &bus));
    bus_host_i2c(0, respond);
    cfg.address = 0x70;
    assert(start() == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg.address = 0x38;
    // CoreS3-SE report (M5GFX #276): CIPHER/FIRMID/VENDID = 64/03/20.
    assert(!start());
    assert(step == 4 && !ft6336_close(&dev, 100));
    const uint8_t bad[][4] = {
        {0x36, 3, 0x20, 0}, {0, 0, 0, 0}, {0xff, 0xff, 0xff, 0xff},
        {0x64, 0, 0x20, 0}, {0x64, 0xff, 0x20, 0}, {0x64, 3, 0, 0},
        {0x64, 3, 0xff, 0}, {0x64, 3, 0x20, 0x40}, {0x64, 3, 0x20, 0xff},
    };
    for (unsigned j = 0; j < sizeof bad / sizeof bad[0]; j++) {
        chip = bad[j][0];
        firmware = bad[j][1];
        vendor = bad[j][2];
        mode = bad[j][3];
        assert(start() == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(!ft6336_pending(&dev) && ft6336_read(&dev, &f, 0) == XIAOTAI_ERR_INVALID_STATE);
    }
    chip = 0x64;
    firmware = 0x10;
    vendor = 0x11;
    mode = 0;
    const uint8_t faults[] = {0xa3, 0xa6, 0xa8, 0x00};
    for (unsigned j = 0; j < sizeof faults; j++) {
        fail_reg = faults[j];
        assert(start() == XIAOTAI_FAIL && step == j);
        assert(!ft6336_pending(&dev) && ft6336_read(&dev, &f, 0) == XIAOTAI_ERR_INVALID_STATE);
        fail_reg = -1;
        assert(!start() && !ft6336_close(&dev, 100));
    }
    firmware = 0x12;
    vendor = 0x42; // Synthetic non-sentinel value, not a module allowlist.
    resets();
    assert(!gpio->open(2, XIAOTAI_GPIO_INPUT, 0, 100, &cfg.irq));
    fail_sub = true;
    assert(start() == XIAOTAI_FAIL && !ft6336_pending(&dev));
    fail_sub = false;
    frames();
    drain();
    assert(!gpio->close(cfg.irq));
    cfg.irq = NULL;
    cfg.left = 4095;
    assert(start() == XIAOTAI_ERR_INVALID_ARG);
    cfg.left = 10;
    cfg.top = 20;
    cfg.span_x = 101;
    cfg.span_y = 201;
    cfg.mirror_y = true;
    cfg.swap_xy = false;
    raw[2] = 110;
    raw[4] = 20;
    assert(!start() && !ft6336_pending(&dev));
    assert(!ft6336_read(&dev, &f, 100) && !f.points[0].x && f.points[0].y == 319);
    raw[2] = 9;
    assert(ft6336_read(&dev, &f, 100) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!ft6336_close(&dev, 100) && !ft6336_close(&dev, 0));
    assert(!i->close(bus));
}
