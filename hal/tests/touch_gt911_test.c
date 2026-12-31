// SPDX-License-Identifier: MIT
/* Host regression tests for the L5 GT911 touch adapter (hal/adapters/touch_gt911.c)
 * reusing the pure C11 L6 driver (hal/drivers/gt911/gt911.c) over the L7
 * XIAOTAI_CHIP_I2C serialized bus. */
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bus_host.h"
#include "i2c_bus_esp.h"
#include "xiaotai/drivers/touch_gt911.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"

void xiaotai_touch_gt911_test_reset(void);

struct xiaotai_i2c_bus {
    int port;
    uint32_t hz;
    xiaotai_i2c_t *l7_bus;
    const xiaotai_i2c_shared_ops_t *i2c_ops;
};

typedef struct {
    xiaotai_i2c_t *handle;
    uint8_t address;
} host_i2c_dev_t;

typedef struct {
    bool ack_5d;
    bool ack_14;
    bool timeout_5d;
    uint8_t info_5d[10];
    uint8_t info_14[10];
    uint8_t status;
    uint8_t points[40];
    enum { FAIL_NONE = 0, FAIL_INFO, FAIL_STATUS, FAIL_POINTS, FAIL_ACK } fail_op;
    unsigned probe_count;
    uint8_t probed[8];
    unsigned add_count;
    unsigned rm_count;
    unsigned xfer_count;
    uint8_t last_xfer_addr;
    const xiaotai_touch_t *reentrant_close_touch;
    bool reentrant_close_done;
    xiaotai_err_t reentrant_close_err;
    xiaotai_err_t rm_err;
} sim_gt911_t;

static struct xiaotai_i2c_bus s_bus;
static sim_gt911_t s_sim;

static void sim_reset(void)
{
    static const uint8_t default_info[10] = {'9', '1', '1', 0, 0x40, 0x10, 0xe0, 0x01, 0x20, 0x03}; /* 480 x 800 */
    memset(&s_sim, 0, sizeof(s_sim));
    s_sim.ack_5d = true;
    memcpy(s_sim.info_5d, default_info, sizeof(default_info));
    memcpy(s_sim.info_14, default_info, sizeof(default_info));
}

static int host_i2c_responder(uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t len, uint32_t ms)
{
    (void)ms;
    assert(n >= 2u && tx[0] == 0x81u);
    ++s_sim.xfer_count;
    s_sim.last_xfer_addr = (uint8_t)addr;

    if (addr == 0x5Du && !s_sim.ack_5d) return XIAOTAI_ERR_NOT_FOUND;
    if (addr == 0x14u && !s_sim.ack_14) return XIAOTAI_ERR_NOT_FOUND;

    if (n == 3u) {
        assert(tx[1] == 0x4Eu && tx[2] == 0u && len == 0u);
        if (s_sim.fail_op == FAIL_ACK) return XIAOTAI_FAIL;
        s_sim.status = 0u;
        return XIAOTAI_OK;
    }

    assert(n == 2u && rx != NULL);
    if (tx[1] == 0x40u) {
        assert(len == 10u);
        if (s_sim.fail_op == FAIL_INFO) return XIAOTAI_FAIL;
        memcpy(rx, addr == 0x5Du ? s_sim.info_5d : s_sim.info_14, 10u);
        return XIAOTAI_OK;
    }
    if (tx[1] == 0x4Eu) {
        assert(len == 1u);
        if (s_sim.fail_op == FAIL_STATUS) return XIAOTAI_FAIL;
        if (s_sim.reentrant_close_touch && !s_sim.reentrant_close_done) {
            s_sim.reentrant_close_done = true;
            s_sim.reentrant_close_err =
                s_sim.reentrant_close_touch->close(s_sim.reentrant_close_touch->self);
        }
        *rx = s_sim.status;
        return XIAOTAI_OK;
    }
    if (tx[1] == 0x4Fu) {
        assert(len > 0u && len <= sizeof(s_sim.points));
        if (s_sim.fail_op == FAIL_POINTS) return XIAOTAI_FAIL;
        memcpy(rx, s_sim.points, len);
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_INVALID_RESPONSE;
}

/* Bridge xiaotai_i2c_bus_esp_* onto L7 XIAOTAI_CHIP_I2C so the adapter is
 * exercised over port/common/i2c_shared.c's real per-controller lock. */
int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus) { return bus ? bus->port : -1; }
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { return bus ? bus->hz : 0u; }

xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    assert(bus == &s_bus);
    if (s_sim.probe_count < sizeof(s_sim.probed)) {
        s_sim.probed[s_sim.probe_count] = address;
    }
    ++s_sim.probe_count;
    if (address == 0x5Du) {
        if (s_sim.timeout_5d) return XIAOTAI_ERR_TIMEOUT;
        return s_sim.ack_5d ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
    }
    if (address == 0x14u) {
        return s_sim.ack_14 ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    assert(bus == &s_bus && out_dev && hz > 0u);
    host_i2c_dev_t *dev = calloc(1, sizeof(*dev));
    assert(dev);
    assert(!bus->i2c_ops->open_device(bus->l7_bus, address, hz, &dev->handle));
    dev->address = address;
    ++s_sim.add_count;
    *out_dev = dev;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    assert(bus == &s_bus && dev);
    host_i2c_dev_t *d = (host_i2c_dev_t *)dev;
    assert(!bus->i2c_ops->base.close(d->handle));
    ++s_sim.rm_count;
    free(d);
    return s_sim.rm_err;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    assert(bus == &s_bus && dev && tx && tx_size > 0u);
    host_i2c_dev_t *d = (host_i2c_dev_t *)dev;
    const uint32_t ms = timeout_ms > 0 ? (uint32_t)timeout_ms : 100u;
    return bus->i2c_ops->base.transfer(d->handle, d->address, tx, (uint32_t)tx_size, NULL, 0u, ms);
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    assert(bus == &s_bus && dev && tx && tx_size > 0u && rx && rx_size > 0u);
    host_i2c_dev_t *d = (host_i2c_dev_t *)dev;
    const uint32_t ms = timeout_ms > 0 ? (uint32_t)timeout_ms : 100u;
    return bus->i2c_ops->base.transfer(d->handle, d->address, tx, (uint32_t)tx_size, rx, (uint32_t)rx_size, ms);
}

static void set_point(unsigned index, uint8_t id, uint16_t x, uint16_t y, uint16_t size)
{
    uint8_t *p = s_sim.points + index * 8u;
    p[0] = id;
    p[1] = (uint8_t)(x & 0xffu);
    p[2] = (uint8_t)(x >> 8);
    p[3] = (uint8_t)(y & 0xffu);
    p[4] = (uint8_t)(y >> 8);
    p[5] = (uint8_t)(size & 0xffu);
    p[6] = (uint8_t)(size >> 8);
    p[7] = 0u;
}

static xiaotai_touch_gt911_config_t base_config(void)
{
    return (xiaotai_touch_gt911_config_t){
        .bus = &s_bus,
        .address = 0x5Du,
        .alternate_address = 0x14u,
        .pins_explicit = true,
        .reset_pin = -1,
        .int_pin = -1,
        .use_interrupt = false,
        .native_width = 480u,
        .native_height = 800u,
        .rotation = 0u,
    };
}

static void test_config_validation(void)
{
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    const xiaotai_touch_t *touch = NULL;
    xiaotai_touch_gt911_config_t cfg = base_config();

    assert(xiaotai_touch_gt911_create(NULL, &touch) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_touch_gt911_create(&cfg, NULL) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.bus = NULL;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.address = 0x38u;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.alternate_address = 0x5Du; /* duplicate of primary */
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.alternate_address = 0x38u; /* non-GT911 alternate */
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.native_width = 0u;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.native_height = 1u;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.rotation = 45u;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.reset_pin = -2;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.int_pin = -2;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.reset_pin = 5;
    cfg.int_pin = 5;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    /* use_interrupt without connected INT is INVALID_ARG. */
    cfg = base_config();
    cfg.use_interrupt = true;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    cfg = base_config();
    cfg.pins_explicit = false;
    cfg.int_pin = 5; /* ignored when pins_explicit is false */
    cfg.use_interrupt = true;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_INVALID_ARG);

    /* Connected INT with use_interrupt or connected RST requires capabilities not yet wired. */
    cfg = base_config();
    cfg.int_pin = 5;
    cfg.use_interrupt = true;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_NOT_SUPPORTED);

    cfg = base_config();
    cfg.reset_pin = 0; /* 0 is a valid GPIO when pins_explicit is true */
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_ERR_NOT_SUPPORTED);

    /* pins_explicit == false ignores pin fields (zero-init compatible). */
    cfg = (xiaotai_touch_gt911_config_t){
        .bus = &s_bus,
        .address = 0x5Du,
        .native_width = 480u,
        .native_height = 800u,
    };
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);
    assert(touch && touch->desc.width == 480u && touch->desc.height == 800u && touch->desc.max_points == 5u);
    /* create() must never touch the hardware. */
    assert(s_sim.probe_count == 0u && s_sim.add_count == 0u && s_sim.xfer_count == 0u);

    /* Static pool capacity (zero heap allocation): filling remaining slots exhausts with NO_MEM. */
    const xiaotai_touch_t *extra = NULL;
    assert(xiaotai_touch_gt911_create(&cfg, &extra) == XIAOTAI_OK);
    assert(extra && extra != touch);
    assert(xiaotai_touch_gt911_create(&cfg, &extra) == XIAOTAI_ERR_NO_MEM);
    xiaotai_touch_gt911_test_reset();
}

