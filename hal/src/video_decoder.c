// SPDX-License-Identifier: MIT
#include "xiaotai/hal_video_decoder.h"

typedef xiaotai_hal_video_decoder_t decoder_t;
typedef xiaotai_hal_video_decoder_caps_t caps_t;
typedef xiaotai_hal_video_decoder_config_t config_t;
typedef xiaotai_hal_video_frame_t frame_t;

bool xiaotai_hal_board_ready(void);

#ifdef XIAOTAI_VIDEO_DECODER
#include "video_decoder_internal.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"

_Static_assert((uint32_t)XIAOTAI_PIXEL_RGB565 == XT_VIDEO_PIXEL_RGB565, "pixel enum mismatch");

enum {
    XT_VIDEO_DECODER_MAX_SLOTS = 2U,
};

/* Control handle lives strictly in XIAOTAI_MEM_INTERNAL (never BULK/PSRAM).
 * gate serializes same-handle API calls without blocking; cross-handle
 * hardware engine contention is serialized in the platform backend. */
struct xiaotai_hal_video_decoder {
    atomic_flag gate;
    bool live;
    uint8_t slot_count;
    xt_video_decoder_t *device;
    uintptr_t serial;
    frame_t *loans[XT_VIDEO_DECODER_MAX_SLOTS];
    frame_t snapshots[XT_VIDEO_DECODER_MAX_SLOTS];
};

