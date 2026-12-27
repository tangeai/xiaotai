// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/camera.h"

#define IDF_PCM_LIMIT 4096U
#define IDF_CAMERA_LIMIT (4U * 1024U * 1024U)
extern const xiaotai_pcm_ops_t bus_pcm;
extern const xiaotai_camera_ops_t bus_camera;

/* Assembly owns the native resources until unbound. Serialize routing with
 * open/close. Never route a device still in use by the legacy drivers.
 * Endpoint zero accepts one disabled, initialized S16LE I2S channel per
 * direction (standard mono/stereo or four-slot TDM RX). NULL unbinds. */
int bus_route_pcm(uint32_t mode, void *channel, uint32_t rate_hz, uint32_t channels);

/* Exclusive, running camera. DVP uses the esp_camera singleton. CSI uses
 * an esp_video nonblocking USERPTR queue with all buffers already queued.
 * Specify the actual wire format; paired YUV420 is not NV12. NULL unbinds. */
typedef struct {
    uint32_t format, width, height;
    int fd;
    uint32_t count, capacity, stride;
    uint8_t *pool[4];
} bus_camera_route_t;
int bus_route_camera(const bus_camera_route_t *route);