static void test_probe_primary_and_alternate_fallback(void)
{
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    const xiaotai_touch_t *touch = NULL;
    xiaotai_touch_gt911_config_t cfg = base_config();
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);

    /* 1) Primary 0x5D responds: opens at 0x5D without probing 0x14, idempotent open. */
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_sim.probe_count == 1u && s_sim.probed[0] == 0x5Du);
    assert(s_sim.last_xfer_addr == 0x5Du && s_sim.add_count == 1u && s_sim.rm_count == 0u);
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_sim.probe_count == 1u && s_sim.add_count == 1u);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.rm_count == 1u);
    /* Idempotent close. */
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.rm_count == 1u);

    /* 2) Primary 0x5D missing, alternate 0x14 present -> probes 0x5D then 0x14 and opens at 0x14. */
    sim_reset();
    s_sim.ack_5d = false;
    s_sim.ack_14 = true;
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_sim.probe_count == 2u && s_sim.probed[0] == 0x5Du && s_sim.probed[1] == 0x14u);
    assert(s_sim.last_xfer_addr == 0x14u && s_sim.add_count == 1u && s_sim.rm_count == 0u);

    set_point(0u, 0u, 120u, 340u, 12u);
    s_sim.status = 0x81u;
    xiaotai_touch_point_t pt = {0};
    size_t count = 99u;
    assert(touch->read(touch->self, &pt, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u && pt.x == 120u && pt.y == 340u && s_sim.last_xfer_addr == 0x14u);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == s_sim.rm_count);

    /* 3) Primary 0x5D ACKs I2C probe, but returns bad product ID -> rolls back 0x5D and falls back to 0x14. */
    sim_reset();
    s_sim.ack_5d = true;
    s_sim.ack_14 = true;
    s_sim.info_5d[3] = '0'; /* "9110" invalid for GT911 */
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_sim.probe_count == 2u && s_sim.probed[0] == 0x5Du && s_sim.probed[1] == 0x14u);
    assert(s_sim.add_count == 2u && s_sim.rm_count == 1u && s_sim.last_xfer_addr == 0x14u);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == s_sim.rm_count);

    /* 4) Neither address responds -> NOT_FOUND, clean rollback, retryable once 0x14 appears. */
    sim_reset();
    s_sim.ack_5d = false;
    s_sim.ack_14 = false;
    assert(touch->open(touch->self) == XIAOTAI_ERR_NOT_FOUND);
    assert(s_sim.probe_count == 2u && s_sim.add_count == 0u && s_sim.rm_count == 0u);
    count = 99u;
    assert(touch->read(touch->self, &pt, 1u, &count) == XIAOTAI_ERR_INVALID_STATE);
    assert(count == 0u);

    s_sim.ack_14 = true;
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == s_sim.rm_count);

    /* 4b) Primary 0x5D times out and alternate 0x14 is missing -> surfaces TIMEOUT, not masked by NOT_FOUND. */
    sim_reset();
    s_sim.ack_5d = false;
    s_sim.timeout_5d = true;
    s_sim.ack_14 = false;
    assert(touch->open(touch->self) == XIAOTAI_ERR_TIMEOUT);
    assert(s_sim.add_count == 0u && s_sim.rm_count == 0u);

    /* 5) Primary 0x14 with no alternate (0): fails without probing 0x5D. */
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    s_sim.ack_5d = true;
    s_sim.ack_14 = false;
    cfg = base_config();
    cfg.address = 0x14u;
    cfg.alternate_address = 0u;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);
    assert(touch->open(touch->self) == XIAOTAI_ERR_NOT_FOUND);
    assert(s_sim.probe_count == 1u && s_sim.probed[0] == 0x14u);
    xiaotai_touch_gt911_test_reset();
}

