// SPDX-License-Identifier: MIT
/* Virtual fixed-rate sensor. Generate neutral paired rows before streaming,
 * so the simulated DMA completion path only handles timestamps and indices. */
#include "csi_internal.h"
#include "bus_internal.h"
#include <string.h>

static uint32_t queued, sequence;
static int64_t first;
static bool running;

int csi_device_open(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                    csi_pool_t *pool)
{
    (void)c;
    if (a->fps != 45 || a->exposure_us || a->flip || a->mirror) return XIAOTAI_ERR_NOT_SUPPORTED;
    pool->count = a->buffers;
    return XIAOTAI_OK;
}

bool csi_device_memory(const void *ptr) { return ptr != NULL; }

int csi_device_queue(uint32_t index, uint8_t *data, uint32_t capacity)
{
    if (!running) memset(data, 128, capacity);
    queued |= 1U << index;
    return XIAOTAI_OK;
}

int csi_device_start(void)
{
    running = true;
    first = xiaotai_time_us();
    sequence = 0;
    return XIAOTAI_OK;
}

int csi_device_poll(csi_completion_t *done)
{
    int64_t now = xiaotai_time_us();
    uint32_t current = (uint32_t)((now - first) * 45 / 1000000) + 1U;
    if (!queued || sequence == current) return XIAOTAI_ERR_TIMEOUT;
    uint32_t i = 0;
    while (!(queued & (1U << i))) ++i;
    queued &= ~(1U << i);
    sequence = current;
    *done = (csi_completion_t){.index = i, .sequence = sequence, .timestamp = now};
    return XIAOTAI_OK;
}

int csi_device_close(uint32_t ms)
{
    (void)ms;
    running = false;
    queued = 0;
    return XIAOTAI_OK;
}
