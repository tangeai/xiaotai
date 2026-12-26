// SPDX-License-Identifier: MIT
/* ESP32-P4 hardware JPEG encoder backend (driver/jpeg_encode.h) for
 * xiaotai/hal_video_encoder.h.
 *
 * Hardware invariants:
 * - Shares the single on-chip JPEG codec engine + 2D-DMA with video_decoder_jpeg.c;
 *   all engine creation and jpeg_encoder_process() calls are serialized under the
 *   shared static internal-RAM priority-inheritance mutex xt_jpeg_hw_lock().
 * - Persistent encoder engine handle is warmed up during decoder prewarm() and
 *   NEVER destroyed on close(), avoiding ESP-IDF's lock-free jpeg_isr_deregister()
 *   SLIST race and internal DMA SRAM fragmentation across sessions.
 * - Both 128 B-aligned PSRAM input and output buffers are allocated once in open()
 *   via jpeg_alloc_encoder_mem() and freed in close() via heap_caps_free() (zero
 *   per-frame allocation, zero bare heap).
 * - Silicon revision split (ESP-IDF 6.1.1 driver/jpeg_types.h + jpeg_encode.c):
 *   * CONFIG_ESP_REV_MIN_FULL < 300: hardware encoder lacks YUV420 input; convert
 *     O_UYY_E_VYY (limited-range BT.601) to RGB565LE in the 128 B-aligned PSRAM
 *     input buffer and encode with JPEG_ENCODE_IN_FORMAT_RGB565 (ESP_COLOR_FOURCC_RGB16),
 *     JPEG_DOWN_SAMPLING_YUV420, pixel_reverse=false -> Baseline 4:2:0 JPEG.
 *   * CONFIG_ESP_REV_MIN_FULL >= 300: copy O_UYY_E_VYY directly to the 128 B-aligned
 *     PSRAM input buffer and encode with JPEG_ENCODE_IN_FORMAT_YUV420
 *     (ESP_COLOR_FOURCC_OUYY_EVYY), JPEG_DOWN_SAMPLING_YUV420, pixel_reverse=false. */
#include "video_encoder_internal.h"
#include "video_decoder_internal.h"

#include <limits.h>
#include <string.h>

#include "driver/jpeg_encode.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define JPEG_ENC_TAG "video_enc_jpeg"

#if defined(CONFIG_ESP_REV_MIN_FULL) && (CONFIG_ESP_REV_MIN_FULL < 300)
#define XT_JPEG_ENC_DIRECT_YUV420 0
#else
#define XT_JPEG_ENC_DIRECT_YUV420 1
#endif

enum {
    XT_JPEG_ENC_MAX_WIDTH = 640U,
    XT_JPEG_ENC_MAX_HEIGHT = 480U,
    XT_JPEG_ENC_DIM_ALIGN = 16U,
    XT_JPEG_ENC_BUF_ALIGN = 128U,
    XT_JPEG_ENC_DEFAULT_TIMEOUT_MS = 200U,
    XT_JPEG_ENC_MAX_TIMEOUT_MS = 60000U,
};

/* Persistent hardware encoder engine handle guarded by xt_jpeg_hw_lock(). */
static jpeg_encoder_handle_t s_enc_engine;
static uint32_t s_enc_timeout_ms;

struct xt_video_encoder_jpeg {
    uint16_t width;
    uint16_t height;
    uint8_t quality;
    uint32_t timeout_ms;
    size_t yuv420_bytes;
    size_t in_bytes;
    uint8_t *in_buf;
    size_t in_capacity;
    uint8_t *out_buf;
    size_t out_limit;
    size_t out_capacity;
};

