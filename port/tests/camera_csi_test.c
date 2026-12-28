// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include "bus_host.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/i2c.h"

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    assert(cap && cap->minor >= 4 && (cap->features & XIAOTAI_CAMERA_CSI_QUEUE));
    assert(cap->ops_size >= sizeof(xiaotai_camera_csi_ops_t));
    const xiaotai_camera_csi_ops_t *ops = cap->ops;
    const xiaotai_stream_ops_t *io = &ops->base.stream;
    const xiaotai_i2c_ops_t *bus = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    assert(ops->prepare_csi(1, 0, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(ops->prepare_csi(0, UINT32_MAX, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CAMERA_CAPTURE, XIAOTAI_FORMAT_YUV420_PAIRED, 8, 4, 0, 0};
    xiaotai_camera_csi_options_t a = {sizeof(a), 45, 0, 0, 0, 0};
    xiaotai_stream_t *s = NULL;
    uint32_t alignment = 17;
#define OPEN() ops->open_csi(&c, &a, &s, &alignment)
    assert(ops->open_csi(NULL, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    a.struct_size--;
    a.fps = 0;
    assert(OPEN() == XIAOTAI_ERR_INVALID_SIZE);
    a.struct_size++;
    assert(OPEN() == XIAOTAI_ERR_INVALID_ARG);
    a.fps = 45;
    a.exposure_us = 22223;
    assert(OPEN() == XIAOTAI_ERR_INVALID_ARG);
    a.exposure_us = 0;
    a.buffers = 5;
    assert(OPEN() == XIAOTAI_ERR_INVALID_ARG);
    a.buffers = 0;
    c.width = UINT32_MAX - 1U;
    c.endpoint = 1;
    c.format = XIAOTAI_FORMAT_NV12;
    assert(OPEN() == XIAOTAI_ERR_INVALID_SIZE);
    c.width = 8;
    assert(OPEN() == XIAOTAI_ERR_NOT_FOUND);
    c.endpoint = 0;
    assert(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    c.format = XIAOTAI_FORMAT_YUV420_PAIRED;
    a.flip = XIAOTAI_CAMERA_ON;
    assert(OPEN() == XIAOTAI_ERR_INVALID_STATE);
    static xiaotai_i2c_t *wire; /* Board lifetime, including between streams. */
    assert(!bus->open(0, 100000, &wire));
    assert(ops->prepare_csi(0, 0, 123) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!ops->prepare_csi(0, 0, 0));
    assert(!ops->prepare_csi(0, 0, 100000));
    assert(ops->prepare_csi(0, UINT32_MAX, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(ops->prepare_csi(0, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->prepare_csi(0, 0, 400000) == XIAOTAI_ERR_BUSY);
    assert(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!s && alignment == 17);
    a.flip = 0;
    assert(!OPEN() && s && alignment == 64);
    a.mirror = XIAOTAI_CAMERA_ON;
    assert(OPEN() == XIAOTAI_ERR_BUSY);
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_ERR_BUSY);
    c.width = 10;
    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
    xiaotai_buffer_t b = {.struct_size = sizeof(b) - 1};
    assert(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_SIZE);
    b.struct_size++;
    assert(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!ops->start_csi(s));
    assert(ops->start_csi(s) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->acquire(s, &loan, &data, &b, 20));
    assert(b.width == 8 && b.height == 4 && b.stride == 12 && b.bytes == 48 && b.capacity == 64);
    assert(!((uintptr_t)data % alignment) && !b.x && !b.y);
    assert(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_BUSY);
    xiaotai_camera_csi_info_t info = {.struct_size = sizeof(info) - 1};
    assert(ops->csi_info(loan, &info) == XIAOTAI_ERR_INVALID_SIZE);
    ++info.struct_size;
    assert(!ops->csi_info(loan, &info) && info.buffers == 3);
    assert(io->release(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->release((xiaotai_loan_t *)&info) == XIAOTAI_ERR_INVALID_STATE);
    assert(io->close(s, 0) == XIAOTAI_ERR_BUSY);
    assert(!io->release(loan));
    assert(io->release(loan) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->csi_info(loan, &info) == XIAOTAI_ERR_INVALID_STATE);
    assert(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->close(s, 0));
    assert(bus->close(wire) == XIAOTAI_ERR_BUSY);
    a.mirror = 0;
    a.buffers = 1;
    assert(!OPEN() && !io->close(s, 0));
    return 0;
}
