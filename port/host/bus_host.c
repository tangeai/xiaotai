// SPDX-License-Identifier: MIT
#include "i2c_internal.h"
#include "bus_host.h"
#include "csi_internal.h"
#include "dvp_internal.h"
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>

static pthread_mutex_t registry = PTHREAD_MUTEX_INITIALIZER;
static int take(pthread_mutex_t *m)
{
    int e = pthread_mutex_lock(m);
    if (e == ENOMEM || e == EAGAIN)
        return XIAOTAI_ERR_NO_MEM;
    return e ? XIAOTAI_ERR_INVALID_STATE : 0;
}
static void give(pthread_mutex_t *m)
{
    if (pthread_mutex_unlock(m))
        abort();
}
int bus_registry_lock(void) { return take(&registry); }
void bus_registry_unlock(void) { give(&registry); }

static bus_responder responders[BUS_PORTS];
static atomic_uint clocks[BUS_PORTS], levels[BUS_PINS], dirs[BUS_PINS];
static atomic_int pin_fail_err[BUS_PINS];
void bus_host_i2c(uint32_t port, bus_responder fn)
{
    if (port < BUS_PORTS)
        responders[port] = fn;
}
int csi_device_prepare(uint32_t port, uint32_t hz, bool bind)
{
    int err = i2c_csi_begin(port);
    if (err) return err;
    if (hz != 100000 && hz != 400000) err = XIAOTAI_ERR_NOT_SUPPORTED;
    i2c_csi_end(port, !err && bind);
    return err;
}

bool dvp_controller_exists(uint32_t port) { return port < BUS_PORTS; }

bool i2c_valid_pin(uint32_t pin) { return pin < BUS_PINS; }

int i2c_default_route(uint32_t port, xiaotai_i2c_config_t *r)
{
    r->sda = 2 * port;
    r->scl = r->sda + 1;
    return 0;
}
int i2c_start(const xiaotai_i2c_config_t *r) { (void)r; return 0; }
int i2c_stop(uint32_t port) { (void)port; return 0; }
int i2c_attach(uint32_t port, bus_i2c_device *d) { (void)port; (void)d; return 0; }
int i2c_detach(bus_i2c_device *d) { (void)d; return 0; }
int i2c_wire(uint32_t port, const bus_i2c_device *d, const uint8_t *tx, uint32_t n,
             uint8_t *rx, uint32_t m, uint32_t ms)
{
    bus_responder fn = responders[port];
    return fn ? fn(d->address, tx, n, rx, m, ms) : XIAOTAI_ERR_INVALID_RESPONSE;
}
int i2c_ping(uint32_t port, uint32_t addr, uint32_t hz, uint32_t ms)
{
    const bus_i2c_device dev = {addr, hz, NULL};
    int err = i2c_wire(port, &dev, NULL, 0, NULL, 0, ms);
    return err == XIAOTAI_ERR_INVALID_RESPONSE ? XIAOTAI_ERR_NOT_FOUND : err;
}
bool i2c_idle(const xiaotai_i2c_config_t *r) { (void)r; return true; }
int i2c_reset(uint32_t port) { (void)port; return 0; }
int bus_spi_add(xiaotai_spi_t *d, bool first)
{
    (void)first;
    if (d->cs != UINT32_MAX)
        levels[d->cs] = 1;
    return 0;
}
int bus_spi_remove(xiaotai_spi_t *d, bool last)
{
    (void)d;
    (void)last;
    return 0;
}
uint32_t bus_host_bytes(uint32_t port) { return port < BUS_PORTS ? atomic_load(&clocks[port]) : 0; }
int bus_spi_io(xiaotai_spi_t *d, const xiaotai_spi_segment_t *s, uint32_t count, bus_budget b)
{
    for (uint32_t i = 0; i < count; i++, s++) {
        if (expired(b)) {
            if (d->cs != UINT32_MAX)
                levels[d->cs] = 1;
            return XIAOTAI_ERR_TIMEOUT;
        }
        if (d->cs != UINT32_MAX)
            levels[d->cs] = 0;
        if (s->rx) {
            if (s->tx)
                memcpy(s->rx, s->tx, s->bytes);
            else
                memset(s->rx, 255, s->bytes);
        }
        clocks[d->port] += s->bytes;
        if (d->cs != UINT32_MAX && (s->pulse_cs || expired(b) || i + 1 == count))
            levels[d->cs] = 1;
    }
    return 0;
}
int bus_pin_setup(uint32_t pin, uint32_t dir, uint32_t level)
{
    if (pin >= BUS_PINS)
        return XIAOTAI_ERR_NOT_FOUND;
    const int injected = atomic_exchange(&pin_fail_err[pin], XIAOTAI_OK);
    if (injected != XIAOTAI_OK)
        return injected;
    dirs[pin] = dir;
    if (dir == XIAOTAI_GPIO_INPUT_PULL_UP)
        levels[pin] = 1U;
    else if (dir == XIAOTAI_GPIO_INPUT_PULL_DOWN || dir == XIAOTAI_GPIO_INPUT_NO_PULL)
        levels[pin] = 0U;
    else
        levels[pin] = level;
    return 0;
}
int bus_pin_write(uint32_t pin, uint32_t level)
{
    levels[pin] = level;
    return 0;
}
int bus_pin_read(uint32_t pin, uint32_t *out)
{
    *out = levels[pin];
    return 0;
}
uint32_t bus_host_level(uint32_t pin) { return pin < BUS_PINS ? atomic_load(&levels[pin]) : 0; }
uint32_t bus_host_pin_dir(uint32_t pin) { return pin < BUS_PINS ? atomic_load(&dirs[pin]) : 0; }
void bus_host_pin_fail(uint32_t pin, xiaotai_err_t error)
{
    if (pin < BUS_PINS)
        atomic_store(&pin_fail_err[pin], error);
}
int bus_pin_reset(uint32_t pin)
{
    dirs[pin] = 0;
    levels[pin] = 0;
    return 0;
}
const bus_wave_limits_t bus_wave_limits = {.timers = 8, .channels = 8, .max_bits = 31};
int bus_wave_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *freq, uint32_t *ppm)
{
    if (d->resolution_bits) {
        const uint32_t scale = 1U << d->resolution_bits;
        const uint32_t ticks = ((uint64_t)duty * scale + 499999) / 1000000;
        if (duty && duty < 1000000 && (!ticks || ticks == scale))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        duty = ((uint64_t)ticks * 1000000 + scale / 2) / scale;
    }
    *freq = d->hz = hz;
    *ppm = d->duty = duty;
    levels[d->pin] = (duty == 1000000) ^ d->active_low;
    return 0;
}
int bus_wave_stop(xiaotai_pwm_t *d)
{
    return bus_pin_setup(d->pin, XIAOTAI_GPIO_OUTPUT, d->idle_level);
}

