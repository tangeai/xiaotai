// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/hal_video_encoder.h"
#include "video_encoder_internal.h"
#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void xt_video_decoder_test_reset(void);

static const xiaotai_board_ops_t s_board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

/* ---------------- Fake ESP-IDF JPEG hardware codec driver ---------------- */

struct jpeg_decoder_t {
    int timeout_ms;
    uint32_t magic;
};

struct jpeg_encoder_t {
    int timeout_ms;
    uint32_t magic;
};

static atomic_int s_dec_new_calls;
static atomic_int s_dec_del_calls;
static atomic_int s_enc_new_calls;
static atomic_int s_enc_del_calls;
static atomic_int s_alloc_live;
static atomic_int s_alloc_calls;
static atomic_int s_alloc_fail_on; /* 1-based alloc index to fail, 0 = never */
static atomic_int s_dec_new_err;
static atomic_int s_enc_new_err;
static atomic_int s_enc_process_err;
static atomic_int s_enc_bad_out_mode; /* 0=ok, 1=zero, 2=oversize */
static atomic_int s_hw_active;
static atomic_int s_hw_max_concurrent;
static atomic_bool s_hw_slow;
static jpeg_encode_cfg_t s_last_enc_cfg;
static uint32_t s_last_inbuf_size;
static uint8_t s_captured_in[64 * 32 * 2];
static size_t s_captured_in_len;

static size_t align_up(size_t v, size_t a) { return (v + a - 1U) & ~(a - 1U); }

static void *alloc_jpeg_buf(size_t size, size_t *allocated_size)
{
    assert(allocated_size != NULL);
    const int n = atomic_fetch_add(&s_alloc_calls, 1) + 1;
    const int fail_at = atomic_load(&s_alloc_fail_on);
    if (fail_at > 0 && n == fail_at) {
        *allocated_size = 0U;
        return NULL;
    }
    const size_t aligned = align_up(size, 128U);
    void *ptr = NULL;
    if (posix_memalign(&ptr, 128U, aligned) != 0 || !ptr) {
        *allocated_size = 0U;
        return NULL;
    }
    memset(ptr, 0, aligned);
    *allocated_size = aligned;
    atomic_fetch_add(&s_alloc_live, 1);
    return ptr;
}

void *jpeg_alloc_decoder_mem(size_t size, const jpeg_decode_memory_alloc_cfg_t *mem_cfg,
                             size_t *allocated_size)
{
    assert(mem_cfg != NULL);
    return alloc_jpeg_buf(size, allocated_size);
}

void *jpeg_alloc_encoder_mem(size_t size, const jpeg_encode_memory_alloc_cfg_t *mem_cfg,
                             size_t *allocated_size)
{
    assert(mem_cfg != NULL);
    return alloc_jpeg_buf(size, allocated_size);
}

void heap_caps_free(void *ptr)
{
    if (!ptr) return;
    atomic_fetch_sub(&s_alloc_live, 1);
    free(ptr);
}

esp_err_t jpeg_new_decoder_engine(const jpeg_decode_engine_cfg_t *dec_eng_cfg,
                                  jpeg_decoder_handle_t *ret_decoder)
{
    assert(dec_eng_cfg != NULL && ret_decoder != NULL);
    atomic_fetch_add(&s_dec_new_calls, 1);
    const esp_err_t fail = (esp_err_t)atomic_load(&s_dec_new_err);
    if (fail != ESP_OK) {
        *ret_decoder = NULL;
        return fail;
    }
    struct jpeg_decoder_t *eng = calloc(1U, sizeof(*eng));
    if (!eng) return ESP_ERR_NO_MEM;
    eng->timeout_ms = dec_eng_cfg->timeout_ms;
    eng->magic = 0x4A444543U;
    *ret_decoder = eng;
    return ESP_OK;
}

esp_err_t jpeg_del_decoder_engine(jpeg_decoder_handle_t decoder_engine)
{
    if (!decoder_engine) return ESP_ERR_INVALID_ARG;
    assert(decoder_engine->magic == 0x4A444543U);
    decoder_engine->magic = 0U;
    free(decoder_engine);
    atomic_fetch_add(&s_dec_del_calls, 1);
    return ESP_OK;
}

