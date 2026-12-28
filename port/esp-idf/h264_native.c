// SPDX-License-Identifier: MIT
#include "h264_device.h"
#include "esp_h264_enc_single_hw.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

static xiaotai_err_t result(esp_h264_err_t err)
{
    switch (err) {
    case ESP_H264_ERR_OK: return XIAOTAI_OK;
    case ESP_H264_ERR_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_H264_ERR_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_H264_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case ESP_H264_ERR_OVERFLOW: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_H264_ERR_UNSUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    case ESP_H264_ERR_FAIL: return XIAOTAI_FAIL;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t prepare(h264_device_t *d, const xiaotai_stream_config_t *c,
                              const xiaotai_codec_h264_config_t *a)
{
    esp_h264_enc_cfg_hw_t cfg = {
        .pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY, .gop = a->key_interval, .fps = a->fps,
        .res = {.width = c->width, .height = c->height},
        .rc = {.bitrate = a->bitrate_bps, .qp_min = a->min_qp, .qp_max = a->max_qp},
    };
    esp_h264_enc_handle_t encoder = NULL;
    esp_h264_enc_param_hw_handle_t control = NULL;
    const char *step = "esp_h264_enc_hw_new";
    esp_h264_err_t raw = esp_h264_enc_hw_new(&cfg, &encoder);
    d->encoder = encoder;
    if (raw == ESP_H264_ERR_OK && encoder) {
        step = "esp_h264_enc_hw_get_param_hd";
        raw = esp_h264_enc_hw_get_param_hd(encoder, &control);
        d->control = control;
        if (raw == ESP_H264_ERR_OK && control) {
            step = "esp_h264_enc_open";
            raw = esp_h264_enc_open(encoder);
            if (raw == ESP_H264_ERR_OK) return XIAOTAI_OK;
        }
    }
    xiaotai_mem_stats_t stats = {0};
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &stats);
    XIAOTAI_LOGE("h264", "%s failed: res=%ux%u bitrate_bps=%lu fps=%u err=%d internal_largest_free=%lu",
                 step, (unsigned)c->width, (unsigned)c->height, (unsigned long)a->bitrate_bps,
                 (unsigned)a->fps, (int)raw, (unsigned long)stats.largest_block);
    return raw == ESP_H264_ERR_OK ? XIAOTAI_FAIL : result(raw);
}

static xiaotai_err_t encode(h264_device_t *d, const uint8_t *input, const xiaotai_buffer_t *b,
                             bool idr, uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    esp_h264_enc_param_hw_handle_t control = d->control;
    if (idr) {
        xiaotai_err_t err = result(esp_h264_enc_force_idr(&control->base));
        if (err) return err;
    }
    esp_h264_enc_in_frame_t in = {.raw_data = {.buffer = (uint8_t *)input, .len = b->bytes},
                                    .pts = (uint32_t)(b->timestamp_us / 1000)};
    esp_h264_enc_out_frame_t out = {.raw_data = {.buffer = output, .len = capacity}};
    xiaotai_err_t err = result(esp_h264_enc_process(d->encoder, &in, &out));
    if (!err) *produced = out.length;
    return err;
}

static xiaotai_err_t stop(h264_device_t *d) { return result(esp_h264_enc_close(d->encoder)); }
static xiaotai_err_t release(h264_device_t *d) { return result(esp_h264_enc_del(d->encoder)); }

const h264_device_ops_t idf_h264_device = {prepare, encode, stop, release};
