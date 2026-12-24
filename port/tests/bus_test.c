// SPDX-License-Identifier: MIT
#include "chip_suite.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include "bus_host.h"
#include "xiaotai/port/os.h"

#include <errno.h>
#include "../common/bus_internal.h"
#include "../esp-idf/include/bus_idf.h"

static unsigned installs;
static int install_service(int flags)
{
    assert(flags == 0);
    return ++installs == 1 ? XIAOTAI_ERR_INVALID_STATE : 0;
}
static void test_admission(void)
{
    assert(bus_check_topology(BUS_I2C_UNKNOWN) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(bus_check_topology(BUS_I2C_MULTI_MASTER) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(bus_check_topology((bus_i2c_topology)99) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!bus_check_topology(BUS_I2C_SINGLE_MASTER));
    bool owned = false;
    assert(bus_claim_irq_service(&owned, install_service) == XIAOTAI_ERR_BUSY && !owned);
    assert(!bus_claim_irq_service(&owned, install_service) && owned);
    assert(!bus_claim_irq_service(&owned, install_service) && installs == 2);
}

static _Thread_local int fail_lock;
static _Thread_local pthread_mutex_t *denied;
int __real_pthread_mutex_lock(pthread_mutex_t *);
int __real_pthread_mutex_unlock(pthread_mutex_t *);
int __wrap_pthread_mutex_lock(pthread_mutex_t *m)
{
    if (fail_lock) {
        int err = fail_lock;
        fail_lock = 0;
        denied = m;
        return err;
    }
    denied = NULL;
    return __real_pthread_mutex_lock(m);
}
int __wrap_pthread_mutex_unlock(pthread_mutex_t *m)
{
    assert(m != denied);
    return __real_pthread_mutex_unlock(m);
}
static const xiaotai_i2c_ops_t *i2c;
static const xiaotai_gpio_ops_t *gpio;
static atomic_int active, hold, calls;
static int respond(unsigned addr, const uint8_t *tx, unsigned n, uint8_t *rx, unsigned m, unsigned ms)
{
    (void)ms;
    assert(addr == 0x20 && n == 1 && m == 1);
    assert(atomic_fetch_add(&active, 1) == 0);
    while (hold)
        xiaotai_delay_ms(1);
    *rx = *tx;
    active--;
    return 0;
}
static void *transactions(void *arg)
{
    for (int i = 0; i < 1000; i++) {
        uint8_t tx = (uint8_t)i, rx = 0;
        assert(i2c->transfer(arg, 0x20, &tx, 1, &rx, 1, UINT32_MAX) == 0 && rx == tx);
    }
    return NULL;
}
static void test_i2c(void)
{
    i2c = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_i2c_t *a = NULL, *b = NULL;
    assert(i2c->open(0, 100000, &a) == 0 && i2c->open(0, 400000, &b) == 0);
    uint8_t x = 0, y = 0;
    assert(i2c->transfer(a, 7, &x, 1, &y, 1, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(i2c->transfer(a, 120, &x, 1, &y, 1, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(i2c->transfer(a, 8, &x, UINT32_MAX, &y, 1, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(i2c->transfer(a, 8, &x, 1, &y, 1, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    bus_host_i2c(0, respond);
    pthread_t t, u;
    hold = 1;
    assert(!pthread_create(&t, NULL, transactions, a));
    while (!active)
        xiaotai_delay_ms(1);
    assert(i2c->transfer(b, 32, &x, 1, &y, 1, 1) == XIAOTAI_ERR_TIMEOUT);
    assert(i2c->close(b) == XIAOTAI_ERR_BUSY);
    hold = 0;
    assert(!pthread_create(&u, NULL, transactions, b));
    assert(!pthread_join(t, NULL) && !pthread_join(u, NULL));
    assert(!i2c->close(a) && !i2c->close(b));
}
static unsigned bytes(void *ctx)
{
    (void)ctx;
    return bus_host_bytes(1);
}
static int select_cs(void *ctx, unsigned state)
{
    *(unsigned *)ctx = state;
    return 0;
}
static void test_spi(void)
{
    unsigned selected = 0;
    chip_spi_fixture_t f = {1, 3, 1000000, &selected, select_cs, bytes};
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_SPI);
    assert(!chip_check_spi(cap, &f) && !selected);
    const xiaotai_spi_ops_t *spi = cap->ops;
    xiaotai_spi_t *d = NULL, *other = NULL;
    assert(!spi->open(1, 3, 3, f.hz, &d));
    assert(spi->open(0, 3, 1, f.hz, &other) == XIAOTAI_ERR_BUSY && !other);
    assert(!spi->open(1, 4, 0, f.hz, &other));
    uint8_t rx = 0;
    xiaotai_spi_segment_t s = {NULL, &rx, 1, 0};
    assert(!spi->transfer(d, &s, 1, 0) && rx == 255 && bus_host_level(3));
    s.bytes = UINT32_MAX;
    assert(spi->transfer(d, &s, 1, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!spi->close(d) && !spi->close(other));
}
static void irq(void *ctx, unsigned level, uint64_t stamp)
{
    assert(ctx == &calls && level == 1 && stamp);
    calls++;
    while (hold)
        xiaotai_delay_ms(1);
}
static void test_gpio(void)
{
    xiaotai_gpio_t *d;
    assert(!gpio->open(2, 0, 0, 100, &d));
    assert(gpio->write(d, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(gpio->subscribe(d, 1, XIAOTAI_GPIO_ISR, irq, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    fail_lock = EAGAIN;
    assert(gpio->subscribe(d, 1, XIAOTAI_GPIO_TASK, irq, &calls) == XIAOTAI_ERR_NO_MEM);
    assert(gpio->unsubscribe(d, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!gpio->subscribe(d, 1, XIAOTAI_GPIO_TASK, irq, &calls));
    assert(gpio->close(d) == XIAOTAI_ERR_BUSY);
    hold = 1;
    calls = 0;
    bus_host_edge(2, 1);
    while (!calls)
        xiaotai_delay_ms(1);
    bus_host_edge(2, 0);
    bus_host_edge(2, 1);
    assert(gpio->unsubscribe(d, 0) == XIAOTAI_ERR_TIMEOUT);
    hold = 0;
    assert(!gpio->unsubscribe(d, 1000) && calls == 1);
    assert(!gpio->close(d));
}
static int write_pin(void *ctx, unsigned offset, unsigned value, unsigned ms)
{
    (void)ms;
    assert(offset == 1);
    *(unsigned *)ctx = value;
    return 0;
}
static int configure(void *ctx, unsigned offset, unsigned dir, unsigned value, unsigned ms)
{
    assert(dir == 1);
    xiaotai_i2c_t *d;
    assert(!i2c->open(0, 100000, &d));
    uint8_t tx = 1, rx;
    assert(!i2c->transfer(d, 32, &tx, 1, &rx, 1, ms));
    assert(!i2c->close(d));
    return write_pin(ctx, offset, value, ms);
}
static int read_pin(void *ctx, unsigned offset, unsigned *out, unsigned ms)
{
    (void)ms;
    assert(offset == 1);
    *out = *(unsigned *)ctx;
    return 0;
}
static void *open_virtual(void *arg)
{
    assert(!gpio->open(0x80000001, 1, 1, UINT32_MAX, arg));
    return NULL;
}
static void test_bridge(void)
{
    unsigned value = 0, level = 0, base = 0x80000000;
    xiaotai_gpio_provider_t p = {4, &value, configure, read_pin, write_pin};
    xiaotai_gpio_binding_t *v, *other = NULL;
    assert(gpio->bind(base, 2, &p, &v) == XIAOTAI_ERR_INVALID_SIZE);
    p.struct_size = sizeof(p);
    assert(gpio->bind(UINT32_MAX, 2, &p, &v) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!gpio->bind(base, 2, &p, &v));
    assert(gpio->bind(base + 1, 1, &p, &other) == XIAOTAI_ERR_BUSY && !other);
    xiaotai_gpio_t *d, *x = NULL;
    // Hold configure inside the I2C responder. The binding must remain
    // pinned, yet the registry must be available to the draining caller.
    pthread_t t;
    hold = 1;
    assert(!pthread_create(&t, NULL, open_virtual, &d));
    while (!active)
        xiaotai_delay_ms(1);
    assert(gpio->unbind(v, 0) == XIAOTAI_ERR_TIMEOUT);
    hold = 0;
    assert(!pthread_join(t, NULL));
    assert(!gpio->read(d, &level, 0) && level == 1);
    assert(gpio->unbind(v, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(gpio->open(base, 0, 0, 0, &x) == XIAOTAI_ERR_BUSY && !x);
    assert(!gpio->write(d, 0, 0) && !value);
    assert(!gpio->close(d) && !gpio->unbind(v, 0));
}
static void test_pwm(void)
{
    const xiaotai_pwm_ops_t *p = xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    xiaotai_pwm_t *d;
    xiaotai_gpio_t *g;
    unsigned hz = 0, ppm = 0;
    d = NULL;
    fail_lock = ENOMEM;
    assert(p->open(0, &d) == XIAOTAI_ERR_NO_MEM && !d);
    assert(!p->open(0, &d) && !bus_host_level(0));
    assert(gpio->open(0, 1, 0, 0, &g) == XIAOTAI_ERR_BUSY);
    assert(!p->set(d, 1, 0, &hz, &ppm) && hz == 1 && ppm == 0);
    assert(!p->set(d, 100, 500000, &hz, &ppm) && hz == 100 && ppm == 500000);
    assert(!p->set(d, 100, 1000000, &hz, &ppm) && bus_host_level(0));
    assert(p->set(d, 100, 1000001, &hz, &ppm) == XIAOTAI_ERR_INVALID_ARG && ppm == 1000000);
    assert(!p->close(d) && !bus_host_level(0));
    assert(!gpio->open(0, 1, 0, 0, &g) && !gpio->write(g, 1, 0) && !gpio->close(g));
}
int main(void)
{
    unsigned ids[] = {XIAOTAI_CHIP_DISCOVERY, XIAOTAI_CHIP_SYSTEM, XIAOTAI_CHIP_NETWORK,
                      XIAOTAI_CHIP_STORAGE,   XIAOTAI_CHIP_HTTP,   XIAOTAI_CHIP_MQTT,
                      XIAOTAI_CHIP_I2C,       XIAOTAI_CHIP_SPI,    XIAOTAI_CHIP_GPIO,
                      XIAOTAI_CHIP_PWM};
    for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++) {
        unsigned id = ids[i];
        assert(chip_check_cap(xiaotai_chip_query(id), id, 0) == 0);
    }
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION));
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_KWS));
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_AUDIO_READY));
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_PCM) && !xiaotai_chip_query(UINT32_MAX));
    gpio = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    test_admission();
    test_pwm();
    test_i2c();
    test_spi();
    test_gpio();
    test_bridge();
}