esp_err_t jpeg_new_encoder_engine(const jpeg_encode_engine_cfg_t *enc_eng_cfg,
                                  jpeg_encoder_handle_t *ret_encoder)
{
    assert(enc_eng_cfg != NULL && ret_encoder != NULL);
    atomic_fetch_add(&s_enc_new_calls, 1);
    const esp_err_t fail = (esp_err_t)atomic_load(&s_enc_new_err);
    if (fail != ESP_OK) {
        *ret_encoder = NULL;
        return fail;
    }
    struct jpeg_encoder_t *eng = calloc(1U, sizeof(*eng));
    if (!eng) return ESP_ERR_NO_MEM;
    eng->timeout_ms = enc_eng_cfg->timeout_ms;
    eng->magic = 0x4A454E43U;
    *ret_encoder = eng;
    return ESP_OK;
}

esp_err_t jpeg_del_encoder_engine(jpeg_encoder_handle_t encoder_engine)
{
    if (!encoder_engine) return ESP_ERR_INVALID_ARG;
    assert(encoder_engine->magic == 0x4A454E43U);
    encoder_engine->magic = 0U;
    free(encoder_engine);
    atomic_fetch_add(&s_enc_del_calls, 1);
    return ESP_OK;
}

/* Minimal valid Baseline 4:2:0 JPEG builder accepted by hal/src/video_layout.h. */
static size_t emit_valid_baseline420(uint8_t *out, size_t cap, uint16_t width, uint16_t height)
{
    const uint8_t dqt_hdr[] = {0xFFU, 0xDBU, 0x00U, 0x43U, 0x00U};
    const uint8_t dht[] = {
        0xFFU, 0xC4U, 0x00U, 0x26U,
        0x00U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0x00U,
        0x10U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0x00U,
    };
    const uint8_t sof[] = {
        0xFFU, 0xC0U, 0x00U, 0x11U, 8U,
        (uint8_t)(height >> 8U), (uint8_t)(height & 0xFFU),
        (uint8_t)(width >> 8U), (uint8_t)(width & 0xFFU),
        3U,
        1U, 0x22U, 0U,
        2U, 0x11U, 0U,
        3U, 0x11U, 0U,
    };
    const uint8_t sos[] = {
        0xFFU, 0xDAU, 0x00U, 0x0CU, 3U,
        1U, 0x00U, 2U, 0x00U, 3U, 0x00U,
        0U, 63U, 0U,
    };
    const size_t total = 2U + sizeof(dqt_hdr) + 64U + sizeof(dht) + sizeof(sof) + sizeof(sos) + 4U + 2U;
    if (cap < total) return 0U;
    size_t n = 0U;
    out[n++] = 0xFFU;
    out[n++] = 0xD8U;
    memcpy(out + n, dqt_hdr, sizeof(dqt_hdr));
    n += sizeof(dqt_hdr);
    memset(out + n, 1, 64U);
    n += 64U;
    memcpy(out + n, dht, sizeof(dht));
    n += sizeof(dht);
    memcpy(out + n, sof, sizeof(sof));
    n += sizeof(sof);
    memcpy(out + n, sos, sizeof(sos));
    n += sizeof(sos);
    out[n++] = 0x00U;
    out[n++] = 0x11U;
    out[n++] = 0x22U;
    out[n++] = 0x33U;
    out[n++] = 0xFFU;
    out[n++] = 0xD9U;
    assert(n == total);
    return n;
}

