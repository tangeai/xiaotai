// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_video_decoder.h"
#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Test-only teardown hook compiled into video_decoder_jpeg.c under
 * XIAOTAI_VIDEO_DECODER_TEST=1 to verify zero-leak LSan shutdown. */
void xt_video_decoder_test_reset(void);

static const xiaotai_board_ops_t s_board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

/* ---------------- Fake ESP-IDF JPEG hardware decoder driver ---------------- */

struct jpeg_decoder_t {
    int timeout_ms;
    uint32_t magic;
};

static atomic_int s_engine_new_calls;
static atomic_int s_engine_del_calls;
static atomic_int s_alloc_live;
static atomic_int s_alloc_calls;
static atomic_int s_alloc_fail_on; /* 1-based alloc index to fail, 0 = never */
static atomic_int s_process_calls;
static atomic_int s_hw_active;
static atomic_int s_hw_max_concurrent;
static atomic_bool s_hw_slow;
static atomic_int s_new_engine_err;
static atomic_int s_process_err;
static atomic_bool s_bad_out_size;
static jpeg_decode_cfg_t s_last_cfg;
static uint8_t s_fill_seed;

static size_t align_up(size_t v, size_t a) { return (v + a - 1U) & ~(a - 1U); }

void *jpeg_alloc_decoder_mem(size_t size, const jpeg_decode_memory_alloc_cfg_t *mem_cfg,
                             size_t *allocated_size)
{
    assert(mem_cfg != NULL && allocated_size != NULL);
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
    atomic_fetch_add(&s_engine_new_calls, 1);
    const esp_err_t fail = (esp_err_t)atomic_load(&s_new_engine_err);
    if (fail != ESP_OK) {
        *ret_decoder = NULL;
        return fail;
    }
    struct jpeg_decoder_t *eng = calloc(1U, sizeof(*eng));
    if (!eng) return ESP_ERR_NO_MEM;
    eng->timeout_ms = dec_eng_cfg->timeout_ms;
    eng->magic = 0x4A504547U;
    *ret_decoder = eng;
    return ESP_OK;
}

esp_err_t jpeg_del_decoder_engine(jpeg_decoder_handle_t decoder_engine)
{
    if (!decoder_engine) return ESP_ERR_INVALID_ARG;
    assert(decoder_engine->magic == 0x4A504547U);
    decoder_engine->magic = 0U;
    free(decoder_engine);
    atomic_fetch_add(&s_engine_del_calls, 1);
    return ESP_OK;
}

