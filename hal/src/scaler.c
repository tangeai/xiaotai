// SPDX-License-Identifier: MIT
/* Only the integrated assembly builds this optional postprocessor. The
 * codec query is injected by a system-managed board, never by the UI. */
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/mem.h"
#if defined(XIAOTAI_HAL_SCALER) && XIAOTAI_HAL_SCALER
#include "integrated_streams.h"

struct xiaotai_hal_video_cover {
    const xiaotai_codec_ops_t *io;
    xiaotai_stream_t *channel;
    uint32_t bytes, limit, alignment;
    uint16_t width, height;
};

xiaotai_err_t xiaotai_hal_video_cover_open(uint16_t width, uint16_t height,
                                           xiaotai_hal_video_cover_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!width || !height) return XIAOTAI_ERR_INVALID_ARG;
    if ((uint32_t)width * height > UINT32_MAX / 4u) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_chip_cap_t *cap = integrated_processor(XIAOTAI_CHIP_CODEC,
        XIAOTAI_CODEC_API_VERSION_MAJOR, 1, XIAOTAI_CODEC_ROTATE90_COVER, sizeof(xiaotai_codec_ops_t));
    if (!cap || !usable_stream(cap->ops, true)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_codec_ops_t *io = cap->ops;
    const uint32_t limit = cap->limit;
    const uint32_t bytes = (uint32_t)width * height * 4u;
    if (bytes > limit) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_hal_video_cover_t *cover = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, sizeof(*cover));
    if (!cover) return XIAOTAI_ERR_NO_MEM;
    *cover = (xiaotai_hal_video_cover_t){.io = io, .bytes = bytes, .limit = limit,
                                        .width = width, .height = height};
    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg), .mode = XIAOTAI_CODEC_ROTATE90_COVER,
        .format = XIAOTAI_FORMAT_XRGB8888, .width = width, .height = height,
    };
    xiaotai_err_t rc = io->open(&cfg, &cover->channel, &cover->alignment);
    if (!rc && (!cover->channel || !cover->alignment ||
                (cover->alignment & (cover->alignment - 1u)))) {
        if (cover->channel) xiaotai_hal_video_cover_close(cover);
        else xiaotai_mem_free(cover);
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (rc) {
        xiaotai_mem_free(cover);
        return rc;
    }
    *out = cover;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_cover_rotate90(xiaotai_hal_video_cover_t *cover,
                                              const xiaotai_hal_video_frame_t *source,
                                              uint8_t *output, size_t capacity)
{
    if (!cover || !source || !source->data || !output || !source->width || !source->height)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!cover->channel) return XIAOTAI_ERR_INVALID_STATE;
    if (source->pixel != XIAOTAI_PIXEL_XRGB8888 || source->swap_bytes)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (source->padded_width < source->width || source->padded_height < source->height ||
        source->stride_bytes % 4u || source->stride_bytes < 4u * source->padded_width ||
        source->stride_bytes > source->size / source->padded_height ||
        source->stride_bytes > cover->limit / source->height ||
        capacity < cover->bytes)
        return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bytes = source->stride_bytes * source->height;
    const uintptr_t src = (uintptr_t)source->data, dst = (uintptr_t)output;
    /* The entire decoder loan is read-only, including the padded rows. */
    if ((src <= dst && dst - src < source->size) || (dst < src && src - dst < cover->bytes))
        return XIAOTAI_ERR_INVALID_ARG;
    if ((src | dst) & (cover->alignment - 1u)) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* Whole-pixel cover crop after rotation. Products fit in uint32_t. */
    if ((uint32_t)source->width * cover->width < cover->height ||
        (uint32_t)source->height * cover->height < cover->width)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_buffer_t info = {
        .struct_size = sizeof(info), .bytes = bytes, .capacity = bytes,
        .stride = source->stride_bytes, .width = source->width, .height = source->height,
    };
    xiaotai_job_t *job = NULL;
    xiaotai_err_t rc = cover->io->submit(cover->channel, source->data, &info, NULL,
                                        output, cover->bytes, &job);
    if (rc) return rc;
    if (!job) return XIAOTAI_ERR_INVALID_RESPONSE;
    uint32_t produced = 0;
    xiaotai_err_t result = XIAOTAI_FAIL;
    /* A successful submit borrows both buffers. If wait times out we must
     * retire the job before fallback can write to the same destination. */
    rc = cover->io->wait(job, 100, &result, &produced);
    if (rc) {
        /* Timeouts retain both loans. If the provider has already
         * retired the token, require a successful channel drain before
         * returning either buffer, then reject further submissions. */
        for (;;) {
            const xiaotai_err_t cancelled = cover->io->cancel(job, UINT32_MAX);
            if (!cancelled) break;
            const xiaotai_err_t waited = cover->io->wait(job, UINT32_MAX, &result, &produced);
            if (!waited) break;
            if ((cancelled == XIAOTAI_ERR_INVALID_ARG || cancelled == XIAOTAI_ERR_INVALID_STATE) &&
                (waited == XIAOTAI_ERR_INVALID_ARG || waited == XIAOTAI_ERR_INVALID_STATE) &&
                !cover->io->close(cover->channel, UINT32_MAX)) {
                cover->channel = NULL;
                break;
            }
            xiaotai_delay_ms(1);
        }
        return rc;
    }
    if (result) return result;
    return produced == cover->bytes ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE;
}

void xiaotai_hal_video_cover_close(xiaotai_hal_video_cover_t *cover)
{
    if (!cover) return;
    /* No caller loan remains. A timeout keeps the stream in closing state. */
    while (cover->channel) {
        const xiaotai_err_t rc = cover->io->close(cover->channel, UINT32_MAX);
        if (rc != XIAOTAI_ERR_TIMEOUT && rc != XIAOTAI_ERR_BUSY) break;
        xiaotai_delay_ms(1);
    }
    xiaotai_mem_free(cover);
}
#endif
