// SPDX-License-Identifier: MIT
/* The ESP32-P4 hardware H.264 encoder (xiaotai/drivers/h264_encoder.h) through
 * Espressif's esp_h264 (single-stream hardware encoder). Frames are the camera
 * part's YUV420 row pairs (esp_h264's O_UYY_E_VYY); reference pictures live in
 * external RAM, as the library places them. */
#include "../src/encoder_internal.h"

#include <string.h>
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#ifdef XIAOTAI_CAMERA_H264_HW
#include "../src/camera_cache.h"
#include "esp_h264_enc_single_hw.h"

#define H264_LOG_TAG "h264_hw"

enum {
    MB_SIZE = 16, MIN_DIMENSION = 80, MAX_WIDTH = 1920, MAX_HEIGHT = 2032,
    INPUT_ALIGNMENT = 16, OUTPUT_ALIGNMENT = 128,
};

struct xiaotai_h264_encoder {
    esp_h264_enc_handle_t handle;
    esp_h264_enc_param_hw_handle_t param;
    xiaotai_h264_config_t config;
    const xiaotai_cache_ops_t *cache;
    uint8_t *output;
    bool opened;
    xiaotai_h264_stats_t stats;
};

static xiaotai_err_t result(esp_h264_err_t err)
{
    switch (err) {
    case ESP_H264_ERR_OK: return XIAOTAI_OK;
    case ESP_H264_ERR_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_H264_ERR_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_H264_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case ESP_H264_ERR_OVERFLOW: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_H264_ERR_UNSUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

static size_t rounded(size_t bytes, size_t alignment)
{
    return (bytes + alignment - 1U) & ~(alignment - 1U);
}

static bool geometry(const xiaotai_h264_config_t *c)
{
    return c->width >= MIN_DIMENSION && c->width <= MAX_WIDTH && c->width % MB_SIZE == 0U &&
           c->height >= MIN_DIMENSION && c->height <= MAX_HEIGHT && !(c->height & 1U) &&
           c->rows == rounded(c->height, MB_SIZE);
}

static bool rates(const xiaotai_h264_config_t *c)
{
    return c->fps && c->key_interval && c->bitrate_bps && c->min_qp <= c->max_qp &&
           c->max_qp <= XIAOTAI_H264_QP_MAX;
}

static xiaotai_err_t encoder_cache(const xiaotai_cache_ops_t **ops)
{
    const xiaotai_chip_cap_t *cap;
    const xiaotai_err_t err = camera_cache(XIAOTAI_CACHE_PARTIAL_CLEAN, &cap);
    if (err != XIAOTAI_OK) return err;
    if (cap->limit > OUTPUT_ALIGNMENT) return XIAOTAI_ERR_NOT_SUPPORTED;
    *ops = cap->ops;
    return XIAOTAI_OK;
}

bool xiaotai_h264_available(void)
{
    const xiaotai_cache_ops_t *ops;
    return encoder_cache(&ops) == XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *encoder)
{
    if (!encoder) return XIAOTAI_OK;
    xiaotai_err_t err = XIAOTAI_OK;
    if (encoder->opened) err = result(esp_h264_enc_close(encoder->handle));
    if (encoder->handle) {
        const xiaotai_err_t deleted = result(esp_h264_enc_del(encoder->handle));
        if (err == XIAOTAI_OK) err = deleted;
    }
    xiaotai_mem_free(encoder->output);
    xiaotai_mem_free(encoder);
    return err;
}

static void log_open_failure(const char *step, const xiaotai_h264_config_t *c, esp_h264_err_t raw_err)
{
    xiaotai_mem_stats_t internal = {0};
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    XIAOTAI_LOGE(H264_LOG_TAG,
                 "%s failed: res=%ux%u bitrate_bps=%lu fps=%u err=%d internal_largest_free=%lu",
                 step, (unsigned)c->width, (unsigned)c->height, (unsigned long)c->bitrate_bps,
                 (unsigned)c->fps, (int)raw_err, (unsigned long)internal.largest_block);
}

xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *config, xiaotai_h264_encoder_t **encoder)
{
    if (!encoder) return XIAOTAI_ERR_INVALID_ARG;
    *encoder = NULL;
    if (!config) return XIAOTAI_ERR_INVALID_ARG;
    /* The library's stream carries no colour description, so it cannot say "full range". */
    if (!geometry(config) || config->full_range) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_cache_ops_t *cache;
    const xiaotai_err_t cache_err = encoder_cache(&cache);
    if (cache_err != XIAOTAI_OK) return cache_err;
    if (!rates(config)) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_h264_config_t c = *config;
    if (!c.output_capacity) c.output_capacity = rounded((size_t)c.width * c.rows / 4U, OUTPUT_ALIGNMENT);
    if (c.output_capacity % OUTPUT_ALIGNMENT || c.output_capacity > UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;

    xiaotai_h264_encoder_t *enc = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*enc));
    if (!enc) return XIAOTAI_ERR_NO_MEM;
    enc->cache = cache;
    enc->output = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, OUTPUT_ALIGNMENT, c.output_capacity);
    if (!enc->output) {
        xiaotai_h264_close(enc);
        return XIAOTAI_ERR_NO_MEM;
    }
    esp_h264_enc_cfg_hw_t cfg = {
        .pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY, .gop = c.key_interval, .fps = c.fps,
        .res = {.width = c.width, .height = c.height},
        .rc = {.bitrate = c.bitrate_bps, .qp_min = c.min_qp, .qp_max = c.max_qp},
    };
    const esp_h264_err_t new_err = esp_h264_enc_hw_new(&cfg, &enc->handle);
    xiaotai_err_t err = result(new_err);
    if (new_err != ESP_H264_ERR_OK) {
        log_open_failure("esp_h264_enc_hw_new", &c, new_err);
    } else if (!enc->handle) {
        log_open_failure("esp_h264_enc_hw_new", &c, new_err);
        err = XIAOTAI_FAIL;
    }
    if (err == XIAOTAI_OK) {
        const esp_h264_err_t param_err = esp_h264_enc_hw_get_param_hd(enc->handle, &enc->param);
        err = result(param_err);
        if (param_err != ESP_H264_ERR_OK) {
            log_open_failure("esp_h264_enc_hw_get_param_hd", &c, param_err);
        } else if (!enc->param) {
            log_open_failure("esp_h264_enc_hw_get_param_hd", &c, param_err);
            err = XIAOTAI_FAIL;
        }
    }
    if (err == XIAOTAI_OK) {
        const esp_h264_err_t open_err = esp_h264_enc_open(enc->handle);
        err = result(open_err);
        if (open_err != ESP_H264_ERR_OK) {
            log_open_failure("esp_h264_enc_open", &c, open_err);
        }
    }
    if (err != XIAOTAI_OK) {
        if (xiaotai_h264_finish(enc) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
        return err;
    }
    enc->opened = true;
    enc->config = c;
    *encoder = enc;
    return XIAOTAI_OK;
}

