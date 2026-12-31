// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/chip.h"
#include "xiaotai/port/i2c.h"

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

// Assembly only, before any opens. Use physical controller numbers. Routes
// and low-speed timers and channels used by PWM must be dedicated to
// this port. Do not register a controller still owned by a legacy driver.
// Physical topology is an assembly fact. Neither a free controller nor an
// idle SDA/SCL sample proves that there is no other master on the wires.
typedef enum {
    BUS_I2C_UNKNOWN = 0,
    BUS_I2C_SINGLE_MASTER = 1,
    BUS_I2C_MULTI_MASTER = 2
} bus_i2c_topology;

static inline int bus_check_topology(bus_i2c_topology topology)
{
    return topology == BUS_I2C_SINGLE_MASTER ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}

int bus_route_i2c(uint32_t port, int sda, int scl, bus_i2c_topology topology);
int bus_route_spi(uint32_t port, int mosi, int miso, int clk);

/* Serialized I2C 7-bit address probe (0x08..0x77) sharing the physical
 * controller lock with bus_i2c transactions so in-flight transfers are never
 * disturbed. Suitable for GT911 (0x5D / 0x14) and ES7210 (0x40..0x43). */
xiaotai_err_t bus_i2c_probe(xiaotai_i2c_t *bus, uint32_t address, uint32_t timeout_ms);
xiaotai_err_t bus_i2c_probe_first(xiaotai_i2c_t *bus, const uint8_t *addresses, size_t count,
                                  uint32_t timeout_ms, uint8_t *found_out);

/* MIPI-DSI endpoint route (ESP32-P4 and future DSI-capable targets).
 * Assembly binds PHY lanes, optional on-chip LDO rail (e.g. LDO3 @ 2500 mV),
 * and DPI video timing to endpoint before opening XIAOTAI_CHIP_DSI / DISPLAY. */
typedef struct {
    uint8_t bus_id;
    uint8_t lanes;          /* 1 or 2 */
    uint16_t lane_mbps;     /* 1..1500 */
    uint8_t ldo_channel;    /* 0: external/none; 1..4: on-chip LDO channel */
    uint16_t ldo_mv;        /* required (500..3300 mV) when ldo_channel > 0 */
    uint32_t pixel_clock_hz;
    uint16_t h_size, v_size;
    uint16_t hsync, hbp, hfp;
    uint16_t vsync, vbp, vfp;
    uint8_t buffers;        /* 1 or 2 DPI frame buffers */
} bus_dsi_route_t;

int bus_route_dsi(uint32_t endpoint, const bus_dsi_route_t *route);

/* Register a GPIO/LEDC backlight pin for reboot-safe shutdown.
 * At registration time, drives the pin to its inactive (OFF) level and calls
 * gpio_hold_dis() so any cross-reboot pad hold from a prior esp_restart() is
 * released cleanly before display bring-up. Inside esp_restart(), the
 * registered shutdown handler disconnects LEDC, drives the OFF level, and
 * calls gpio_hold_en() so the backlight stays dark across soft reboot.
 * pin < 0 is a safe no-op returning XIAOTAI_OK. */
int bus_register_backlight_shutdown(int pin, bool active_low);