static xiaotai_err_t map_esp_err(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_INVALID_SIZE: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_NOT_SUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static size_t align_up_size(size_t value, size_t align)
{
    return (value + align - 1U) & ~(align - 1U);
}

static xiaotai_err_t ensure_enc_engine_locked(uint32_t timeout_ms)
{
    if (s_enc_engine != NULL) return XIAOTAI_OK;
    const uint32_t eff_timeout = timeout_ms ? timeout_ms : XT_JPEG_ENC_DEFAULT_TIMEOUT_MS;
    const jpeg_encode_engine_cfg_t cfg = {
        .intr_priority = 0,
        .timeout_ms = (int)eff_timeout,
        .flags = {.allow_pd = 0U},
    };
    jpeg_encoder_handle_t handle = NULL;
    const esp_err_t err = jpeg_new_encoder_engine(&cfg, &handle);
    if (err != ESP_OK || !handle) {
        if (handle) (void)jpeg_del_encoder_engine(handle);
        xiaotai_mem_stats_t internal = {0};
        xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
        XIAOTAI_LOGE(JPEG_ENC_TAG,
                     "jpeg_new_encoder_engine failed: err=%d internal_free=%lu internal_largest=%lu",
                     (int)err, (unsigned long)internal.free, (unsigned long)internal.largest_block);
        return err != ESP_OK ? map_esp_err(err) : XIAOTAI_FAIL;
    }
    s_enc_engine = handle;
    s_enc_timeout_ms = eff_timeout;
    XIAOTAI_LOGI(JPEG_ENC_TAG, "hardware JPEG encoder engine ready (timeout_ms=%lu)",
                 (unsigned long)s_enc_timeout_ms);
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_encoder_jpeg_prewarm_locked(void)
{
    return ensure_enc_engine_locked(XT_JPEG_ENC_DEFAULT_TIMEOUT_MS);
}

#if !XT_JPEG_ENC_DIRECT_YUV420
/* Fixed-point BT.601 limited-range YUV -> RGB565LE conversion.
 * Per ESP-IDF 6.1.1 hal/color_types.h (ESP_COLOR_FOURCC_RGB16) and
 * jpeg_encode.c (pixel_reverse=false, DMA2D_CSC_TX_NONE):
 *   Byte 0: [G2 G1 G0 | B4 B3 B2 B1 B0]
 *   Byte 1: [R4 R3 R2 R1 R0 | G5 G4 G3] */
static inline uint8_t clamp_u8_q8(int32_t v)
{
    if (v <= 0) return 0U;
    if (v >= 255 * 256) return 255U;
    return (uint8_t)((uint32_t)v >> 8U);
}

static inline void write_rgb565_le(uint8_t *dst, int32_t luma, int32_t cr_r, int32_t cg_uv, int32_t cb_u)
{
    const uint8_t r = clamp_u8_q8(luma + cr_r);
    const uint8_t g = clamp_u8_q8(luma + cg_uv);
    const uint8_t b = clamp_u8_q8(luma + cb_u);
    const uint16_t px = (uint16_t)(((uint16_t)(r & 0xF8U) << 8U) |
                                   ((uint16_t)(g & 0xFCU) << 3U) |
                                   ((uint16_t)b >> 3U));
    dst[0] = (uint8_t)(px & 0xFFU);
    dst[1] = (uint8_t)(px >> 8U);
}

static void ouyy_evyy_to_rgb565_le(const uint8_t *src, uint8_t *dst, uint16_t width, uint16_t height)
{
    const size_t src_stride = (size_t)width * 3U / 2U;
    const size_t dst_stride = (size_t)width * 2U;
    for (uint32_t y = 0U; y < height; y += 2U) {
        const uint8_t *even_row = src + (size_t)y * src_stride;
        const uint8_t *odd_row = even_row + src_stride;
        uint8_t *out0 = dst + (size_t)y * dst_stride;
        uint8_t *out1 = out0 + dst_stride;
        for (uint32_t x = 0U; x < width; x += 2U) {
            const size_t s_off = (size_t)(x >> 1U) * 3U;
            const int32_t u = (int32_t)even_row[s_off] - 128;
            const int32_t v = (int32_t)odd_row[s_off] - 128;
            const int32_t cr_r = 409 * v + 128;
            const int32_t cg_uv = -100 * u - 208 * v + 128;
            const int32_t cb_u = 516 * u + 128;

            const uint8_t y00 = even_row[s_off + 1U];
            const uint8_t y01 = even_row[s_off + 2U];
            const uint8_t y10 = odd_row[s_off + 1U];
            const uint8_t y11 = odd_row[s_off + 2U];

            const int32_t l00 = (y00 > 16U) ? (int32_t)(y00 - 16U) * 298 : 0;
            const int32_t l01 = (y01 > 16U) ? (int32_t)(y01 - 16U) * 298 : 0;
            const int32_t l10 = (y10 > 16U) ? (int32_t)(y10 - 16U) * 298 : 0;
            const int32_t l11 = (y11 > 16U) ? (int32_t)(y11 - 16U) * 298 : 0;

            const size_t d_off = (size_t)x * 2U;
            write_rgb565_le(out0 + d_off, l00, cr_r, cg_uv, cb_u);
            write_rgb565_le(out0 + d_off + 2U, l01, cr_r, cg_uv, cb_u);
            write_rgb565_le(out1 + d_off, l10, cr_r, cg_uv, cb_u);
            write_rgb565_le(out1 + d_off + 2U, l11, cr_r, cg_uv, cb_u);
        }
    }
}
#endif

bool xt_video_encoder_jpeg_available(void)
{
    return true;
}

xiaotai_err_t xt_video_encoder_jpeg_open(const xt_video_encoder_jpeg_config_t *config,
                                         xt_video_encoder_jpeg_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!config) return XIAOTAI_ERR_INVALID_ARG;
    if (config->width == 0U || config->height == 0U ||
        (config->width % XT_JPEG_ENC_DIM_ALIGN) != 0U ||
        (config->height % XT_JPEG_ENC_DIM_ALIGN) != 0U ||
        config->quality == 0U || config->quality > 100U ||
        config->timeout_ms > XT_JPEG_ENC_MAX_TIMEOUT_MS) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (config->width > XT_JPEG_ENC_MAX_WIDTH || config->height > XT_JPEG_ENC_MAX_HEIGHT) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    const uint64_t pixels = (uint64_t)config->width * (uint64_t)config->height;
    const uint64_t yuv420_bytes_64 = (pixels * 3ULL) / 2ULL;
#if XT_JPEG_ENC_DIRECT_YUV420
    const uint64_t in_bytes_64 = yuv420_bytes_64;
#else
    const uint64_t in_bytes_64 = pixels * 2ULL;
#endif
    const uint64_t out_limit_64 = config->output_capacity ? (uint64_t)config->output_capacity : pixels;
    if (in_bytes_64 == 0ULL || in_bytes_64 > (uint64_t)(UINT32_MAX - XT_JPEG_ENC_BUF_ALIGN) ||
        out_limit_64 == 0ULL || out_limit_64 > (uint64_t)INT_MAX) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    const size_t in_bytes = (size_t)in_bytes_64;
    const size_t out_limit = (size_t)out_limit_64;
    const size_t in_req = align_up_size(in_bytes, XT_JPEG_ENC_BUF_ALIGN);
    const size_t out_req = align_up_size(out_limit, XT_JPEG_ENC_BUF_ALIGN);
    const uint32_t timeout_ms = config->timeout_ms ? config->timeout_ms : XT_JPEG_ENC_DEFAULT_TIMEOUT_MS;

    xiaotai_err_t err = xt_jpeg_hw_lock(XIAOTAI_WAIT_FOREVER);
    if (err != XIAOTAI_OK) return err;
    err = ensure_enc_engine_locked(timeout_ms);
    xt_jpeg_hw_unlock();
    if (err != XIAOTAI_OK) return err;

    /* Control handle stays in internal RAM; large 128 B-aligned DMA2D buffers live in PSRAM. */
    xt_video_encoder_jpeg_t *enc =
        (xt_video_encoder_jpeg_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*enc));
    if (!enc) return XIAOTAI_ERR_NO_MEM;

    const jpeg_encode_memory_alloc_cfg_t in_cfg = {.buffer_direction = JPEG_ENC_ALLOC_INPUT_BUFFER};
    const jpeg_encode_memory_alloc_cfg_t out_cfg = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    size_t in_alloc = 0U;
    size_t out_alloc = 0U;

    enc->in_buf = (uint8_t *)jpeg_alloc_encoder_mem(in_req, &in_cfg, &in_alloc);
    if (!enc->in_buf || in_alloc < in_req || ((uintptr_t)enc->in_buf & (XT_JPEG_ENC_BUF_ALIGN - 1U)) != 0U) {
        if (enc->in_buf) heap_caps_free(enc->in_buf);
        xiaotai_mem_free(enc);
        return XIAOTAI_ERR_NO_MEM;
    }

    enc->out_buf = (uint8_t *)jpeg_alloc_encoder_mem(out_req, &out_cfg, &out_alloc);
    if (!enc->out_buf || out_alloc < out_req || out_alloc > (size_t)UINT32_MAX ||
        ((uintptr_t)enc->out_buf & (XT_JPEG_ENC_BUF_ALIGN - 1U)) != 0U) {
        if (enc->out_buf) heap_caps_free(enc->out_buf);
        heap_caps_free(enc->in_buf);
        xiaotai_mem_free(enc);
        return XIAOTAI_ERR_NO_MEM;
    }

    enc->width = config->width;
    enc->height = config->height;
    enc->quality = config->quality;
    enc->timeout_ms = timeout_ms;
    enc->yuv420_bytes = (size_t)yuv420_bytes_64;
    enc->in_bytes = in_bytes;
    enc->in_capacity = in_alloc;
    enc->out_limit = out_limit;
    enc->out_capacity = out_alloc;
    *out = enc;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_encoder_jpeg_encode(xt_video_encoder_jpeg_t *enc,
                                           const uint8_t *yuv420_paired, size_t in_size,
                                           xt_video_encoder_jpeg_packet_t *packet)
{
    if (!enc || !yuv420_paired || !packet) return XIAOTAI_ERR_INVALID_ARG;
    *packet = (xt_video_encoder_jpeg_packet_t){0};
    if (in_size < enc->yuv420_bytes) return XIAOTAI_ERR_INVALID_ARG;

    const int64_t began_us = xiaotai_time_us();

    /* Prepare 128 B-aligned PSRAM input buffer BEFORE acquiring xt_jpeg_hw_lock()
     * so concurrent hardware JPEG decoding is never stalled during CPU staging. */
#if XT_JPEG_ENC_DIRECT_YUV420
    memcpy(enc->in_buf, yuv420_paired, enc->yuv420_bytes);
    const jpeg_encode_cfg_t encode_cfg = {
        .height = enc->height,
        .width = enc->width,
        .src_type = JPEG_ENCODE_IN_FORMAT_YUV420,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV420,
        .image_quality = enc->quality,
        .pixel_reverse = false,
    };
#else
    ouyy_evyy_to_rgb565_le(yuv420_paired, enc->in_buf, enc->width, enc->height);
    const jpeg_encode_cfg_t encode_cfg = {
        .height = enc->height,
        .width = enc->width,
        .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV420,
        .image_quality = enc->quality,
        .pixel_reverse = false,
    };
#endif

    xiaotai_err_t err = xt_jpeg_hw_lock(enc->timeout_ms);
    if (err != XIAOTAI_OK) return err;

    err = ensure_enc_engine_locked(enc->timeout_ms);
    uint32_t out_size = 0U;
    if (err == XIAOTAI_OK) {
        const esp_err_t hw_err = jpeg_encoder_process(s_enc_engine, &encode_cfg, enc->in_buf,
                                                      (uint32_t)enc->in_bytes, enc->out_buf,
                                                      (uint32_t)enc->out_limit, &out_size);
        if (hw_err != ESP_OK) {
            err = map_esp_err(hw_err);
        } else if (out_size == 0U || (size_t)out_size > enc->out_limit ||
                   (size_t)out_size > enc->out_capacity) {
            err = XIAOTAI_FAIL;
        }
    }
    xt_jpeg_hw_unlock();
    if (err != XIAOTAI_OK) return err;

    const int64_t elapsed_us = xiaotai_time_us() - began_us;
    *packet = (xt_video_encoder_jpeg_packet_t){
        .data = enc->out_buf,
        .size = (size_t)out_size,
        .encode_us = elapsed_us > 0 ? (elapsed_us > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed_us) : 0U,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_encoder_jpeg_close(xt_video_encoder_jpeg_t *enc)
{
    if (!enc) return XIAOTAI_OK;
    if (enc->out_buf) heap_caps_free(enc->out_buf);
    if (enc->in_buf) heap_caps_free(enc->in_buf);
    xiaotai_mem_free(enc);
    /* Retain persistent s_enc_engine across sessions to avoid ESP-IDF's lock-free
     * jpeg_isr_deregister() SLIST race and internal DMA SRAM fragmentation. */
    return XIAOTAI_OK;
}

#ifdef XIAOTAI_VIDEO_DECODER_TEST
void xt_video_encoder_jpeg_test_reset_locked(void)
{
    if (s_enc_engine) {
        (void)jpeg_del_encoder_engine(s_enc_engine);
        s_enc_engine = NULL;
        s_enc_timeout_ms = 0U;
    }
}
#endif
