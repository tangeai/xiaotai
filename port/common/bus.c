// SPDX-License-Identifier: MIT
#include "bus_internal.h"
#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
#endif
#ifdef BUS_SPI_PANEL
#include "panel_internal.h"
#endif
#include <stdatomic.h>
#include <stdlib.h>

// Registry protects reservations only. Never block on a controller under it.
// Controller locks live for the lifetime of the port, even across last close.
// Rollback and close can release reservations without a second fallible lock.
static atomic_bool pins[BUS_PINS], timers[BUS_PINS], channels[BUS_PINS];
typedef struct {
    xiaotai_mutex_t lock;
    bool initialized, exclusive;
    uint32_t refs;
    atomic_bool panel;
} controller;
// Assembly runs before opening devices. Keep multiplexed signal pins out
// of the native CS/GPIO/PWM namespace for the lifetime of the route.
int bus_reserve_route(int a, int b, int optional)
{
    if (a < 0 || b < 0 || a >= BUS_PINS || b >= BUS_PINS || optional >= BUS_PINS)
        return XIAOTAI_ERR_INVALID_ARG;
    if (pins[a] || pins[b] || (optional >= 0 && pins[optional]))
        return XIAOTAI_ERR_BUSY;
    pins[a] = pins[b] = true;
    if (optional >= 0)
        pins[optional] = true;
    return 0;
}
#if defined(BUS_DVP_CAPTURE) && defined(BUS_CAMERA_DVP)
/* Reserve the whole parallel route atomically against GPIO, SPI and PWM.
 * An external oscillator consumes neither a clock pin nor a timer/channel. */
int dvp_route_claim(const dvp_route_t *r)
{
    int signals[] = {r->data[0], r->data[1], r->data[2], r->data[3], r->data[4], r->data[5],
                     r->data[6], r->data[7], r->vsync, r->href, r->pclk, r->xclk};
    unsigned count = r->xclk < 0 ? 11 : 12;
    if (r->xclk >= 0 && (r->timer >= bus_wave_limits.timers || r->channel >= bus_wave_limits.channels))
        return XIAOTAI_ERR_INVALID_STATE;
    int err = bus_registry_lock();
    if (err) return err;
    for (unsigned i = 0; i < count && !err; ++i) {
        if (signals[i] < 0 || signals[i] >= BUS_PINS) err = XIAOTAI_ERR_INVALID_STATE;
        else if (pins[signals[i]]) err = XIAOTAI_ERR_BUSY;
    }
    if (!err && r->xclk >= 0 && (timers[r->timer] || channels[r->channel])) err = XIAOTAI_ERR_BUSY;
    if (!err) {
        for (unsigned i = 0; i < count; ++i) pins[signals[i]] = true;
        if (r->xclk >= 0) timers[r->timer] = channels[r->channel] = true;
    }
    bus_registry_unlock();
    return err;
}

void dvp_route_release(const dvp_route_t *r)
{
    for (unsigned i = 0; i < 8; ++i) pins[r->data[i]] = false;
    pins[r->vsync] = pins[r->href] = pins[r->pclk] = false;
    if (r->xclk >= 0) pins[r->xclk] = timers[r->timer] = channels[r->channel] = false;
}
#endif
static controller i2c[BUS_PORTS], spi[BUS_PORTS];
static int manage(controller *c)
{
    if (!c->initialized) {
        int err = xiaotai_mutex_init(&c->lock);
        if (err)
            return err;
        c->initialized = true;
    }
    return xiaotai_mutex_lock(&c->lock, 0) ? 0 : XIAOTAI_ERR_BUSY;
}
static int enter(controller *c, bus_budget b)
{
    if (!xiaotai_mutex_lock(&c->lock, remaining(b)))
        return XIAOTAI_ERR_TIMEOUT;
    if (!expired(b))
        return 0;
    xiaotai_mutex_unlock(&c->lock);
    return XIAOTAI_ERR_TIMEOUT;
}
static int leave(controller *c, bus_budget b, int err)
{
    xiaotai_mutex_unlock(&c->lock);
    return expired(b) ? XIAOTAI_ERR_TIMEOUT : err;
}
#if defined(BUS_DVP_CAPTURE) && defined(BUS_CSI_QUEUE)
/* The host sensor shares the same lock as transfers and last-close. */
static bool dvp_pinned[BUS_PORTS];
bool dvp_controller_exists(uint32_t port) { return port < BUS_PORTS; }