esp_err_t jpeg_decoder_get_info(const uint8_t *bit_stream, uint32_t stream_size,
                                jpeg_decode_picture_info_t *picture_info)
{
    if (!bit_stream || stream_size == 0U || !picture_info) return ESP_ERR_INVALID_ARG;
    uint32_t pos = 0U;
    while (pos + 1U < stream_size) {
        if (bit_stream[pos++] != 0xFFU) continue;
        uint8_t b1 = bit_stream[pos++];
        while (b1 == 0xFFU && pos < stream_size) b1 = bit_stream[pos++];
        if (b1 == 0xC0U) {
            if (stream_size - pos < 11U) return ESP_ERR_INVALID_ARG;
            picture_info->height = (uint16_t)(((uint16_t)bit_stream[pos + 3U] << 8U) | bit_stream[pos + 4U]);
            picture_info->width = (uint16_t)(((uint16_t)bit_stream[pos + 5U] << 8U) | bit_stream[pos + 6U]);
            picture_info->sample_method = JPEG_DOWN_SAMPLING_YUV420;
            return ESP_OK;
        }
        if (b1 == 0xD8U || (b1 >= 0xD0U && b1 <= 0xD7U)) continue;
        if (b1 == 0xD9U || b1 == 0xDAU) break;
        if (stream_size - pos < 2U) break;
        const uint16_t seg_len = (uint16_t)(((uint16_t)bit_stream[pos] << 8U) | bit_stream[pos + 1U]);
        if (seg_len < 2U || stream_size - pos < seg_len) return ESP_ERR_INVALID_ARG;
        pos += seg_len;
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t jpeg_decoder_process(jpeg_decoder_handle_t decoder_engine,
                               const jpeg_decode_cfg_t *decode_cfg,
                               const uint8_t *bit_stream, uint32_t stream_size,
                               uint8_t *decode_outbuf, uint32_t outbuf_size,
                               uint32_t *out_size)
{
    if (!decoder_engine || !decode_cfg || !bit_stream || !stream_size || !decode_outbuf || !outbuf_size)
        return ESP_ERR_INVALID_ARG;
    assert(decoder_engine->magic == 0x4A444543U);
    assert(((uintptr_t)bit_stream & 127U) == 0U);
    assert(((uintptr_t)decode_outbuf & 127U) == 0U);

    const int cur = atomic_fetch_add(&s_hw_active, 1) + 1;
    int prev_max = atomic_load(&s_hw_max_concurrent);
    while (cur > prev_max && !atomic_compare_exchange_weak(&s_hw_max_concurrent, &prev_max, cur)) {}

    if (atomic_load(&s_hw_slow)) {
        for (volatile int spin = 0; spin < 200000; ++spin) {}
    }

    jpeg_decode_picture_info_t info = {0};
    esp_err_t ret = jpeg_decoder_get_info(bit_stream, stream_size, &info);
    if (ret == ESP_OK) {
        const uint32_t bytes = info.width * info.height * 2U;
        if (bytes > outbuf_size) ret = ESP_ERR_INVALID_ARG;
        else {
            memset(decode_outbuf, 0x3CU, bytes);
            if (out_size) *out_size = bytes;
        }
    }

    atomic_fetch_sub(&s_hw_active, 1);
    return ret;
}

esp_err_t jpeg_encoder_process(jpeg_encoder_handle_t encoder_engine,
                               const jpeg_encode_cfg_t *encode_cfg,
                               const uint8_t *encode_inbuf, uint32_t inbuf_size,
                               uint8_t *encode_outbuf, uint32_t outbuf_size,
                               uint32_t *out_size)
{
    if (!encoder_engine || !encode_cfg || !encode_inbuf || !encode_outbuf || !out_size)
        return ESP_ERR_INVALID_ARG;
    assert(encoder_engine->magic == 0x4A454E43U);
    /* Verify strict 128-byte cache-line & DMA2D alignment of BOTH input and output buffers. */
    assert(((uintptr_t)encode_inbuf & 127U) == 0U);
    assert(((uintptr_t)encode_outbuf & 127U) == 0U);

    const int cur = atomic_fetch_add(&s_hw_active, 1) + 1;
    int prev_max = atomic_load(&s_hw_max_concurrent);
    while (cur > prev_max && !atomic_compare_exchange_weak(&s_hw_max_concurrent, &prev_max, cur)) {}

    if (atomic_load(&s_hw_slow)) {
        for (volatile int spin = 0; spin < 200000; ++spin) {}
    }

    s_last_enc_cfg = *encode_cfg;
    s_last_inbuf_size = inbuf_size;
    if (inbuf_size <= sizeof(s_captured_in)) {
        memcpy(s_captured_in, encode_inbuf, inbuf_size);
        s_captured_in_len = inbuf_size;
    }

    esp_err_t ret = (esp_err_t)atomic_load(&s_enc_process_err);
    if (ret == ESP_OK) {
        const int bad = atomic_load(&s_enc_bad_out_mode);
        if (bad == 1) {
            *out_size = 0U;
        } else if (bad == 2) {
            *out_size = outbuf_size + 16U;
        } else {
            const size_t n = emit_valid_baseline420(encode_outbuf, outbuf_size,
                                                    (uint16_t)encode_cfg->width,
                                                    (uint16_t)encode_cfg->height);
            if (n == 0U) ret = ESP_ERR_INVALID_ARG;
            else *out_size = (uint32_t)n;
        }
    }

    atomic_fetch_sub(&s_hw_active, 1);
    return ret;
}

/* --------------------- O_UYY_E_VYY frame builder ---------------------- */

static void set_ouyy_evyy_block(uint8_t *buf, uint16_t width, uint16_t bx, uint16_t by,
                                uint8_t y00, uint8_t y01, uint8_t y10, uint8_t y11,
                                uint8_t u, uint8_t v)
{
    const size_t stride = (size_t)width * 3U / 2U;
    uint8_t *even_row = buf + (size_t)(by * 2U) * stride;
    uint8_t *odd_row = even_row + stride;
    const size_t off = (size_t)bx * 3U;
    even_row[off + 0U] = u;
    even_row[off + 1U] = y00;
    even_row[off + 2U] = y01;
    odd_row[off + 0U] = v;
    odd_row[off + 1U] = y10;
    odd_row[off + 2U] = y11;
}

static void fill_ouyy_evyy_solid(uint8_t *buf, uint16_t width, uint16_t height,
                                 uint8_t y, uint8_t u, uint8_t v)
{
    for (uint16_t by = 0U; by < height / 2U; ++by) {
        for (uint16_t bx = 0U; bx < width / 2U; ++bx) {
            set_ouyy_evyy_block(buf, width, bx, by, y, y, y, y, u, v);
        }
    }
}

static void *prewarm_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 8; ++i) {
        assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_OK);
    }
    return NULL;
}

