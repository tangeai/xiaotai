// SPDX-License-Identifier: MIT
#pragma once
/* Platform-private assembly contract for Beken BK7258 (port/beken).
 *
 * Used by firmware/beken/ startup assembly and Beken HAL adapters; never
 * included by portable layers (L1-L4). */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/chip.h"
#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Discovery entry point injected by port/beken at assembly. */
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

/* Physical I2C topology declared at assembly. */
typedef enum {
    BUS_BK_I2C_UNKNOWN = 0,
    BUS_BK_I2C_SINGLE_MASTER = 1,
    BUS_BK_I2C_MULTI_MASTER = 2,
} bus_bk_i2c_topology_t;

/* Register physical I2C/SPI pin routes before opening devices.
 * On BK7258, routing SPI with clk=GPIO2, cs/dc/mosi on GPIO3/4 transparently
 * enables hardware SPI/QSPI1 acceleration inside port/beken without exposing
 * controller handoff to L5/L6. */
int bus_bk_route_i2c(uint32_t controller, int sda, int scl, bus_bk_i2c_topology_t topology);
int bus_bk_route_spi(uint32_t controller, int mosi, int miso, int clk);

/* Shared physical I2C controller mutex (e.g. SIM_I2C1 on GPIO42/43 shared
 * between FT6336 touch I2C transactions and DVP camera SCCB probe/open/close). */
xiaotai_err_t bus_bk_i2c_shared_lock(uint32_t controller, uint32_t timeout_ms);
void bus_bk_i2c_shared_unlock(uint32_t controller);

/* Camera DVP board-level pin/SCCB routing registered before opening XIAOTAI_CHIP_CAMERA. */
typedef struct {
    uint32_t sccb_controller; /* physical I2C controller shared with touch (default 2 = SIM_I2C1 on GPIO42/43) */
    int scl_pin;
    int sda_pin;
    int pwdn_pin;             /* -1 or 0xff if unused */
    int reset_pin;            /* -1 or 0xff if unused */
    int power_pin;            /* -1 or 0xff if unused */
    int shared_power_pin;     /* -1 or 0xff if unused; shared peripheral rail (never driven low on camera close) */
} xiaotai_bk_camera_pins_t;

xiaotai_err_t xiaotai_bk_camera_set_pins(uint32_t endpoint, const xiaotai_bk_camera_pins_t *pins);

/* Pre-reserve the DVP H.264 controller (and its 40 KiB internal SRAM line
 * buffer) during early AP boot before Wi-Fi/MQTT/TiRTC fragment internal SRAM.
 * Idempotent: subsequent calls on an already-reserved endpoint return OK. */
xiaotai_err_t xiaotai_bk_camera_reserve(uint32_t endpoint);

/* Request an immediate H.264 IDR keyframe on an open DVP camera stream
 * (DVP_IOCTL_CMD_H264_IDR_RESET). */
xiaotai_err_t xiaotai_bk_camera_request_keyframe(xiaotai_stream_t *stream);

/* Display endpoint routing (endpoint 0: primary SPI/QSPI1, endpoint 1: secondary QSPI0). */
typedef struct {
    uint32_t bus_id;          /* Armino LCD SPI/QSPI controller ID (1=QSPI1/SPI1, 0=QSPI0) */
    int dc_pin;
    int reset_pin;
    int te_pin;               /* -1 if unused */
    uint32_t clock_hz;
} xiaotai_bk_display_route_t;

xiaotai_err_t xiaotai_bk_display_set_route(uint32_t endpoint, const xiaotai_bk_display_route_t *route);

#ifdef __cplusplus
}
#endif
