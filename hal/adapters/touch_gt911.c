// SPDX-License-Identifier: MIT
/* L5 HAL touch adapter for xiaotai_touch_gt911_create()
 * (xiaotai/drivers/touch_gt911.h -> xiaotai/hal.h).
 * Reuses the pure C11 L6 GT911 driver (hal/drivers/gt911/gt911.c) over the
 * serialized shared I2C bus without vendor SDK/RTOS headers or heap
 * allocations. */
#include "xiaotai/drivers/touch_gt911.h"
#include "xiaotai/hal.h"
#include "../drivers/esp-idf/i2c_bus_esp.h"
#include "../drivers/gt911/gt911.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"

enum {
    GT911_ADDR_PRIMARY = 0x5Du,
    GT911_ADDR_ALTERNATE = 0x14u,
    GT911_PART_SLOTS = 2,
    GT911_OPEN_TIMEOUT_MS = 1000u,
    GT911_READ_TIMEOUT_MS = 100u,
    GT911_CLOSE_TIMEOUT_MS = 200u,
    GT911_I2C_TRANSFER_LIMIT = 64u,
    GT911_HOLD_EXPIRE_US = 100000, /* 100 ms without a ready frame clears held state */
};

typedef struct {
    xiaotai_i2c_bus_t *bus;
    void *dev;
    uint8_t address;
} gt911_bus_bridge_t;

typedef struct {
    atomic_bool allocated;
    xiaotai_touch_t part;
    xiaotai_touch_gt911_config_t cfg;
    gt911_bus_bridge_t bridge;
    gt911_t dev;
    uint16_t mid_width;
    uint16_t mid_height;
    uint8_t last_count;
    xiaotai_touch_point_t last_points[GT911_MAX_POINTS];
    int64_t last_update_us;
    bool open;
} gt911_part_t;

static gt911_part_t s_parts[GT911_PART_SLOTS];

static bool valid_gt911_addr(uint8_t addr)
{
    return addr == GT911_ADDR_PRIMARY || addr == GT911_ADDR_ALTERNATE;
}

static bool valid_rotation(uint16_t rot)
{
    return rot == 0u || rot == 90u || rot == 180u || rot == 270u;
}