typedef struct {
    xiaotai_hal_video_encoder_t *enc;
    const xiaotai_camera_frame_t *frame;
    unsigned loops;
} enc_worker_ctx_t;

typedef struct {
    xiaotai_hal_video_decoder_t *dec;
    const uint8_t *bs;
    size_t sz;
    unsigned loops;
} dec_worker_ctx_t;

static void *concurrent_enc_thread(void *arg)
{
    enc_worker_ctx_t *c = (enc_worker_ctx_t *)arg;
    for (unsigned i = 0U; i < c->loops; ++i) {
        xiaotai_hal_video_packet_t pkt = {0};
        assert(xiaotai_hal_video_encoder_encode(c->enc, c->frame, false, &pkt) == XIAOTAI_OK);
        assert(pkt.data != NULL && pkt.size > 4U && pkt.key);
        assert(xiaotai_hal_video_encoder_release(c->enc, &pkt) == XIAOTAI_OK);
    }
    return NULL;
}

static void *concurrent_dec_thread(void *arg)
{
    dec_worker_ctx_t *c = (dec_worker_ctx_t *)arg;
    for (unsigned i = 0U; i < c->loops; ++i) {
        xiaotai_hal_video_frame_t f = {0};
        assert(xiaotai_hal_video_decoder_decode(c->dec, c->bs, c->sz, &f) == XIAOTAI_OK);
        assert(f.width == 32U && f.height == 16U);
        assert(xiaotai_hal_video_decoder_release(c->dec, &f) == XIAOTAI_OK);
    }
    return NULL;
}