static void test_polling_errors_and_no_ghost_touch(void)
{
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    const xiaotai_touch_t *touch = NULL;
    xiaotai_touch_gt911_config_t cfg = base_config();
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);
    assert(touch->open(touch->self) == XIAOTAI_OK);

    xiaotai_touch_point_t pts[5] = {0};
    size_t count = 99u;

    /* Arg validation. */
    assert(touch->read(touch->self, pts, 1u, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(touch->read(touch->self, NULL, 1u, &count) == XIAOTAI_ERR_INVALID_ARG);
    assert(count == 0u);

    /* Idle poll immediately after open -> 0 points (no ghost touch). */
    s_sim.status = 0x00u;
    count = 99u;
    assert(touch->read(touch->self, pts, 5u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    /* Multi-touch (3 points), read with capacity 2 truncates cleanly. */
    set_point(0u, 0u, 10u, 20u, 5u);
    set_point(1u, 1u, 100u, 200u, 6u);
    set_point(2u, 2u, 479u, 799u, 7u);
    s_sim.status = 0x83u;
    assert(touch->read(touch->self, pts, 2u, &count) == XIAOTAI_OK);
    assert(count == 2u && pts[0].x == 10u && pts[0].y == 20u && pts[1].x == 100u && pts[1].y == 200u);
    assert(s_sim.status == 0u); /* ACKed */

    /* Brief not-ready poll between scans preserves hold without flicker. */
    assert(touch->read(touch->self, pts, 5u, &count) == XIAOTAI_OK);
    assert(count == 3u && pts[2].x == 479u && pts[2].y == 799u);

    /* Explicit release frame (0x80) clears touch state immediately. */
    s_sim.status = 0x80u;
    assert(touch->read(touch->self, pts, 5u, &count) == XIAOTAI_OK);
    assert(count == 0u && s_sim.status == 0u);
    assert(touch->read(touch->self, pts, 5u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    /* Error during active touch must clear state so subsequent not-ready polls never produce ghost touches. */
    set_point(0u, 0u, 50u, 60u, 5u);
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u && pts[0].x == 50u && pts[0].y == 60u);

    s_sim.fail_op = FAIL_STATUS;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_FAIL);
    assert(count == 0u);
    s_sim.fail_op = FAIL_NONE;
    s_sim.status = 0x00u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u); /* NO ghost touch! */

    /* Points read failure and ACK failure also clear active touch state. */
    set_point(0u, 0u, 55u, 65u, 5u);
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u);
    s_sim.status = 0x81u;
    s_sim.fail_op = FAIL_POINTS;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_FAIL);
    assert(count == 0u);
    s_sim.fail_op = FAIL_NONE;
    s_sim.status = 0x00u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    set_point(0u, 0u, 65u, 75u, 5u);
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u);
    s_sim.status = 0x81u;
    s_sim.fail_op = FAIL_ACK;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_FAIL);
    assert(count == 0u);
    s_sim.fail_op = FAIL_NONE;
    s_sim.status = 0x00u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    /* Malformed status flags (key/large-area/count>5) and out-of-range raw coords reject & clear. */
    set_point(0u, 0u, 70u, 80u, 5u);
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u);

    s_sim.status = 0x86u; /* count = 6 > GT911_MAX_POINTS */
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(count == 0u && s_sim.status == 0u);
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    set_point(0u, 0u, 480u, 10u, 5u); /* x == span_x (out of bounds) */
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(count == 0u && s_sim.status == 0u);
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    /* Stale hold expires after 100 ms of no ready frames (protects against missed release / ESD reset). */
    set_point(0u, 0u, 90u, 100u, 5u);
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u);
    xiaotai_delay_ms(110u);
    s_sim.status = 0x00u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    /* Capacity 0 still polls & ACKs hardware cleanly. */
    set_point(0u, 0u, 20u, 30u, 5u);
    s_sim.status = 0x81u;
    assert(touch->read(touch->self, NULL, 0u, &count) == XIAOTAI_OK);
    assert(count == 0u && s_sim.status == 0u);

    /* Reopen clears any active touch state. */
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(touch->open(touch->self) == XIAOTAI_OK);
    s_sim.status = 0x00u;
    assert(touch->read(touch->self, pts, 1u, &count) == XIAOTAI_OK);
    assert(count == 0u);

    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == s_sim.rm_count);
    xiaotai_touch_gt911_test_reset();
}

