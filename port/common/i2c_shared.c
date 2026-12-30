// SPDX-License-Identifier: MIT
#include "i2c_internal.h"
#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
#endif
#include <stdlib.h>

_Static_assert(sizeof(xiaotai_i2c_config_t) == 24, "I2C v1.1 config prefix");

enum { CACHE = 8, PINNED = 16, TEMP = CACHE + PINNED };
typedef struct {
    bus_i2c_device dev;
    unsigned refs;
    bool retiring;
} entry;

typedef struct {
    xiaotai_mutex_t lock;
    bool initialized, stopping, stuck;
    bool dvp_pinned, csi_pinned;
    unsigned refs, victim;
    xiaotai_i2c_config_t route;
    entry devices[TEMP + 1];
} controller;

// Static internal RAM. The registry initializes locks once and only ever
// tries a controller lock, never waits on it or performs hardware I/O.
#ifndef BUS_I2C_PORTS
#define BUS_I2C_PORTS BUS_PORTS
#endif
_Static_assert(BUS_I2C_PORTS > 0 && BUS_I2C_PORTS <= BUS_PORTS, "invalid I2C capacity");
static controller controllers[BUS_I2C_PORTS];

struct xiaotai_i2c {
    controller *bus;
    xiaotai_i2c_t *parent;
    entry *device;
    uint32_t hz, children;
    bool closing;
};

static int rate(uint32_t hz)
{
    if (!hz) return XIAOTAI_ERR_INVALID_ARG;
    return hz < XIAOTAI_I2C_MIN_HZ || hz > XIAOTAI_I2C_MAX_HZ ? XIAOTAI_ERR_NOT_SUPPORTED : 0;
}

static bool valid(uint32_t a) { return a >= 8 && a <= 0x77; }

static int manage(controller *c)
{
    if (!c->initialized) {
        int err = xiaotai_mutex_init(&c->lock);
        if (err) return err;
        c->initialized = true;
    }
    return xiaotai_mutex_lock(&c->lock, 0) ? 0 : XIAOTAI_ERR_BUSY;
}

static int open_route(xiaotai_i2c_config_t r, bool assembled, xiaotai_i2c_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    int err = rate(r.hz);
    if (err) return err;
    if (r.controller >= BUS_I2C_PORTS) return XIAOTAI_ERR_NOT_FOUND;
    if (!assembled && (!i2c_valid_pin(r.sda) || !i2c_valid_pin(r.scl)))
        return XIAOTAI_ERR_NOT_FOUND;
    controller *c = &controllers[r.controller];
    xiaotai_i2c_t *h = calloc(1, sizeof(*h));
    if (!h) return XIAOTAI_ERR_NO_MEM;
    h->bus = c;
    h->hz = r.hz;
    err = bus_registry_lock();
    if (err) goto fail;
    err = manage(c);
    if (err) {
        bus_registry_unlock();
        goto fail;
    }
    if (c->stopping) err = XIAOTAI_ERR_BUSY;
    else if (c->stuck) err = XIAOTAI_ERR_INVALID_STATE;
    else if (c->refs) {
        if (!assembled && (c->route.sda != r.sda || c->route.scl != r.scl || c->route.pullup != r.pullup))
            err = XIAOTAI_ERR_BUSY;
    } else {
        if (assembled) err = i2c_default_route(r.controller, &r);
        if (!err) err = bus_reserve_route((int)r.sda, (int)r.scl, -1);
    }
    bus_registry_unlock();
    if (!err && !c->refs) {
        err = i2c_start(&r);
        if (err) bus_release_i2c_pins(r.sda, r.scl);
        else c->route = r;
    }
    if (!err) ++c->refs;
    xiaotai_mutex_unlock(&c->lock);
fail:
    if (err) free(h);
    else *out = h;
    return err;
}

static int open_config(const xiaotai_i2c_config_t *cfg, xiaotai_i2c_t **out)
{
    if (!cfg || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_i2c_config_t r = *cfg;
    r.struct_size = sizeof(r);
    if (r.sda == r.scl || r.pullup > 1) return XIAOTAI_ERR_INVALID_ARG;
    return open_route(r, false, out);
}

static int open_bus(uint32_t port, uint32_t hz, xiaotai_i2c_t **out)
{
    xiaotai_i2c_config_t r = {sizeof(r), port, 0, 0, hz, 1};
    return open_route(r, true, out);
}

static int camera_begin(uint32_t port, uint32_t ms, bool dvp)
{
    bus_budget b = budget_start(ms);
    if (port >= BUS_I2C_PORTS) return XIAOTAI_ERR_NOT_FOUND;
    controller *c = &controllers[port];
    int err = bus_registry_lock();
    if (err) return err;
    bool initialized = c->initialized;
    bus_registry_unlock();
    if (!initialized) return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&c->lock, remaining(b))) return XIAOTAI_ERR_TIMEOUT;
    if (expired(b)) err = XIAOTAI_ERR_TIMEOUT;
    else if (c->stopping) err = XIAOTAI_ERR_BUSY;
    // A stuck bus still allows an existing DVP binding to drain.
    else if (!c->refs || (c->stuck && !(dvp && c->dvp_pinned))) err = XIAOTAI_ERR_INVALID_STATE;
    if (err) xiaotai_mutex_unlock(&c->lock);
    return err;
}