/* Faithful subset of ESP-IDF 6.1.1 jpeg_decoder_get_info (SOF0 parsing). */
esp_err_t jpeg_decoder_get_info(const uint8_t *bit_stream, uint32_t stream_size,
                                jpeg_decode_picture_info_t *picture_info)
{
    if (!bit_stream || stream_size == 0U || !picture_info) return ESP_ERR_INVALID_ARG;
    uint32_t pos = 0U;
    while (pos + 1U < stream_size) {
        if (bit_stream[pos++] != 0xFFU) continue;
        uint8_t b1 = bit_stream[pos++];
        while (b1 == 0xFFU && pos < stream_size) b1 = bit_stream[pos++];
        if (b1 == 0x00U || b1 == 0xFFU) continue;
        const uint16_t marker = (uint16_t)(0xFF00U | b1);
        if (marker == 0xFFC0U) {
            if (stream_size - pos < 11U) return ESP_ERR_INVALID_ARG;
            const uint16_t h = (uint16_t)(((uint16_t)bit_stream[pos + 3U] << 8U) | bit_stream[pos + 4U]);
            const uint16_t w = (uint16_t)(((uint16_t)bit_stream[pos + 5U] << 8U) | bit_stream[pos + 6U]);
            const uint8_t nf = bit_stream[pos + 7U];
            const uint8_t hivi = bit_stream[pos + 9U];
            picture_info->width = w;
            picture_info->height = h;
            if (nf == 3U) {
                if (hivi == 0x11U) picture_info->sample_method = JPEG_DOWN_SAMPLING_YUV444;
                else if (hivi == 0x21U) picture_info->sample_method = JPEG_DOWN_SAMPLING_YUV422;
                else if (hivi == 0x22U) picture_info->sample_method = JPEG_DOWN_SAMPLING_YUV420;
                else return ESP_ERR_INVALID_STATE;
                return ESP_OK;
            }
            if (nf == 1U) {
                picture_info->sample_method = JPEG_DOWN_SAMPLING_GRAY;
                return ESP_OK;
            }
            return ESP_ERR_INVALID_STATE;
        }
        if (marker == 0xFFD8U || (b1 >= 0xD0U && b1 <= 0xD7U)) continue;
        if (marker == 0xFFD9U) break;
        if (marker == 0xFFDAU) return ESP_ERR_NOT_FOUND;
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
    assert(decoder_engine->magic == 0x4A504547U);
    /* Verify strict 128-byte cache-line & DMA2D alignment of BOTH input and output buffers. */
    assert(((uintptr_t)bit_stream & 127U) == 0U);
    assert(((uintptr_t)decode_outbuf & 127U) == 0U);
    assert((outbuf_size & 127U) == 0U);

    const int cur = atomic_fetch_add(&s_hw_active, 1) + 1;
    int prev_max = atomic_load(&s_hw_max_concurrent);
    while (cur > prev_max && !atomic_compare_exchange_weak(&s_hw_max_concurrent, &prev_max, cur)) {}

    if (atomic_load(&s_hw_slow)) {
        for (volatile int spin = 0; spin < 200000; ++spin) {}
    }

    s_last_cfg = *decode_cfg;
    atomic_fetch_add(&s_process_calls, 1);

    esp_err_t ret = (esp_err_t)atomic_load(&s_process_err);
    if (ret == ESP_OK) {
        jpeg_decode_picture_info_t info = {0};
        ret = jpeg_decoder_get_info(bit_stream, stream_size, &info);
        if (ret == ESP_OK) {
            uint32_t mcux = 16U, mcuy = 16U;
            if (info.sample_method == JPEG_DOWN_SAMPLING_YUV422) { mcux = 16U; mcuy = 8U; }
            else if (info.sample_method == JPEG_DOWN_SAMPLING_YUV444) { mcux = 8U; mcuy = 8U; }
            else if (info.sample_method == JPEG_DOWN_SAMPLING_GRAY) { ret = ESP_ERR_INVALID_ARG; }
            if (ret == ESP_OK) {
                const uint32_t pw = (info.width + mcux - 1U) / mcux * mcux;
                const uint32_t ph = (info.height + mcuy - 1U) / mcuy * mcuy;
                const uint32_t bytes = pw * ph * 2U;
                if (bytes > outbuf_size) {
                    ret = ESP_ERR_INVALID_ARG;
                } else {
                    const uint8_t tag = (uint8_t)(s_fill_seed + (decode_cfg->rgb_order == JPEG_DEC_RGB_ELEMENT_ORDER_RGB ? 0x80U : 0x10U));
                    memset(decode_outbuf, tag, bytes);
                    if (out_size) *out_size = atomic_load(&s_bad_out_size) ? (bytes - 2U) : bytes;
                }
            }
        }
    }

    atomic_fetch_sub(&s_hw_active, 1);
    return ret;
}

/* --------------------- Minimal JPEG bitstream builder ---------------------- */

static size_t build_jpeg(uint8_t *buf, size_t cap, uint8_t sof_marker_low,
                         uint16_t w, uint16_t h, uint8_t nf, uint8_t hivi, bool with_eoi)
{
    assert(cap >= 64U);
    size_t n = 0U;
    buf[n++] = 0xFFU; buf[n++] = 0xD8U; /* SOI */
    /* APP0 segment */
    buf[n++] = 0xFFU; buf[n++] = 0xE0U;
    buf[n++] = 0x00U; buf[n++] = 0x04U;
    buf[n++] = 0x4AU; buf[n++] = 0x46U;
    /* SOFx segment */
    const uint16_t lf = (uint16_t)(8U + 3U * nf);
    buf[n++] = 0xFFU; buf[n++] = sof_marker_low;
    buf[n++] = (uint8_t)(lf >> 8U); buf[n++] = (uint8_t)(lf & 0xFFU);
    buf[n++] = 8U; /* 8-bit precision */
    buf[n++] = (uint8_t)(h >> 8U); buf[n++] = (uint8_t)(h & 0xFFU);
    buf[n++] = (uint8_t)(w >> 8U); buf[n++] = (uint8_t)(w & 0xFFU);
    buf[n++] = nf;
    for (uint8_t i = 0U; i < nf; ++i) {
        buf[n++] = (uint8_t)(i + 1U);
        buf[n++] = (i == 0U) ? hivi : 0x11U;
        buf[n++] = 0U;
    }
    /* SOS + 2 bytes dummy entropy */
    buf[n++] = 0xFFU; buf[n++] = 0xDAU;
    buf[n++] = 0x00U; buf[n++] = 0x04U;
    buf[n++] = 0x01U; buf[n++] = 0x00U;
    buf[n++] = 0xAAU; buf[n++] = 0x55U;
    if (with_eoi) {
        buf[n++] = 0xFFU; buf[n++] = 0xD9U; /* EOI */
    }
    return n;
}

typedef struct {
    xiaotai_hal_video_decoder_t *dec;
    const uint8_t *bs;
    size_t sz;
    unsigned loops;
} concurrent_ctx_t;

static void *concurrent_decode_thread(void *arg)
{
    concurrent_ctx_t *c = (concurrent_ctx_t *)arg;
    for (unsigned i = 0U; i < c->loops; ++i) {
        xiaotai_hal_video_frame_t f = {0};
        assert(xiaotai_hal_video_decoder_decode(c->dec, c->bs, c->sz, &f) == XIAOTAI_OK);
        assert(f.width == 320U && f.height == 240U && f.padded_width == 320U && f.padded_height == 240U);
        assert(xiaotai_hal_video_decoder_release(c->dec, &f) == XIAOTAI_OK);
    }
    return NULL;
}

static void *concurrent_prewarm_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 8; ++i) {
        assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_OK);
    }
    return NULL;
}

