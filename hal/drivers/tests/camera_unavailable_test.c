// SPDX-License-Identifier: MIT
/* A build without native camera components must still provide safe stubs. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/hal.h"
#include "xiaotai/drivers/h264_encoder.h"
#include "xiaotai/drivers/jpeg_encoder.h"

#include "bus_host.h"
#include "camera_query.h"

const xiaotai_chip_query_t xiaotai_camera_query = xiaotai_chip_query;
int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus) { (void)bus; assert(0); return -1; }

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    (void)id;
    return NULL;
}

int main(void)
{
    const xiaotai_camera_t *camera = NULL;
    int rc = xiaotai_camera_dvp_create(NULL, &camera);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!camera);
    bool h264_available = xiaotai_h264_available();
    assert(!h264_available);
    bool jpeg_available = xiaotai_jpeg_available();
    assert(!jpeg_available);
    int token;
    xiaotai_h264_encoder_t *h264 = (void *)&token;
    xiaotai_jpeg_encoder_t *jpeg = (void *)&token;
    rc = xiaotai_h264_open(NULL, &h264);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED && !h264);
    rc = xiaotai_jpeg_open(NULL, &jpeg);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED && !jpeg);
    xiaotai_h264_close(h264);
    xiaotai_jpeg_close(jpeg);
    return 0;
}