int main(void)
{
    /* 1. Pre-init calls return INVALID_STATE with zero hardware engine creations. */
    xiaotai_hal_video_encoder_caps_t ecaps = {0};
    assert(xiaotai_hal_video_encoder_query(XIAOTAI_CODEC_JPEG, &ecaps) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&s_dec_new_calls) == 0 && atomic_load(&s_enc_new_calls) == 0);

    assert(xiaotai_hal_init() == XIAOTAI_OK);

    /* 2. Query capabilities. */
    assert(xiaotai_hal_video_encoder_query(XIAOTAI_CODEC_JPEG, &ecaps) == XIAOTAI_OK);
    assert(ecaps.input_formats == XIAOTAI_CAMERA_YUV420_PAIRED);
    assert(ecaps.max_width == 640U && ecaps.max_height == 480U && ecaps.max_fps == 0U);

    /* 3. Dual prewarm: encoder failure does not recreate decoder on retry;
     * concurrent calls create each engine exactly once. */
    atomic_store(&s_enc_new_err, ESP_ERR_NO_MEM);
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_ERR_NO_MEM);
    assert(atomic_load(&s_dec_new_calls) == 1 && atomic_load(&s_enc_new_calls) == 1);
    atomic_store(&s_enc_new_err, ESP_OK);

    pthread_t pw[4];
    for (int i = 0; i < 4; ++i) assert(pthread_create(&pw[i], NULL, prewarm_thread, NULL) == 0);
    for (int i = 0; i < 4; ++i) assert(pthread_join(pw[i], NULL) == 0);
    assert(atomic_load(&s_dec_new_calls) == 1);
    assert(atomic_load(&s_enc_new_calls) == 2); /* 1 failed + 1 succeeded */
    assert(atomic_load(&s_dec_del_calls) == 0 && atomic_load(&s_enc_del_calls) == 0);

    /* 4. Direct backend validation: reject non-16-aligned and invalid geometries. */
    xt_video_encoder_jpeg_t *raw_enc = NULL;
    const xt_video_encoder_jpeg_config_t bad_cfgs[] = {
        {.width = 0U, .height = 16U, .quality = 80U, .output_capacity = 4096U},
        {.width = 16U, .height = 0U, .quality = 80U, .output_capacity = 4096U},
        {.width = 18U, .height = 16U, .quality = 80U, .output_capacity = 4096U},
        {.width = 16U, .height = 18U, .quality = 80U, .output_capacity = 4096U},
        {.width = 322U, .height = 240U, .quality = 80U, .output_capacity = 4096U},
        {.width = 320U, .height = 242U, .quality = 80U, .output_capacity = 4096U},
        {.width = 32U, .height = 16U, .quality = 0U, .output_capacity = 4096U},
        {.width = 32U, .height = 16U, .quality = 101U, .output_capacity = 4096U},
    };
    for (size_t i = 0U; i < sizeof(bad_cfgs) / sizeof(bad_cfgs[0]); ++i) {
        assert(xt_video_encoder_jpeg_open(&bad_cfgs[i], &raw_enc) == XIAOTAI_ERR_INVALID_ARG && raw_enc == NULL);
    }
    const xt_video_encoder_jpeg_config_t oversize_cfg = {
        .width = 656U, .height = 480U, .quality = 80U, .output_capacity = 4096U,
    };
    assert(xt_video_encoder_jpeg_open(&oversize_cfg, &raw_enc) == XIAOTAI_ERR_INVALID_SIZE && raw_enc == NULL);
    assert(atomic_load(&s_alloc_live) == 0);

    /* 5. OOM rollback during open() on both 1st and 2nd PSRAM allocations. */
    const xiaotai_hal_video_encoder_config_t cfg_32x16 = {
        .codec = XIAOTAI_CODEC_JPEG,
        .input = {.width = 32U, .height = 16U, .format = XIAOTAI_CAMERA_YUV420_PAIRED, .fps = 0U},
        .rows = 16U,
        .quality = 75U,
        .output_capacity = 4000U, /* deliberately not multiple of 128 to verify round-up */
    };
    for (int fail_step = 1; fail_step <= 2; ++fail_step) {
        atomic_store(&s_alloc_calls, 0);
        atomic_store(&s_alloc_fail_on, fail_step);
        xiaotai_hal_video_encoder_t *oom = (xiaotai_hal_video_encoder_t *)1;
        assert(xiaotai_hal_video_encoder_open(&cfg_32x16, &oom) == XIAOTAI_ERR_NO_MEM && oom == NULL);
        assert(atomic_load(&s_alloc_live) == 0);
    }
    atomic_store(&s_alloc_fail_on, 0);

    /* 6. Open via HAL, verify primary color conversion / direct YUV420 staging & byte order. */
    xiaotai_hal_video_encoder_t *enc = NULL;
    assert(xiaotai_hal_video_encoder_open(&cfg_32x16, &enc) == XIAOTAI_OK && enc != NULL);
    /* Reused warmed encoder engine: no new engine created. */
    assert(atomic_load(&s_enc_new_calls) == 2);
    assert(atomic_load(&s_alloc_live) == 2);

    /* Deliberately unaligned (+3) input buffer to verify 128B staging alignment. */
    uint8_t raw_storage[32U * 16U * 3U / 2U + 16U];
    uint8_t *yuv = raw_storage + 3U;
    fill_ouyy_evyy_solid(yuv, 32U, 16U, 16U, 128U, 128U); /* Black background */
    /* Block 0 (x=0..1, y=0..1): Pure Red (Y=81, U=90, V=240) -> RGB565LE 0xF800 [0x00, 0xF8] */
    set_ouyy_evyy_block(yuv, 32U, 0U, 0U, 81U, 81U, 81U, 81U, 90U, 240U);
    /* Block 1 (x=2..3, y=0..1): Pure Green (Y=145, U=54, V=34) -> RGB565LE 0x07E0 [0xE0, 0x07] */
    set_ouyy_evyy_block(yuv, 32U, 1U, 0U, 145U, 145U, 145U, 145U, 54U, 34U);
    /* Block 2 (x=4..5, y=0..1): Pure Blue (Y=41, U=240, V=110) -> RGB565LE 0x001F [0x1F, 0x00] */
    set_ouyy_evyy_block(yuv, 32U, 2U, 0U, 41U, 41U, 41U, 41U, 240U, 110U);
    /* Block 3 (x=6..7, y=0..1): Pure White (Y=235, U=128, V=128) -> RGB565LE 0xFFFF [0xFF, 0xFF] */
    set_ouyy_evyy_block(yuv, 32U, 3U, 0U, 235U, 235U, 235U, 235U, 128U, 128U);
    /* Block 4 (x=8..9, y=0..1): Pure Black (Y=16, U=128, V=128) -> RGB565LE 0x0000 [0x00, 0x00] */
    set_ouyy_evyy_block(yuv, 32U, 4U, 0U, 16U, 16U, 16U, 16U, 128U, 128U);
    /* Block 5 (x=10..11, y=0..1): Distinct luma across 2x2 with shared U=90 (even row) & V=240 (odd row).
     * y00=81 -> Red [0x00, 0xF8]; y01=235 -> clipped bright pinkish-white; y10=16 -> dark red; y11=81 -> Red */
    set_ouyy_evyy_block(yuv, 32U, 5U, 0U, 81U, 235U, 16U, 81U, 90U, 240U);

    const xiaotai_camera_frame_t frame = {
        .data = yuv,
        .size = 32U * 16U * 3U / 2U,
        .width = 32U,
        .height = 16U,
        .rows = 16U,
        .format = XIAOTAI_CAMERA_YUV420_PAIRED,
        .captured_us = 987654,
    };
    xiaotai_hal_video_packet_t pkt = {0};
    assert(xiaotai_hal_video_encoder_encode(enc, &frame, false, &pkt) == XIAOTAI_OK);
    assert(pkt.data != NULL && pkt.size > 4U && pkt.size <= cfg_32x16.output_capacity);
    assert(pkt.key && !pkt.sps && !pkt.pps && !pkt.idr && pkt.timestamp_ms == 987U);
    assert(s_last_enc_cfg.width == 32U && s_last_enc_cfg.height == 16U);
    assert(s_last_enc_cfg.sub_sample == JPEG_DOWN_SAMPLING_YUV420);
    assert(s_last_enc_cfg.image_quality == 75U);
    assert(s_last_enc_cfg.pixel_reverse == false);

