// SPDX-License-Identifier: MIT
/* Host regression tests for hal/drivers/camera/esp-idf/h264_hw.c:
 * verifies 320x240, 640x480 and 1280x960 (16-aligned O_UYY_E_VYY) open/encode
 * paths plus XIAOTAI_LOGE failure diagnostics (step name, resolution,
 * bitrate_bps, fps, raw esp_h264_err_t, internal largest free block) and
 * leak-free cleanup on esp_h264_enc_hw_new / get_param_hd / open failures. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "encoder_internal.h"
#include "cache_mock.h"
#include "esp_h264_enc_single_hw.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

static int s_handle_token;
static esp_h264_enc_param_hw_t s_param_token;

static struct {
    bool has_external;
    size_t internal_largest_free;

    int internal_live;
    int bulk_live;
    size_t last_bulk_alignment;
    size_t last_bulk_size;

    esp_h264_enc_cfg_hw_t last_cfg;
    esp_h264_err_t new_err;
    bool new_return_null;
    esp_h264_err_t param_err;
    bool param_return_null;
    esp_h264_err_t open_err;

    int handles_live;
    int opened_live;
    unsigned new_calls;
    unsigned param_calls;
    unsigned open_calls;
    unsigned close_calls;
    unsigned del_calls;
    unsigned force_idr_calls;
    unsigned process_calls;
    uint32_t last_in_len;
    uint32_t last_out_cap;
    bool next_idr;
} s;

typedef struct {
    void *ptr;
    xiaotai_mem_kind_t kind;
} mem_rec_t;

static mem_rec_t s_recs[32];
static size_t s_rec_count;

/* ----------------------------------------------------- mock port & IDF */

bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    (void)level;
    (void)tag;
    return true;
}

int64_t xiaotai_time_us(void)
{
    static int64_t t = 1000;
    t += 500;
    return t;
}

bool xiaotai_mem_has_external(void)
{
    return s.has_external;
}

void xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    assert(stats != NULL);
    memset(stats, 0, sizeof(*stats));
    if (kind == XIAOTAI_MEM_INTERNAL) {
        stats->largest_block = s.internal_largest_free;
        stats->free = s.internal_largest_free;
        stats->total = 512U * 1024U;
    }
}

size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    (void)caps;
    return s.internal_largest_free;
}

static void record_mem(void *ptr, xiaotai_mem_kind_t kind)
{
    assert(s_rec_count < sizeof(s_recs) / sizeof(s_recs[0]));
    s_recs[s_rec_count++] = (mem_rec_t){.ptr = ptr, .kind = kind};
    if (kind == XIAOTAI_MEM_INTERNAL) ++s.internal_live;
    else if (kind == XIAOTAI_MEM_BULK) ++s.bulk_live;
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    void *p = calloc(count, size);
    assert(p != NULL);
    record_mem(p, kind);
    return p;
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    void *p = NULL;
    assert(posix_memalign(&p, alignment < sizeof(void *) ? sizeof(void *) : alignment, size ? size : 1) == 0);
    memset(p, 0, size);
    if (kind == XIAOTAI_MEM_BULK) {
        s.last_bulk_alignment = alignment;
        s.last_bulk_size = size;
    }
    record_mem(p, kind);
    return p;
}

void xiaotai_mem_free(void *ptr)
{
    if (!ptr) return;
    bool found = false;
    for (size_t i = 0; i < s_rec_count; ++i) {
        if (s_recs[i].ptr == ptr) {
            if (s_recs[i].kind == XIAOTAI_MEM_INTERNAL) --s.internal_live;
            else if (s_recs[i].kind == XIAOTAI_MEM_BULK) --s.bulk_live;
            s_recs[i] = s_recs[--s_rec_count];
            found = true;
            break;
        }
    }
    assert(found);
    free(ptr);
}

esp_h264_err_t esp_h264_enc_hw_new(const esp_h264_enc_cfg_hw_t *cfg, esp_h264_enc_handle_t *out_enc)
{
    assert(cfg && out_enc);
    ++s.new_calls;
    s.last_cfg = *cfg;
    if (s.new_err != ESP_H264_ERR_OK) return s.new_err;
    if (s.new_return_null) {
        *out_enc = NULL;
        return ESP_H264_ERR_OK;
    }
    ++s.handles_live;
    *out_enc = (esp_h264_enc_handle_t)&s_handle_token;
    return ESP_H264_ERR_OK;
}

