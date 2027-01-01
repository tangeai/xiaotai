// SPDX-License-Identifier: MIT
#pragma once
/* A JPEG encoder for camera frames (MJPEG video): one packed YUV422 frame
 * (XIAOTAI_CAMERA_YUV422) in, one baseline JPEG out, 4:2:0. In software on
 * the ESP32-S3 (Espressif's esp_new_jpeg); elsewhere xiaotai_jpeg_available()
 * is false and open() reports XIAOTAI_ERR_NOT_SUPPORTED. The encoder keeps
 * its output buffer in external RAM; a packet stays valid until the next
 * encode or close. Plain C, no platform types. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_camera_frame;

typedef struct xiaotai_jpeg_encoder xiaotai_jpeg_encoder_t;

typedef struct {
    uint16_t width, height;
    uint8_t quality;              /* 1..100 */
} xiaotai_jpeg_config_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    uint32_t encode_us;
} xiaotai_jpeg_packet_t;

bool xiaotai_jpeg_available(void);
xiaotai_err_t xiaotai_jpeg_open(const xiaotai_jpeg_config_t *config, xiaotai_jpeg_encoder_t **out);
/* The frame must have the configured size and the YUV422 format. */
xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *encoder, const struct xiaotai_camera_frame *frame,
                                  xiaotai_jpeg_packet_t *packet);
void xiaotai_jpeg_close(xiaotai_jpeg_encoder_t *encoder);

#ifdef __cplusplus
}
#endif
