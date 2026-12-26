// SPDX-License-Identifier: MIT
/* Synthetic chip and renderer. No SDK, physical panel, camera or DMA heap. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/port/codec.h"
#include "managed_parts.h"
#include "scaler_driver.h"
#include "stream_private.h"

struct xt_scaler_t { unsigned width, height; };
static struct xt_scaler_t device;
static int references, fits, error;
static uint32_t input[320 * 240], output[24 * 32 + 1];
static xiaotai_chip_cap_t cap;
static xiaotai_codec_ops_t ops;

int xt_port_scaler_open(xt_scaler_t **out, unsigned width, unsigned height)
{
    if (error) return error;
    assert(width == 24 && height == 32 && !references);
    device = (xt_scaler_t){width, height};
    ++references;
    *out = &device;
    return 0;
}

int xt_port_scaler_fit(xt_scaler_t *ctx, const uint32_t *src, size_t bytes,
                       unsigned char *dst, size_t size)
{
    assert(ctx == &device && references == 1);
    assert(src == input && bytes == sizeof(input));
    assert(dst == (uint8_t *)output && size == device.width * device.height * 4);
    ++fits;
    if (error) return error;
    memset(dst, 42, size);
    return 0;
}

void xt_port_scaler_close(xt_scaler_t *ctx)
{
    assert(ctx == &device && references == 1);
    --references;
}

static const xiaotai_chip_cap_t *lookup(uint32_t id)
{
    static const xiaotai_chip_cap_t discovery = {
        .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY,
        .major = XIAOTAI_CHIP_API_VERSION_MAJOR, .minor = XIAOTAI_CHIP_API_VERSION_MINOR,
    };
    return id == XIAOTAI_CHIP_DISCOVERY ? &discovery : id == XIAOTAI_CHIP_CODEC ? &cap : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static xiaotai_chip_query_t query = lookup;
    static const xiaotai_board_ops_t board = {.ctx = &query};
    return &board;
}

static void stream_lifetime(void)
{
    const xiaotai_codec_ops_t *io = &xt_linux_cover_ops;
    xiaotai_stream_t *channel = NULL;
    xiaotai_job_t *job = NULL;
    xiaotai_err_t status;
    uint32_t bytes, alignment;
    xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg), .mode = XIAOTAI_CODEC_ROTATE90_COVER,
        .format = XIAOTAI_FORMAT_XRGB8888, .width = 24, .height = 32,
    };
    xiaotai_buffer_t info = {
        .struct_size = sizeof(info), .width = 320, .height = 240, .stride = 320 * 4,
        .capacity = sizeof(input), .bytes = sizeof(input),
    };
    const uint8_t *src = (const uint8_t *)input;
    uint8_t *dst = (uint8_t *)output;
    cfg.width = UINT32_MAX;
    assert(io->open(&cfg, &channel, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED);
    cfg.width = 24;
    assert(io->open(&cfg, &channel, &alignment) == XIAOTAI_OK && alignment == 4);
    --info.capacity;
    assert(io->submit(channel, src, &info, NULL, dst, sizeof(output), &job) == XIAOTAI_ERR_INVALID_SIZE);
    ++info.capacity;
    assert(io->submit(channel, src, &info, NULL, (uint8_t *)input + 4,
                      sizeof(output), &job) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->submit(channel, src, &info, NULL, dst, 4, &job) == XIAOTAI_OK);
    assert(io->wait(job, 0, &status, &bytes) == XIAOTAI_OK);
    assert(status == XIAOTAI_ERR_INVALID_SIZE && !bytes && !fits);
    assert(io->submit(channel, src, &info, NULL, dst, sizeof(output), &job) == XIAOTAI_OK);
    assert(io->submit(channel, src, &info, NULL, dst, sizeof(output), &job) == XIAOTAI_ERR_BUSY);
    assert(io->close(channel, 0) == XIAOTAI_ERR_BUSY && references == 1);
    assert(io->cancel(job, 0) == XIAOTAI_OK);
    assert(io->wait(job, 0, &status, &bytes) == XIAOTAI_ERR_INVALID_STATE);
    assert(io->submit(channel, src, &info, NULL, dst, sizeof(output), &job) == XIAOTAI_ERR_INVALID_STATE);
    assert(io->close(channel, 0) == XIAOTAI_OK && !references);
}

static xiaotai_err_t timeout_once(xiaotai_job_t *job, uint32_t timeout,
                                  xiaotai_err_t *result, uint32_t *size)
{
    ops.wait = xt_linux_cover_ops.wait;
    (void)job;
    (void)timeout;
    (void)result;
    (void)size;
    return XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t cancel_timeout_once(xiaotai_job_t *job, uint32_t timeout)
{
    assert(job && timeout == UINT32_MAX);
    ops.cancel = xt_linux_cover_ops.cancel;
    return XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t close_timeout_once(xiaotai_stream_t *channel, uint32_t timeout)
{
    assert(channel && timeout == UINT32_MAX);
    ops.close = xt_linux_cover_ops.close;
    return XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t lost_completion(xiaotai_job_t *job, uint32_t timeout,
                                      xiaotai_err_t *result, uint32_t *size)
{
    (void)xt_linux_cover_ops.wait(job, timeout, result, size);
    return XIAOTAI_ERR_INVALID_STATE;
}

static void managed_cover(void)
{
    xiaotai_hal_video_cover_t *cover = NULL;
    cap = (xiaotai_chip_cap_t){sizeof(cap), XIAOTAI_CHIP_CODEC, 1, 0, 0,
                               XIAOTAI_CODEC_ROTATE90_COVER, XT_COVER_LIMIT, sizeof(ops), &ops};
    ops = xt_linux_cover_ops;
    assert(xiaotai_hal_video_cover_open(24, 32, &cover) == XIAOTAI_ERR_NOT_SUPPORTED && !cover);
    cap.minor = 1;
    cap.limit = 24 * 32 * 4 - 1;
    assert(xiaotai_hal_video_cover_open(24, 32, &cover) == XIAOTAI_ERR_NOT_SUPPORTED && !cover);
    assert(xiaotai_hal_video_cover_open(UINT16_MAX, UINT16_MAX, &cover) == XIAOTAI_ERR_INVALID_SIZE && !cover);
    cap.limit = XT_COVER_LIMIT;
    ops.cancel = NULL;
    assert(xiaotai_hal_video_cover_open(24, 32, &cover) == XIAOTAI_ERR_NOT_SUPPORTED && !cover);
    ops = xt_linux_cover_ops;
    error = -ENOSYS;
    assert(xiaotai_hal_video_cover_open(24, 32, &cover) == XIAOTAI_ERR_NOT_SUPPORTED && !cover);
    error = 0;
    assert(!xiaotai_hal_video_cover_open(24, 32, &cover) && cover);
    xiaotai_hal_video_frame_t frame = {
        .data = (uint8_t *)input, .size = sizeof(input),
        .width = 320, .height = 240, .padded_width = 320, .padded_height = 240,
        .stride_bytes = 320 * 4, .pixel = XIAOTAI_PIXEL_XRGB8888, .release_ctx = input,
    };
    uint8_t *dst = (uint8_t *)output;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, 4) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst + 1, sizeof(output) - 1) ==
           XIAOTAI_ERR_NOT_SUPPORTED);
    /* Even padding outside the visible rectangle is part of the loan. */
    frame.height -= 4;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, (uint8_t *)&input[320 * 236],
                                           sizeof(output)) == XIAOTAI_ERR_INVALID_ARG);
    frame.height += 4;
    frame.padded_width = frame.width = 319;
    frame.stride_bytes = 319 * 4 + 1;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_INVALID_SIZE);
    frame.padded_width = frame.width = 320;
    frame.stride_bytes = UINT32_MAX;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_INVALID_SIZE);
    frame.stride_bytes = 320 * 4;
    frame.width = 319;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_NOT_SUPPORTED);
    frame.width = 320;
    memset(output, 0, sizeof(output));
    error = -EIO;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_FAIL);
    error = 0;
    ops.wait = timeout_once;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_TIMEOUT);
    ops.wait = timeout_once;
    ops.cancel = cancel_timeout_once;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_TIMEOUT);
    assert(ops.cancel == xt_linux_cover_ops.cancel);
    assert(!xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)));
    assert(output[0] == 0x2a2a2a2au && output[24 * 32] == 0 && frame.release_ctx == input);
    ops.close = close_timeout_once;
    xiaotai_hal_video_cover_close(cover);
    assert(ops.close == xt_linux_cover_ops.close);
    assert(!references);
    assert(!xiaotai_hal_video_cover_open(24, 32, &cover));
    ops.wait = lost_completion;
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_INVALID_STATE);
    assert(!references);
    assert(xiaotai_hal_video_cover_rotate90(cover, &frame, dst, sizeof(output)) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_hal_video_cover_close(cover);
    assert(!references);
}

int main(void)
{
    stream_lifetime();
    managed_cover();
    puts("Cover transform: version, bounds, loans, shutdown and retry passed");
    return 0;
}