esp_h264_err_t esp_h264_enc_hw_get_param_hd(esp_h264_enc_handle_t enc, esp_h264_enc_param_hw_handle_t *out_param)
{
    assert(enc == (esp_h264_enc_handle_t)&s_handle_token && out_param);
    ++s.param_calls;
    if (s.param_err != ESP_H264_ERR_OK) return s.param_err;
    *out_param = s.param_return_null ? NULL : &s_param_token;
    return ESP_H264_ERR_OK;
}

esp_h264_err_t esp_h264_enc_open(esp_h264_enc_handle_t enc)
{
    assert(enc == (esp_h264_enc_handle_t)&s_handle_token);
    ++s.open_calls;
    if (s.open_err != ESP_H264_ERR_OK) return s.open_err;
    ++s.opened_live;
    return ESP_H264_ERR_OK;
}

esp_h264_err_t esp_h264_enc_close(esp_h264_enc_handle_t enc)
{
    assert(enc == (esp_h264_enc_handle_t)&s_handle_token && s.opened_live > 0);
    ++s.close_calls;
    --s.opened_live;
    return ESP_H264_ERR_OK;
}

esp_h264_err_t esp_h264_enc_del(esp_h264_enc_handle_t enc)
{
    assert(enc == (esp_h264_enc_handle_t)&s_handle_token && s.handles_live > 0);
    ++s.del_calls;
    --s.handles_live;
    return ESP_H264_ERR_OK;
}

esp_h264_err_t esp_h264_enc_force_idr(esp_h264_enc_param_t *param)
{
    assert(param == &s_param_token.base);
    ++s.force_idr_calls;
    s.next_idr = true;
    return ESP_H264_ERR_OK;
}

esp_h264_err_t esp_h264_enc_process(esp_h264_enc_handle_t enc, esp_h264_enc_in_frame_t *in_frame,
                                    esp_h264_enc_out_frame_t *out_frame)
{
    assert(enc == (esp_h264_enc_handle_t)&s_handle_token && in_frame && out_frame);
    ++s.process_calls;
    s.last_in_len = in_frame->raw_data.len;
    s.last_out_cap = out_frame->raw_data.len;

    static const uint8_t key_au[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E, /* SPS (type 7) */
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80, /* PPS (type 8) */
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21, /* IDR (type 5) */
    };
    static const uint8_t p_au[] = {
        0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x24, 0x6C, /* non-IDR slice (type 1) */
    };
    const uint8_t *src = s.next_idr ? key_au : p_au;
    const size_t len = s.next_idr ? sizeof(key_au) : sizeof(p_au);
    s.next_idr = false;
    assert(out_frame->raw_data.len >= len);
    memcpy(out_frame->raw_data.buffer, src, len);
    out_frame->length = (uint32_t)len;
    return ESP_H264_ERR_OK;
}

/* ----------------------------------------------------- stderr log capture */

typedef struct {
    int saved_fd;
    int pipe_rd;
} stderr_capture_t;

static stderr_capture_t capture_begin(void)
{
    int fds[2] = {-1, -1};
    assert(pipe(fds) == 0);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    assert(saved >= 0);
    assert(dup2(fds[1], STDERR_FILENO) >= 0);
    close(fds[1]);
    return (stderr_capture_t){.saved_fd = saved, .pipe_rd = fds[0]};
}