int i2c_csi_begin(uint32_t port) { return camera_begin(port, XIAOTAI_WAIT_FOREVER, false); }

void i2c_csi_end(uint32_t port, bool bind)
{
    if (port >= BUS_I2C_PORTS) return;
    controller *c = &controllers[port];
    if (bind) c->csi_pinned = true;
    xiaotai_mutex_unlock(&c->lock);
}

#ifdef BUS_DVP_CAPTURE
int dvp_bus_begin(uint32_t port, uint32_t ms) { return camera_begin(port, ms, true); }

void dvp_bus_end(uint32_t port, bool bound)
{
    if (port >= BUS_I2C_PORTS) return;
    controller *c = &controllers[port];
    c->dvp_pinned = bound;
    xiaotai_mutex_unlock(&c->lock);
}
#endif

static int teardown(int err) { return err == XIAOTAI_ERR_BUSY ? XIAOTAI_FAIL : err; }

static int remove_entry(entry *e)
{
    e->retiring = true;
    int err = teardown(i2c_detach(&e->dev));
    if (!err) *e = (entry){0};
    return err;
}

static int drain(controller *c, bool all)
{
    int first = 0;
    for (unsigned i = 0; i <= TEMP; ++i) {
        entry *e = &c->devices[i];
        if (e->refs || !e->dev.hz || (!all && !e->retiring)) continue;
        int err = remove_entry(e);
        if (!first) first = err;
    }
    return first;
}

// Pinned handles share one native device per key. After the idle cache
// fills, reserve the temporary slot *before* creating an overflow device.
// A failed explicit close retains its reference, so drain cannot touch it.
static int obtain(controller *c, uint32_t a, uint32_t hz, bool pin, entry **out)
{
    entry *slot = NULL;
    for (unsigned i = 0; i < TEMP; ++i) {
        entry *e = &c->devices[i];
        if (e->dev.address == a && e->dev.hz == hz) {
            if (e->retiring) return XIAOTAI_ERR_BUSY;
            *out = e;
            return 0;
        }
        if (!slot && !e->dev.hz && (pin == (i >= CACHE))) slot = e;
    }
    if (!slot) {
        if (pin) return XIAOTAI_ERR_NO_MEM;
        slot = &c->devices[TEMP];
        if (slot->dev.hz) return XIAOTAI_ERR_BUSY;
    }
    bus_i2c_device dev = {a, hz, NULL};
    int err = i2c_attach(c->route.controller, &dev);
    if (err) return err;
    slot->dev = dev;
    *out = slot;
    return 0;
}

static int bus_only(xiaotai_i2c_t *h)
{
    if (!h) return XIAOTAI_ERR_INVALID_ARG;
    return h->parent || h->closing ? XIAOTAI_ERR_INVALID_STATE : 0;
}

static int open_device(xiaotai_i2c_t *h, uint32_t a, uint32_t hz, xiaotai_i2c_t **out)
{
    if (!out || !valid(a)) return XIAOTAI_ERR_INVALID_ARG;
    int err = bus_only(h);
    if (err) return err;
    if (!hz) hz = h->hz;
    if ((err = rate(hz))) return err;
    controller *c = h->bus;
    if (!xiaotai_mutex_lock(&c->lock, 0)) return XIAOTAI_ERR_BUSY;
    xiaotai_i2c_t *d = NULL;
    if (c->stuck) err = XIAOTAI_ERR_INVALID_STATE;
    else if (!(d = calloc(1, sizeof(*d)))) err = XIAOTAI_ERR_NO_MEM;
    else {
        err = drain(c, false);
        if (!err) err = obtain(c, a, hz, true, &d->device);
        if (!err) {
            ++d->device->refs;
            ++h->children;
            d->bus = c;
            d->parent = h;
            d->hz = hz;
            *out = d;
        } else free(d);
    }
    xiaotai_mutex_unlock(&c->lock);
    return err;
}

static int release_cached(xiaotai_i2c_t *h)
{
    int err = bus_only(h);
    if (err) return err;
    controller *c = h->bus;
    if (!xiaotai_mutex_lock(&c->lock, 0)) return XIAOTAI_ERR_BUSY;
    err = c->stuck ? XIAOTAI_ERR_INVALID_STATE : drain(c, true);
    xiaotai_mutex_unlock(&c->lock);
    return err;
}