static void check_point_rotation(uint16_t rotation, bool mirror_x, bool mirror_y, bool swap_xy,
                                 uint16_t exp_w, uint16_t exp_h,
                                 uint16_t raw_x, uint16_t raw_y, uint16_t exp_x, uint16_t exp_y)
{
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    xiaotai_touch_gt911_config_t cfg = base_config();
    cfg.mirror_x = mirror_x;
    cfg.mirror_y = mirror_y;
    cfg.swap_xy = swap_xy;
    cfg.rotation = rotation;

    const xiaotai_touch_t *touch = NULL;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);
    assert(touch->desc.width == exp_w && touch->desc.height == exp_h);
    assert(touch->open(touch->self) == XIAOTAI_OK);

    set_point(0u, 0u, raw_x, raw_y, 10u);
    s_sim.status = 0x81u;
    xiaotai_touch_point_t pt = {0};
    size_t count = 0u;
    assert(touch->read(touch->self, &pt, 1u, &count) == XIAOTAI_OK);
    assert(count == 1u);
    assert(pt.x < touch->desc.width && pt.y < touch->desc.height);
    assert(pt.x == exp_x && pt.y == exp_y);

    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == s_sim.rm_count);
    xiaotai_touch_gt911_test_reset();
}

static void test_rotations_and_transforms(void)
{
    /* Native 480 x 800, no mirror/swap:
     * 0 deg:   (x, y)            in 480x800
     * 90 CW:   (799 - y, x)      in 800x480
     * 180 CW:  (479 - x, 799 - y) in 480x800
     * 270 CW:  (y, 479 - x)      in 800x480 */
    check_point_rotation(0u, false, false, false, 480u, 800u, 0u, 0u, 0u, 0u);
    check_point_rotation(0u, false, false, false, 480u, 800u, 479u, 799u, 479u, 799u);

    check_point_rotation(90u, false, false, false, 800u, 480u, 0u, 0u, 799u, 0u);
    check_point_rotation(90u, false, false, false, 800u, 480u, 479u, 0u, 799u, 479u);
    check_point_rotation(90u, false, false, false, 800u, 480u, 479u, 799u, 0u, 479u);
    check_point_rotation(90u, false, false, false, 800u, 480u, 0u, 799u, 0u, 0u);

    check_point_rotation(180u, false, false, false, 480u, 800u, 0u, 0u, 479u, 799u);
    check_point_rotation(180u, false, false, false, 480u, 800u, 100u, 200u, 379u, 599u);

    check_point_rotation(270u, false, false, false, 800u, 480u, 0u, 0u, 0u, 479u);
    check_point_rotation(270u, false, false, false, 800u, 480u, 479u, 0u, 0u, 0u);
    check_point_rotation(270u, false, false, false, 800u, 480u, 479u, 799u, 799u, 0u);
    check_point_rotation(270u, false, false, false, 800u, 480u, 0u, 799u, 799u, 479u);

    /* Combined: mirror_x on 480x800, then swap_xy -> 800x480, then rotate 90 CW -> 480x800.
     * Raw (10, 20):
     *   mirror_x -> (469, 20)
     *   swap_xy  -> (20, 469) in 800x480
     *   rot 90   -> (479 - 469, 20) = (10, 20) in 480x800 */
    check_point_rotation(90u, true, false, true, 480u, 800u, 10u, 20u, 10u, 20u);
}

