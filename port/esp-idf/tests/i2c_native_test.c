// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus_idf.h"
#include "i2c_internal.h"
#include "streams_idf.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
/* ----------------------------------------------------- minimal bus.c hooks */

static pthread_mutex_t s_reg_lock = PTHREAD_MUTEX_INITIALIZER;
int bus_registry_lock(void) { return pthread_mutex_lock(&s_reg_lock) == 0 ? XIAOTAI_OK : XIAOTAI_FAIL; }
void bus_registry_unlock(void) { (void)pthread_mutex_unlock(&s_reg_lock); }
int bus_pin_setup(uint32_t pin, uint32_t dir, uint32_t level) { (void)pin; (void)dir; (void)level; return 0; }
int bus_pin_read(uint32_t pin, uint32_t *level) { (void)pin; *level = 0; return 0; }
int bus_pin_write(uint32_t pin, uint32_t level) { (void)pin; (void)level; return 0; }
int bus_pin_reset(uint32_t pin) { (void)pin; return 0; }
int bus_watch(uint32_t pin, uint32_t edges, xiaotai_gpio_irq_t fn, void *ctx)
{
    (void)pin; (void)edges; (void)fn; (void)ctx;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int bus_unwatch(uint32_t pin, bus_budget b) { (void)pin; (void)b; return 0; }
const bus_wave_limits_t bus_wave_limits = {0};
int bus_wave_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *f, uint32_t *p)
{
    (void)d; (void)hz; (void)duty; (void)f; (void)p;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int bus_wave_stop(xiaotai_pwm_t *d) { (void)d; return 0; }
static xiaotai_err_t stub_kv_ro_get_str(const char *p, const char *s, const char *k,
                                        char *out, size_t cap, uint32_t ms)
{
    (void)p; (void)s; (void)k; (void)out; (void)cap; (void)ms;
    return XIAOTAI_ERR_NOT_FOUND;
}
const xiaotai_kv_ro_ops_t bus_kv_ro = {stub_kv_ro_get_str};

/* ----------------------------------------------------- mock IDF I2C */

static int s_i2c_bus_token;
static bool low;
static int start_err, add_err, rm_err, stop_err, wire_err, reset_err;
static unsigned adds, removes, stops, resets, speed;

int gpio_get_level(int pin) { (void)pin; return !low; }
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t bus)
{
    assert(bus == (i2c_master_bus_handle_t)&s_i2c_bus_token);
    ++resets;
    return reset_err;
}
#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
const xiaotai_camera_dvp_ops_t bus_camera_dvp = {0};
#endif

static struct {
    atomic_int active_ops;
    atomic_bool hold_io;
    atomic_bool io_entered;
    bool ack_addr[128];
    esp_err_t probe_override;
    unsigned probe_calls;
    unsigned io_calls;
} s_i2c_mock;

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *bus_config, i2c_master_bus_handle_t *ret_bus_handle)
{
    assert(bus_config && ret_bus_handle);
    if (start_err) return start_err;
    assert(bus_config->glitch_ignore_cnt == 7 && bus_config->flags.enable_internal_pullup);
    *ret_bus_handle = (i2c_master_bus_handle_t)&s_i2c_bus_token;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus_handle)
{
    assert(bus_handle == (i2c_master_bus_handle_t)&s_i2c_bus_token);
    ++stops;
    return stop_err;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus_handle, const i2c_device_config_t *dev_config,
                                    i2c_master_dev_handle_t *ret_handle)
{
    assert(bus_handle == (i2c_master_bus_handle_t)&s_i2c_bus_token && dev_config && ret_handle);
    if (add_err) return add_err;
    ++adds;
    speed = dev_config->scl_speed_hz;
    *ret_handle = malloc(1);
    assert(*ret_handle);
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t handle)
{
    if (rm_err) return rm_err;
    ++removes;
    free(handle);
    return ESP_OK;
}