#if CONFIG_ESP_REV_MIN_FULL < 300
    /* Rev < 3.0 path: O_UYY_E_VYY -> RGB565LE (JPEG_ENCODE_IN_FORMAT_RGB565, pixel_reverse=false). */
    assert(s_last_enc_cfg.src_type == JPEG_ENCODE_IN_FORMAT_RGB565);
    assert(s_last_inbuf_size == 32U * 16U * 2U);
    assert(s_captured_in_len == 32U * 16U * 2U);

    const struct {
        uint16_t bx;
        uint8_t lo;
        uint8_t hi;
    } color_checks[] = {
        {0U, 0x00U, 0xF8U}, /* Pure Red   0xF800 */
        {1U, 0xE0U, 0x07U}, /* Pure Green 0x07E0 */
        {2U, 0x1FU, 0x00U}, /* Pure Blue  0x001F */
        {3U, 0xFFU, 0xFFU}, /* Pure White 0xFFFF */
        {4U, 0x00U, 0x00U}, /* Pure Black 0x0000 */
    };
    for (size_t i = 0U; i < sizeof(color_checks) / sizeof(color_checks[0]); ++i) {
        const uint16_t x0 = (uint16_t)(color_checks[i].bx * 2U);
        const size_t row0 = (size_t)x0 * 2U;
        const size_t row1 = (size_t)(32U + x0) * 2U;
        /* All 4 pixels in the 2x2 block match exact RGB565LE byte order (zero R/B swap, zero inversion). */
        assert(s_captured_in[row0 + 0U] == color_checks[i].lo && s_captured_in[row0 + 1U] == color_checks[i].hi);
        assert(s_captured_in[row0 + 2U] == color_checks[i].lo && s_captured_in[row0 + 3U] == color_checks[i].hi);
        assert(s_captured_in[row1 + 0U] == color_checks[i].lo && s_captured_in[row1 + 1U] == color_checks[i].hi);
        assert(s_captured_in[row1 + 2U] == color_checks[i].lo && s_captured_in[row1 + 3U] == color_checks[i].hi);
    }
    /* Block 5: verify odd/even row UV pairing with per-pixel luma. */
    const size_t b5_r0 = 10U * 2U;
    const size_t b5_r1 = (32U + 10U) * 2U;
    /* (10,0) Y=81,U=90,V=240 -> Pure Red [0x00, 0xF8] */
    assert(s_captured_in[b5_r0 + 0U] == 0x00U && s_captured_in[b5_r0 + 1U] == 0xF8U);
    /* (11,1) Y=81,U=90,V=240 -> Pure Red [0x00, 0xF8] */
    assert(s_captured_in[b5_r1 + 2U] == 0x00U && s_captured_in[b5_r1 + 3U] == 0xF8U);
    /* (10,1) Y=16,U=90,V=240 -> R=(0+45808+128)>>8=179 -> R5=22 (0xB0), G=0, B=0 -> [0x00, 0xB0] */
    assert(s_captured_in[b5_r1 + 0U] == 0x00U && s_captured_in[b5_r1 + 1U] == 0xB0U);
    /* (11,0) Y=235,U=90,V=240 -> R=255(31), G=179(44), B=178(22) -> 0xFD96 -> [0x96, 0xFD] */
    assert(s_captured_in[b5_r0 + 2U] == 0x96U && s_captured_in[b5_r0 + 3U] == 0xFDU);
