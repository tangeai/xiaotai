// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "xiaotai/port/camera.h"

#define CSI_LIMIT (4U * 1024U * 1024U)
#define CSI_SLOTS 4U

extern const xiaotai_camera_csi_ops_t bus_camera_csi;

/* One endpoint. The caller serializes operations including cleanup retries.
 * A failed open may still need device_close, even before allocating slots. */
typedef struct {
    uint32_t count, minimum;
} csi_pool_t;

typedef struct {
    uint32_t index, bytes, sequence;
    uint64_t timestamp;
    uintptr_t address;
    bool bad;
} csi_completion_t;

int csi_device_prepare(uint32_t port, uint32_t hz, bool bind);
int csi_device_open(const xiaotai_stream_config_t *, const xiaotai_camera_csi_options_t *, csi_pool_t *);
bool csi_device_memory(const void *ptr);
int csi_device_queue(uint32_t index, uint8_t *data, uint32_t capacity);
int csi_device_start(void);
int csi_device_poll(csi_completion_t *done);
int csi_device_close(uint32_t ms);

bool csi_bound(void);
#ifdef BUS_CAMERA_CSI
bool csi_base_routed(void);
int csi_bus_lock(uint32_t port, void **native);
void csi_bus_unlock(uint32_t port, bool bind);
#endif
