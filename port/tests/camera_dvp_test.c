// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include "bus_host.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/i2c.h"

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    assert(cap && cap->minor >= 5 && (cap->features & XIAOTAI_CAMERA_DVP_CAPTURE));
    assert(cap->ops_size >= sizeof(xiaotai_camera_dvp_ops_t) && (cap->features & XIAOTAI_CAMERA_CSI_QUEUE));
    const xiaotai_camera_dvp_ops_t *ops = cap->ops;
    const xiaotai_stream_ops_t *io = &ops->base.base.stream;
    const xiaotai_i2c_ops_t *bus = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CAMERA_CAPTURE, XIAOTAI_FORMAT_YUYV, 320, 240, 0, 0};
    xiaotai_camera_dvp_options_t a = {sizeof(a), 0, 20000000, 0, 0x9b, 0x2145};
    xiaotai_stream_t *s = (void *)&c;
    uint32_t alignment = 17, pid = 42;
#define OPEN() ops->open_dvp(&c, &a, &s, &alignment, &pid)
    assert(ops->open_dvp(&c, &a, &s, &alignment, NULL) == XIAOTAI_ERR_INVALID_ARG);
    a.struct_size--;
    a.buffers = 256;
    assert(OPEN() == XIAOTAI_ERR_INVALID_SIZE);
    a.struct_size++;
    assert(OPEN() == XIAOTAI_ERR_INVALID_ARG);
    a.buffers = 0;
    c.width = UINT32_MAX - 1;
    a.controller = UINT32_MAX;
    c.format = XIAOTAI_FORMAT_NV12;
    assert(OPEN() == XIAOTAI_ERR_INVALID_SIZE);
    c.width = 320;
    assert(OPEN() == XIAOTAI_ERR_NOT_FOUND);
    a.controller = 0;
    assert(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    c.format = XIAOTAI_FORMAT_YUYV;
    assert(OPEN() == XIAOTAI_ERR_INVALID_STATE);
    static xiaotai_i2c_t *wire;
    assert(!bus->open(0, 100000, &wire));
    a.xclk_hz++;
    assert(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    a.xclk_hz--;
    a.alternate_sensor_id = 0;
    assert(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s == (void *)&c && alignment == 17 && pid == 42);
    a.alternate_sensor_id = 0x2145;
    xiaotai_loan_t *previous = NULL;
    for (unsigned i = 0; i < 100; ++i) {
        xiaotai_stream_t *stale = s;
        assert(!OPEN() && pid == 0x2145 && alignment && !(alignment & (alignment - 1)));
        assert(io->close(stale, 0) == XIAOTAI_ERR_INVALID_STATE);
        assert(OPEN() == XIAOTAI_ERR_BUSY);
        assert(bus->close(wire) == XIAOTAI_ERR_BUSY);
        assert(ops->base.prepare_csi(0, 0, 0) == XIAOTAI_ERR_BUSY);
        assert(io->open(&c, &s, &alignment) == XIAOTAI_ERR_BUSY);
        xiaotai_loan_t *loan;
        const uint8_t *data;
        struct { xiaotai_buffer_t info; uint32_t tail; } b = {{.struct_size = sizeof(b)}, 123};
        assert(!io->acquire(s, &loan, &data, &b.info, 0));
        assert(data && !((uintptr_t)data % alignment) && b.info.bytes == 153600 && b.info.stride == 640);
        assert(b.info.struct_size == sizeof(b) && b.tail == 123 && b.info.width == 320 && b.info.height == 240);
        assert(io->acquire(s, &loan, &data, &b.info, 0) == XIAOTAI_ERR_BUSY);
        if (previous) assert(io->release(previous) == XIAOTAI_ERR_INVALID_STATE);
        assert(io->close(s, 0) == XIAOTAI_ERR_BUSY);
        assert(io->acquire(s, &loan, &data, &b.info, 0) == XIAOTAI_ERR_INVALID_STATE);
        assert(!io->release(loan));
        assert(io->release(loan) == XIAOTAI_ERR_INVALID_STATE);
        previous = loan;
        assert(!io->close(s, UINT32_MAX));
        assert(io->close(s, 0) == XIAOTAI_ERR_INVALID_STATE);
    }
    assert(!bus->close(wire));
    assert(!bus->open(0, 100000, &wire));
    assert(!ops->base.prepare_csi(0, 0, 0));
    assert(OPEN() == XIAOTAI_ERR_BUSY);
    return 0;
}