static esp_err_t mock_i2c_txrx(void)
{
    assert(atomic_fetch_add(&s_i2c_mock.active_ops, 1) == 0);
    atomic_store(&s_i2c_mock.io_entered, true);
    while (atomic_load(&s_i2c_mock.hold_io)) xiaotai_delay_ms(1);
    ++s_i2c_mock.io_calls;
    atomic_fetch_sub(&s_i2c_mock.active_ops, 1);
    return wire_err;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t n, int timeout_ms)
{
    (void)dev; (void)tx; (void)n; (void)timeout_ms;
    return mock_i2c_txrx();
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t *rx, size_t m, int timeout_ms)
{
    (void)dev; (void)timeout_ms;
    if (rx && m) memset(rx, 0x5A, m);
    return mock_i2c_txrx();
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t n,
                                      uint8_t *rx, size_t m, int timeout_ms)
{
    (void)dev; (void)tx; (void)n; (void)timeout_ms;
    if (rx && m) memset(rx, 0xA5, m);
    return mock_i2c_txrx();
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus_handle, uint16_t address, int xfer_timeout_ms)
{
    assert(bus_handle == (i2c_master_bus_handle_t)&s_i2c_bus_token);
    assert(address < 128 && xfer_timeout_ms >= 0);
    /* Must NEVER overlap with an in-flight I2C transfer on the same bus. */
    assert(atomic_fetch_add(&s_i2c_mock.active_ops, 1) == 0);
    ++s_i2c_mock.probe_calls;
    esp_err_t rc = s_i2c_mock.probe_override != ESP_OK
                       ? s_i2c_mock.probe_override
                       : (s_i2c_mock.ack_addr[address] ? ESP_OK : ESP_ERR_NOT_FOUND);
    atomic_fetch_sub(&s_i2c_mock.active_ops, 1);
    return rc;
}

/* ----------------------------------------------------- I2C probe tests */

static void *inflight_io_worker(void *arg)
{
    xiaotai_i2c_t *bus = (xiaotai_i2c_t *)arg;
    const xiaotai_i2c_ops_t *ops = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    uint8_t tx = 0x10, rx = 0;
    assert(ops->transfer(bus, 0x18, &tx, 1, &rx, 1, 1000) == XIAOTAI_OK);
    return NULL;
}