typedef struct {
    xiaotai_gpio_irq_t fn;
    void *ctx;
    uint32_t edges, generation;
    bool running;
} subscription;
typedef struct {
    uint32_t pin, level, generation;
    uint64_t stamp;
} event;
static subscription subs[BUS_PINS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static event queue[32];
static uint32_t head, size, dropped;
static void *dispatch(void *arg)
{
    (void)arg;
    if (take(&lock))
        return NULL;
    for (;;) {
        while (!size)
            if (pthread_cond_wait(&ready, &lock)) {
                give(&lock);
                return NULL;
            }
        event e = queue[head++ % 32];
        size--;
        subscription *s = subs + e.pin;
        if (!s->fn || s->generation != e.generation)
            continue;
        s->running = true;
        xiaotai_gpio_irq_t fn = s->fn;
        void *ctx = s->ctx;
        give(&lock);
        fn(ctx, e.level, e.stamp);
        if (take(&lock))
            return NULL;
        s->running = false;
    }
    return NULL;
}
void bus_host_edge(uint32_t pin, uint32_t level)
{
    if (pin >= BUS_PINS || level > 1)
        return;
    if (take(&lock))
        return;
    subscription *s = subs + pin;
    if (atomic_exchange(&levels[pin], level) != level && s->fn && (s->edges & (level ? 1 : 2))) {
        if (size == 32)
            dropped++;
        else {
            queue[(head + size++) % 32] = (event){pin, level, s->generation, xiaotai_time_us()};
            pthread_cond_signal(&ready);
        }
    }
    give(&lock);
}
int bus_watch(uint32_t pin, uint32_t edges, xiaotai_gpio_irq_t fn, void *ctx)
{
    static bool started;
    int err = take(&lock);
    if (err)
        return err;
    if (!started) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, dispatch, NULL)) {
            give(&lock);
            return XIAOTAI_ERR_NO_MEM;
        }
        pthread_detach(thread);
        started = true;
    }
    subscription *s = subs + pin;
    *s = (subscription){fn, ctx, edges, s->generation + 1, false};
    give(&lock);
    return 0;
}
int bus_unwatch(uint32_t pin, bus_budget b)
{
    int err = take(&lock);
    if (err)
        return err;
    subscription *s = subs + pin;
    s->fn = NULL;
    s->ctx = NULL;
    while (s->running) {
        give(&lock);
        if (!remaining(b))
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
        err = take(&lock);
        if (err)
            return err;
    }
    give(&lock);
    return 0;
}
