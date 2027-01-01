// SPDX-License-Identifier: MIT
#pragma once
/* A camera sensor on MIPI CSI behind the image signal processor as a camera
 * part (xiaotai_camera_t). One size (the sensor mode the firmware project
 * configures), frames as XIAOTAI_CAMERA_YUV420_PAIRED. The sensor's control
 * bus (SCCB) is the shared I2C bus. set_power(true) starts the video subsystem
 * once and checks the sensor's identity; open() takes the frame memory on
 * first use and keeps it for later sessions. Plain C, no platform types. */
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_camera;

/* A register change applied after each open(): reg = (reg & ~mask) | (value & mask). */
typedef struct {
    uint16_t reg;
    uint8_t value;
    uint8_t mask;
} xiaotai_camera_csi_reg_t;

typedef struct {
    xiaotai_i2c_bus_t *sccb;
    uint32_t sccb_hz;
    uint8_t sensor_address;       /* 7-bit */
    uint16_t sensor_id_reg;       /* high byte at reg, low byte at reg + 1; 0: no check */
    uint16_t sensor_id;
    uint16_t width, height;       /* the configured sensor mode after the processor */
    uint8_t fps;
    uint8_t rotation;             /* quarter turns clockwise, see xiaotai_camera_desc_t */
    uint8_t buffers;              /* frame buffers; 0: 3 */
    const xiaotai_camera_csi_reg_t *setup;
    size_t setup_count;
} xiaotai_camera_csi_config_t;

/* Creates the part (once; no I/O). */
xiaotai_err_t xiaotai_camera_csi_create(const xiaotai_camera_csi_config_t *config,
                                        const struct xiaotai_camera **camera);

/* One line: sensor, state, frame size and counters. */
void xiaotai_camera_csi_report(const struct xiaotai_camera *camera,
                               void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