static void test_i2c_probe(void)
{
    memset(&s_i2c_mock, 0, sizeof(s_i2c_mock));
    assert(bus_route_i2c(1, 7, 8, BUS_I2C_SINGLE_MASTER) == XIAOTAI_OK);
    const xiaotai_i2c_ops_t *i2c = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_i2c_t *bus = NULL;
    assert(i2c->open(1, 400000, &bus) == XIAOTAI_OK && bus != NULL);

    /* Argument checks */
    uint8_t found = 0xFF;
    assert(bus_i2c_probe(NULL, 0x5D, 50) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_i2c_probe(bus, 0x07, 50) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_i2c_probe(bus, 0x78, 50) == XIAOTAI_ERR_INVALID_ARG);
    const uint8_t gt911_addrs[] = {0x5D, 0x14};
    assert(bus_i2c_probe_first(bus, NULL, 2, 50, &found) == XIAOTAI_ERR_INVALID_ARG && found == 0xFF);
    assert(bus_i2c_probe_first(bus, gt911_addrs, 0, 50, &found) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_i2c_probe_first(bus, gt911_addrs, 2, 50, NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* GT911 fallback 0x5D -> 0x14 */
    s_i2c_mock.ack_addr[0x14] = true;
    assert(bus_i2c_probe(bus, 0x5D, 50) == XIAOTAI_ERR_NOT_FOUND);
    assert(bus_i2c_probe(bus, 0x14, 50) == XIAOTAI_OK);
    assert(bus_i2c_probe_first(bus, gt911_addrs, 2, 100, &found) == XIAOTAI_OK && found == 0x14);

    /* ES7210 scan 0x40..0x43 */
    const uint8_t es7210_addrs[] = {0x40, 0x41, 0x42, 0x43};
    found = 0xFF;
    assert(bus_i2c_probe_first(bus, es7210_addrs, 4, 100, &found) == XIAOTAI_ERR_NOT_FOUND && found == 0xFF);
    s_i2c_mock.ack_addr[0x42] = true;
    assert(bus_i2c_probe_first(bus, es7210_addrs, 4, 100, &found) == XIAOTAI_OK && found == 0x42);

    /* Timeout propagation */
    s_i2c_mock.probe_override = ESP_ERR_TIMEOUT;
    assert(bus_i2c_probe(bus, 0x42, 20) == XIAOTAI_ERR_TIMEOUT);
    s_i2c_mock.probe_override = ESP_OK;

    /* Concurrency lock: probe must wait/timeout instead of colliding with an in-flight I2C transfer */
    atomic_store(&s_i2c_mock.hold_io, true);
    atomic_store(&s_i2c_mock.io_entered, false);
    pthread_t th;
    assert(pthread_create(&th, NULL, inflight_io_worker, bus) == 0);
    while (!atomic_load(&s_i2c_mock.io_entered)) xiaotai_delay_ms(1);
    assert(bus_i2c_probe(bus, 0x14, 5) == XIAOTAI_ERR_TIMEOUT);
    atomic_store(&s_i2c_mock.hold_io, false);
    assert(pthread_join(th, NULL) == 0);
    assert(bus_i2c_probe(bus, 0x14, 100) == XIAOTAI_OK);

    assert(i2c->close(bus) == XIAOTAI_OK);
}

static bool deny;
extern bool __real_xiaotai_mutex_lock(xiaotai_mutex_t *lock, uint32_t ms);
bool __wrap_xiaotai_mutex_lock(xiaotai_mutex_t *lock, uint32_t ms)
{
    return !deny && __real_xiaotai_mutex_lock(lock, ms);
}

static void test_faults(const xiaotai_i2c_shared_ops_t *o)
{
    const xiaotai_i2c_config_t cfg = {sizeof(cfg), 0, 4, 5, 400000, 1};
    xiaotai_i2c_t *bus = NULL, *peer = NULL, *a = NULL, *b = NULL;
    uint8_t tx = 1, rx = 0;
#ifdef BUS_DVP_CAPTURE
    assert(dvp_bus_begin(0, 0) == XIAOTAI_ERR_INVALID_STATE);
#endif
    start_err = ESP_ERR_NO_MEM;
    assert(o->open_config(&cfg, &bus) == XIAOTAI_ERR_NO_MEM && !bus);
    start_err = ESP_ERR_INVALID_STATE;
    assert(o->open_config(&cfg, &bus) == XIAOTAI_ERR_BUSY && !bus);
    start_err = 0;
    assert(!o->open_config(&cfg, &bus));
    xiaotai_i2c_config_t bad = cfg;
    bad.sda = 55; // outside the mock SoC, inside the shared pin table
    a = bus;
    assert(o->open_config(&bad, &a) == XIAOTAI_ERR_NOT_FOUND && a == bus);
    bad = cfg;
    bad.scl = UINT32_MAX;
    deny = true;
    assert(o->open_config(&bad, &a) == XIAOTAI_ERR_NOT_FOUND && a == bus);
    deny = false;
#ifdef BUS_DVP_CAPTURE
    assert(!dvp_bus_begin(0, 0));
    dvp_bus_end(0, false); // failed init rolled back the borrow
    assert(!o->base.close(bus));
    assert(!o->open_config(&cfg, &bus));
    assert(!dvp_bus_begin(0, 0));
    dvp_bus_end(0, true);
    assert(o->base.close(bus) == XIAOTAI_ERR_BUSY);
    assert(!dvp_bus_begin(0, 0));
    dvp_bus_end(0, true); // failed teardown preserves the same binding
    assert(o->base.close(bus) == XIAOTAI_ERR_BUSY);
    assert(!dvp_bus_begin(0, 0));
    dvp_bus_end(0, false);
#endif

    assert(!o->base.open(0, 10000, &peer));
    unsigned before = s_i2c_mock.probe_calls;
    assert(o->probe(peer, 8, 0) == XIAOTAI_ERR_NOT_SUPPORTED && s_i2c_mock.probe_calls == before);
    s_i2c_mock.probe_override = ESP_FAIL;
    assert(o->probe(bus, 8, 0) == XIAOTAI_FAIL);
    s_i2c_mock.probe_override = ESP_ERR_INVALID_RESPONSE;
    assert(o->probe(bus, 8, 0) == XIAOTAI_ERR_NOT_FOUND);
    s_i2c_mock.probe_override = 0;
    add_err = ESP_ERR_NO_MEM;
    a = bus;
    assert(o->open_device(peer, 8, 0, &a) == XIAOTAI_ERR_NO_MEM && a == bus);
    add_err = 0;
    before = adds;
    assert(!o->open_device(peer, 8, 0, &a) && speed == 10000);
    assert(!o->open_device(peer, 8, 0, &b) && b != a && adds == before + 1);
    assert(!o->base.close(a));
    assert(!o->base.transfer(b, 8, NULL, 0, &rx, 1, UINT32_MAX) && rx == 0x5a);
    wire_err = ESP_ERR_TIMEOUT;
    assert(o->base.transfer(b, 8, &tx, 1, NULL, 0, 1) == XIAOTAI_ERR_TIMEOUT);
    wire_err = 0;
    assert(!o->base.transfer(b, 8, &tx, 1, NULL, 0, 0));

    low = true;
    wire_err = ESP_ERR_TIMEOUT;
    assert(o->base.transfer(b, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_TIMEOUT);
    before = s_i2c_mock.io_calls;
    wire_err = 0;
    a = peer;
    assert(o->base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(o->base.transfer(b, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(o->base.open(0, 100000, &a) == XIAOTAI_ERR_INVALID_STATE && a == peer);
    assert(o->open_config(&cfg, &a) == XIAOTAI_ERR_INVALID_STATE && a == peer);
    assert(o->open_device(bus, 8, 0, &a) == XIAOTAI_ERR_INVALID_STATE && a == peer);
    assert(o->release_cached(bus) == XIAOTAI_ERR_INVALID_STATE);
    assert(o->probe(bus, 8, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(o->recover(bus, 0) == XIAOTAI_FAIL);
    low = false;
    reset_err = ESP_FAIL;
    assert(o->recover(bus, 0) == XIAOTAI_FAIL && o->probe(bus, 8, 0) == XIAOTAI_ERR_INVALID_STATE);
    reset_err = 0;
    assert(!o->recover(bus, 0) && !o->recover(peer, 0) && resets == 3);
    assert(s_i2c_mock.io_calls == before && !o->base.transfer(b, 8, &tx, 1, NULL, 0, 0));

    rm_err = ESP_ERR_INVALID_STATE;
    assert(o->base.close(b) == XIAOTAI_FAIL);
    deny = true;
    assert(o->base.close(b) == XIAOTAI_ERR_BUSY);
    deny = false;
    assert(o->base.transfer(b, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(o->base.close(peer) == XIAOTAI_ERR_BUSY);
    rm_err = 0;
    assert(!o->release_cached(bus) && !o->base.close(b) && !o->base.close(peer));

    for (unsigned i = 8; i < 16; ++i)
        assert(!o->base.transfer(bus, i, &tx, 1, NULL, 0, 0));
    before = adds;
    assert(!o->base.transfer(bus, 8, &tx, 1, NULL, 0, 0) && adds == before);
    wire_err = ESP_ERR_INVALID_RESPONSE;
    rm_err = XIAOTAI_ERR_BUSY;
    assert(o->base.transfer(bus, 16, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    wire_err = 0;
    assert(o->base.transfer(bus, 16, &tx, 1, NULL, 0, 0) == XIAOTAI_FAIL && adds == before + 1);
    rm_err = 0;
    assert(!o->base.transfer(bus, 16, &tx, 1, NULL, 0, 0) && adds == before + 2);
    assert(!o->base.transfer(bus, 16, &tx, 1, NULL, 0, 0) && adds == before + 2);
    rm_err = ESP_FAIL;
    assert(o->base.transfer(bus, 17, &tx, 1, NULL, 0, 0) == XIAOTAI_FAIL);
    assert(o->release_cached(bus) == XIAOTAI_FAIL);
    before = stops;
    assert(o->base.close(bus) == XIAOTAI_FAIL && stops == before);
    rm_err = 0;
    stop_err = XIAOTAI_ERR_BUSY;
    assert(o->base.close(bus) == XIAOTAI_FAIL && stops == before + 1 && adds == removes);
    deny = true;
    assert(o->base.close(bus) == XIAOTAI_ERR_BUSY);
    deny = false;
    assert(o->recover(bus, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(o->base.transfer(bus, 8, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    a = bus;
    assert(o->open_config(&cfg, &a) == XIAOTAI_ERR_BUSY && a == bus);
#ifdef BUS_DVP_CAPTURE
    assert(dvp_bus_begin(0, 0) == XIAOTAI_ERR_BUSY);
#endif
    stop_err = 0;
    assert(!o->base.close(bus) && adds == removes);
    assert(!o->open_config(&cfg, &bus) && !o->base.close(bus));
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    assert(cap && (cap->features & XIAOTAI_I2C_SHARED) && cap->ops_size >= sizeof(xiaotai_i2c_shared_ops_t));
#ifdef BUS_I2C_PORTS
    const xiaotai_i2c_shared_ops_t *ops = cap->ops;
    xiaotai_i2c_t *missing = NULL;
    int err = ops->base.open(BUS_I2C_PORTS, 400000, &missing);
    assert(err == XIAOTAI_ERR_NOT_FOUND && !missing);
#endif
    test_i2c_probe();
    test_faults(cap->ops);
}
