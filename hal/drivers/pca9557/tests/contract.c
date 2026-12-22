// SPDX-License-Identifier: MIT
#include "../pca9557.h"
#include "bus_host.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

static pca9557_t dev;
static uint8_t regs[] = {0, 0, 0xf0, 0xff};
static unsigned trace[128], count, fail_at;
static int fault;
static bool applied, recurse;
static unsigned delayed, remaining_ms;
static int respond(uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t m, uint32_t ms)
{
    assert(addr == 0x19 && tx && tx[0] < 4);
    unsigned r = tx[0];
    assert((n == 1 && m == 1 && rx) || (n == 2 && !m && r));
    trace[count++ % 128] = m ? r : 0x1000 | (r << 8) | tx[1];
    if (delayed && count == delayed) xiaotai_delay_ms(5);
    if (delayed && count == delayed + 1) remaining_ms = ms;
    if (recurse) {
        recurse = false;
        assert(pca9557_close(&dev) == XIAOTAI_ERR_BUSY);
        assert(pca9557_unbind(&dev, UINT32_MAX) == XIAOTAI_ERR_BUSY);
        assert(pca9557_write(&dev, 1, 1, ms) == XIAOTAI_ERR_BUSY);
    }
    if (count == fail_at && !applied) return fault;
    if (m) *rx = regs[r] ^ (r ? 0 : regs[2]);
    else regs[r] = tx[1];
    return count == fail_at ? fault : 0;
}


static void irq(void *ctx, uint32_t level, uint64_t time)
{
    (void)ctx; (void)level; (void)time;
    assert(false);
}

static void *stress(void *arg)
{
    uint32_t mask = *(uint32_t *)arg;
    for (unsigned j = 0; j < 10000; ++j) {
        int e;
        do {
            e = pca9557_write(&dev, mask, j & 1 ? mask : 0, UINT32_MAX);
        } while (e == XIAOTAI_ERR_BUSY);
        assert(!e);
    }
    return NULL;
}

static void exercise(void)
{
    uint32_t bits = 99;
    assert(pca9557_read(&dev, 4, 1, &bits, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(pca9557_write(&dev, 0, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(pca9557_direction(&dev, 256, 0, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(pca9557_invert(&dev, 1, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(pca9557_write(&dev, 8, 8, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!pca9557_invert(&dev, 0x30, 0x20, 0));
    assert(!pca9557_invert(&dev, 0x10, 0x10, 0));
    assert(!pca9557_read(&dev, PCA_PINS, 0xf0, &bits, 0) && bits == 0x30);
    assert(!pca9557_read(&dev, PCA_LATCH, 7, &bits, 0) && bits == 4);
    fail_at = count + 1;
    fault = XIAOTAI_FAIL; // port maps incomplete transfers to failure
    assert(pca9557_read(&dev, PCA_PINS, 1, &bits, 0) == fault && bits == 4);
    fail_at = count + 4;
    fault = XIAOTAI_ERR_INVALID_RESPONSE;
    assert(pca9557_direction(&dev, 8, 8, 8, 0) == fault);
    assert(regs[1] == 12 && regs[3] == 0xf8);
    assert(!pca9557_direction(&dev, 8, 8, 8, 0));
    applied = true;
    fail_at = count + 3;
    fault = XIAOTAI_ERR_TIMEOUT;
    assert(pca9557_write(&dev, 1, 1, 100) == fault);
    assert(!pca9557_write(&dev, 6, 2, 100) && regs[1] == 11);
    applied = false;
    delayed = count + 1;
    assert(!pca9557_write(&dev, 3, 3, 1000));
    assert(remaining_ms && remaining_ms < 1000);
    delayed = count + 1;
    assert(pca9557_write(&dev, 3, 0, 1) == XIAOTAI_ERR_TIMEOUT);
    assert(count == delayed && regs[1] == 11);
    delayed = 0;

    const xiaotai_gpio_ops_t *g = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    uint32_t base = 0x80000000;
    assert(pca9557_bind(&dev, UINT32_MAX) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!pca9557_bind(&dev, base));
    assert(pca9557_close(&dev) == XIAOTAI_ERR_BUSY);
    assert(dev.provider.configure(&dev, 8, 0, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(dev.provider.configure(&dev, 0, 2, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_gpio_t *pin = NULL;
    fail_at = count + 2;
    assert(g->open(base + 7, 1, 1, 100, &pin) == fault && !pin);
    unsigned start = count;
    recurse = true;
    assert(!g->open(base + 7, 1, 1, 100, &pin) && !recurse);
    unsigned sequence[] = {1, 0x118b, 3, 0x1370};
    assert(count == start + 4 && !memcmp(trace + start, sequence, sizeof(sequence)));
    assert(regs[1] == 139 && regs[3] == 0x70);
    assert(!g->read(pin, &bits, 100) && !bits);
    assert(!g->write(pin, 0, 100) && regs[1] == 11);
    assert(g->subscribe(pin, 1, XIAOTAI_GPIO_TASK, irq, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(pca9557_unbind(&dev, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(pca9557_close(&dev) == XIAOTAI_ERR_BUSY);
    assert(!g->write(pin, 1, 100));
    assert(!g->write(pin, 0, 100));
    assert(!g->close(pin));
    assert(!pca9557_unbind(&dev, 100));
    assert(g->open(base, 0, 0, 100, &pin) == XIAOTAI_ERR_NOT_FOUND);

    pthread_t threads[2];
    uint32_t masks[] = {3, 12};
    for (int j = 0; j < 2; ++j) assert(!pthread_create(threads+j, NULL, stress, masks+j));
    for (int j = 0; j < 2; ++j) assert(!pthread_join(threads[j], NULL));
    assert(regs[1] == 15);
}
int main(void)
{
    const xiaotai_i2c_ops_t *i = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_i2c_t *bus;
    bus_host_i2c(0, respond);
    assert(!i->open(0, 400000, &bus));
    pca9557_config_t cfg = {0x19, 7, 4, 0};
    assert(!strcmp(pca9557_driver.model, "PCA9557"));
    assert(!pca9557_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 100));
    unsigned init[] = {0x13ff, 0x1104, 0x1200, 0x13f8};
    assert(count == 4 && !memcmp(init, trace, sizeof(init)));
    exercise();
    assert(!pca9557_close(&dev));
    cfg.address = 0x20;
    assert(pca9557_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 100) == XIAOTAI_ERR_INVALID_ARG);
    cfg = (pca9557_config_t){.address = 0x19};
    fail_at = count + 2;
    assert(pca9557_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 100) == fault);
    assert(!pca9557_driver.open(&dev, xiaotai_chip_query, bus, &cfg, 100));
    assert(regs[3] == 255 && !regs[1] && !regs[2]);
    assert(!pca9557_close(&dev));
    assert(!i->close(bus));
}