static int close_handle(xiaotai_i2c_t *h)
{
    if (!h) return XIAOTAI_ERR_INVALID_ARG;
    controller *c = h->bus;
    if (!xiaotai_mutex_lock(&c->lock, 0)) return XIAOTAI_ERR_BUSY;
    if (h->children || (!h->parent && c->refs == 1 && (c->dvp_pinned || c->csi_pinned))) {
        xiaotai_mutex_unlock(&c->lock);
        return XIAOTAI_ERR_BUSY;
    }
    h->closing = true;
    int err = 0;
    if (h->parent) {
        if (h->device->refs > 1) --h->device->refs;
        else err = remove_entry(h->device);
        if (!err) --h->parent->children;
    } else {
        if (c->refs == 1) {
            c->stopping = true;
            err = drain(c, true);
            if (!err) err = teardown(i2c_stop(c->route.controller));
            if (!err) {
                bus_release_i2c_pins(c->route.sda, c->route.scl);
                c->stopping = c->stuck = false;
            }
        }
        if (!err) --c->refs;
    }
    xiaotai_mutex_unlock(&c->lock);
    if (!err) free(h);
    return err;
}

static int enter(controller *c, bus_budget b, bool recovery)
{
    if (!xiaotai_mutex_lock(&c->lock, remaining(b))) return XIAOTAI_ERR_TIMEOUT;
    if (!expired(b) && (recovery || !c->stuck)) return 0;
    int err = c->stuck && !recovery ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT;
    xiaotai_mutex_unlock(&c->lock);
    return err;
}

static int finish(controller *c, bus_budget b, int err)
{
    if ((err == XIAOTAI_ERR_TIMEOUT || err == XIAOTAI_FAIL) && !i2c_idle(&c->route))
        c->stuck = true;
    return expired(b) ? XIAOTAI_ERR_TIMEOUT : err;
}

// Promote successful overflow transactions by rotating idle entries. A
// pinned entry is never evicted, and a failed victim remains quarantined.
static int finish_temporary(controller *c, bool promote)
{
    entry *temp = &c->devices[TEMP];
    if (promote) {
        for (unsigned i = 0; i < CACHE; ++i) {
            entry *victim = &c->devices[c->victim++ % CACHE];
            if (victim->refs) continue;
            int err = remove_entry(victim);
            if (err) {
                temp->retiring = true;
                return err;
            }
            *victim = *temp;
            *temp = (entry){0};
            return 0;
        }
    }
    return remove_entry(temp);
}

static int transfer(xiaotai_i2c_t *h, uint32_t a, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t m, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    if (!h || !valid(a) || (n && !tx) || (m && !rx)) return XIAOTAI_ERR_INVALID_ARG;
    if (h->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (h->device && h->device->dev.address != a) return XIAOTAI_ERR_INVALID_ARG;
    if ((!n && !m) || n > BUS_BYTES || m > BUS_BYTES - n) return XIAOTAI_ERR_INVALID_SIZE;
    controller *c = h->bus;
    int err = enter(c, b, false);
    if (err) return err;
    entry *e = h->device;
    if (!e) {
        err = drain(c, false);
        if (!err) err = obtain(c, a, h->hz, false, &e);
    }
    if (!err) {
        err = expired(b) ? XIAOTAI_ERR_TIMEOUT :
              i2c_wire(c->route.controller, &e->dev, tx, n, rx, m, remaining(b));
        err = finish(c, b, err);
        if (e == &c->devices[TEMP]) {
            int cleanup = finish_temporary(c, !err);
            if (!err) err = cleanup;
        }
    }
    xiaotai_mutex_unlock(&c->lock);
    return err;
}

static int probe(xiaotai_i2c_t *h, uint32_t a, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    int err = bus_only(h);
    if (err) return err;
    if (!valid(a)) return XIAOTAI_ERR_INVALID_ARG;
    controller *c = h->bus;
    err = enter(c, b, false);
    if (err) return err;
    err = i2c_ping(c->route.controller, a, h->hz, remaining(b));
    err = finish(c, b, err);
    xiaotai_mutex_unlock(&c->lock);
    return err;
}

static int recover(xiaotai_i2c_t *h, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    int err = bus_only(h);
    if (err) return err;
    controller *c = h->bus;
    err = enter(c, b, true);
    if (err) return err;
    if (c->stuck) {
        err = i2c_reset(c->route.controller);
        if (!err && !i2c_idle(&c->route)) err = XIAOTAI_FAIL;
        if (expired(b)) err = XIAOTAI_ERR_TIMEOUT;
        if (!err) c->stuck = false;
    }
    xiaotai_mutex_unlock(&c->lock);
    return err;
}

const xiaotai_i2c_ops_t bus_i2c = {open_bus, transfer, close_handle};
const xiaotai_i2c_shared_ops_t bus_i2c_shared = {
    {open_bus, transfer, close_handle}, open_config, probe, open_device, release_cached, recover
};
