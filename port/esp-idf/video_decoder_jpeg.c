// SPDX-License-Identifier: MIT
/* ESP32-P4 hardware JPEG decoder backend (driver/jpeg_decode.h) for
 * xiaotai/hal_video_decoder.h.
 *
 * Hardware invariants:
 * - Single on-chip JPEG codec engine + 2D-DMA (independent of H.264 HW encoder
 *   and MIPI-CSI DW-GDMA): serialized by static internal-RAM s_engine_lock.
 * - Persistent engine handle warmed up via prewarm() before Wi-Fi/RTC/audio
 *   fragment internal DMA SRAM, reused across open()/close() sessions.
 * - Both aligned input staging and output pixel buffers are allocated in PSRAM
 *   via jpeg_alloc_decoder_mem() (128 B cache-line & DMA2D aligned) and paired
 *   strictly with heap_caps_free(). Control state & locks stay in internal RAM.
 * - Output RGB565 byte order matches display contract with zero CPU swap:
 *   swap_bytes == false -> JPEG_DEC_RGB_ELEMENT_ORDER_BGR (RGB565LE, ST7701)
 *   swap_bytes == true  -> JPEG_DEC_RGB_ELEMENT_ORDER_RGB (RGB565BE, SPI LCD) */
#include "video_decoder_internal.h"

#include <limits.h>
#include <string.h>

#include "driver/jpeg_decode.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define JPEG_DEC_TAG "video_dec_jpeg"

enum {
    XT_JPEG_DEFAULT_MAX_WIDTH = 640U,
    XT_JPEG_DEFAULT_MAX_HEIGHT = 480U,
    XT_JPEG_CAP_MAX_WIDTH = 1280U,
    XT_JPEG_CAP_MAX_HEIGHT = 960U,
    XT_JPEG_CAP_MAX_PIXELS = XT_JPEG_CAP_MAX_WIDTH * XT_JPEG_CAP_MAX_HEIGHT,
    XT_JPEG_DIM_ALIGN = 16U,
    XT_JPEG_DEFAULT_TIMEOUT_MS = 200U,
    XT_JPEG_MAX_TIMEOUT_MS = 60000U,
    XT_JPEG_MIN_INPUT_BYTES = 262144U, /* 256 KiB aligned PSRAM staging */
    XT_JPEG_MAX_INPUT_BYTES = 524288U, /* 512 KiB staging ceiling */
    XT_JPEG_BPP = 2U,                  /* RGB565 */
    XT_JPEG_MAX_OUTPUT_BUFFERS = 2U,   /* ping-pong double output slots */
};

enum {
    LOCK_UNINIT = 0U,
    LOCK_INITING = 1U,
    LOCK_READY = 2U,
};

/* Single-engine mutex and persistent hardware handle live strictly in static
 * internal BSS (never XIAOTAI_MEM_BULK / PSRAM). */
static atomic_uchar s_lock_state = LOCK_UNINIT;
static xiaotai_mutex_t s_engine_lock;
static jpeg_decoder_handle_t s_engine;
static uint32_t s_engine_timeout_ms;