static void test_landscape_primary_only(void)
{
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    xiaotai_touch_gt911_config_t cfg = base_config();
    cfg.alternate_address = 0;
    cfg.native_width = 1024;
    cfg.native_height = 600;
    const xiaotai_touch_t *touch = NULL;
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);
    s_sim.ack_5d = false;
    s_sim.ack_14 = true;
    assert(touch->open(touch->self) == XIAOTAI_ERR_NOT_FOUND);
    assert(s_sim.probe_count == 1 && s_sim.probed[0] == 0x5d);

    s_sim.ack_5d = true;
    const uint8_t span[] = {0x00, 0x04, 0x58, 0x02}; /* 1024 x 600, little endian */
    memcpy(s_sim.info_5d + 6, span, sizeof(span));
    assert(touch->open(touch->self) == XIAOTAI_OK);
    set_point(0, 0, 0, 0, 5);
    set_point(1, 1, 1023, 599, 5);
    s_sim.status = 0x82;
    xiaotai_touch_point_t pts[2] = {0};
    size_t count = 0;
    assert(touch->read(touch->self, pts, 2, &count) == XIAOTAI_OK);
    assert(count == 2 && pts[0].x == 0 && pts[0].y == 0);
    assert(pts[1].x == 1023 && pts[1].y == 599 && s_sim.status == 0);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == s_sim.rm_count);
    xiaotai_touch_gt911_test_reset();
}

static void test_close_error_and_reentry_guards(void)
{
    xiaotai_touch_gt911_test_reset();
    sim_reset();
    const xiaotai_touch_t *touch = NULL;
    xiaotai_touch_gt911_config_t cfg = base_config();
    assert(xiaotai_touch_gt911_create(&cfg, &touch) == XIAOTAI_OK);
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == 1u && s_sim.rm_count == 0u);

    /* 1. If gt911_close() fails with BUSY during an active read(), part_close()
     *    must NOT remove the I2C device token or clear open/bridge state, so
     *    the in-flight read completes cleanly and a later close() succeeds. */
    set_point(0u, 0u, 123u, 456u, 10u);
    s_sim.status = 0x81u;
    s_sim.reentrant_close_touch = touch;
    s_sim.reentrant_close_done = false;
    s_sim.reentrant_close_err = XIAOTAI_OK;

    xiaotai_touch_point_t pt = {0};
    size_t count = 0u;
    assert(touch->read(touch->self, &pt, 1u, &count) == XIAOTAI_OK);
    s_sim.reentrant_close_touch = NULL;
    assert(s_sim.reentrant_close_done);
    assert(s_sim.reentrant_close_err == XIAOTAI_ERR_BUSY);
    assert(count == 1u && pt.x == 123u && pt.y == 456u && s_sim.status == 0u);
    assert(s_sim.rm_count == 0u);

    /* Retrying close() after read() exits closes gt911 and removes the token once. */
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.rm_count == 1u && s_sim.add_count == s_sim.rm_count);
    assert(touch->read(touch->self, &pt, 1u, &count) == XIAOTAI_ERR_INVALID_STATE);

    /* 2. Per i2c_bus_esp.h contract ("Removal consumes the token, including on
     *    failure"), a failed xiaotai_i2c_bus_esp_rm_device() still propagates
     *    the error, retires the local token without double-removing on a
     *    subsequent close(), and allows clean reopen. */
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == 2u && s_sim.rm_count == 1u);
    s_sim.rm_err = XIAOTAI_FAIL;
    assert(touch->close(touch->self) == XIAOTAI_FAIL);
    s_sim.rm_err = XIAOTAI_OK;
    assert(s_sim.rm_count == 2u);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.rm_count == 2u);
    assert(touch->read(touch->self, &pt, 1u, &count) == XIAOTAI_ERR_INVALID_STATE);
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(touch->close(touch->self) == XIAOTAI_OK);
    assert(s_sim.add_count == 3u && s_sim.rm_count == 3u);
    xiaotai_touch_gt911_test_reset();
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    assert(cap && cap->ops);
    s_bus.port = 1;
    s_bus.hz = 400000u;
    assert((cap->features & XIAOTAI_I2C_SHARED) && cap->ops_size >= sizeof(*s_bus.i2c_ops));
    s_bus.i2c_ops = cap->ops;
    assert(s_bus.i2c_ops->base.open((uint32_t)s_bus.port, s_bus.hz, &s_bus.l7_bus) == XIAOTAI_OK);
    bus_host_i2c((uint32_t)s_bus.port, host_i2c_responder);

    test_config_validation();
    test_probe_primary_and_alternate_fallback();
    test_polling_errors_and_no_ghost_touch();
    test_rotations_and_transforms();
    test_landscape_primary_only();
    test_close_error_and_reentry_guards();

    assert(s_bus.i2c_ops->base.close(s_bus.l7_bus) == XIAOTAI_OK);
    return 0;
}
