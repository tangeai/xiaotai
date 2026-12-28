// SPDX-License-Identifier: MIT
#include "xiaotai/port/i2c.h"
#include "chip_suite.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stddef.h>

/* Two independent controllers, each with one idle cache slot. Inject wire
 * outcomes and teardown failures separately, without a platform SDK. */
enum { LIMIT = 4 };
typedef struct {
    xiaotai_i2c_config_t route;
    unsigned refs, borrowed, busy, stopping, stuck, missing, arbitration_lost;
    unsigned cached, cached_hz, retired, adds, removes, temporary;
    int remove_fault, stop_fault, reset_fault;
    unsigned fixed_probe_hz, resets;
    unsigned queue_ms, wire_ms, clocks, last_hz;
} controller_t;

struct xiaotai_i2c {
    controller_t *port;
    xiaotai_i2c_t *parent;
    unsigned hz, address, children, closing;
};

static controller_t ports[2];
static xiaotai_i2c_t handles[4];

static int rate(uint32_t hz)
{
    if (!hz) return XIAOTAI_ERR_INVALID_ARG;
    if (hz < XIAOTAI_I2C_MIN_HZ || hz > XIAOTAI_I2C_MAX_HZ) return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

static int claim(controller_t *p, xiaotai_i2c_t *parent, uint32_t address, uint32_t hz, xiaotai_i2c_t **out)
{
    if (p->busy) return XIAOTAI_ERR_BUSY;
    for (size_t i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i) {
        if (handles[i].port) continue;
        xiaotai_i2c_t h = {p, parent, hz, address, 0, 0};
        handles[i] = h;
        if (parent) ++parent->children;
        else ++p->refs;
        *out = &handles[i];
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NO_MEM;
}

static int open_config(const xiaotai_i2c_config_t *c, xiaotai_i2c_t **out)
{
    if (!c || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->sda == c->scl || c->pullup > 1) return XIAOTAI_ERR_INVALID_ARG;
    int err = rate(c->hz);
    if (err) return err;
    if (c->controller >= 2) return XIAOTAI_ERR_NOT_FOUND;
    controller_t *p = &ports[c->controller];
    if (p->stopping) return XIAOTAI_ERR_BUSY;
    if (p->stuck) return XIAOTAI_ERR_INVALID_STATE;
    for (unsigned i = 0; i < 2; ++i) {
        const xiaotai_i2c_config_t *r = &ports[i].route;
        if (!ports[i].refs) continue;
        if (i == c->controller) {
            if (r->sda != c->sda || r->scl != c->scl || r->pullup != c->pullup)
                return XIAOTAI_ERR_BUSY;
        } else if (r->sda == c->sda || r->sda == c->scl || r->scl == c->sda || r->scl == c->scl)
            return XIAOTAI_ERR_BUSY;
    }
    err = claim(p, NULL, 0, c->hz, out);
    if (!err && p->refs == 1) {
        p->route = *c;
        p->route.struct_size = sizeof(p->route);
    }
    return err;
}

static int open_bus(uint32_t id, uint32_t hz, xiaotai_i2c_t **out)
{
    xiaotai_i2c_config_t c = {sizeof(c), id, id * 2, id * 2 + 1, hz, 1};
    return open_config(&c, out);
}

static int check_bus(xiaotai_i2c_t *h)
{
    if (!h) return XIAOTAI_ERR_INVALID_ARG;
    return h->closing || h->parent ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
}

static int valid(uint32_t a) { return a >= 0x08 && a <= 0x77; }

static int open_device(xiaotai_i2c_t *h, uint32_t a, uint32_t hz, xiaotai_i2c_t **out)
{
    if (!out || !valid(a)) return XIAOTAI_ERR_INVALID_ARG;
    int err = check_bus(h);
    if (err) return err;
    if (h->port->stuck) return XIAOTAI_ERR_INVALID_STATE;
    if (!hz) hz = h->hz;
    err = rate(hz);
    if (err) return err;
    return claim(h->port, h, a, hz, out);
}

/* Once teardown starts BUSY can no longer mean "nothing changed". */
static int teardown_result(int err)
{
    return err == XIAOTAI_ERR_BUSY ? XIAOTAI_FAIL : err;
}

static int evict(controller_t *p)
{
    if (!p->cached) return XIAOTAI_OK;
    if (p->remove_fault) {
        p->retired = 1;
        return teardown_result(p->remove_fault);
    }
    ++p->removes;
    p->retired = 0;
    p->cached = 0;
    return XIAOTAI_OK;
}

static int release_cached(xiaotai_i2c_t *h)
{
    int err = check_bus(h);
    if (err) return err;
    if (h->port->stuck) return XIAOTAI_ERR_INVALID_STATE;
    return h->port->busy ? XIAOTAI_ERR_BUSY : evict(h->port);
}

static int close_handle(xiaotai_i2c_t *h)
{
    if (!h) return XIAOTAI_ERR_INVALID_ARG;
    controller_t *p = h->port;
    if (p->busy || h->children || (!h->parent && p->refs == 1 && p->borrowed))
        return XIAOTAI_ERR_BUSY;
    h->closing = 1;
    if (h->parent) {
        if (p->remove_fault) return teardown_result(p->remove_fault);
        --h->parent->children;
    } else {
        if (p->refs == 1) {
            p->stopping = 1;
            int err = evict(p);
            if (err) return err;
            if (p->stop_fault) return teardown_result(p->stop_fault);
            p->stopping = 0;
            p->stuck = 0;
        }
        --p->refs;
    }
    h->port = NULL;
    return XIAOTAI_OK;
}

static int wait_bus(controller_t *p, uint32_t ms)
{
    if (p->busy || (ms != UINT32_MAX && (p->queue_ms > ms || p->wire_ms > ms - p->queue_ms)))
        return XIAOTAI_ERR_TIMEOUT;
    return XIAOTAI_OK;
}

static int wire(xiaotai_i2c_t *h, uint32_t a, uint32_t ms, int probing)
{
    controller_t *p = h->port;
    if (p->stuck || h->closing) return XIAOTAI_ERR_INVALID_STATE;
    uint32_t hz = probing && p->fixed_probe_hz ? p->fixed_probe_hz : h->hz;
    if (hz > h->hz) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (wait_bus(p, ms)) return XIAOTAI_ERR_TIMEOUT;
    if (!probing && !h->parent && (p->retired || p->cached != a || p->cached_hz != h->hz)) {
        if (evict(p)) return XIAOTAI_FAIL;
        p->cached = a;
        p->cached_hz = h->hz;
        ++p->adds;
    }
    ++p->clocks;
    p->last_hz = hz;
    int err = XIAOTAI_OK;
    if (p->arbitration_lost) err = XIAOTAI_FAIL;
    else if (p->missing == a) err = probing ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_INVALID_RESPONSE;
    if (!probing && !h->parent && p->temporary) {
        int cleanup = evict(p);
        if (!err) err = cleanup;
    }
    return err;
}

static int probe(xiaotai_i2c_t *h, uint32_t a, uint32_t ms)
{
    int err = check_bus(h);
    if (err) return err;
    return valid(a) ? wire(h, a, ms, 1) : XIAOTAI_ERR_INVALID_ARG;
}

static int transfer(xiaotai_i2c_t *h, uint32_t a, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t m, uint32_t ms)
{
    if (!h || !valid(a) || (h->parent && a != h->address) || (n && !tx) || (m && !rx))
        return XIAOTAI_ERR_INVALID_ARG;
    if ((!n && !m) || n > LIMIT || m > LIMIT - n) return XIAOTAI_ERR_INVALID_SIZE;
    int err = wire(h, a, ms, 0);
    if (!err) {
        for (uint32_t i = 0; i < m; ++i) rx[i] = n ? tx[0] : 0x55;
    }
    return err;
}

static int recover(xiaotai_i2c_t *h, uint32_t ms)
{
    int err = check_bus(h);
    if (err) return err;
    controller_t *p = h->port;
    if (p->busy || p->queue_ms > ms) return XIAOTAI_ERR_TIMEOUT;
    if (!p->stuck) return XIAOTAI_OK;
    if (wait_bus(p, ms)) return XIAOTAI_ERR_TIMEOUT;
    ++p->resets;
    if (p->reset_fault) return p->reset_fault;
    p->stuck = 0;
    return XIAOTAI_OK;
}

static const xiaotai_i2c_shared_ops_t ops = {
    {open_bus, transfer, close_handle}, open_config, probe, open_device, release_cached, recover
};

static void discovery(void)
{
    xiaotai_i2c_shared_ops_t copy = ops;
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_I2C, 1, 1, 0, XIAOTAI_I2C_SHARED,
                              LIMIT, sizeof(copy), &copy};
    assert(chip_check_cap(&cap, XIAOTAI_CHIP_I2C, 1) == XIAOTAI_OK);
    cap.minor = 0;
    assert(chip_check_cap(&cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 1;
    --cap.ops_size;
    assert(chip_check_cap(&cap, XIAOTAI_CHIP_I2C, 1) == XIAOTAI_ERR_INVALID_SIZE);
    ++cap.ops_size;
    cap.limit = 0;
    assert(chip_check_cap(&cap, XIAOTAI_CHIP_I2C, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = LIMIT;
#define MISSING(slot) do { copy = ops; copy.slot = NULL; \
    assert(chip_check_cap(&cap, XIAOTAI_CHIP_I2C, 1) == XIAOTAI_ERR_NOT_SUPPORTED); } while (0)
    MISSING(base.open);
    MISSING(base.transfer);
    MISSING(base.close);
    MISSING(open_config);
    MISSING(probe);
    MISSING(open_device);
    MISSING(release_cached);
    MISSING(recover);
#undef MISSING
    cap.features = 0; /* 1.1 alone does not enable or require the tail. */
    cap.ops_size = sizeof(copy.base);
    assert(chip_check_cap(&cap, XIAOTAI_CHIP_I2C, 1) == XIAOTAI_OK);
}

static void transactions(xiaotai_i2c_t *bus, xiaotai_i2c_t *other)
{
    controller_t *p = &ports[0];
    uint8_t tx = 9, rx[4] = {0};
    const uint32_t invalid[] = {0, 7, 0x78, 0x7f, 0x80, 0x3ff, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(ops.probe(bus, invalid[i], 0) == XIAOTAI_ERR_INVALID_ARG);
        assert(ops.base.transfer(bus, invalid[i], &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    }
    assert(ops.base.transfer(NULL, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops.base.transfer(bus, 8, NULL, 1, rx, 1, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 1, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops.base.transfer(bus, 8, NULL, 0, NULL, 0, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops.base.transfer(bus, 8, &tx, 1, rx, UINT32_MAX, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops.base.transfer(bus, 8, &tx, 1, rx, 4, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!p->clocks && !p->adds);
    assert(!ops.base.transfer(bus, 8, NULL, 0, rx, 4, 0) && rx[3] == 0x55);
    assert(!ops.base.transfer(bus, 8, &tx, 1, rx, 3, 0) && rx[2] == tx);
    assert(p->adds == 1 && p->removes == 0);
    p->missing = 0x77;
    assert(ops.probe(bus, 0x77, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(!ops.probe(bus, 8, 0) && p->cached == 8 && !p->removes);
    assert(ops.base.transfer(bus, 0x77, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    p->missing = 0;
    assert(!ops.base.transfer(bus, 0x77, &tx, 1, NULL, 0, 0));
    assert(p->adds == 2 && p->removes == 1);
    p->busy = 1;
    assert(ops.base.close(bus) == XIAOTAI_ERR_BUSY);
    assert(ops.release_cached(bus) == XIAOTAI_ERR_BUSY);
    assert(ops.probe(bus, 8, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(!ops.probe(other, 8, 0));
    p->busy = 0;
    p->queue_ms = 2;
    p->wire_ms = 3;
    assert(ops.probe(bus, 8, 4) == XIAOTAI_ERR_TIMEOUT);
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 4) == XIAOTAI_ERR_TIMEOUT);
    assert(!ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 5));
    p->arbitration_lost = 1;
    assert(ops.probe(bus, 8, UINT32_MAX) == XIAOTAI_FAIL);
    p->arbitration_lost = 0;
    p->stuck = 1;
    unsigned before = p->clocks;
    assert(ops.recover(bus, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ops.probe(bus, 8, UINT32_MAX) == XIAOTAI_ERR_INVALID_STATE);
    assert(!ops.recover(bus, UINT32_MAX) && p->clocks == before);
    assert(!ops.probe(bus, 8, 5));
    p->queue_ms = p->wire_ms = 0;
}

static void bus_only_rejected(xiaotai_i2c_t *h, int expected)
{
    xiaotai_i2c_t *out = &handles[0];
    assert(ops.probe(h, 8, 0) == expected);
    assert(ops.open_device(h, 8, 0, &out) == expected && out == &handles[0]);
    assert(ops.release_cached(h) == expected);
    assert(ops.recover(h, 0) == expected);
}

static void probe_ceiling(xiaotai_i2c_t *slow, xiaotai_i2c_t *fast)
{
    controller_t *p = &ports[0];
    unsigned before = p->clocks;
    p->fixed_probe_hz = 100000;
    assert(ops.probe(slow, 8, 0) == XIAOTAI_ERR_NOT_SUPPORTED && p->clocks == before);
    assert(!ops.probe(fast, 8, 0) && p->last_hz == 100000);
    p->fixed_probe_hz = 0;
}

static void isolation(xiaotai_i2c_t *bus, xiaotai_i2c_t *peer)
{
    controller_t *p = &ports[0];
    xiaotai_i2c_t *dev = NULL, *out = peer;
    uint8_t tx = 1;
    assert(!ops.open_device(bus, 8, 0, &dev));
    unsigned before = p->clocks, resets = p->resets;
    p->stuck = 1;
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops.base.transfer(dev, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops.base.open(0, 100000, &out) == XIAOTAI_ERR_INVALID_STATE && out == peer);
    assert(ops.open_config(&p->route, &out) == XIAOTAI_ERR_INVALID_STATE && out == peer);
    assert(ops.open_device(peer, 8, 0, &out) == XIAOTAI_ERR_INVALID_STATE && out == peer);
    assert(ops.release_cached(peer) == XIAOTAI_ERR_INVALID_STATE && p->cached == 8);
    p->reset_fault = XIAOTAI_FAIL;
    assert(ops.recover(bus, UINT32_MAX) == XIAOTAI_FAIL && p->stuck);
    assert(ops.probe(peer, 8, 0) == XIAOTAI_ERR_INVALID_STATE);
    p->reset_fault = 0;
    assert(!ops.recover(bus, UINT32_MAX) && !p->stuck && p->resets == resets + 2);
    /* The next lock holder sees a healthy bus, even if another reset would fail. */
    p->reset_fault = XIAOTAI_FAIL;
    assert(!ops.recover(peer, 0) && p->resets == resets + 2 && p->clocks == before);
    p->reset_fault = 0;
    assert(!ops.base.transfer(dev, 8, &tx, 1, NULL, 0, 0));
    p->stuck = 1;
    assert(!ops.base.close(dev));
    assert(!ops.recover(peer, 0));
}

static void ownership(xiaotai_i2c_t *bus, xiaotai_i2c_t *peer)
{
    controller_t *p = &ports[0];
    uint8_t tx = 1;
    xiaotai_i2c_t *dev = peer;
    assert(!ops.base.transfer(peer, 8, &tx, 1, NULL, 0, 0));
    assert(p->cached_hz == 1000000 && p->adds == 4);
    assert(ops.open_device(bus, 7, 0, &dev) == XIAOTAI_ERR_INVALID_ARG && dev == peer);
    assert(ops.open_device(bus, 8, 9999, &dev) == XIAOTAI_ERR_NOT_SUPPORTED && dev == peer);
    assert(ops.open_device(bus, 8, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!ops.open_device(bus, 8, 0, &dev));
    assert(!ops.base.transfer(dev, 8, &tx, 1, NULL, 0, 0) && p->last_hz == 10000);
    assert(ops.base.transfer(dev, 9, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    bus_only_rejected(dev, XIAOTAI_ERR_INVALID_STATE);
    xiaotai_i2c_t *unchanged = peer;
    assert(ops.open_device(bus, 9, 0, &unchanged) == XIAOTAI_ERR_NO_MEM && unchanged == peer);
    assert(!ops.base.close(dev));
    assert(!ops.open_device(bus, 8, 400000, &dev));
    p->remove_fault = XIAOTAI_ERR_BUSY;
    assert(ops.release_cached(peer) == XIAOTAI_FAIL && p->cached == 8);
    unsigned before = p->clocks;
    assert(ops.base.transfer(peer, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_FAIL);
    assert(p->clocks == before && p->retired);
    assert(!ops.base.transfer(dev, 8, &tx, 1, NULL, 0, 0) && p->last_hz == 400000);
    assert(ops.base.close(dev) == XIAOTAI_FAIL);
    assert(ops.base.transfer(dev, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    p->busy = 1;
    assert(ops.base.close(dev) == XIAOTAI_ERR_BUSY);
    p->busy = 0;
    assert(ops.base.transfer(dev, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops.base.close(bus) == XIAOTAI_ERR_BUSY);
    p->remove_fault = 0;
    assert(!ops.release_cached(peer) && !p->cached && !p->retired);
    assert(ops.base.close(bus) == XIAOTAI_ERR_BUSY);
    assert(!ops.base.close(dev));
    assert(!ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 0));
    assert(!ops.base.close(peer) && p->refs == 1);
    p->borrowed = 1; /* A same-chip camera pinned the controller by ID. */
    assert(ops.base.close(bus) == XIAOTAI_ERR_BUSY);
    p->borrowed = 0;
    p->remove_fault = XIAOTAI_ERR_BUSY;
    assert(ops.base.close(bus) == XIAOTAI_FAIL && p->cached == 8 && p->refs == 1);
    bus_only_rejected(bus, XIAOTAI_ERR_INVALID_STATE);
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    unchanged = bus;
    assert(ops.base.open(0, 100000, &unchanged) == XIAOTAI_ERR_BUSY && unchanged == bus);
    p->remove_fault = 0;
    p->stop_fault = XIAOTAI_ERR_BUSY;
    assert(ops.base.close(bus) == XIAOTAI_FAIL && !p->cached && p->refs == 1);
    p->busy = 1;
    assert(ops.base.close(bus) == XIAOTAI_ERR_BUSY);
    p->busy = 0;
    bus_only_rejected(bus, XIAOTAI_ERR_INVALID_STATE);
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    p->stop_fault = 0;
    assert(!ops.base.close(bus) && !p->refs && p->removes == p->adds);
}

static void duplicate_devices(xiaotai_i2c_t *bus)
{
    uint8_t tx = 1;
    xiaotai_i2c_t *a = NULL, *b = NULL;
    assert(!ops.open_device(bus, 8, 0, &a));
    assert(!ops.open_device(bus, 8, 0, &b) && a != b);
    assert(!ops.base.close(a));
    assert(ops.base.close(bus) == XIAOTAI_ERR_BUSY);
    assert(!ops.base.transfer(b, 8, &tx, 1, NULL, 0, 0));
    assert(!ops.base.close(b));
}

static void deferred_cleanup(xiaotai_i2c_t *bus)
{
    controller_t *p = &ports[1];
    uint8_t tx = 1;
    p->temporary = 1;
    p->missing = 8;
    p->remove_fault = XIAOTAI_FAIL;
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(p->retired && p->cached == 8 && p->removes == 0);
    p->remove_fault = 0;
    assert(!ops.release_cached(bus) && !p->retired && p->removes == 1);
    p->missing = 0;
    p->remove_fault = XIAOTAI_FAIL;
    assert(ops.base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_FAIL && p->retired);
    p->remove_fault = 0;
    assert(!ops.release_cached(bus) && p->removes == p->adds);
}

int main(void)
{
    discovery();
    assert(ops.base.close(NULL) == XIAOTAI_ERR_INVALID_ARG);
    bus_only_rejected(NULL, XIAOTAI_ERR_INVALID_ARG);
    xiaotai_i2c_t *other = NULL;
    assert(!ops.base.open(1, 100000, &other) && other);
    xiaotai_i2c_t *bus = other, *peer = NULL;
    struct extended { xiaotai_i2c_config_t config; uint32_t tail; };
    struct extended ext = {{sizeof(ext), 0, 0, 1, 10000, 1}, 42};
    xiaotai_i2c_config_t c = ext.config;
    c.struct_size = sizeof(c);
    assert(ops.open_config(NULL, &bus) == XIAOTAI_ERR_INVALID_ARG && bus == other);
    assert(ops.open_config(&c, NULL) == XIAOTAI_ERR_INVALID_ARG);
    --c.struct_size;
    assert(ops.open_config(&c, &bus) == XIAOTAI_ERR_INVALID_SIZE && bus == other);
    ++c.struct_size;
    assert(ops.base.open(0, 0, &bus) == XIAOTAI_ERR_INVALID_ARG && bus == other);
    assert(ops.base.open(0, 1000001, &bus) == XIAOTAI_ERR_NOT_SUPPORTED && bus == other);
    assert(ops.base.open(2, 100000, &bus) == XIAOTAI_ERR_NOT_FOUND && bus == other);
    assert(!ops.open_config(&ext.config, &bus) && ext.tail == 42 && ext.config.struct_size == sizeof(ext));
    assert(!ops.base.open(0, 1000000, &peer) && peer != bus && ports[0].refs == 2);
    xiaotai_i2c_t *out = peer;
    c.pullup = 2;
    assert(ops.open_config(&c, &out) == XIAOTAI_ERR_INVALID_ARG && out == peer);
    c.pullup = 0;
    assert(ops.open_config(&c, &out) == XIAOTAI_ERR_BUSY && out == peer);
    c.pullup = 1;
    c.scl = 0;
    assert(ops.open_config(&c, &out) == XIAOTAI_ERR_INVALID_ARG && out == peer);
    c.scl = 3;
    assert(ops.open_config(&c, &out) == XIAOTAI_ERR_BUSY && out == peer);
    c.controller = 1;
    assert(ops.open_config(&c, &out) == XIAOTAI_ERR_BUSY && out == peer);
    transactions(bus, other);
    probe_ceiling(bus, peer);
    isolation(bus, peer);
    ownership(bus, peer);
    duplicate_devices(other);
    deferred_cleanup(other);
    assert(!ops.base.close(other));
    return 0;
}
