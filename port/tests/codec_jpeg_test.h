// SPDX-License-Identifier: MIT
#pragma once
#include "bus_host.h"
#include "xiaotai/port/codec.h"
#include <stddef.h>
#include <assert.h>

#ifndef CODEC_JPEG_EXPECTED_ALIGNMENT
#define CODEC_JPEG_EXPECTED_ALIGNMENT 1U
#endif

static const xiaotai_codec_jpeg_ops_t *ops;
static xiaotai_stream_config_t config = {sizeof(config), 0, XIAOTAI_CODEC_JPEG_ENCODE, XIAOTAI_FORMAT_YUYV, 16, 16, 0, 0};
static xiaotai_stream_t *stream;
static uint8_t storage[16 * 34 + 1], output[2048];
static xiaotai_buffer_t info = {.struct_size = sizeof(info), .bytes = 544, .capacity = 544,
                                 .width = 16, .height = 16, .stride = 34};
static void rejected(uint32_t q, xiaotai_err_t error)
{
    uint32_t align = 777;
    xiaotai_stream_t *s = (void *)&config;
    assert(ops->open_jpeg(&config, q, &s, &align) == error);
    assert(align == 777 && s == (void *)&config);
}
static uint32_t encode(uint32_t capacity, xiaotai_err_t expected)
{
    xiaotai_job_t *job = NULL;
    assert(!ops->stream.submit(stream, storage + 1, &info, NULL, output, capacity, &job) && job);
    xiaotai_job_t *another = NULL;
    assert(ops->stream.submit(stream, storage + 1, &info, NULL, output, capacity, &another) == XIAOTAI_ERR_BUSY);
    assert(!another);
    uint32_t n = UINT32_MAX;
    xiaotai_err_t result;
    assert(!ops->stream.wait(job, 0, &result, &n) && result == expected);
    if (expected) assert(n == 0);
    else assert(n >= 4 && n <= capacity && output[0] == 255 && output[1] == 216 &&
                output[n - 2] == 255 && output[n - 1] == 217);
    return n;
}
static void exercise(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    assert(cap && cap->major == 1 && cap->minor >= 2 && cap->ops_size >= sizeof(*ops));
    const uint32_t bits = XIAOTAI_CODEC_JPEG_QUALITY | XIAOTAI_CODEC_JPEG_ENCODE;
    assert((cap->features & bits) == bits && cap->limit >= 153600);
    ops = cap->ops;
    config.mode = XIAOTAI_CODEC_JPEG_QUALITY;
    rejected(50, XIAOTAI_ERR_INVALID_ARG);
    config.mode = XIAOTAI_CODEC_JPEG_ENCODE;
    config.channels = 1;
    rejected(50, XIAOTAI_ERR_INVALID_ARG);
    config.channels = 0;
    rejected(0, XIAOTAI_ERR_INVALID_ARG);
    rejected(101, XIAOTAI_ERR_INVALID_ARG);
    config.struct_size--;
    rejected(1, XIAOTAI_ERR_INVALID_SIZE);
    config.struct_size++;
    config.width = 15;
    rejected(1, XIAOTAI_ERR_INVALID_ARG);
    config.width = UINT32_MAX - 1;
    rejected(1, XIAOTAI_ERR_INVALID_SIZE);
    config.width = 16;
    config.format = XIAOTAI_FORMAT_JPEG;
    rejected(1, XIAOTAI_ERR_NOT_SUPPORTED);
    config.format = XIAOTAI_FORMAT_YUYV;
    uint32_t alignment;
    assert(!ops->stream.open(&config, &stream, &alignment));
    assert(!ops->stream.close(stream, 0));
    assert(!ops->open_jpeg(&config, 85, &stream, &alignment) && alignment == CODEC_JPEG_EXPECTED_ALIGNMENT);
    for (unsigned i = 0; i < 512; ++i) storage[1 + i + i / 32 * 2] = (uint8_t)i;
    xiaotai_job_t *job = NULL;
    info.struct_size--;
    assert(ops->stream.submit(stream, storage, &info, NULL, output, 20, &job) == XIAOTAI_ERR_INVALID_SIZE && !job);
    info.struct_size++;
    info.stride = UINT32_MAX;
    assert(ops->stream.submit(stream, storage, &info, NULL, output, 20, &job) == XIAOTAI_ERR_INVALID_SIZE && !job);
    info.stride = 34;
    info.bytes--;
    assert(ops->stream.submit(stream, storage, &info, NULL, output, 20, &job) == XIAOTAI_ERR_INVALID_SIZE && !job);
    info.bytes++;
    assert(ops->stream.submit(stream, storage, &info, storage, output, 20, &job) == XIAOTAI_ERR_INVALID_ARG && !job);
    output[2] = 42;
    encode(2, XIAOTAI_ERR_INVALID_SIZE);
    assert(output[2] == 42);
    encode(sizeof output, XIAOTAI_OK);
    assert(!ops->stream.submit(stream, storage + 1, &info, NULL, output, sizeof output, &job));
    assert(ops->stream.close(stream, 0) == XIAOTAI_ERR_BUSY);
    assert(!ops->stream.cancel(job, 0));
    assert(ops->stream.submit(stream, storage, &info, NULL, output, 20, &job) == XIAOTAI_ERR_INVALID_STATE);
    assert(!ops->stream.close(stream, 0));
}
