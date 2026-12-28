// SPDX-License-Identifier: MIT
#include "chip_suite.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/pwm.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include "bus_host.h"
#include "xiaotai_kv_host.h"
#include "xiaotai/port/os.h"
#include <string.h>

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
    xiaotai_i2c_t *a = NULL, *b = NULL, *other = NULL;
    assert(i2c->open(1, XIAOTAI_I2C_MAX_HZ, &other) == XIAOTAI_OK);
    assert(other);
    a = other;
    assert(i2c->open(0, 0, &a) == XIAOTAI_ERR_INVALID_ARG && a == other);
    assert(i2c->open(0, XIAOTAI_I2C_MIN_HZ - 1, &a) == XIAOTAI_ERR_NOT_SUPPORTED && a == other);
    assert(i2c->open(0, XIAOTAI_I2C_MAX_HZ + 1, &a) == XIAOTAI_ERR_NOT_SUPPORTED && a == other);
    assert(i2c->open(0, 100000, &a) == 0 && i2c->open(0, 400000, &b) == 0);
    uint8_t x = 0, y = 0;
    assert(i2c->transfer(a, 8, NULL, 0, NULL, 0, 0) == XIAOTAI_ERR_INVALID_SIZE);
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
    /* Controller 0 is still locked. Controller 1 must reach its own wire. */
    assert(i2c->transfer(other, 8, NULL, 0, &y, 1, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(i2c->close(other) == XIAOTAI_OK);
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

    /* GPIO 1.1 input bias: NO_PULL / PULL_UP / PULL_DOWN, invalid args, rollback, IRQ. */
    xiaotai_gpio_t *sent = (xiaotai_gpio_t *)(uintptr_t)0x1234U;
    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_NO_PULL, 1, 100, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);
    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_PULL_UP, 1, 100, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);
    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_PULL_DOWN, 1, 100, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);
    assert(gpio->open(2, 5, 0, 100, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);
    assert(gpio->open(BUS_PINS, XIAOTAI_GPIO_INPUT_PULL_UP, 0, 100, &sent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);

    /* Backend setup failure (NOT_SUPPORTED / hardware fail) rolls back pin reservation. */
    bus_host_pin_fail(2, XIAOTAI_ERR_NOT_SUPPORTED);
    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_PULL_UP, 0, 100, &sent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);
    bus_host_pin_fail(2, XIAOTAI_FAIL);
    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0, 100, &sent) == XIAOTAI_FAIL &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0x1234U);

    uint32_t lvl = 2;
    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_NO_PULL, 0, 100, &d) == XIAOTAI_OK && d);
    assert(bus_host_pin_dir(2) == XIAOTAI_GPIO_INPUT_NO_PULL);
    assert(gpio->write(d, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(gpio->read(d, &lvl, 0) == XIAOTAI_OK && lvl == 0);
    assert(gpio->close(d) == XIAOTAI_OK);

    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_PULL_UP, 0, 100, &d) == XIAOTAI_OK && d);
    assert(bus_host_pin_dir(2) == XIAOTAI_GPIO_INPUT_PULL_UP);
    assert(gpio->read(d, &lvl, 0) == XIAOTAI_OK && lvl == 1);
    assert(gpio->write(d, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    /* Pull-up input supports TASK edge subscription. */
    assert(gpio->subscribe(d, XIAOTAI_GPIO_RISING, XIAOTAI_GPIO_TASK, irq, &calls) == XIAOTAI_OK);
    calls = 0;
    bus_host_edge(2, 0);
    bus_host_edge(2, 1);
    while (!calls)
        xiaotai_delay_ms(1);
    assert(gpio->unsubscribe(d, 1000) == XIAOTAI_OK && calls == 1);
    assert(gpio->close(d) == XIAOTAI_OK);

    assert(gpio->open(2, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0, 100, &d) == XIAOTAI_OK && d);
    assert(bus_host_pin_dir(2) == XIAOTAI_GPIO_INPUT_PULL_DOWN);
    assert(gpio->read(d, &lvl, 0) == XIAOTAI_OK && lvl == 0);
    assert(gpio->write(d, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(gpio->close(d) == XIAOTAI_OK);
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
    /* Bound virtual pins reject GPIO 1.1 pull directions with NOT_SUPPORTED, no handle acquired. */
    xiaotai_gpio_t *vsent = (xiaotai_gpio_t *)(uintptr_t)0x5678U;
    assert(gpio->open(base + 1, XIAOTAI_GPIO_INPUT_NO_PULL, 0, 100, &vsent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           vsent == (xiaotai_gpio_t *)(uintptr_t)0x5678U);
    assert(gpio->open(base + 1, XIAOTAI_GPIO_INPUT_PULL_UP, 0, 100, &vsent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           vsent == (xiaotai_gpio_t *)(uintptr_t)0x5678U);
    assert(gpio->open(base + 1, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0, 100, &vsent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           vsent == (xiaotai_gpio_t *)(uintptr_t)0x5678U);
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
static void test_pwm_config(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_PWM);
    assert(cap->features & XIAOTAI_PWM_CONFIG);
    assert(cap->ops_size >= sizeof(xiaotai_pwm_config_ops_t));
    const xiaotai_pwm_config_ops_t *p = cap->ops;
    xiaotai_pwm_t *d = NULL, *other = NULL;
    uint32_t hz, ppm;
    xiaotai_pwm_config_t cfg = {0};
    assert(!p->open_config(0, &cfg, &d) && !bus_host_level(0));
    assert(!p->base.set(d, 5000, 123456, &hz, &ppm) && ppm == 123456);
    assert(!p->base.close(d) && !bus_host_level(0));

    cfg = (xiaotai_pwm_config_t){.active_low = 1, .explicit_route = 1,
                                 .timer = 0, .channel = 2, .resolution_bits = 8};
    bus_host_pin_fail(0, XIAOTAI_FAIL);
    assert(p->open_config(0, &cfg, &d) == XIAOTAI_FAIL);
    assert(!p->open_config(0, &cfg, &d) && bus_host_level(0));
    cfg.timer = 1;
    assert(p->open_config(1, &cfg, &other) == XIAOTAI_ERR_BUSY && !other);
    cfg.timer = cfg.channel = 0;
    assert(p->open_config(1, &cfg, &other) == XIAOTAI_ERR_BUSY && !other);
    assert(!p->base.open(1, &other) && !p->base.close(other));
    assert(!p->base.set(d, 5000, 0, &hz, &ppm) && bus_host_level(0));
    assert(!p->base.set(d, 5000, 100000, &hz, &ppm) && ppm == 101563);
    assert(p->base.set(d, 5000, 1, &hz, &ppm) == XIAOTAI_ERR_NOT_SUPPORTED && ppm == 101563);
    assert(!p->base.set(d, 5000, 1000000, &hz, &ppm) && !bus_host_level(0));
    assert(p->close_at(d, 2) == XIAOTAI_ERR_INVALID_ARG);
    bus_host_pin_fail(0, XIAOTAI_FAIL);
    assert(p->close_at(d, 1) == XIAOTAI_FAIL);
    assert(p->base.open(0, &other) == XIAOTAI_ERR_BUSY);
    assert(p->base.set(d, 5000, 0, &hz, &ppm) == XIAOTAI_ERR_INVALID_STATE);
    assert(!p->close_at(d, 1) && bus_host_level(0));
    assert(bus_host_pin_dir(0) == XIAOTAI_GPIO_OUTPUT);
    assert(!p->open_config(0, &cfg, &d) && !p->close_at(d, 0) && !bus_host_level(0));
    assert(!p->open_config(0, &cfg, &d) && !p->base.close(d) && bus_host_level(0));

    cfg.timer = cfg.channel = 7;
    assert(!p->open_config(0, &cfg, &d) && !p->base.close(d));
    cfg.channel = 8;
    assert(p->open_config(0, &cfg, &d) == XIAOTAI_ERR_NOT_FOUND);
    cfg.timer = UINT32_MAX;
    cfg.channel = 0;
    assert(p->open_config(0, &cfg, &d) == XIAOTAI_ERR_NOT_FOUND);
    assert(!p->base.open(0, &d) && !p->close_at(d, 1) && bus_host_level(0));
    const xiaotai_pwm_config_t invalid[] = {
        {.active_low = 2}, {.explicit_route = 2}, {.channel = 1}, {.timer = 1},
        {.resolution_bits = 32},
    };
    assert(p->open_config(0, NULL, &d) == XIAOTAI_ERR_INVALID_ARG);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        assert(p->open_config(0, &invalid[i], &d) == XIAOTAI_ERR_INVALID_ARG);
}

static void test_pwm(void)
{
    assert(chip_check_cap(xiaotai_chip_query(XIAOTAI_CHIP_PWM), XIAOTAI_CHIP_PWM, 1U) == XIAOTAI_OK);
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
typedef struct {
    const xiaotai_kv_ro_ops_t *ops;
    xiaotai_err_t result;
    char out[32];
} kvro_holder_t;

static void *kvro_holder_thread(void *arg)
{
    kvro_holder_t *h = (kvro_holder_t *)arg;
    h->result = h->ops->get_str("launcher", "wifi", "ssid", h->out, sizeof(h->out), UINT32_MAX);
    return NULL;
}

static void test_kv_ro(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_KV_RO);
    assert(cap != NULL && chip_check_cap(cap, XIAOTAI_CHIP_KV_RO, 0U) == XIAOTAI_OK);
    assert(cap->features == 0U && cap->limit == BUS_KV_RO_LIMIT);
    const xiaotai_kv_ro_ops_t *kv = (const xiaotai_kv_ro_ops_t *)cap->ops;

    xiaotai_kv_ro_host_clear();
    assert(xiaotai_kv_init() == XIAOTAI_OK);
    assert(xiaotai_kv_set_str("wifi", "ssid", "DefaultKvShouldNotLeak", 1000U) == XIAOTAI_OK);

    assert(xiaotai_kv_ro_host_set_str("launcher", "wifi", "ssid", "LauncherHost") == XIAOTAI_OK);
    assert(xiaotai_kv_ro_host_set_str("launcher", "wifi", "empty", "") == XIAOTAI_OK);
    assert(xiaotai_kv_ro_host_set_str("factory", "wifi", "ssid", "FactoryHost") == XIAOTAI_OK);

    char max_str[BUS_KV_RO_LIMIT];
    memset(max_str, 'A', BUS_KV_RO_LIMIT - 1U);
    max_str[BUS_KV_RO_LIMIT - 1U] = '\0';
    assert(xiaotai_kv_ro_host_set_str("factory", "prov", "maxstr", max_str) == XIAOTAI_OK);

    char over_str[BUS_KV_RO_LIMIT + 1U];
    memset(over_str, 'B', BUS_KV_RO_LIMIT);
    over_str[BUS_KV_RO_LIMIT] = '\0';
    assert(xiaotai_kv_ro_host_set_str("factory", "prov", "over", over_str) == XIAOTAI_OK);

    char buf[64], untouched[64];
    memset(buf, 0x5A, sizeof(buf));
    memset(untouched, 0x5A, sizeof(untouched));

    /* Argument validation leaves out unchanged. */
    assert(kv->get_str(NULL, "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", NULL, "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", NULL, buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "ssid", NULL, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, 0U, 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(memcmp(buf, untouched, sizeof(buf)) == 0);

    /* Never falls back to default KV even when partition == "nvs". */
    assert(kv->get_str("nvs", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(kv->get_str("missing", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(kv->get_str("launcher", "other", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(kv->get_str("launcher", "wifi", "other", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(memcmp(buf, untouched, sizeof(buf)) == 0);

    /* Exact capacity boundary & empty string boundary. */
    assert(kv->get_str("launcher", "wifi", "ssid", buf, 12U, 100U) == XIAOTAI_ERR_INVALID_SIZE);
    assert(memcmp(buf, untouched, sizeof(buf)) == 0);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, 13U, 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "LauncherHost") == 0);

    memset(buf, 0x5A, sizeof(buf));
    assert(kv->get_str("launcher", "wifi", "empty", buf, 1U, 100U) == XIAOTAI_OK);
    assert(buf[0] == '\0' && (unsigned char)buf[1] == 0x5AU);

    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "FactoryHost") == 0);

    /* Limit boundary: == limit OK, > limit INVALID_SIZE preserving out. */
    char big[BUS_KV_RO_LIMIT + 16U];
    memset(big, 0x42, sizeof(big));
    assert(kv->get_str("factory", "prov", "over", big, sizeof(big), 100U) == XIAOTAI_ERR_INVALID_SIZE);
    for (size_t i = 0U; i < sizeof(big); ++i) assert((unsigned char)big[i] == 0x42U);
    assert(kv->get_str("factory", "prov", "maxstr", big, BUS_KV_RO_LIMIT, 100U) == XIAOTAI_OK);
    assert(memcmp(big, max_str, BUS_KV_RO_LIMIT) == 0);

    /* Backend failure preserves out. */
    memset(buf, 0x5A, sizeof(buf));
    xiaotai_kv_ro_host_fail(XIAOTAI_FAIL);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_FAIL);
    assert(memcmp(buf, untouched, sizeof(buf)) == 0);
    xiaotai_kv_ro_host_fail(XIAOTAI_OK);

    /* P1-1: Concurrent lock contention honors timeout_ms (0 poll & finite ms) and preserves out. */
    kvro_holder_t holder = {.ops = kv, .result = XIAOTAI_FAIL};
    xiaotai_kv_ro_host_gate(false);
    pthread_t th;
    assert(pthread_create(&th, NULL, kvro_holder_thread, &holder) == 0);
    assert(xiaotai_kv_ro_host_wait_held(1000U));

    memset(buf, 0x5A, sizeof(buf));
    const int64_t t0 = xiaotai_time_us();
    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 0U) == XIAOTAI_ERR_TIMEOUT);
    assert((xiaotai_time_us() - t0) / 1000 < 200);
    assert(memcmp(buf, untouched, sizeof(buf)) == 0);

    const int64_t t1 = xiaotai_time_us();
    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 25U) == XIAOTAI_ERR_TIMEOUT);
    const int64_t dt_ms = (xiaotai_time_us() - t1) / 1000;
    assert(dt_ms >= 15 && dt_ms < 500);
    assert(memcmp(buf, untouched, sizeof(buf)) == 0);

    xiaotai_kv_ro_host_gate(true);
    assert(pthread_join(th, NULL) == 0);
    assert(holder.result == XIAOTAI_OK && strcmp(holder.out, "LauncherHost") == 0);
    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "FactoryHost") == 0);

    xiaotai_kv_ro_host_clear();
    xiaotai_kv_host_clear();
}
int main(void)
{
    unsigned ids[] = {XIAOTAI_CHIP_DISCOVERY, XIAOTAI_CHIP_SYSTEM, XIAOTAI_CHIP_NETWORK,
                      XIAOTAI_CHIP_STORAGE,   XIAOTAI_CHIP_HTTP,   XIAOTAI_CHIP_MQTT,
                      XIAOTAI_CHIP_KV_RO,     XIAOTAI_CHIP_I2C,    XIAOTAI_CHIP_SPI,
                      XIAOTAI_CHIP_GPIO,      XIAOTAI_CHIP_PWM};
    for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++) {
        unsigned id = ids[i];
        assert(chip_check_cap(xiaotai_chip_query(id), id, 0) == 0);
    }
    assert(xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY)->minor >= 3U);
    const xiaotai_chip_cap_t *gcap = xiaotai_chip_query(XIAOTAI_CHIP_GPIO);
    assert(chip_check_cap(gcap, XIAOTAI_CHIP_GPIO, 1U) == XIAOTAI_OK);
    assert((gcap->features & XIAOTAI_GPIO_PULL) != 0U);
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION));
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_KWS));
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_AUDIO_READY));
    assert(chip_check_cap(xiaotai_chip_query(XIAOTAI_CHIP_PCM), XIAOTAI_CHIP_PCM, 2) == 0);
    assert(!xiaotai_chip_query(UINT32_MAX));
    gpio = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    test_admission();
    test_pwm();
    test_pwm_config();
    test_i2c();
    test_spi();
    test_gpio();
    test_bridge();
    test_kv_ro();
}