static xiaotai_err_t encode(xiaotai_h264_encoder_t *enc, const xiaotai_camera_frame_t *frame, bool force_key,
                            xiaotai_h264_packet_t *packet)
{
    const xiaotai_h264_config_t *c = &enc->config;
    const size_t bytes = (size_t)c->width * c->rows * 3U / 2U;
    if (!frame->data || frame->format != XIAOTAI_CAMERA_YUV420_PAIRED || frame->width != c->width ||
        frame->height != c->height || frame->rows != c->rows || frame->size < bytes ||
        (uintptr_t)frame->data % INPUT_ALIGNMENT)
        return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t err = enc->cache->clean(frame->data, (uint32_t)bytes);
    if (err != XIAOTAI_OK) return err;
    if (force_key) {
        err = result(esp_h264_enc_force_idr(&enc->param->base));
        if (err != XIAOTAI_OK) return err;
    }
    const uint32_t stamp = frame->captured_us > 0 ? (uint32_t)(frame->captured_us / 1000) : 0U;
    esp_h264_enc_in_frame_t input = {.raw_data = {.buffer = (uint8_t *)frame->data, .len = (uint32_t)bytes},
                                     .pts = stamp};
    esp_h264_enc_out_frame_t output = {.raw_data = {.buffer = enc->output, .len = (uint32_t)c->output_capacity}};
    const int64_t began = xiaotai_time_us();
    err = result(esp_h264_enc_process(enc->handle, &input, &output));
    const uint32_t spent = (uint32_t)(xiaotai_time_us() - began);
    if (err != XIAOTAI_OK) return err;
    if (!output.length || output.length > c->output_capacity) return XIAOTAI_ERR_INVALID_SIZE;
    /* Capacity is a multiple of OUTPUT_ALIGNMENT, so rounding stays in bounds. */
    err = enc->cache->invalidate(enc->output, (uint32_t)rounded(output.length, OUTPUT_ALIGNMENT));
    if (err != XIAOTAI_OK) return err;
    xiaotai_h264_nals_t nals;
    xiaotai_h264_scan(enc->output, output.length, &nals);
    const bool key = nals.idr && nals.sps && nals.pps;
    if (!nals.valid || (nals.idr && !key) || (force_key && !key)) return XIAOTAI_FAIL;
    *packet = (xiaotai_h264_packet_t){.data = enc->output, .size = output.length, .key = key, .encode_us = spent,
                                      .nals = nals};
    ++enc->stats.frames;
    enc->stats.keys += key;
    enc->stats.raw_bytes += bytes;
    enc->stats.coded_bytes += output.length;
    enc->stats.encode_us += spent;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *encoder, const xiaotai_camera_frame_t *frame,
                                  bool force_key, xiaotai_h264_packet_t *packet)
{
    if (!packet) return XIAOTAI_ERR_INVALID_ARG;
    *packet = (xiaotai_h264_packet_t){0};
    if (!encoder || !frame) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = encode(encoder, frame, force_key, packet);
    if (err != XIAOTAI_OK) {
        *packet = (xiaotai_h264_packet_t){0};
        ++encoder->stats.errors;
    }
    return err;
}

void xiaotai_h264_stats(const xiaotai_h264_encoder_t *encoder, xiaotai_h264_stats_t *stats)
{
    if (!stats) return;
    *stats = encoder ? encoder->stats : (xiaotai_h264_stats_t){0};
}

#else /* no hardware encoder on this chip */

bool xiaotai_h264_available(void)
{
    return false;
}

xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *config, xiaotai_h264_encoder_t **encoder)
{
    (void)config;
    if (encoder) *encoder = NULL;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *encoder, const xiaotai_camera_frame_t *frame,
                                  bool force_key, xiaotai_h264_packet_t *packet)
{
    (void)encoder;
    (void)frame;
    (void)force_key;
    if (packet) memset(packet, 0, sizeof *packet);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_h264_stats(const xiaotai_h264_encoder_t *encoder, xiaotai_h264_stats_t *stats)
{
    (void)encoder;
    if (stats) memset(stats, 0, sizeof *stats);
}

xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *encoder)
{
    (void)encoder;
    return XIAOTAI_OK;
}

#endif

void xiaotai_h264_close(xiaotai_h264_encoder_t *encoder)
{
    (void)xiaotai_h264_finish(encoder);
}
