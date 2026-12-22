// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/jpeg_encoder.h in software through Espressif's
 * esp_new_jpeg (ESP32-S3: SIMD). Input YCbYCr (packed YUYV), output 4:2:0.
 * The library wants 16-byte aligned input; a frame that is not is copied into
 * an aligned staging buffer first (taken on first need, external RAM). */
#include "../src/encoder_internal.h"
#include <limits.h>

#include <string.h>

#include "sdkconfig.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_jpeg_common.h"
#include "esp_jpeg_enc.h"

#define ALIGN 16U

struct xiaotai_jpeg_encoder {
    jpeg_enc_handle_t handle;
    xiaotai_jpeg_config_t config;
    uint8_t *out, *staging;
    size_t out_capacity, in_size;
};

static xiaotai_err_t from_jpeg(jpeg_error_t err)
{
    switch (err) {
    case JPEG_ERR_OK: return XIAOTAI_OK;
    case JPEG_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case JPEG_ERR_INVALID_PARAM: return XIAOTAI_ERR_INVALID_ARG;
    case JPEG_ERR_UNSUPPORT_FMT:
    case JPEG_ERR_UNSUPPORT_STD: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

bool xiaotai_jpeg_available(void) { return xiaotai_mem_has_external(); }

static xiaotai_err_t open_device(const xiaotai_jpeg_config_t *config, size_t capacity, bool reserve,
                                 xiaotai_jpeg_encoder_t **out)
{
    if (!config || !out || !config->width || !config->height || !config->quality || config->quality > 100U ||
        config->width % 2U || (uint32_t)config->width * config->height > INT_MAX / 2U || capacity > INT_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    xiaotai_jpeg_encoder_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    e->config = *config;
    e->in_size = (size_t)config->width * config->height * 2U;
    /* Half the raw frame holds any sensible quality of a camera picture. */
    e->out_capacity = capacity ? capacity : e->in_size / 2U;
    if (reserve) e->staging = jpeg_calloc_align(e->in_size, ALIGN);
    e->out = jpeg_calloc_align(e->out_capacity, ALIGN);
    jpeg_enc_config_t native = DEFAULT_JPEG_ENC_CONFIG();
    native.width = config->width;
    native.height = config->height;
    native.src_type = JPEG_PIXEL_FORMAT_YCbYCr;
    native.subsampling = JPEG_SUBSAMPLE_420;
    native.quality = config->quality;
    native.rotate = JPEG_ROTATE_0D;
    native.task_enable = false;
    xiaotai_err_t err = e->out && (!reserve || e->staging)
                            ? from_jpeg(jpeg_enc_open(&native, &e->handle)) : XIAOTAI_ERR_NO_MEM;
    if (err == XIAOTAI_OK && !e->handle) err = XIAOTAI_FAIL;
    if (err != XIAOTAI_OK) {
        if (xiaotai_jpeg_finish(e) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
        return err;
    }
    *out = e;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *e, const xiaotai_camera_frame_t *frame,
                                  xiaotai_jpeg_packet_t *packet)
{
    if (!e || !frame || !packet || !frame->data) return XIAOTAI_ERR_INVALID_ARG;
    *packet = (xiaotai_jpeg_packet_t){0};
    if (frame->format != XIAOTAI_CAMERA_YUV422 || frame->width != e->config.width ||
        frame->height != e->config.height || frame->size < e->in_size)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint8_t *in = frame->data;
    if ((uintptr_t)in % ALIGN) {
        if (!e->staging) e->staging = jpeg_calloc_align(e->in_size, ALIGN);
        if (!e->staging) return XIAOTAI_ERR_NO_MEM;
        memcpy(e->staging, in, e->in_size);
        in = e->staging;
    }
    int size = 0;
    const int64_t began = xiaotai_time_us();
    const xiaotai_err_t err = from_jpeg(jpeg_enc_process(e->handle, in, (int)e->in_size, e->out,
                                                         (int)e->out_capacity, &size));
    if (err != XIAOTAI_OK) return err;
    if (size <= 0 || (size_t)size > e->out_capacity) return XIAOTAI_FAIL;
    *packet = (xiaotai_jpeg_packet_t){.data = e->out, .size = (size_t)size,
                                      .encode_us = (uint32_t)(xiaotai_time_us() - began)};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *e)
{
    if (!e) return XIAOTAI_OK;
    xiaotai_err_t err = e->handle ? from_jpeg(jpeg_enc_close(e->handle)) : XIAOTAI_OK;
    if (e->out) jpeg_free_align(e->out);
    if (e->staging) jpeg_free_align(e->staging);
    xiaotai_mem_free(e);
    return err;
}

#else /* no JPEG encoder for this chip */

bool xiaotai_jpeg_available(void) { return false; }

static xiaotai_err_t open_device(const xiaotai_jpeg_config_t *config, size_t capacity, bool reserve,
                                 xiaotai_jpeg_encoder_t **out)
{
    (void)capacity;
    (void)reserve;
    (void)config;
    if (out) *out = NULL;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *encoder, const xiaotai_camera_frame_t *frame,
                                  xiaotai_jpeg_packet_t *packet)
{
    (void)encoder;
    (void)frame;
    if (packet) *packet = (xiaotai_jpeg_packet_t){0};
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *encoder) { (void)encoder; return XIAOTAI_OK; }

#endif

xiaotai_err_t xiaotai_jpeg_open_reserved(const xiaotai_jpeg_config_t *config, size_t capacity,
                                         xiaotai_jpeg_encoder_t **out)
{
    return open_device(config, capacity, true, out);
}

xiaotai_err_t xiaotai_jpeg_open(const xiaotai_jpeg_config_t *config, xiaotai_jpeg_encoder_t **out)
{
    return open_device(config, 0, false, out);
}

void xiaotai_jpeg_close(xiaotai_jpeg_encoder_t *encoder)
{
    (void)xiaotai_jpeg_finish(encoder);
}