static xiaotai_err_t enter(decoder_t *d)
{
    return atomic_flag_test_and_set_explicit(&d->gate, memory_order_acquire) ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t leave(decoder_t *d, xiaotai_err_t result)
{
    atomic_flag_clear_explicit(&d->gate, memory_order_release);
    return result;
}

static uint32_t align_up_u32(uint32_t value, uint32_t align)
{
    if (align <= 1U) return value;
    return ((value + align - 1U) / align) * align;
}

static uint32_t pixel_bpp(xiaotai_pixel_t pixel)
{
    switch (pixel) {
    case XIAOTAI_PIXEL_RGB565: return 2U;
    case XIAOTAI_PIXEL_RGB888: return 3U;
    default: return 0U;
    }
}

static bool frame_valid(const frame_t *f)
{
    const uint32_t bpp = pixel_bpp(f->pixel);
    if (!f->data || f->size == 0U || bpp == 0U) return false;
    if (f->width == 0U || f->height == 0U) return false;
    if (f->padded_width < f->width || f->padded_height < f->height) return false;
    const uint64_t min_stride = (uint64_t)f->padded_width * (uint64_t)bpp;
    if ((uint64_t)f->stride_bytes < min_stride) return false;
    const uint64_t total = (uint64_t)f->padded_height * (uint64_t)f->stride_bytes;
    return total > 0ULL && total <= (uint64_t)f->size;
}

static bool frame_unchanged(const frame_t *a, const frame_t *b)
{
    return a->data == b->data && a->size == b->size && a->width == b->width && a->height == b->height &&
           a->padded_width == b->padded_width && a->padded_height == b->padded_height &&
           a->stride_bytes == b->stride_bytes && a->pixel == b->pixel && a->swap_bytes == b->swap_bytes &&
           a->decode_us == b->decode_us && a->release_ctx == b->release_ctx;
}
#endif

xiaotai_err_t xiaotai_hal_video_decoder_query(xiaotai_codec_t codec, caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    *caps = (caps_t){.output_pixels = 0U};
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_DECODER
    xt_video_decoder_caps_t raw = {0};
    const xiaotai_err_t err = xt_video_decoder_query(codec, &raw);
    if (err != XIAOTAI_OK) return err;
    *caps = (caps_t){
        .output_pixels = raw.output_pixels,
        .max_width = raw.max_width,
        .max_height = raw.max_height,
        .max_pixels = raw.max_pixels,
        .dim_align = raw.dim_align,
        .supports_swap_bytes = raw.supports_swap_bytes,
        .max_output_buffers = raw.max_output_buffers ? raw.max_output_buffers : 1U,
    };
    return XIAOTAI_OK;
#else
    (void)codec;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_video_decoder_prewarm(xiaotai_codec_t codec)
{
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_DECODER
    return xt_video_decoder_prewarm(codec);
#else
    (void)codec;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_video_decoder_open(const config_t *config, decoder_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!config) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_DECODER
    xt_video_decoder_caps_t caps = {0};
    xiaotai_err_t err = xt_video_decoder_query(config->codec, &caps);
    if (err != XIAOTAI_OK) return err;
    if ((unsigned)config->output_pixel >= 32U || (caps.output_pixels & (1U << (unsigned)config->output_pixel)) == 0U)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (config->swap_bytes && !caps.supports_swap_bytes) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (config->max_width > caps.max_width || config->max_height > caps.max_height) return XIAOTAI_ERR_INVALID_SIZE;
    if (config->max_width != 0U && config->max_height != 0U) {
        const uint32_t pw = align_up_u32(config->max_width, caps.dim_align);
        const uint32_t ph = align_up_u32(config->max_height, caps.dim_align);
        if ((uint64_t)pw * (uint64_t)ph > (uint64_t)caps.max_pixels) return XIAOTAI_ERR_INVALID_SIZE;
    }

    const uint8_t cap_slots = caps.max_output_buffers ? caps.max_output_buffers : 1U;
    const uint8_t req_slots = config->output_buffers ? config->output_buffers : 1U;
    if (req_slots > cap_slots || req_slots > XT_VIDEO_DECODER_MAX_SLOTS) return XIAOTAI_ERR_NOT_SUPPORTED;

    decoder_t *d = (decoder_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*d));
    if (!d) return XIAOTAI_ERR_NO_MEM;
    atomic_flag_clear(&d->gate);

    const xt_video_decoder_config_t dev_cfg = {
        .codec = config->codec,
        .output_pixel = (uint32_t)config->output_pixel,
        .swap_bytes = config->swap_bytes,
        .max_width = config->max_width,
        .max_height = config->max_height,
        .timeout_ms = config->timeout_ms,
        .output_buffers = config->output_buffers,
    };
    err = xt_video_decoder_open(&dev_cfg, &d->device);
    if (err != XIAOTAI_OK || !d->device) {
        if (d->device) (void)xt_video_decoder_close(d->device);
        xiaotai_mem_free(d);
        return err != XIAOTAI_OK ? err : XIAOTAI_FAIL;
    }
    d->slot_count = req_slots;
    d->live = true;
    *out = d;
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_video_decoder_decode(decoder_t *d, const uint8_t *bitstream, size_t size, frame_t *frame)
{
    if (!d || !bitstream || size == 0U || !frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_DECODER
    if (enter(d) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
    if (!d->live) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    /* Active loan on the same descriptor pointer or all slots busy: leave loans untouched. */
    uint8_t free_slot = XT_VIDEO_DECODER_MAX_SLOTS;
    for (uint8_t i = 0U; i < d->slot_count; ++i) {
        if (d->loans[i] == frame) return leave(d, XIAOTAI_ERR_BUSY);
        if (!d->loans[i] && free_slot == XT_VIDEO_DECODER_MAX_SLOTS) free_slot = i;
    }
    if (free_slot >= d->slot_count) return leave(d, XIAOTAI_ERR_BUSY);

    xt_video_decoder_frame_t raw = {.slot_index = free_slot};
    xiaotai_err_t err = xt_video_decoder_decode(d->device, bitstream, size, &raw);
    frame_t next = {
        .data = raw.data,
        .size = raw.size,
        .width = raw.width,
        .height = raw.height,
        .padded_width = raw.padded_width,
        .padded_height = raw.padded_height,
        .stride_bytes = raw.stride_bytes,
        .pixel = (xiaotai_pixel_t)raw.pixel,
        .swap_bytes = raw.swap_bytes,
        .decode_us = raw.decode_us,
        .release_ctx = NULL,
    };
    if (err == XIAOTAI_OK && !frame_valid(&next)) err = XIAOTAI_FAIL;
    if (err != XIAOTAI_OK) {
        *frame = (frame_t){0};
        return leave(d, err);
    }
    if (!++d->serial) ++d->serial;
    next.release_ctx = (void *)d->serial;
    d->loans[free_slot] = frame;
    d->snapshots[free_slot] = *frame = next;
    return leave(d, XIAOTAI_OK);
#else
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}

xiaotai_err_t xiaotai_hal_video_decoder_release(decoder_t *d, frame_t *frame)
{
    if (!d || !frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_DECODER
    if (enter(d) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
    if (!d->live) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    for (uint8_t i = 0U; i < d->slot_count; ++i) {
        if (d->loans[i] == frame && frame_unchanged(frame, &d->snapshots[i])) {
            d->loans[i] = NULL;
            d->snapshots[i] = *frame = (frame_t){0};
            return leave(d, XIAOTAI_OK);
        }
    }
    return leave(d, XIAOTAI_ERR_INVALID_STATE);
#else
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}

xiaotai_err_t xiaotai_hal_video_decoder_close(decoder_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_DECODER
    if (enter(d) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
    if (!d->live) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    for (uint8_t i = 0U; i < d->slot_count; ++i) {
        if (d->loans[i]) return leave(d, XIAOTAI_ERR_BUSY);
    }
    d->live = false;
    xt_video_decoder_t *dev = d->device;
    d->device = NULL;
    const xiaotai_err_t err = xt_video_decoder_close(dev);
    atomic_flag_clear_explicit(&d->gate, memory_order_release);
    xiaotai_mem_free(d);
    return err;
#else
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}

/* The default decoder remains linkable without an optional postprocessor.
 * A board that opts in supplies all three operations from its HAL target. */
#if !defined(XIAOTAI_HAL_SCALER) || !XIAOTAI_HAL_SCALER
xiaotai_err_t xiaotai_hal_video_cover_open(uint16_t width, uint16_t height,
                                           xiaotai_hal_video_cover_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    return width && height ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_INVALID_ARG;
}
xiaotai_err_t xiaotai_hal_video_cover_rotate90(xiaotai_hal_video_cover_t *cover,
                                              const xiaotai_hal_video_frame_t *source,
                                              uint8_t *output, size_t capacity)
{
    if (!cover || !source || !source->data || !output || !source->width || !source->height)
        return XIAOTAI_ERR_INVALID_ARG;
    (void)capacity;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
void xiaotai_hal_video_cover_close(xiaotai_hal_video_cover_t *cover) { (void)cover; }
#endif
