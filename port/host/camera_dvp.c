// SPDX-License-Identifier: MIT
/* Simulated GC2145, fixed 20 MHz clock, QVGA YUYV at 30 fps. */
#include "dvp_internal.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <string.h>

static uint8_t *pool;
static uint32_t count;
static int64_t first, last;

int dvp_device_open(const xiaotai_camera_dvp_options_t *a, uint32_t *id)
{
    if (a->xclk_hz != 20000000) return XIAOTAI_ERR_NOT_SUPPORTED;
    count = a->buffers;
    pool = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, DVP_ALIGNMENT, count * DVP_BYTES);
    if (!pool) return XIAOTAI_ERR_NO_MEM;
    memset(pool, 128, count * DVP_BYTES);
    first = xiaotai_time_us();
    last = -1;
    *id = 0x2145;
    return XIAOTAI_OK;
}

int dvp_device_poll(dvp_frame_t *frame)
{
    int64_t n = (xiaotai_time_us() - first) * 30 / 1000000;
    if (n == last) return XIAOTAI_ERR_TIMEOUT;
    last = n;
    *frame = (dvp_frame_t){pool + (n % count) * DVP_BYTES, first + n * 1000000 / 30, DVP_BYTES, true};
    return XIAOTAI_OK;
}

int dvp_device_return(void) { return XIAOTAI_OK; }

int dvp_device_close(uint32_t ms)
{
    (void)ms;
    if (pool) xiaotai_mem_free(pool);
    pool = NULL;
    return XIAOTAI_OK;
}