int dvp_bus_begin(uint32_t port, uint32_t ms)
{
    controller *c = &i2c[port];
    int err = bus_registry_lock();
    if (err) return err;
    bool ready = c->initialized;
    bus_registry_unlock();
    if (!ready) return XIAOTAI_ERR_INVALID_STATE;
    err = enter(c, budget_start(ms));
    if (err) return err;
    if (c->refs) return XIAOTAI_OK;
    xiaotai_mutex_unlock(&c->lock);
    return XIAOTAI_ERR_INVALID_STATE;
}

void dvp_bus_end(uint32_t port, bool bound)
{
    dvp_pinned[port] = bound;
    xiaotai_mutex_unlock(&i2c[port].lock);
}
#endif

static int i_open(uint32_t port, uint32_t hz, xiaotai_i2c_t **out)
{
    if (!out || !hz)
        return XIAOTAI_ERR_INVALID_ARG;
    if (port >= BUS_PORTS)
        return XIAOTAI_ERR_NOT_FOUND;
    if (hz < 10000 || hz > 1000000)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_i2c_t *d = malloc(sizeof(*d));
    if (!d)
        return XIAOTAI_ERR_NO_MEM;
    *d = (xiaotai_i2c_t){port, hz};
    controller *c = i2c + port;
    int err = bus_registry_lock();
    if (err) {
        free(d);
        return err;
    }
    err = manage(c);
    bus_registry_unlock();
    if (!err) {
        if (!c->refs)
            err = bus_i2c_start(port);
        if (!err)
            c->refs++;
        xiaotai_mutex_unlock(&c->lock);
    }
    if (err)
        free(d);
    else
        *out = d;
    return err;
}
static int i_close(xiaotai_i2c_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    controller *c = i2c + d->port;
    if (!xiaotai_mutex_lock(&c->lock, 0))
        return XIAOTAI_ERR_BUSY;
#if defined(BUS_DVP_CAPTURE) && defined(BUS_CSI_QUEUE)
    if (c->refs == 1 && dvp_pinned[d->port]) {
        xiaotai_mutex_unlock(&c->lock);
        return XIAOTAI_ERR_BUSY;
    }
#endif
    int err = c->refs == 1 ? bus_i2c_stop(d->port) : 0;
    if (!err) {
        c->refs--;
        free(d);
    }
    xiaotai_mutex_unlock(&c->lock);
    return err;
}
static int i_transfer(xiaotai_i2c_t *d, uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx,
                      uint32_t m, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    if (!d || addr < 8 || addr > 119 || (n && !tx) || (m && !rx))
        return XIAOTAI_ERR_INVALID_ARG;
    if ((!n && !m) || n > BUS_BYTES || m > BUS_BYTES - n)
        return XIAOTAI_ERR_INVALID_SIZE;
    controller *c = i2c + d->port;
    int e = enter(c, b);
    if (e)
        return e;
    return leave(c, b, bus_i2c_io(d, addr, tx, n, rx, m, b));
}
const xiaotai_i2c_ops_t bus_i2c = {i_open, i_transfer, i_close};
static int s_open(uint32_t port, uint32_t cs, uint32_t mode, uint32_t hz, xiaotai_spi_t **out)
{
    bool external = cs == XIAOTAI_SPI_CS_EXTERNAL;
    if (!out || !hz || mode > 3)
        return XIAOTAI_ERR_INVALID_ARG;
    if (port >= BUS_PORTS || (!external && cs >= BUS_PINS))
        return XIAOTAI_ERR_NOT_FOUND;
    xiaotai_spi_t *d = malloc(sizeof(*d));
    if (!d)
        return XIAOTAI_ERR_NO_MEM;
    *d = (xiaotai_spi_t){port, cs, hz, mode, NULL};
    controller *c = spi + port;
    int e = bus_registry_lock();
    if (e) {
        free(d);
        return e;
    }
    e = (!external && pins[cs]) ? XIAOTAI_ERR_BUSY : manage(c);
    if (!e && !external)
        pins[cs] = true;
    bus_registry_unlock();
    if (!e) {
        if (c->panel || c->exclusive || (external && c->refs))
            e = XIAOTAI_ERR_BUSY;
        else
            e = bus_spi_add(d, !c->refs);
        if (!e) {
            c->refs++;
            c->exclusive = external;
        }
        xiaotai_mutex_unlock(&c->lock);
        if (e && !external)
            pins[cs] = false;
    }
    if (e)
        free(d);
    else
        *out = d;
    return e;
}
static int s_close(xiaotai_spi_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    controller *c = spi + d->port;
    int e = xiaotai_mutex_lock(&c->lock, 0) ? 0 : XIAOTAI_ERR_BUSY;
    if (!e) {
        e = bus_spi_remove(d, c->refs == 1);
        if (!e) {
            if (!c->exclusive)
                pins[d->cs] = false;
            c->exclusive = false;
            c->refs--;
            free(d);
        }
        xiaotai_mutex_unlock(&c->lock);
    }
    return e;
}
static int s_transfer(xiaotai_spi_t *d, const xiaotai_spi_segment_t *s, uint32_t count, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    if (!d || !s)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!count || count > BUS_BYTES)
        return XIAOTAI_ERR_INVALID_SIZE;
    uint32_t left = BUS_BYTES;
    for (uint32_t i = 0; i < count; i++) {
        if (!s[i].bytes || s[i].bytes > left)
            return XIAOTAI_ERR_INVALID_SIZE;
        left -= s[i].bytes;
        if ((!s[i].tx && !s[i].rx) || s[i].pulse_cs > 1)
            return XIAOTAI_ERR_INVALID_ARG;
        if (s[i].pulse_cs) {
            if (d->cs == XIAOTAI_SPI_CS_EXTERNAL)
                return XIAOTAI_ERR_NOT_SUPPORTED;
            if (i + 1 == count)
                return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    controller *c = spi + d->port;
    int e = enter(c, b);
    if (e)
        return e;
    return leave(c, b, bus_spi_io(d, s, count, b));
}
const xiaotai_spi_ops_t bus_spi = {s_open, s_transfer, s_close};

#ifdef BUS_SPI_PANEL
const xiaotai_spi_panel_ops_t bus_panel = {
    {s_open, s_transfer, s_close}, panel_open, panel_control, panel_init, panel_binding,
    panel_submit, panel_wait, panel_cancel, panel_close,
};

int panel_claim(xiaotai_spi_panel_t *p)
{
    controller *c = spi + p->cfg.controller;
    int err = bus_registry_lock();
    if (err) return err;
    err = manage(c);
    if (!err) {
        if (c->refs || c->panel) err = XIAOTAI_ERR_BUSY;
        for (unsigned i = 0; i < PANEL_PINS; ++i)
            if (p->pins[i] != UINT32_MAX && pins[p->pins[i]]) err = XIAOTAI_ERR_BUSY;
        if (!err) {
            c->panel = true;
            for (unsigned i = 0; i < PANEL_PINS; ++i)
                if (p->pins[i] != UINT32_MAX) pins[p->pins[i]] = true;
        }
        xiaotai_mutex_unlock(&c->lock);
    }
    bus_registry_unlock();
    return err;
}

void panel_unclaim(xiaotai_spi_panel_t *p)
{
    for (unsigned i = 0; i < PANEL_PINS; ++i)
        if (p->pins[i] != UINT32_MAX) pins[p->pins[i]] = false;
    spi[p->cfg.controller].panel = false;
}
#endif

#define VIRTUAL_BASE (1u << 31)
struct xiaotai_gpio_binding {
    const xiaotai_gpio_provider_t *ops;
    uint32_t first, count;
    atomic_uint held[2];
    bool stopping;
    struct xiaotai_gpio_binding *next;
};
struct xiaotai_gpio {
    uint32_t pin, dir;
    bool subscribed;
    xiaotai_gpio_binding_t *binding;
};
static xiaotai_gpio_binding_t *bindings;
static int g_bind(uint32_t first, uint32_t count, const xiaotai_gpio_provider_t *p,
                  xiaotai_gpio_binding_t **out)
{
    if (!p || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    if (p->struct_size < sizeof(*p))
        return XIAOTAI_ERR_INVALID_SIZE;
    if (!p->configure || !p->read || !p->write || first < VIRTUAL_BASE)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!count || count > UINT32_MAX - first || count > BUS_VIRTUAL)
        return XIAOTAI_ERR_INVALID_SIZE;
    int lock_err = bus_registry_lock();
    if (lock_err)
        return lock_err;
    uint32_t total = count;
    for (xiaotai_gpio_binding_t *it = bindings; it; it = it->next) {
        if (first < it->first + it->count && it->first < first + count) {
            bus_registry_unlock();
            return XIAOTAI_ERR_BUSY;
        }
        total += it->count;
    }
    int e = 0;
    if (total > BUS_VIRTUAL)
        e = XIAOTAI_ERR_BUSY;
    else {
        xiaotai_gpio_binding_t *v = calloc(1, sizeof(*v));
        if (!v)
            e = XIAOTAI_ERR_NO_MEM;
        else {
            v->ops = p;
            v->first = first;
            v->count = count;
            atomic_init(&v->held[0], 0);
            atomic_init(&v->held[1], 0);
            v->next = bindings;
            bindings = v;
            *out = v;
        }
    }
    bus_registry_unlock();
    return e;
}
static int g_unbind(xiaotai_gpio_binding_t *v, uint32_t ms)
{
    if (!v)
        return XIAOTAI_ERR_INVALID_ARG;
    bus_budget b = budget_start(ms);
    int err = bus_registry_lock();
    if (err)
        return err;
    v->stopping = true;
    while (v->held[0] || v->held[1]) {
        bus_registry_unlock();
        if (!remaining(b))
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
        if (expired(b))
            return XIAOTAI_ERR_TIMEOUT;
        err = bus_registry_lock();
        if (err)
            return err;
    }
    xiaotai_gpio_binding_t **it = &bindings;
    while (*it != v)
        it = &(*it)->next;
    *it = v->next;
    bus_registry_unlock();
    free(v);
    return 0;
}
// The reservation covers configure through close, including provider calls.
static void drop_pin(xiaotai_gpio_t *d)
{
    // Clearing the bit is the last access to the borrowed binding.
    if (d->binding)
        atomic_fetch_and(&d->binding->held[d->pin / 32], ~(1u << (d->pin % 32)));
    else
        pins[d->pin] = false;
    free(d);
}
static bool gpio_is_pull_input(uint32_t dir)
{
    return dir == XIAOTAI_GPIO_INPUT_NO_PULL || dir == XIAOTAI_GPIO_INPUT_PULL_UP ||
           dir == XIAOTAI_GPIO_INPUT_PULL_DOWN;
}
static bool gpio_is_input(uint32_t dir)
{
    return dir == XIAOTAI_GPIO_INPUT || gpio_is_pull_input(dir);
}
static int g_open(uint32_t pin, uint32_t dir, uint32_t initial, uint32_t ms, xiaotai_gpio_t **out)
{
    bus_budget b = budget_start(ms);
    if (!out || dir > XIAOTAI_GPIO_INPUT_PULL_DOWN ||
        (dir == XIAOTAI_GPIO_OUTPUT ? initial > 1 : initial != 0))
        return XIAOTAI_ERR_INVALID_ARG;
    if (gpio_is_pull_input(dir) && pin >= BUS_PINS)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_gpio_t *d = calloc(1, sizeof(*d));
    if (!d)
        return XIAOTAI_ERR_NO_MEM;
    int e = XIAOTAI_ERR_NOT_FOUND;
    d->dir = dir;
    int lock_err = bus_registry_lock();
    if (lock_err) {
        free(d);
        return lock_err;
    }
    if (pin < BUS_PINS) {
        d->pin = pin;
        e = atomic_exchange(&pins[pin], true) ? XIAOTAI_ERR_BUSY : 0;
    } else
        for (xiaotai_gpio_binding_t *v = bindings; v; v = v->next) {
            uint32_t offset = pin - v->first;
            if (offset >= v->count)
                continue;
            unsigned bit = 1u << (offset % 32);
            if (v->stopping || (v->held[offset / 32] & bit))
                e = XIAOTAI_ERR_BUSY;
            else {
                atomic_fetch_or(&v->held[offset / 32], bit);
                d->binding = v;
                d->pin = offset;
                e = 0;
            }
            break;
        }
    bus_registry_unlock();
    if (e) {
        free(d);
        return e;
    }
    const xiaotai_gpio_provider_t *p = d->binding ? d->binding->ops : NULL;
    if (expired(b))
        e = XIAOTAI_ERR_TIMEOUT;
    else
        e = p ? p->configure(p->ctx, d->pin, dir, initial, remaining(b))
              : bus_pin_setup(pin, dir, initial);
    if (!e && expired(b)) {
        if (!p)
            bus_pin_reset(pin);
        e = XIAOTAI_ERR_TIMEOUT;
    }
    if (e)
        drop_pin(d);
    else
        *out = d;
    return e;
}
static int g_read(xiaotai_gpio_t *d, uint32_t *out, uint32_t ms)
{
    if (!d || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    bus_budget b = budget_start(ms);
    uint32_t level = 2;
    const xiaotai_gpio_provider_t *p = d->binding ? d->binding->ops : NULL;
    int e = p ? p->read(p->ctx, d->pin, &level, remaining(b)) : bus_pin_read(d->pin, &level);
    if (expired(b))
        return XIAOTAI_ERR_TIMEOUT;
    if (e)
        return e;
    if (level > 1)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    *out = level;
    return 0;
}
static int g_write(xiaotai_gpio_t *d, uint32_t level, uint32_t ms)
{
    if (!d || level > 1)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->dir != XIAOTAI_GPIO_OUTPUT)
        return XIAOTAI_ERR_INVALID_STATE;
    bus_budget b = budget_start(ms);
    const xiaotai_gpio_provider_t *p = d->binding ? d->binding->ops : NULL;
    int e = p ? p->write(p->ctx, d->pin, level, remaining(b)) : bus_pin_write(d->pin, level);
    return expired(b) ? XIAOTAI_ERR_TIMEOUT : e;
}
static int g_sub(xiaotai_gpio_t *d, uint32_t edges, uint32_t dispatch, xiaotai_gpio_irq_t fn, void *ctx)
{
    if (!d || !fn || !edges)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->binding || edges > 3 || dispatch != XIAOTAI_GPIO_TASK)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!gpio_is_input(d->dir))
        return XIAOTAI_ERR_INVALID_STATE;
    if (d->subscribed)
        return XIAOTAI_ERR_BUSY;
    int e = bus_watch(d->pin, edges, fn, ctx);
    if (!e)
        d->subscribed = true;
    return e;
}
static int g_unsub(xiaotai_gpio_t *d, uint32_t ms)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!d->subscribed)
        return XIAOTAI_ERR_INVALID_STATE;
    int e = bus_unwatch(d->pin, budget_start(ms));
    if (!e)
        d->subscribed = false;
    return e;
}
static int g_close(xiaotai_gpio_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->subscribed)
        return XIAOTAI_ERR_BUSY;
    int e = d->binding ? 0 : bus_pin_reset(d->pin);
    if (!e)
        drop_pin(d);
    return e;
}
const xiaotai_gpio_ops_t bus_gpio = {g_open, g_read, g_write, g_sub, g_unsub, g_close, g_bind, g_unbind};