#else
    /* Rev >= 3.0 path: direct O_UYY_E_VYY (JPEG_ENCODE_IN_FORMAT_YUV420, pixel_reverse=false). */
    assert(s_last_enc_cfg.src_type == JPEG_ENCODE_IN_FORMAT_YUV420);
    assert(s_last_inbuf_size == 32U * 16U * 3U / 2U);
    assert(s_captured_in_len == 32U * 16U * 3U / 2U);
    assert(memcmp(s_captured_in, yuv, s_captured_in_len) == 0);
#endif
    assert(xiaotai_hal_video_encoder_release(enc, &pkt) == XIAOTAI_OK);

    /* 7. Error paths: zero output, oversize output, hardware timeout/fail, and clean recovery. */
    atomic_store(&s_enc_bad_out_mode, 1);
    assert(xiaotai_hal_video_encoder_encode(enc, &frame, false, &pkt) == XIAOTAI_FAIL);
    atomic_store(&s_enc_bad_out_mode, 2);
    assert(xiaotai_hal_video_encoder_encode(enc, &frame, false, &pkt) == XIAOTAI_FAIL);
    atomic_store(&s_enc_bad_out_mode, 0);

    atomic_store(&s_enc_process_err, ESP_ERR_TIMEOUT);
    assert(xiaotai_hal_video_encoder_encode(enc, &frame, false, &pkt) == XIAOTAI_ERR_TIMEOUT);
    atomic_store(&s_enc_process_err, ESP_FAIL);
    assert(xiaotai_hal_video_encoder_encode(enc, &frame, false, &pkt) == XIAOTAI_FAIL);
    atomic_store(&s_enc_process_err, ESP_OK);

    assert(xiaotai_hal_video_encoder_encode(enc, &frame, false, &pkt) == XIAOTAI_OK);
    uint8_t dec_bs[256];
    assert(pkt.size <= sizeof(dec_bs));
    memcpy(dec_bs, pkt.data, pkt.size);
    const size_t dec_bs_len = pkt.size;
    assert(xiaotai_hal_video_encoder_release(enc, &pkt) == XIAOTAI_OK);

    /* 8. Concurrent encode + decode strictly serialized by shared priority-inheritance mutex. */
    const xiaotai_hal_video_decoder_config_t dcfg = {
        .codec = XIAOTAI_CODEC_JPEG,
        .output_pixel = XIAOTAI_PIXEL_RGB565,
        .swap_bytes = false,
        .max_width = 64U,
        .max_height = 64U,
        .timeout_ms = 500U,
    };
    xiaotai_hal_video_decoder_t *dec = NULL;
    assert(xiaotai_hal_video_decoder_open(&dcfg, &dec) == XIAOTAI_OK && dec != NULL);

    atomic_store(&s_hw_max_concurrent, 0);
    atomic_store(&s_hw_slow, true);
    enc_worker_ctx_t ectx = {.enc = enc, .frame = &frame, .loops = 25U};
    dec_worker_ctx_t dctx = {.dec = dec, .bs = dec_bs, .sz = dec_bs_len, .loops = 25U};
    pthread_t te, td;
    assert(pthread_create(&te, NULL, concurrent_enc_thread, &ectx) == 0);
    assert(pthread_create(&td, NULL, concurrent_dec_thread, &dctx) == 0);
    assert(pthread_join(te, NULL) == 0);
    assert(pthread_join(td, NULL) == 0);
    atomic_store(&s_hw_slow, false);
    assert(atomic_load(&s_hw_max_concurrent) == 1);

    /* 9. Close frees PSRAM session buffers while keeping persistent engines intact; reopen reuses them. */
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_OK);
    assert(xiaotai_hal_video_encoder_close(enc) == XIAOTAI_OK);
    assert(atomic_load(&s_alloc_live) == 0);
    assert(atomic_load(&s_dec_del_calls) == 0);
    assert(atomic_load(&s_enc_del_calls) == 0);

    assert(xiaotai_hal_video_encoder_open(&cfg_32x16, &enc) == XIAOTAI_OK && enc != NULL);
    assert(atomic_load(&s_enc_new_calls) == 2); /* Still reused persistent handle */
    assert(xiaotai_hal_video_encoder_close(enc) == XIAOTAI_OK);
    assert(atomic_load(&s_alloc_live) == 0);
    assert(atomic_load(&s_enc_del_calls) == 0);

    /* 10. Test-only teardown cleans both persistent engines for strict LSan zero-leak check. */
    xt_video_decoder_test_reset();
    assert(atomic_load(&s_dec_del_calls) == 1);
    assert(atomic_load(&s_enc_del_calls) == 1);
    assert(atomic_load(&s_alloc_live) == 0);

    printf("port_video_encoder_jpeg_idf (rev=%d): ok\n", CONFIG_ESP_REV_MIN_FULL);
    return 0;
}
