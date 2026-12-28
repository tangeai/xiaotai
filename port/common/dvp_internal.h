// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/camera.h"

#define DVP_LIMIT (4U * 1024U * 1024U)
#define DVP_WIDTH 320U
#define DVP_HEIGHT 240U
#define DVP_ALIGNMENT 16U
#define DVP_BYTES (2U * DVP_WIDTH * DVP_HEIGHT)

extern const xiaotai_camera_dvp_ops_t bus_camera_dvp;
bool dvp_bound(void);

typedef struct {
    int data[8], vsync, href, pclk, xclk;
    uint32_t hz, timer, channel;
} dvp_route_t;

typedef struct {
    const uint8_t *data;
    uint64_t timestamp;
    size_t bytes;
    bool valid;
} dvp_frame_t;

/* The caller serializes endpoint zero. Begin/end bracket all sensor I/O.
 * Binding survives a failed rollback or a failed close. */
bool dvp_controller_exists(uint32_t port);
int dvp_bus_begin(uint32_t port, uint32_t ms);
void dvp_bus_end(uint32_t port, bool bound);
int dvp_device_open(const xiaotai_camera_dvp_options_t *, uint32_t *id);
int dvp_device_close(uint32_t ms);
int dvp_device_poll(dvp_frame_t *frame);
int dvp_device_return(void);

#ifdef BUS_CAMERA_DVP
bool dvp_base_routed(void);
int dvp_route_claim(const dvp_route_t *route);
void dvp_route_release(const dvp_route_t *route);
#endif