int main(void)
{
    /* 1. Pre-init prewarm MUST return INVALID_STATE without creating hardware engine. */
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&s_engine_new_calls) == 0);

    assert(xiaotai_hal_init() == XIAOTAI_OK);

    /* 2. Query capabilities. */
    xiaotai_hal_video_decoder_caps_t caps = {0};
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_H264, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, &caps) == XIAOTAI_OK);
    assert(caps.output_pixels == (1U << (unsigned)XIAOTAI_PIXEL_RGB565));
    assert(caps.max_width >= 640U && caps.max_height >= 480U);
    assert(caps.dim_align == 16U && caps.supports_swap_bytes);

    /* 3. Prewarm failure rollback + concurrent idempotent prewarm. */
    atomic_store(&s_new_engine_err, ESP_ERR_NO_MEM);
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_ERR_NO_MEM);
    atomic_store(&s_new_engine_err, ESP_OK);
    atomic_store(&s_engine_new_calls, 0);

    pthread_t pw[4];
    for (int i = 0; i < 4; ++i) assert(pthread_create(&pw[i], NULL, concurrent_prewarm_thread, NULL) == 0);
    for (int i = 0; i < 4; ++i) assert(pthread_join(pw[i], NULL) == 0);
    assert(atomic_load(&s_engine_new_calls) == 1);
    assert(atomic_load(&s_engine_del_calls) == 0);

    /* 4. Normal decode across standard & non-16-aligned dimensions + byte orders. */
    xiaotai_hal_video_decoder_config_t cfg = {
        .codec = XIAOTAI_CODEC_JPEG,
        .output_pixel = XIAOTAI_PIXEL_RGB565,
        .swap_bytes = false,
        .max_width = 640U,
        .max_height = 640U,
        .timeout_ms = 200U,
    };
    xiaotai_hal_video_decoder_t *dec = NULL;
    assert(xiaotai_hal_video_decoder_open(&cfg, &dec) == XIAOTAI_OK && dec != NULL);
    /* Reused warmed engine: no new engine created. */
    assert(atomic_load(&s_engine_new_calls) == 1);

    /* Deliberately pass an UNALIGNED input buffer (offset +3) to prove staging alignment. */
    uint8_t raw_storage[128];
    uint8_t *unaligned_bs = raw_storage + 3U;
    xiaotai_hal_video_frame_t frame = {0};

    const struct {
        uint16_t w, h;
        uint8_t hivi;
        uint16_t pw, ph;
    } cases[] = {
        {640U, 480U, 0x22U, 640U, 480U}, /* VGA YUV420 */
        {480U, 640U, 0x22U, 480U, 640U}, /* Portrait VGA YUV420 */
        {320U, 240U, 0x22U, 320U, 240U}, /* QVGA YUV420 */
        {360U, 640U, 0x22U, 368U, 640U}, /* Non-16 width YUV420 */
        {480U, 360U, 0x22U, 480U, 368U}, /* Non-16 height YUV420 */
        {360U, 244U, 0x21U, 368U, 248U}, /* Non-16 YUV422 (16x8 MCU) */
        {362U, 244U, 0x11U, 368U, 248U}, /* Non-16 YUV444 (8x8 MCU) */
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        s_fill_seed = (uint8_t)(i + 1U);
        const size_t sz = build_jpeg(unaligned_bs, 96U, 0xC0U, cases[i].w, cases[i].h, 3U, cases[i].hivi, true);
        assert(xiaotai_hal_video_decoder_decode(dec, unaligned_bs, sz, &frame) == XIAOTAI_OK);
        assert(frame.width == cases[i].w && frame.height == cases[i].h);
        assert(frame.padded_width == cases[i].pw && frame.padded_height == cases[i].ph);
        assert(frame.stride_bytes == (uint32_t)cases[i].pw * 2U);
        assert(frame.size == (size_t)cases[i].ph * (size_t)frame.stride_bytes);
        assert(frame.pixel == XIAOTAI_PIXEL_RGB565 && !frame.swap_bytes);
        assert(s_last_cfg.output_format == JPEG_DECODE_OUT_FORMAT_RGB565);
        assert(s_last_cfg.rgb_order == JPEG_DEC_RGB_ELEMENT_ORDER_BGR);
        assert(s_last_cfg.conv_std == JPEG_YUV_RGB_CONV_STD_BT601);
        assert(frame.data[0] == (uint8_t)(s_fill_seed + 0x10U));
        assert(frame.data[frame.size - 1U] == (uint8_t)(s_fill_seed + 0x10U));
        assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);
    }

    /* 5. BUSY while frame on loan preserves frame descriptor AND decoded buffer bytes. */
    uint8_t vga_storage[128];
    uint8_t *vga_bs = vga_storage + 5U; /* deliberately unaligned */
    s_fill_seed = 0x22U;
    const size_t vga_sz = build_jpeg(vga_bs, 96U, 0xC0U, 320U, 240U, 3U, 0x22U, true);
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_OK);
    const xiaotai_hal_video_frame_t snap = frame;
    const uint8_t expected_byte = frame.data[0];
    s_fill_seed = 0x55U;
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_ERR_BUSY);
    assert(memcmp(&frame, &snap, sizeof(frame)) == 0);
    assert(frame.data[0] == expected_byte && frame.data[frame.size - 1U] == expected_byte);
    assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);

    /* 6. Error rejections & recovery (truncated, non-SOF0, grayscale, (w*h)%8!=0, oversize, hw fail). */
    /* Missing SOI / missing EOI / too short */
    const uint8_t bad_soi[4] = {0x00U, 0xD8U, 0xFFU, 0xD9U};
    assert(xiaotai_hal_video_decoder_decode(dec, bad_soi, sizeof(bad_soi), &frame) == XIAOTAI_ERR_INVALID_ARG);
    const size_t no_eoi_sz = build_jpeg(unaligned_bs, 96U, 0xC0U, 320U, 240U, 3U, 0x22U, false);
    assert(xiaotai_hal_video_decoder_decode(dec, unaligned_bs, no_eoi_sz, &frame) == XIAOTAI_ERR_INVALID_ARG);
    /* Progressive SOF2 -> NOT_SUPPORTED */
    const size_t prog_sz = build_jpeg(unaligned_bs, 96U, 0xC2U, 320U, 240U, 3U, 0x22U, true);
    assert(xiaotai_hal_video_decoder_decode(dec, unaligned_bs, prog_sz, &frame) == XIAOTAI_ERR_NOT_SUPPORTED);
    /* Grayscale nf==1 -> NOT_SUPPORTED */
    const size_t gray_sz = build_jpeg(unaligned_bs, 96U, 0xC0U, 320U, 240U, 1U, 0x11U, true);
    assert(xiaotai_hal_video_decoder_decode(dec, unaligned_bs, gray_sz, &frame) == XIAOTAI_ERR_NOT_SUPPORTED);
    /* (width * height) % 8 != 0 -> NOT_SUPPORTED */
    const size_t odd_sz = build_jpeg(unaligned_bs, 96U, 0xC0U, 17U, 17U, 3U, 0x22U, true);
    assert(xiaotai_hal_video_decoder_decode(dec, unaligned_bs, odd_sz, &frame) == XIAOTAI_ERR_NOT_SUPPORTED);
    /* Oversize vs open config (800x480 > 640x640) -> INVALID_SIZE */
    const size_t big_sz = build_jpeg(unaligned_bs, 96U, 0xC0U, 800U, 480U, 3U, 0x22U, true);
    assert(xiaotai_hal_video_decoder_decode(dec, unaligned_bs, big_sz, &frame) == XIAOTAI_ERR_INVALID_SIZE);
    /* Oversize compressed payload (> input staging capacity) -> INVALID_SIZE */
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, 1024U * 1024U, &frame) == XIAOTAI_ERR_INVALID_SIZE);
    /* Hardware process timeout / fault / wrong out_size -> error + clean recovery */
    atomic_store(&s_process_err, ESP_ERR_TIMEOUT);
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_ERR_TIMEOUT);
    assert(frame.data == NULL && frame.release_ctx == NULL);
    atomic_store(&s_process_err, ESP_FAIL);
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_FAIL);
    atomic_store(&s_process_err, ESP_OK);
    atomic_store(&s_bad_out_size, true);
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_FAIL);
    atomic_store(&s_bad_out_size, false);
    /* Subsequent valid frame recovers immediately. */
    assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_OK);
    assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);

    /* 7. swap_bytes=true -> JPEG_DEC_RGB_ELEMENT_ORDER_RGB (big-endian for SPI LCD). */
    xiaotai_hal_video_decoder_config_t be_cfg = {
        .codec = XIAOTAI_CODEC_JPEG,
        .output_pixel = XIAOTAI_PIXEL_RGB565,
        .swap_bytes = true,
        .max_width = 0U,  /* backend default 640 */
        .max_height = 0U, /* backend default 480 */
        .timeout_ms = 0U, /* backend default */
    };
    xiaotai_hal_video_decoder_t *dec_be = NULL;
    assert(xiaotai_hal_video_decoder_open(&be_cfg, &dec_be) == XIAOTAI_OK && dec_be != NULL);
    s_fill_seed = 0x05U;
    assert(xiaotai_hal_video_decoder_decode(dec_be, vga_bs, vga_sz, &frame) == XIAOTAI_OK);
    assert(frame.swap_bytes);
    assert(s_last_cfg.rgb_order == JPEG_DEC_RGB_ELEMENT_ORDER_RGB);
    assert(frame.data[0] == (uint8_t)(0x05U + 0x80U));
    assert(xiaotai_hal_video_decoder_release(dec_be, &frame) == XIAOTAI_OK);

    /* 8. Cross-handle concurrency serialized by internal-RAM engine mutex (max_concurrent == 1). */
    atomic_store(&s_hw_max_concurrent, 0);
    atomic_store(&s_hw_slow, true);
    concurrent_ctx_t c1 = {.dec = dec, .bs = vga_bs, .sz = vga_sz, .loops = 20U};
    concurrent_ctx_t c2 = {.dec = dec_be, .bs = vga_bs, .sz = vga_sz, .loops = 20U};
    pthread_t t1, t2;
    assert(pthread_create(&t1, NULL, concurrent_decode_thread, &c1) == 0);
    assert(pthread_create(&t2, NULL, concurrent_decode_thread, &c2) == 0);
    assert(pthread_join(t1, NULL) == 0);
    assert(pthread_join(t2, NULL) == 0);
    atomic_store(&s_hw_slow, false);
    assert(atomic_load(&s_hw_max_concurrent) == 1);

    /* 9. Continuous 200-frame decode/release loop. */
    for (unsigned i = 0U; i < 200U; ++i) {
        assert(xiaotai_hal_video_decoder_decode(dec, vga_bs, vga_sz, &frame) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);
    }

    assert(xiaotai_hal_video_decoder_close(dec_be) == XIAOTAI_OK);
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_OK);
    /* All PSRAM session buffers freed, persistent engine still retained. */
    assert(atomic_load(&s_alloc_live) == 0);
    assert(atomic_load(&s_engine_new_calls) == 1);
    assert(atomic_load(&s_engine_del_calls) == 0);

    /* 10. OOM rollback during open() (1st PSRAM alloc fails, then 2nd PSRAM alloc fails). */
    for (int fail_step = 1; fail_step <= 2; ++fail_step) {
        atomic_store(&s_alloc_calls, 0);
        atomic_store(&s_alloc_fail_on, fail_step);
        xiaotai_hal_video_decoder_t *oom = (xiaotai_hal_video_decoder_t *)1;
        assert(xiaotai_hal_video_decoder_open(&be_cfg, &oom) == XIAOTAI_ERR_NO_MEM && oom == NULL);
        assert(atomic_load(&s_alloc_live) == 0);
    }
    atomic_store(&s_alloc_fail_on, 0);

    /* 10b. Ping-pong 2-slot mode + 3-alloc OOM rollback (in_buf, out_buf[0], out_buf[1]). */
    xiaotai_hal_video_decoder_config_t pp_cfg = cfg;
    pp_cfg.output_buffers = 2U;
    for (int fail_step = 1; fail_step <= 3; ++fail_step) {
        atomic_store(&s_alloc_calls, 0);
        atomic_store(&s_alloc_fail_on, fail_step);
        xiaotai_hal_video_decoder_t *oom = (xiaotai_hal_video_decoder_t *)1;
        assert(xiaotai_hal_video_decoder_open(&pp_cfg, &oom) == XIAOTAI_ERR_NO_MEM && oom == NULL);
        assert(atomic_load(&s_alloc_live) == 0);
    }
    atomic_store(&s_alloc_fail_on, 0);

    xiaotai_hal_video_decoder_t *dec_pp = NULL;
    assert(caps.max_output_buffers == 2U);
    assert(xiaotai_hal_video_decoder_open(&pp_cfg, &dec_pp) == XIAOTAI_OK && dec_pp != NULL);
    xiaotai_hal_video_frame_t f0 = {0}, f1 = {0};
    s_fill_seed = 0x11U;
    assert(xiaotai_hal_video_decoder_decode(dec_pp, vga_bs, vga_sz, &f0) == XIAOTAI_OK);
    const uint8_t f0_byte = f0.data[0];
    s_fill_seed = 0x22U;
    assert(xiaotai_hal_video_decoder_decode(dec_pp, vga_bs, vga_sz, &f1) == XIAOTAI_OK);
    assert(f1.data != f0.data && f0.data[0] == f0_byte && f1.data[0] != f0_byte);
    assert(xiaotai_hal_video_decoder_release(dec_pp, &f0) == XIAOTAI_OK);
    assert(xiaotai_hal_video_decoder_release(dec_pp, &f1) == XIAOTAI_OK);
    assert(xiaotai_hal_video_decoder_close(dec_pp) == XIAOTAI_OK);
    assert(atomic_load(&s_alloc_live) == 0);

    /* 11. Teardown persistent engine for strict LSan zero-leak check. */
    xt_video_decoder_test_reset();
    assert(atomic_load(&s_engine_del_calls) == 1);
    assert(atomic_load(&s_alloc_live) == 0);

    puts("port_video_decoder_jpeg_idf: ok");
    return 0;
}