struct xt_video_decoder {
    uint16_t max_width;
    uint16_t max_height;
    uint32_t timeout_ms;
    bool swap_bytes;
    uint8_t *in_buf;
    size_t in_capacity;
    uint8_t *out_bufs[XT_JPEG_MAX_OUTPUT_BUFFERS];
    size_t out_capacities[XT_JPEG_MAX_OUTPUT_BUFFERS];
    uint8_t out_count;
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

static uint32_t align_up_u32(uint32_t v, uint32_t align)
{
    return ((v + align - 1U) / align) * align;
}

static xiaotai_err_t ensure_engine_lock(void)
{
    for (;;) {
        const unsigned char state = atomic_load_explicit(&s_lock_state, memory_order_acquire);
        if (state == LOCK_READY) return XIAOTAI_OK;
        if (state == LOCK_UNINIT) {
            unsigned char expected = LOCK_UNINIT;
            if (atomic_compare_exchange_strong_explicit(&s_lock_state, &expected, LOCK_INITING,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                const xiaotai_err_t err = xiaotai_mutex_init(&s_engine_lock);
                if (err != XIAOTAI_OK) {
                    atomic_store_explicit(&s_lock_state, LOCK_UNINIT, memory_order_release);
                    return err;
                }
                atomic_store_explicit(&s_lock_state, LOCK_READY, memory_order_release);
                return XIAOTAI_OK;
            }
        }
        xiaotai_delay_ms(1U);
    }
}

xiaotai_err_t xt_jpeg_hw_lock(uint32_t timeout_ms)
{
    const xiaotai_err_t err = ensure_engine_lock();
    if (err != XIAOTAI_OK) return err;
    return xiaotai_mutex_lock(&s_engine_lock, timeout_ms) ? XIAOTAI_OK : XIAOTAI_ERR_TIMEOUT;
}

void xt_jpeg_hw_unlock(void)
{
    xiaotai_mutex_unlock(&s_engine_lock);
}

static xiaotai_err_t ensure_engine_locked(uint32_t timeout_ms)
{
    if (s_engine != NULL) return XIAOTAI_OK;
    const uint32_t eff_timeout = timeout_ms ? timeout_ms : XT_JPEG_DEFAULT_TIMEOUT_MS;
    const jpeg_decode_engine_cfg_t cfg = {
        .intr_priority = 0,
        .timeout_ms = (int)eff_timeout,
        .flags = {.allow_pd = 0U},
    };
    jpeg_decoder_handle_t handle = NULL;
    const esp_err_t err = jpeg_new_decoder_engine(&cfg, &handle);
    if (err != ESP_OK || !handle) {
        if (handle) (void)jpeg_del_decoder_engine(handle);
        xiaotai_mem_stats_t internal = {0};
        xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
        XIAOTAI_LOGE(JPEG_DEC_TAG,
                     "jpeg_new_decoder_engine failed: err=%d internal_free=%lu internal_largest=%lu",
                     (int)err, (unsigned long)internal.free, (unsigned long)internal.largest_block);
        return err != ESP_OK ? map_esp_err(err) : XIAOTAI_FAIL;
    }
    s_engine = handle;
    s_engine_timeout_ms = eff_timeout;
    XIAOTAI_LOGI(JPEG_DEC_TAG, "hardware JPEG decoder engine ready (timeout_ms=%lu)",
                 (unsigned long)s_engine_timeout_ms);
    return XIAOTAI_OK;
}

static bool is_unsupported_sof_marker(uint8_t low)
{
    /* Baseline DCT is 0xC0. 0xC4=DHT, 0xC8=JPG, 0xCC=DAC. All other 0xC1..0xCF
     * are non-baseline SOF variants (e.g. Progressive 0xC2, Lossless 0xC3). */
    return low >= 0xC1U && low <= 0xCFU && low != 0xC4U && low != 0xC8U && low != 0xCCU;
}

/* Fast, allocation-free header precheck: verifies SOI..EOI framing, rejects
 * non-baseline SOF (e.g. Progressive SOF2) with NOT_SUPPORTED and truncated
 * marker segments with INVALID_ARG before touching hardware. */
static xiaotai_err_t precheck_jpeg_markers(const uint8_t *bs, size_t size)
{
    if (size < 4U || bs[0] != 0xFFU || bs[1] != 0xD8U ||
        bs[size - 2U] != 0xFFU || bs[size - 1U] != 0xD9U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    size_t pos = 2U;
    bool sof0_seen = false;
    while (pos + 1U < size) {
        if (bs[pos++] != 0xFFU) return XIAOTAI_ERR_INVALID_ARG;
        uint8_t b1 = bs[pos++];
        while (b1 == 0xFFU && pos < size) b1 = bs[pos++];
        if (b1 == 0x00U || b1 == 0xFFU) return XIAOTAI_ERR_INVALID_ARG;
        if (b1 == 0xD9U) break;                                 /* EOI */
        if (b1 == 0xD8U || (b1 >= 0xD0U && b1 <= 0xD7U)) continue; /* SOI/RST */
        if (is_unsupported_sof_marker(b1)) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (size - pos < 2U) return XIAOTAI_ERR_INVALID_ARG;
        const uint16_t seg_len = (uint16_t)(((uint16_t)bs[pos] << 8U) | bs[pos + 1U]);
        if (seg_len < 2U || size - pos < (size_t)seg_len) return XIAOTAI_ERR_INVALID_ARG;
        if (b1 == 0xC0U) {
            if (seg_len < 11U) return XIAOTAI_ERR_INVALID_ARG;
            sof0_seen = true;
        }
        if (b1 == 0xDAU) { /* SOS: entropy stream follows until EOI */
            return sof0_seen ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
        }
        pos += (size_t)seg_len;
    }
    return sof0_seen ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

xiaotai_err_t xt_video_decoder_query(xiaotai_codec_t codec, xt_video_decoder_caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    if (codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    *caps = (xt_video_decoder_caps_t){
        .output_pixels = 1U << XT_VIDEO_PIXEL_RGB565,
        .max_width = XT_JPEG_CAP_MAX_WIDTH,
        .max_height = XT_JPEG_CAP_MAX_HEIGHT,
        .max_pixels = XT_JPEG_CAP_MAX_PIXELS,
        .dim_align = XT_JPEG_DIM_ALIGN,
        .supports_swap_bytes = true,
        .max_output_buffers = XT_JPEG_MAX_OUTPUT_BUFFERS,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_prewarm(xiaotai_codec_t codec)
{
    if (codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t err = xt_jpeg_hw_lock(XIAOTAI_WAIT_FOREVER);
    if (err != XIAOTAI_OK) return err;
    err = ensure_engine_locked(XT_JPEG_DEFAULT_TIMEOUT_MS);
#if defined(CONFIG_SOC_JPEG_ENCODE_SUPPORTED) && CONFIG_SOC_JPEG_ENCODE_SUPPORTED
    if (err == XIAOTAI_OK) {
        err = xt_video_encoder_jpeg_prewarm_locked();
    }
#endif
    xt_jpeg_hw_unlock();
    return err;
}

xiaotai_err_t xt_video_decoder_open(const xt_video_decoder_config_t *config,
                                    xt_video_decoder_t **out)
{
    if (!config || !out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (config->codec != XIAOTAI_CODEC_JPEG || config->output_pixel != XT_VIDEO_PIXEL_RGB565)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (config->timeout_ms > XT_JPEG_MAX_TIMEOUT_MS) return XIAOTAI_ERR_INVALID_ARG;
    const uint8_t slots = config->output_buffers ? config->output_buffers : 1U;
    if (slots > XT_JPEG_MAX_OUTPUT_BUFFERS) return XIAOTAI_ERR_NOT_SUPPORTED;

    const uint16_t max_w = config->max_width ? config->max_width : XT_JPEG_DEFAULT_MAX_WIDTH;
    const uint16_t max_h = config->max_height ? config->max_height : XT_JPEG_DEFAULT_MAX_HEIGHT;
    if (max_w > XT_JPEG_CAP_MAX_WIDTH || max_h > XT_JPEG_CAP_MAX_HEIGHT) return XIAOTAI_ERR_INVALID_SIZE;

    const uint32_t padded_w = align_up_u32(max_w, XT_JPEG_DIM_ALIGN);
    const uint32_t padded_h = align_up_u32(max_h, XT_JPEG_DIM_ALIGN);
    const uint64_t padded_pixels = (uint64_t)padded_w * (uint64_t)padded_h;
    if (padded_pixels == 0ULL || padded_pixels > (uint64_t)XT_JPEG_CAP_MAX_PIXELS)
        return XIAOTAI_ERR_INVALID_SIZE;
    const uint64_t out_req = padded_pixels * (uint64_t)XT_JPEG_BPP;
    if (out_req > (uint64_t)UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;

    size_t in_req = (size_t)(out_req / 2ULL);
    if (in_req < XT_JPEG_MIN_INPUT_BYTES) in_req = XT_JPEG_MIN_INPUT_BYTES;
    if (in_req > XT_JPEG_MAX_INPUT_BYTES) in_req = XT_JPEG_MAX_INPUT_BYTES;

    const uint32_t timeout_ms = config->timeout_ms ? config->timeout_ms : XT_JPEG_DEFAULT_TIMEOUT_MS;
    xiaotai_err_t err = xt_jpeg_hw_lock(XIAOTAI_WAIT_FOREVER);
    if (err != XIAOTAI_OK) return err;
    err = ensure_engine_locked(timeout_ms);
    xt_jpeg_hw_unlock();
    if (err != XIAOTAI_OK) return err;

    /* Control handle stays in internal RAM; large DMA2D buffers live in PSRAM. */
    xt_video_decoder_t *dec = (xt_video_decoder_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*dec));
    if (!dec) return XIAOTAI_ERR_NO_MEM;

    const jpeg_decode_memory_alloc_cfg_t in_cfg = {.buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER};
    const jpeg_decode_memory_alloc_cfg_t out_cfg = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
    size_t in_alloc = 0U;
    dec->in_buf = (uint8_t *)jpeg_alloc_decoder_mem(in_req, &in_cfg, &in_alloc);
    if (!dec->in_buf || in_alloc < in_req) {
        if (dec->in_buf) heap_caps_free(dec->in_buf);
        xiaotai_mem_free(dec);
        return XIAOTAI_ERR_NO_MEM;
    }
    for (uint8_t i = 0U; i < slots; ++i) {
        size_t out_alloc = 0U;
        dec->out_bufs[i] = (uint8_t *)jpeg_alloc_decoder_mem((size_t)out_req, &out_cfg, &out_alloc);
        if (!dec->out_bufs[i] || out_alloc < (size_t)out_req || out_alloc > (size_t)UINT32_MAX) {
            for (uint8_t j = 0U; j <= i; ++j) {
                if (dec->out_bufs[j]) heap_caps_free(dec->out_bufs[j]);
            }
            heap_caps_free(dec->in_buf);
            xiaotai_mem_free(dec);
            return XIAOTAI_ERR_NO_MEM;
        }
        dec->out_capacities[i] = out_alloc;
    }

    dec->max_width = max_w;
    dec->max_height = max_h;
    dec->timeout_ms = timeout_ms;
    dec->swap_bytes = config->swap_bytes;
    dec->in_capacity = in_alloc;
    dec->out_count = slots;
    *out = dec;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_decode(xt_video_decoder_t *dec,
                                      const uint8_t *bitstream, size_t size,
                                      xt_video_decoder_frame_t *frame)
{
    if (!dec || !bitstream || size == 0U || !frame) return XIAOTAI_ERR_INVALID_ARG;
    const uint8_t slot = frame->slot_index;
    if (slot >= dec->out_count || !dec->out_bufs[slot]) return XIAOTAI_ERR_INVALID_ARG;
    uint8_t *out_buf = dec->out_bufs[slot];
    const size_t out_capacity = dec->out_capacities[slot];
    if (size > dec->in_capacity || size > (size_t)UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;

    xiaotai_err_t err = precheck_jpeg_markers(bitstream, size);
    if (err != XIAOTAI_OK) return err;

    jpeg_decode_picture_info_t picture = {0};
    const esp_err_t info_err = jpeg_decoder_get_info(bitstream, (uint32_t)size, &picture);
    if (info_err != ESP_OK) {
        if (info_err == ESP_ERR_NO_MEM) return XIAOTAI_ERR_NO_MEM;
        if (info_err == ESP_ERR_NOT_SUPPORTED) return XIAOTAI_ERR_NOT_SUPPORTED;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (picture.width == 0U || picture.height == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (picture.width > dec->max_width || picture.height > dec->max_height) return XIAOTAI_ERR_INVALID_SIZE;
    if (((uint64_t)picture.width * (uint64_t)picture.height) % 8ULL != 0ULL) return XIAOTAI_ERR_NOT_SUPPORTED;

    uint32_t mcu_x = 0U;
    uint32_t mcu_y = 0U;
    switch (picture.sample_method) {
    case JPEG_DOWN_SAMPLING_YUV420: mcu_x = 16U; mcu_y = 16U; break;
    case JPEG_DOWN_SAMPLING_YUV422: mcu_x = 16U; mcu_y = 8U; break;
    case JPEG_DOWN_SAMPLING_YUV444: mcu_x = 8U; mcu_y = 8U; break;
    case JPEG_DOWN_SAMPLING_GRAY:
    default:
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const uint32_t padded_w = align_up_u32(picture.width, mcu_x);
    const uint32_t padded_h = align_up_u32(picture.height, mcu_y);
    if (padded_w > UINT16_MAX || padded_h > UINT16_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t stride_bytes = padded_w * XT_JPEG_BPP;
    const uint64_t expected_bytes = (uint64_t)padded_h * (uint64_t)stride_bytes;
    if (expected_bytes == 0ULL || expected_bytes > (uint64_t)out_capacity) return XIAOTAI_ERR_INVALID_SIZE;

    /* Copy into 128 B cache-line & DMA2D-aligned PSRAM staging buffer. */
    memcpy(dec->in_buf, bitstream, size);

    const jpeg_decode_cfg_t decode_cfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = dec->swap_bytes ? JPEG_DEC_RGB_ELEMENT_ORDER_RGB : JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };

    err = xt_jpeg_hw_lock(dec->timeout_ms);
    if (err != XIAOTAI_OK) return err;

    err = ensure_engine_locked(dec->timeout_ms);
    uint32_t out_size = 0U;
    int64_t elapsed_us = 0;
    if (err == XIAOTAI_OK) {
        const int64_t began_us = xiaotai_time_us();
        const esp_err_t hw_err = jpeg_decoder_process(s_engine, &decode_cfg, dec->in_buf, (uint32_t)size,
                                                      out_buf, (uint32_t)out_capacity, &out_size);
        elapsed_us = xiaotai_time_us() - began_us;
        if (hw_err != ESP_OK) {
            err = map_esp_err(hw_err);
        } else if ((uint64_t)out_size != expected_bytes) {
            err = XIAOTAI_FAIL;
        }
    }
    xt_jpeg_hw_unlock();
    if (err != XIAOTAI_OK) return err;

    *frame = (xt_video_decoder_frame_t){
        .data = out_buf,
        .size = (size_t)out_size,
        .width = (uint16_t)picture.width,
        .height = (uint16_t)picture.height,
        .padded_width = (uint16_t)padded_w,
        .padded_height = (uint16_t)padded_h,
        .stride_bytes = stride_bytes,
        .pixel = XT_VIDEO_PIXEL_RGB565,
        .swap_bytes = dec->swap_bytes,
        .decode_us = elapsed_us > 0 ? (elapsed_us > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed_us) : 0U,
        .slot_index = slot,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_close(xt_video_decoder_t *dec)
{
    if (!dec) return XIAOTAI_OK;
    for (uint8_t i = 0U; i < dec->out_count; ++i) {
        if (dec->out_bufs[i]) heap_caps_free(dec->out_bufs[i]);
    }
    if (dec->in_buf) heap_caps_free(dec->in_buf);
    xiaotai_mem_free(dec);
    /* Retain s_engine persistently across sessions so fragmented internal DMA
     * RAM never prevents subsequent video sessions from reopening. */
    return XIAOTAI_OK;
}

#ifdef XIAOTAI_VIDEO_DECODER_TEST
void xt_video_decoder_test_reset(void);
void xt_video_decoder_test_reset(void)
{
    if (atomic_load_explicit(&s_lock_state, memory_order_acquire) == LOCK_READY) {
        if (xiaotai_mutex_lock(&s_engine_lock, XIAOTAI_WAIT_FOREVER)) {
            if (s_engine) {
                (void)jpeg_del_decoder_engine(s_engine);
                s_engine = NULL;
                s_engine_timeout_ms = 0U;
            }
#if defined(CONFIG_SOC_JPEG_ENCODE_SUPPORTED) && CONFIG_SOC_JPEG_ENCODE_SUPPORTED
            xt_video_encoder_jpeg_test_reset_locked();
#endif
            xiaotai_mutex_unlock(&s_engine_lock);
        }
        xiaotai_mutex_deinit(&s_engine_lock);
        atomic_store_explicit(&s_lock_state, LOCK_UNINIT, memory_order_release);
    }
}
#endif