static size_t capture_end(stderr_capture_t cap, char *buf, size_t size)
{
    fflush(stderr);
    assert(dup2(cap.saved_fd, STDERR_FILENO) >= 0);
    close(cap.saved_fd);
    size_t total = 0;
    while (total + 1 < size) {
        ssize_t n = read(cap.pipe_rd, buf + total, size - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(cap.pipe_rd);
    buf[total] = '\0';
    return total;
}

static void test_multi_resolution_open_and_encode(void)
{
    static const struct {
        uint16_t width;
        uint16_t height;
        uint8_t fps;
        uint32_t bitrate_bps;
        size_t expected_out_cap;
    } cases[] = {
        {320U, 240U, 15U, 400000U, 19200U},
        {640U, 480U, 15U, 1200000U, 76800U},
        {1280U, 960U, 15U, 2500000U, 307200U},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memset(&s, 0, sizeof(s));
        s.has_external = true;
        s.internal_largest_free = 131072U;

        const xiaotai_h264_config_t cfg = {
            .width = cases[i].width,
            .height = cases[i].height,
            .rows = cases[i].height,
            .fps = cases[i].fps,
            .key_interval = 30U,
            .bitrate_bps = cases[i].bitrate_bps,
            .min_qp = 18U,
            .max_qp = 40U,
        };
        xiaotai_h264_encoder_t *enc = NULL;
        discovery.minor = 6;
        assert(!xiaotai_h264_available());
        discovery.minor = 7;
        cache.features = XIAOTAI_CACHE_BULK;
        assert(!xiaotai_h264_available());
        cache.features |= XIAOTAI_CACHE_PARTIAL_CLEAN;
        cache.limit = 48;
        assert(!xiaotai_h264_available());
        cache.limit = 256;
        assert(!xiaotai_h264_available());
        cache.limit = 64;
        cache.struct_size--;
        assert(xiaotai_h264_open(&cfg, &enc) == XIAOTAI_ERR_INVALID_SIZE && !enc);
        cache.struct_size++;
        cache.ops_size--;
        assert(xiaotai_h264_open(&cfg, &enc) == XIAOTAI_ERR_INVALID_SIZE && !enc);
        cache.ops_size++;
        assert(xiaotai_h264_open(&cfg, &enc) == XIAOTAI_OK && enc != NULL);
        assert(s.last_cfg.pic_type == ESP_H264_RAW_FMT_O_UYY_E_VYY);
        assert(s.last_cfg.res.width == cases[i].width && s.last_cfg.res.height == cases[i].height);
        assert(s.last_cfg.fps == cases[i].fps && s.last_cfg.gop == 30U);
        assert(s.last_cfg.rc.bitrate == cases[i].bitrate_bps);
        assert(s.last_cfg.rc.qp_min == 18U && s.last_cfg.rc.qp_max == 40U);
        assert(s.last_bulk_alignment == 128U && s.last_bulk_size == cases[i].expected_out_cap);
        assert(s.handles_live == 1 && s.opened_live == 1 && s.internal_live == 1 && s.bulk_live == 1);

        const size_t raw_bytes = (size_t)cases[i].width * cases[i].height * 3U / 2U;
        uint8_t *raw = NULL;
        assert(posix_memalign((void **)&raw, 16U, raw_bytes) == 0);
        memset(raw, 0x55, raw_bytes);
        const xiaotai_camera_frame_t frame = {
            .data = raw,
            .size = raw_bytes,
            .width = cases[i].width,
            .height = cases[i].height,
            .rows = cases[i].height,
            .format = XIAOTAI_CAMERA_YUV420_PAIRED,
            .captured_us = 100000,
        };

        xiaotai_h264_packet_t pkt = {0};
        assert(xiaotai_h264_encode(enc, &frame, true, &pkt) == XIAOTAI_OK);
        assert(pkt.key && pkt.nals.valid && pkt.nals.sps == 1U && pkt.nals.pps == 1U && pkt.nals.idr == 1U);
        assert(s.last_in_len == (uint32_t)raw_bytes && s.last_out_cap == (uint32_t)cases[i].expected_out_cap);

        assert(xiaotai_h264_encode(enc, &frame, false, &pkt) == XIAOTAI_OK);
        assert(!pkt.key && pkt.nals.valid && pkt.nals.slices == 1U);

        xiaotai_h264_stats_t stats = {0};
        xiaotai_h264_stats(enc, &stats);
        assert(stats.frames == 2U && stats.keys == 1U && stats.errors == 0U && stats.raw_bytes == 2ULL * raw_bytes);

        assert(cleaned == raw && cleaned_bytes == raw_bytes);
        assert(invalidated == pkt.data && invalidated_bytes == 128);
        clean_result = XIAOTAI_FAIL;
        assert(xiaotai_h264_encode(enc, &frame, false, &pkt) == XIAOTAI_FAIL);
        assert(!pkt.data && s.process_calls == 2);
        clean_result = XIAOTAI_OK;
        invalidate_result = XIAOTAI_FAIL;
        assert(xiaotai_h264_encode(enc, &frame, false, &pkt) == XIAOTAI_FAIL);
        assert(!pkt.data && s.process_calls == 3);
        invalidate_result = XIAOTAI_OK;
        free(raw);
        assert(xiaotai_h264_finish(enc) == XIAOTAI_OK);
        assert(s.handles_live == 0 && s.opened_live == 0 && s.internal_live == 0 && s.bulk_live == 0);
    }
}

static void assert_open_failure_diag(const char *step, uint16_t width, uint16_t height, uint32_t bitrate_bps,
                                     uint8_t fps, esp_h264_err_t new_err, esp_h264_err_t param_err,
                                     esp_h264_err_t open_err, size_t largest_free, xiaotai_err_t expected_err,
                                     int expected_raw_err, unsigned expected_dels)
{
    memset(&s, 0, sizeof(s));
    s.has_external = true;
    s.internal_largest_free = largest_free;
    s.new_err = new_err;
    s.param_err = param_err;
    s.open_err = open_err;

    const xiaotai_h264_config_t cfg = {
        .width = width,
        .height = height,
        .rows = height,
        .fps = fps,
        .key_interval = 30U,
        .bitrate_bps = bitrate_bps,
        .min_qp = 18U,
        .max_qp = 40U,
    };
    xiaotai_h264_encoder_t *enc = (xiaotai_h264_encoder_t *)(void *)&s_handle_token;
    char log_buf[512] = {0};

    stderr_capture_t cap = capture_begin();
    const xiaotai_err_t rc = xiaotai_h264_open(&cfg, &enc);
    (void)capture_end(cap, log_buf, sizeof(log_buf));

    assert(rc == expected_err);
    assert(enc == NULL);
    assert(s.handles_live == 0 && s.opened_live == 0);
    assert(s.internal_live == 0 && s.bulk_live == 0);
    assert(s.del_calls == expected_dels);

    char res_str[32], br_str[32], fps_str[32], err_str[32], free_str[32];
    snprintf(res_str, sizeof(res_str), "%ux%u", (unsigned)width, (unsigned)height);
    snprintf(br_str, sizeof(br_str), "%lu", (unsigned long)bitrate_bps);
    snprintf(fps_str, sizeof(fps_str), "%u", (unsigned)fps);
    snprintf(err_str, sizeof(err_str), "%d", expected_raw_err);
    snprintf(free_str, sizeof(free_str), "%lu", (unsigned long)largest_free);

    assert(strstr(log_buf, step) != NULL);
    assert(strstr(log_buf, res_str) != NULL);
    assert(strstr(log_buf, br_str) != NULL);
    assert(strstr(log_buf, fps_str) != NULL);
    assert(strstr(log_buf, err_str) != NULL);
    assert(strstr(log_buf, free_str) != NULL);
}

static void test_open_failure_diagnostics(void)
{
    assert_open_failure_diag("esp_h264_enc_hw_new", 1280U, 960U, 2500000U, 15U,
                             ESP_H264_ERR_MEM, ESP_H264_ERR_OK, ESP_H264_ERR_OK,
                             45056U, XIAOTAI_ERR_NO_MEM, (int)ESP_H264_ERR_MEM, 0U);
    assert_open_failure_diag("esp_h264_enc_hw_get_param_hd", 640U, 480U, 800000U, 12U,
                             ESP_H264_ERR_OK, ESP_H264_ERR_ARG, ESP_H264_ERR_OK,
                             32768U, XIAOTAI_ERR_INVALID_ARG, (int)ESP_H264_ERR_ARG, 1U);
    assert_open_failure_diag("esp_h264_enc_open", 320U, 240U, 300000U, 10U,
                             ESP_H264_ERR_OK, ESP_H264_ERR_OK, ESP_H264_ERR_FAIL,
                             16384U, XIAOTAI_FAIL, (int)ESP_H264_ERR_FAIL, 1U);

    /* Null handle / null param defensive branches also log and clean up. */
    memset(&s, 0, sizeof(s));
    s.has_external = true;
    s.internal_largest_free = 24576U;
    s.new_return_null = true;
    const xiaotai_h264_config_t cfg = {
        .width = 320U, .height = 240U, .rows = 240U, .fps = 15U,
        .key_interval = 30U, .bitrate_bps = 400000U, .min_qp = 18U, .max_qp = 40U,
    };
    xiaotai_h264_encoder_t *enc = NULL;
    char log_buf[512] = {0};
    stderr_capture_t cap = capture_begin();
    assert(xiaotai_h264_open(&cfg, &enc) == XIAOTAI_FAIL && enc == NULL);
    (void)capture_end(cap, log_buf, sizeof(log_buf));
    assert(strstr(log_buf, "esp_h264_enc_hw_new") != NULL && strstr(log_buf, "24576") != NULL);
    assert(s.handles_live == 0 && s.internal_live == 0 && s.bulk_live == 0);
}

int main(void)
{
    test_multi_resolution_open_and_encode();
    test_open_failure_diagnostics();
    puts("hal_h264_hw_idf: ok");
    return 0;
}