static xiaotai_err_t bridge_open_unsupported(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)controller;
    (void)hz;
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t bridge_close_unsupported(xiaotai_i2c_t *bus)
{
    (void)bus;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t bridge_transfer(xiaotai_i2c_t *handle, uint32_t address,
                                     const uint8_t *tx, uint32_t tx_bytes,
                                     uint8_t *rx, uint32_t rx_bytes, uint32_t timeout_ms)
{
    const gt911_bus_bridge_t *b = (const gt911_bus_bridge_t *)handle;
    if (!b || !b->bus || !b->dev || address != (uint32_t)b->address ||
        !tx || tx_bytes == 0u || (rx_bytes > 0u && !rx)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const int timeout = timeout_ms == UINT32_MAX ? -1
                      : timeout_ms > (uint32_t)INT_MAX ? INT_MAX
                                                       : (int)timeout_ms;
    if (rx_bytes > 0u) {
        return xiaotai_i2c_bus_esp_transmit_receive(b->bus, b->dev, tx, tx_bytes, rx, rx_bytes, timeout);
    }
    return xiaotai_i2c_bus_esp_transmit(b->bus, b->dev, tx, tx_bytes, timeout);
}

static const xiaotai_i2c_ops_t s_bridge_i2c_ops = {
    .open = bridge_open_unsupported,
    .transfer = bridge_transfer,
    .close = bridge_close_unsupported,
};

static const xiaotai_chip_cap_t s_bridge_i2c_cap = {
    .struct_size = sizeof(xiaotai_chip_cap_t),
    .id = XIAOTAI_CHIP_I2C,
    .major = XIAOTAI_I2C_API_VERSION_MAJOR,
    .minor = XIAOTAI_I2C_API_VERSION_MINOR,
    .patch = XIAOTAI_I2C_API_VERSION_PATCH,
    .features = 0u,
    .limit = GT911_I2C_TRANSFER_LIMIT,
    .ops_size = sizeof(xiaotai_i2c_ops_t),
    .ops = &s_bridge_i2c_ops,
};

static const xiaotai_chip_cap_t *gt911_bus_query(uint32_t id)
{
    return id == XIAOTAI_CHIP_I2C ? &s_bridge_i2c_cap : NULL;
}

static void clear_touch_state(gt911_part_t *p)
{
    p->last_count = 0u;
    p->last_update_us = 0;
}

static void rotate_point(uint16_t x, uint16_t y, uint16_t mid_w, uint16_t mid_h, uint16_t rotation,
                         uint16_t *out_x, uint16_t *out_y)
{
    switch (rotation) {
    case 90u:
        *out_x = (uint16_t)(mid_h - 1u - y);
        *out_y = x;
        break;
    case 180u:
        *out_x = (uint16_t)(mid_w - 1u - x);
        *out_y = (uint16_t)(mid_h - 1u - y);
        break;
    case 270u:
        *out_x = y;
        *out_y = (uint16_t)(mid_w - 1u - x);
        break;
    default:
        *out_x = x;
        *out_y = y;
        break;
    }
}

static xiaotai_err_t try_open_address(gt911_part_t *p, uint8_t address)
{
    const xiaotai_err_t probe_err = xiaotai_i2c_bus_probe(p->cfg.bus, address);
    if (probe_err != XIAOTAI_OK) return probe_err;

    void *dev = NULL;
    const uint32_t hz = xiaotai_i2c_bus_hz(p->cfg.bus);
    xiaotai_err_t err = xiaotai_i2c_bus_esp_add_device(p->cfg.bus, address, hz, &dev);
    if (err != XIAOTAI_OK) return err;

    p->bridge.bus = p->cfg.bus;
    p->bridge.dev = dev;
    p->bridge.address = address;
    memset(&p->dev, 0, sizeof(p->dev));

    const gt911_config_t gt_cfg = {
        .address = address,
        .width = p->cfg.native_width,
        .height = p->cfg.native_height,
        .mirror_x = p->cfg.mirror_x,
        .mirror_y = p->cfg.mirror_y,
        .swap_xy = p->cfg.swap_xy,
    };
    err = (xiaotai_err_t)gt911_driver.open(&p->dev, gt911_bus_query, (xiaotai_i2c_t *)&p->bridge,
                                           &gt_cfg, GT911_OPEN_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        (void)xiaotai_i2c_bus_esp_rm_device(p->cfg.bus, dev);
        p->bridge.dev = NULL;
        p->bridge.address = 0u;
        memset(&p->dev, 0, sizeof(p->dev));
        return err;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t part_open(void *self)
{
    gt911_part_t *p = (gt911_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (p->open) return XIAOTAI_OK;

    const uint8_t candidates[2] = {p->cfg.address, p->cfg.alternate_address};
    const size_t candidate_count = p->cfg.alternate_address ? 2u : 1u;
    xiaotai_err_t last_err = XIAOTAI_ERR_NOT_FOUND;

    for (size_t i = 0u; i < candidate_count; ++i) {
        const xiaotai_err_t err = try_open_address(p, candidates[i]);
        if (err == XIAOTAI_OK) {
            clear_touch_state(p);
            p->open = true;
            return XIAOTAI_OK;
        }
        if (err != XIAOTAI_ERR_NOT_FOUND || last_err == XIAOTAI_ERR_NOT_FOUND) {
            last_err = err;
        }
    }
    clear_touch_state(p);
    return last_err;
}

static xiaotai_err_t part_read(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    gt911_part_t *p = (gt911_part_t *)self;
    if (!count) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0u;
    if (!p || (capacity > 0u && !points)) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) return XIAOTAI_ERR_INVALID_STATE;

    gt911_frame_t frame = {0};
    const xiaotai_err_t err = (xiaotai_err_t)gt911_read(&p->dev, &frame, GT911_READ_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        clear_touch_state(p);
        return err;
    }

    if (frame.ready) {
        if (frame.count == 0u) {
            clear_touch_state(p);
            return XIAOTAI_OK;
        }
        if (frame.count > GT911_MAX_POINTS) {
            clear_touch_state(p);
            return XIAOTAI_ERR_INVALID_RESPONSE;
        }
        xiaotai_touch_point_t mapped[GT911_MAX_POINTS];
        for (uint32_t i = 0u; i < frame.count; ++i) {
            if (frame.points[i].x >= p->mid_width || frame.points[i].y >= p->mid_height) {
                clear_touch_state(p);
                return XIAOTAI_ERR_INVALID_RESPONSE;
            }
            uint16_t lx = 0u, ly = 0u;
            rotate_point((uint16_t)frame.points[i].x, (uint16_t)frame.points[i].y,
                         p->mid_width, p->mid_height, p->cfg.rotation, &lx, &ly);
            if (lx >= p->part.desc.width || ly >= p->part.desc.height) {
                clear_touch_state(p);
                return XIAOTAI_ERR_INVALID_RESPONSE;
            }
            mapped[i] = (xiaotai_touch_point_t){.x = lx, .y = ly};
        }
        memcpy(p->last_points, mapped, frame.count * sizeof(mapped[0]));
        p->last_count = (uint8_t)frame.count;
        p->last_update_us = xiaotai_time_us();
    } else if (p->last_count > 0u) {
        const int64_t elapsed_us = xiaotai_time_us() - p->last_update_us;
        if (elapsed_us < 0 || elapsed_us >= GT911_HOLD_EXPIRE_US) {
            clear_touch_state(p);
        }
    }

    const size_t out_n = p->last_count < capacity ? (size_t)p->last_count : capacity;
    if (out_n > 0u) {
        memcpy(points, p->last_points, out_n * sizeof(points[0]));
    }
    *count = out_n;
    return XIAOTAI_OK;
}

static xiaotai_err_t part_close(void *self)
{
    gt911_part_t *p = (gt911_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) return XIAOTAI_OK;

    xiaotai_err_t err = (xiaotai_err_t)gt911_close(&p->dev, GT911_CLOSE_TIMEOUT_MS);
    if (err != XIAOTAI_OK) return err;
    if (p->bridge.dev) {
        /* Per i2c_bus_esp.h, removal consumes the token even on failure; the
         * shared bus adapter owns retiring and retrying the underlying handle. */
        err = xiaotai_i2c_bus_esp_rm_device(p->cfg.bus, p->bridge.dev);
        p->bridge.dev = NULL;
    }
    p->bridge.address = 0u;
    clear_touch_state(p);
    p->open = false;
    return err;
}

xiaotai_err_t xiaotai_touch_gt911_create(const xiaotai_touch_gt911_config_t *config,
                                         const struct xiaotai_touch **out)
{
    if (!config || !out || !config->bus || !valid_gt911_addr(config->address) ||
        config->native_width < 2u || config->native_height < 2u || !valid_rotation(config->rotation)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (config->alternate_address != 0u &&
        (!valid_gt911_addr(config->alternate_address) || config->alternate_address == config->address)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    const int reset_pin = config->pins_explicit ? config->reset_pin : -1;
    const int int_pin = config->pins_explicit ? config->int_pin : -1;
    if (reset_pin < -1 || int_pin < -1 || (reset_pin >= 0 && reset_pin == int_pin)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (config->use_interrupt) {
        if (int_pin < 0) return XIAOTAI_ERR_INVALID_ARG;
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (reset_pin >= 0) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    gt911_part_t *p = NULL;
    for (size_t i = 0u; i < GT911_PART_SLOTS; ++i) {
        if (!atomic_exchange(&s_parts[i].allocated, true)) {
            p = &s_parts[i];
            break;
        }
    }
    if (!p) return XIAOTAI_ERR_NO_MEM;

    memset(&p->part, 0, sizeof(p->part));
    memset(&p->bridge, 0, sizeof(p->bridge));
    memset(&p->dev, 0, sizeof(p->dev));
    p->cfg = *config;
    p->open = false;
    clear_touch_state(p);

    const uint16_t mid_w = config->swap_xy ? config->native_height : config->native_width;
    const uint16_t mid_h = config->swap_xy ? config->native_width : config->native_height;
    const bool rot_swap = (config->rotation == 90u || config->rotation == 270u);
    p->mid_width = mid_w;
    p->mid_height = mid_h;
    p->part.desc = (xiaotai_touch_desc_t){
        .width = rot_swap ? mid_h : mid_w,
        .height = rot_swap ? mid_w : mid_h,
        .max_points = GT911_MAX_POINTS,
    };
    p->part.open = part_open;
    p->part.read = part_read;
    p->part.close = part_close;
    p->part.self = p;

    *out = &p->part;
    return XIAOTAI_OK;
}

#ifdef XIAOTAI_HAL_TOUCH_GT911_TEST
void xiaotai_touch_gt911_test_reset(void);
void xiaotai_touch_gt911_test_reset(void)
{
    for (size_t i = 0u; i < GT911_PART_SLOTS; ++i) {
        if (s_parts[i].open) {
            (void)part_close(&s_parts[i]);
        }
        memset(&s_parts[i], 0, sizeof(s_parts[i]));
        atomic_store(&s_parts[i].allocated, false);
    }
}
#endif
