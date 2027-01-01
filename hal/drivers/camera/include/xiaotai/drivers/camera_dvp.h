// SPDX-License-Identifier: MIT
#pragma once
/* A camera sensor on the chip's parallel (DVP) camera port as a camera part
 * (xiaotai_camera_t): one size, frames as XIAOTAI_CAMERA_YUV422 (packed YUYV)
 * in external RAM. The sensor's control bus (SCCB) is the shared I2C bus. The
 * board switches the sensor's supply (power below). open() starts the port
 * and the sensor, close() stops both; borrow() never waits: it takes a frame
 * only when the port has one ready. The port's DMA staging stays in internal
 * RAM and is capped by the firmware project's configuration. Plain C, no
 * platform types. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_camera;

typedef struct {
    xiaotai_i2c_bus_t *sccb;
    int xclk_pin;
    uint32_t xclk_hz;
    int xclk_timer, xclk_channel;     /* the PWM timer and channel making the clock */
    int data_pins[8];                 /* D0..D7 */
    int vsync_pin, href_pin, pclk_pin;
    uint16_t sensor_id, alternate_sensor_id; /* the sensor found must be one of them; 0: any */
    uint16_t width, height;           /* the one size: 320 x 240 */
    uint8_t rotation;                 /* quarter turns clockwise, see xiaotai_camera_desc_t */
    uint8_t buffers;                  /* frame buffers in external RAM; 0: 2 */
    /* The board's switch of the sensor supply; NULL: always powered. */
    xiaotai_err_t (*power)(void *ctx, bool on);
    void *power_ctx;
    uint16_t power_settle_ms;
} xiaotai_camera_dvp_config_t;

/* [board] Creates the part (once; no I/O). The configuration is copied. */
xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *config,
                                        const struct xiaotai_camera **camera);

/* [any] One line: sensor, state and counters. */
void xiaotai_camera_dvp_report(const struct xiaotai_camera *camera,
                               void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