static int p_open_config(uint32_t pin, const xiaotai_pwm_config_t *cfg, xiaotai_pwm_t **out)
{
    if (!out || !cfg || cfg->active_low > 1 || cfg->explicit_route > 1 ||
        cfg->resolution_bits > 31 ||
        (!cfg->explicit_route && (cfg->timer || cfg->channel)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (pin >= BUS_PINS)
        return XIAOTAI_ERR_NOT_FOUND;
    const bus_wave_limits_t *limits = &bus_wave_limits;
    if (cfg->timer >= limits->timers || cfg->channel >= limits->channels)
        return XIAOTAI_ERR_NOT_FOUND;
    if (limits->timers > BUS_PINS || limits->channels > BUS_PINS ||
        (limits->fixed_pins && !limits->channels_per_timer) ||
        cfg->resolution_bits > limits->max_bits ||
        (cfg->explicit_route && limits->channels_per_timer &&
         cfg->timer != cfg->channel / limits->channels_per_timer))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    uint32_t timer = cfg->timer, channel = cfg->channel;
    if (limits->fixed_pins) {
        if (!cfg->explicit_route) {
            while (channel < limits->channels && limits->fixed_pins[channel] != pin)
                channel++;
            timer = channel / limits->channels_per_timer;
        }
        if (channel >= limits->channels || limits->fixed_pins[channel] != pin)
            return XIAOTAI_ERR_NOT_FOUND;
    }
    int err = bus_registry_lock();
    if (err)
        return err;
    if (!cfg->explicit_route && !limits->fixed_pins) {
        while (timer < limits->timers && timers[timer])
            timer++;
        while (channel < limits->channels && channels[channel])
            channel++;
    }
    if (timer >= limits->timers || channel >= limits->channels ||
        timers[timer] || channels[channel] || pins[pin]) {
        bus_registry_unlock();
        return XIAOTAI_ERR_BUSY;
    }
    xiaotai_pwm_t *d = calloc(1, sizeof(*d));
    int e = d ? bus_pin_setup(pin, XIAOTAI_GPIO_OUTPUT, cfg->active_low) : XIAOTAI_ERR_NO_MEM;
    if (!e) {
        timers[timer] = channels[channel] = pins[pin] = true;
        d->timer = timer;
        d->channel = channel;
        d->resolution_bits = cfg->resolution_bits;
        d->active_low = cfg->active_low;
        d->pin = pin;
        *out = d;
    } else
        free(d);
    bus_registry_unlock();
    return e;
}
static int p_open(uint32_t pin, xiaotai_pwm_t **out)
{
    return p_open_config(pin, &(xiaotai_pwm_config_t){0}, out);
}
static int p_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *freq, uint32_t *ppm)
{
    if (!d || !freq || !ppm || ppm == freq || !hz || hz > PWM_LIMIT || duty > 1000000)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->closing)
        return XIAOTAI_ERR_INVALID_STATE;
    return bus_wave_set(d, hz, duty, freq, ppm);
}
static int p_close_at(xiaotai_pwm_t *d, uint32_t level)
{
    if (!d || level > 1)
        return XIAOTAI_ERR_INVALID_ARG;
    d->closing = true;
    d->idle_level = level;
    int e = bus_wave_stop(d);
    if (!e) {
        timers[d->timer] = channels[d->channel] = pins[d->pin] = false;
        free(d);
    }
    return e;
}
static int p_close(xiaotai_pwm_t *d)
{
    return p_close_at(d, d ? d->active_low : 0);
}
const xiaotai_pwm_config_ops_t bus_pwm = {
    .base = {p_open, p_set, p_close}, .open_config = p_open_config, .close_at = p_close_at,
};
