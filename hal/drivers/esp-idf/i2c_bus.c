// SPDX-License-Identifier: MIT
#include "i2c_bus_esp.h"
#include "output_query.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

enum { PROBE_MS = 20, MANAGE_MS = 100, DEVICES = 16 };
enum { FREE_SLOT, OWNED, RETIRED };
typedef struct {
    atomic_uint state;
    xiaotai_i2c_t *handle;
    uint8_t address;
} device;

struct xiaotai_i2c_bus {
    const xiaotai_i2c_shared_ops_t *ops;
    xiaotai_i2c_t *handle;
    uint32_t hz, limit;
    int port;
    device devices[DEVICES];
};

static int discover(const xiaotai_i2c_shared_ops_t **ops, uint32_t *limit)
{
    if (!xiaotai_output_query) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *api = xiaotai_output_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (api->struct_size < sizeof(*api)) return XIAOTAI_ERR_INVALID_SIZE;
    if (api->id != XIAOTAI_CHIP_DISCOVERY || api->major != XIAOTAI_CHIP_API_VERSION_MAJOR)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_output_query(XIAOTAI_CHIP_I2C);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cap->id != XIAOTAI_CHIP_I2C || cap->major != XIAOTAI_I2C_API_VERSION_MAJOR ||
        cap->minor < 1 || !(cap->features & XIAOTAI_I2C_SHARED) || !cap->limit || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(**ops)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_i2c_shared_ops_t *o = cap->ops;
    if (!o->base.open || !o->base.transfer || !o->base.close || !o->open_config || !o->probe ||
        !o->open_device || !o->release_cached || !o->recover) return XIAOTAI_ERR_NOT_SUPPORTED;
    *ops = o;
    *limit = cap->limit;
    return 0;
}

int xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *cfg, xiaotai_i2c_bus_t **out)
{
    if (!cfg || !out || cfg->port < 0 || cfg->sda_pin < 0 || cfg->scl_pin < 0 || !cfg->hz)
        return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_i2c_shared_ops_t *ops;
    uint32_t limit;
    int err = discover(&ops, &limit);
    if (err) return err;
    xiaotai_i2c_bus_t *b = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*b));
    if (!b) return XIAOTAI_ERR_NO_MEM;
    const xiaotai_i2c_config_t r = {sizeof(r), cfg->port, cfg->sda_pin, cfg->scl_pin, cfg->hz, cfg->pullup};
    err = ops->open_config(&r, &b->handle);
    if (err) {
        xiaotai_mem_free(b);
        return err;
    }
    for (unsigned i = 0; i < DEVICES; ++i) atomic_init(&b->devices[i].state, FREE_SLOT);
    b->ops = ops;
    b->limit = limit;
    b->port = cfg->port;
    b->hz = cfg->hz;
    *out = b;
    return 0;
}

// The legacy remove operation surrenders its token even on failure. This
// adapter owns the public handle throughout. Never clear it until close
// succeeds. Only a task that claims a retired slot may retry that close.
static int retire(xiaotai_i2c_bus_t *b, device *d, unsigned retries)
{
    int err = b->ops->base.close(d->handle);
    while (err == XIAOTAI_ERR_BUSY && retries) {
        --retries;
        xiaotai_delay_ms(1);
        err = b->ops->base.close(d->handle);
    }
    if (!err) d->handle = NULL;
    atomic_store(&d->state, err ? RETIRED : FREE_SLOT);
    return err;
}

static int retry_retired(xiaotai_i2c_bus_t *b)
{
    int first = 0;
    for (unsigned i = 0; i < DEVICES; ++i) {
        device *d = &b->devices[i];
        unsigned expected = RETIRED;
        if (!atomic_compare_exchange_strong(&d->state, &expected, OWNED)) continue;
        int err = retire(b, d, 0);
        if (!first) first = err;
    }
    return first;
}

int xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *b, uint8_t address)
{
    if (!b) return XIAOTAI_ERR_INVALID_ARG;
    (void)retry_retired(b);
    return b->ops->probe(b->handle, address, PROBE_MS);
}

int xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *b, uint8_t address, const uint8_t *data, size_t size)
{
    if (!b || !data || !size) return XIAOTAI_ERR_INVALID_ARG;
    if (size > b->limit) return XIAOTAI_ERR_INVALID_SIZE;
    int err = b->ops->base.transfer(b->handle, address, data, size, NULL, 0, PROBE_MS);
    return err == XIAOTAI_ERR_INVALID_RESPONSE ? XIAOTAI_ERR_NOT_FOUND : err;
}

int xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *b, uint8_t address, uint32_t hz, void **out)
{
    if (!b || !out) return XIAOTAI_ERR_INVALID_ARG;
    (void)retry_retired(b);
    for (unsigned i = 0; i < DEVICES; ++i) {
        device *d = &b->devices[i];
        unsigned expected = FREE_SLOT;
        if (!atomic_compare_exchange_strong(&d->state, &expected, OWNED)) continue;
        int err = b->ops->open_device(b->handle, address, hz, &d->handle);
        // The legacy API waited for concurrent codec and touch transactions.
        for (unsigned retry = 0; err == XIAOTAI_ERR_BUSY && retry < MANAGE_MS; ++retry) {
            xiaotai_delay_ms(1);
            err = b->ops->open_device(b->handle, address, hz, &d->handle);
        }
        if (err) atomic_store(&d->state, FREE_SLOT);
        else {
            d->address = address;
            *out = d;
        }
        return err;
    }
    return XIAOTAI_ERR_BUSY;
}

int xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *b, void *token)
{
    if (!b || !token) return XIAOTAI_ERR_INVALID_ARG;
    return retire(b, token, MANAGE_MS);
}

int xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *b, void *token, const uint8_t *tx, size_t n,
                                         uint8_t *rx, size_t m, int ms)
{
    device *d = token;
    if (!b || !d || !tx || !n || (m && !rx)) return XIAOTAI_ERR_INVALID_ARG;
    if (n > b->limit || m > b->limit - n) return XIAOTAI_ERR_INVALID_SIZE;
    return b->ops->base.transfer(d->handle, d->address, tx, n, rx, m, ms < 0 ? UINT32_MAX : (uint32_t)ms);
}

int xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *b, void *token, const uint8_t *tx, size_t n, int ms)
{
    return xiaotai_i2c_bus_esp_transmit_receive(b, token, tx, n, NULL, 0, ms);
}

int xiaotai_i2c_bus_esp_release_cached(xiaotai_i2c_bus_t *b)
{
    if (!b) return XIAOTAI_ERR_INVALID_ARG;
    int first = retry_retired(b);
    int err = b->ops->release_cached(b->handle);
    return first ? first : err;
}

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *b) { return b ? b->port : -1; }
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *b) { return b ? b->hz : 0; }
