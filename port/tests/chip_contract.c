// SPDX-License-Identifier: MIT
#include "chip_suite.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/coprocessor.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/hash.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/ota.h"
#include "xiaotai/port/sleep.h"
#include "xiaotai/port/ble_provision.h"
#include "xiaotai/port/kws.h"
#include "xiaotai/port/audio_ready.h"
#include "xiaotai/port/touch.h"
#include "xiaotai/port/tensor.h"
#include <stddef.h>
#ifndef __cplusplus
#include <stdalign.h>
#endif

#ifdef __cplusplus
#define CHECK_LAYOUT static_assert
#define ALIGN alignof
#else
#define CHECK_LAYOUT _Static_assert
#define ALIGN _Alignof
#endif

#define TABLE(name, count) \
    CHECK_LAYOUT(sizeof(xiaotai_##name##_ops_t) == (count) * sizeof(void *), #name); \
    CHECK_LAYOUT(ALIGN(xiaotai_##name##_ops_t) == ALIGN(void *), #name)
CHECK_LAYOUT(XIAOTAI_STREAM_API_VERSION_MAJOR == 1U && XIAOTAI_STREAM_API_VERSION_MINOR >= 1U,
             "stream format registry v1.1");
CHECK_LAYOUT(XIAOTAI_FORMAT_S16LE == 1U && XIAOTAI_FORMAT_RGB565LE == 2U &&
             XIAOTAI_FORMAT_YUYV == 3U && XIAOTAI_FORMAT_JPEG == 4U &&
             XIAOTAI_FORMAT_H264 == 5U, "v1.0 format IDs");
CHECK_LAYOUT(XIAOTAI_FORMAT_NV12 == 6U && XIAOTAI_CAMERA_API_VERSION_MAJOR == 1U &&
             XIAOTAI_CAMERA_API_VERSION_MINOR >= 1U, "optional NV12 capture");
CHECK_LAYOUT(XIAOTAI_FORMAT_XRGB8888 == 7U && XIAOTAI_DISPLAY_API_VERSION_MAJOR == 1U &&
             XIAOTAI_DISPLAY_API_VERSION_MINOR >= 1U, "optional XRGB8888 display");
TABLE(coprocessor, 2);
CHECK_LAYOUT(offsetof(xiaotai_coprocessor_ops_t, wait_ready) == 0 &&
             offsetof(xiaotai_coprocessor_ops_t, identify) == sizeof(void *), "coprocessor v1 order");
CHECK_LAYOUT(ALIGN(xiaotai_coprocessor_identity_t) == ALIGN(void *) &&
             offsetof(xiaotai_coprocessor_identity_t, project) == 8 &&
             offsetof(xiaotai_coprocessor_identity_t, elf_sha256) == 8 + 4 * sizeof(void *),
             "coprocessor identity v1");
TABLE(cache, 2);
CHECK_LAYOUT(XIAOTAI_CHIP_API_VERSION_MINOR >= 7U && XIAOTAI_CHIP_CACHE == 9U &&
             XIAOTAI_CACHE_API_VERSION_MAJOR == 1U && XIAOTAI_CACHE_BULK == 1U &&
             XIAOTAI_CACHE_PARTIAL_CLEAN == 2U, "cache discovery v1");
CHECK_LAYOUT(offsetof(xiaotai_cache_ops_t, clean) == 0 &&
             offsetof(xiaotai_cache_ops_t, invalidate) == sizeof(void *), "cache v1 order");
TABLE(i2c, 3);
TABLE(i2c_shared, 8);
CHECK_LAYOUT(XIAOTAI_CHIP_I2C == 16U && XIAOTAI_I2C_API_VERSION_MINOR >= 1U &&
             XIAOTAI_I2C_SHARED == 1U, "I2C shared discovery");
CHECK_LAYOUT(sizeof(xiaotai_i2c_config_t) == 24 && ALIGN(xiaotai_i2c_config_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_i2c_config_t, struct_size) == 0 &&
             offsetof(xiaotai_i2c_config_t, controller) == 4 &&
             offsetof(xiaotai_i2c_config_t, sda) == 8 && offsetof(xiaotai_i2c_config_t, scl) == 12 &&
             offsetof(xiaotai_i2c_config_t, hz) == 16 && offsetof(xiaotai_i2c_config_t, pullup) == 20,
             "I2C route layout");
CHECK_LAYOUT(offsetof(xiaotai_i2c_shared_ops_t, base) == 0 &&
             offsetof(xiaotai_i2c_shared_ops_t, open_config) == sizeof(xiaotai_i2c_ops_t) &&
             offsetof(xiaotai_i2c_shared_ops_t, probe) == 4 * sizeof(void *) &&
             offsetof(xiaotai_i2c_shared_ops_t, open_device) == 5 * sizeof(void *) &&
             offsetof(xiaotai_i2c_shared_ops_t, release_cached) == 6 * sizeof(void *) &&
             offsetof(xiaotai_i2c_shared_ops_t, recover) == 7 * sizeof(void *), "I2C v1.1 order");
TABLE(spi, 3);
TABLE(spi_panel, 11);
CHECK_LAYOUT(XIAOTAI_CHIP_SPI == 17U && XIAOTAI_SPI_API_VERSION_MAJOR == 1U &&
             XIAOTAI_SPI_API_VERSION_MINOR >= 1U && XIAOTAI_SPI_PANEL == 1U, "SPI panel discovery");
CHECK_LAYOUT(XIAOTAI_SPI_PANEL_DCS == 0 && XIAOTAI_SPI_PANEL_ST7789 == 1 &&
             XIAOTAI_SPI_PANEL_ST7796 == 2 && XIAOTAI_SPI_PANEL_CO5300 == 3, "panel profiles");
CHECK_LAYOUT(XIAOTAI_SPI_PANEL_BGR == 1 && XIAOTAI_SPI_PANEL_INVERT == 2 &&
             XIAOTAI_SPI_PANEL_SWAP_XY == 4 && XIAOTAI_SPI_PANEL_MIRROR_X == 8 &&
             XIAOTAI_SPI_PANEL_MIRROR_Y == 16, "panel flags");
CHECK_LAYOUT(offsetof(xiaotai_spi_panel_ops_t, base) == 0 &&
             offsetof(xiaotai_spi_panel_ops_t, open_panel) == sizeof(xiaotai_spi_ops_t) &&
             offsetof(xiaotai_spi_panel_ops_t, close_panel) == 10 * sizeof(void *), "SPI v1 prefix");
CHECK_LAYOUT(sizeof(xiaotai_spi_panel_config_t) == 72 &&
             ALIGN(xiaotai_spi_panel_config_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_spi_panel_config_t, data) == 32 &&
             offsetof(xiaotai_spi_panel_config_t, max_bytes) == 68, "panel config v1");
CHECK_LAYOUT(sizeof(xiaotai_spi_panel_cmd_t) == 2 * sizeof(void *) &&
             ALIGN(xiaotai_spi_panel_cmd_t) == ALIGN(void *) &&
             offsetof(xiaotai_spi_panel_cmd_t, params) == sizeof(void *), "command stride");
CHECK_LAYOUT(sizeof(xiaotai_spi_panel_rect_t) == 16 &&
             ALIGN(xiaotai_spi_panel_rect_t) == ALIGN(uint32_t), "panel region");
TABLE(gpio, 8);
TABLE(kv_ro, 1);
CHECK_LAYOUT(XIAOTAI_CHIP_KV_RO == 7U && XIAOTAI_KV_RO_API_VERSION_MAJOR == 1U, "read-only KV");
TABLE(hash, 4);
CHECK_LAYOUT(XIAOTAI_CHIP_HASH == 8U && XIAOTAI_CHIP_API_VERSION_MINOR >= 5U &&
             XIAOTAI_HASH_API_VERSION_MAJOR == 1U && XIAOTAI_HASH_SHA256 == 1U &&
             XIAOTAI_SHA256_BYTES == 32U, "incremental SHA-256");
CHECK_LAYOUT(offsetof(xiaotai_hash_ops_t, begin) == 0 &&
             offsetof(xiaotai_hash_ops_t, update) == sizeof(void *) &&
             offsetof(xiaotai_hash_ops_t, finish) == 2 * sizeof(void *) &&
             offsetof(xiaotai_hash_ops_t, abort) == 3 * sizeof(void *), "hash v1 order");
CHECK_LAYOUT(XIAOTAI_GPIO_INPUT == 0U && XIAOTAI_GPIO_OUTPUT == 1U, "GPIO v1 directions");
CHECK_LAYOUT(XIAOTAI_GPIO_INPUT_NO_PULL == 2U && XIAOTAI_GPIO_INPUT_PULL_UP == 3U &&
             XIAOTAI_GPIO_INPUT_PULL_DOWN == 4U, "GPIO v1.1 directions");
TABLE(pwm, 3);
TABLE(pwm_config, 5);
CHECK_LAYOUT(XIAOTAI_PWM_API_VERSION_MAJOR == 1U && XIAOTAI_PWM_API_VERSION_MINOR >= 1U &&
             XIAOTAI_PWM_CONFIG == 1U && sizeof(xiaotai_pwm_config_t) == 20,
             "PWM configuration v1.1");
CHECK_LAYOUT(ALIGN(xiaotai_pwm_config_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_pwm_config_t, active_low) == 0 &&
             offsetof(xiaotai_pwm_config_t, explicit_route) == 4 &&
             offsetof(xiaotai_pwm_config_t, timer) == 8 &&
             offsetof(xiaotai_pwm_config_t, channel) == 12 &&
             offsetof(xiaotai_pwm_config_t, resolution_bits) == 16, "PWM configuration layout");
CHECK_LAYOUT(offsetof(xiaotai_pwm_config_ops_t, base) == 0 &&
             offsetof(xiaotai_pwm_config_ops_t, open_config) == sizeof(xiaotai_pwm_ops_t) &&
             offsetof(xiaotai_pwm_config_ops_t, close_at) == sizeof(xiaotai_pwm_ops_t) + sizeof(void *),
             "PWM v1.0 prefix");
TABLE(dsi, 3);
CHECK_LAYOUT(XIAOTAI_CHIP_DSI == 20U && XIAOTAI_DSI_API_VERSION_MAJOR == 1U, "DSI v1");
TABLE(stream, 7);
TABLE(pcm_control, 10);
TABLE(camera_control, 9);
TABLE(display_control, 8);
TABLE(touch, 1);
TABLE(tensor, 3);
CHECK_LAYOUT(XIAOTAI_CHIP_TENSOR == 39U && XIAOTAI_CHIP_API_VERSION_MINOR >= 6U &&
             XIAOTAI_TENSOR_API_VERSION_MAJOR == 1U && sizeof(xiaotai_tensor_desc_t) == 36 &&
             offsetof(xiaotai_tensor_desc_t, scale) == 32, "tensor v1");
CHECK_LAYOUT(offsetof(xiaotai_tensor_desc_t, scalar) == 0 &&
             offsetof(xiaotai_tensor_desc_t, shape) == 4 &&
             offsetof(xiaotai_tensor_desc_t, pitch) == 20 &&
             offsetof(xiaotai_tensor_desc_t, bytes) == 24 &&
             offsetof(xiaotai_tensor_desc_t, zero_point) == 28, "tensor element offsets");
CHECK_LAYOUT(offsetof(xiaotai_tensor_layout_t, struct_size) == 0 &&
             offsetof(xiaotai_tensor_layout_t, input) == 4 &&
             offsetof(xiaotai_tensor_layout_t, outputs) == 40 &&
             offsetof(xiaotai_tensor_layout_t, writable) == 40 + sizeof(void *) &&
             offsetof(xiaotai_tensor_layout_t, output_count) == 40 + 2 * sizeof(void *) &&
             offsetof(xiaotai_tensor_layout_t, work_used) == 44 + 2 * sizeof(void *) &&
             offsetof(xiaotai_tensor_layout_t, work_capacity) == 48 + 2 * sizeof(void *) &&
             offsetof(xiaotai_tensor_layout_t, reserved) == 52 + 2 * sizeof(void *) &&
             sizeof(xiaotai_tensor_layout_t) == 56 + 2 * sizeof(void *) &&
             sizeof(xiaotai_tensor_layout_t) == XIAOTAI_TENSOR_LAYOUT_V1_SIZE, "dense tensor layout v1");
CHECK_LAYOUT(offsetof(xiaotai_pcm_control_ops_t, stream) == 0 &&
             offsetof(xiaotai_camera_control_ops_t, stream) == 0 &&
             offsetof(xiaotai_display_control_ops_t, stream) == 0, "stream prefix");
CHECK_LAYOUT(XIAOTAI_CHIP_TOUCH == 38U && XIAOTAI_CHIP_API_VERSION_MINOR >= 4U &&
             XIAOTAI_TOUCH_API_VERSION_MAJOR == 1U && sizeof(xiaotai_touch_sample_t) == 20,
             "touch v1");
CHECK_LAYOUT(XIAOTAI_PCM_API_VERSION_MINOR >= 1U && sizeof(xiaotai_pcm_observation_t) == 16 &&
             XIAOTAI_CAMERA_API_VERSION_MINOR >= 2U && XIAOTAI_DISPLAY_API_VERSION_MINOR >= 2U,
             "optional stream controls");
TABLE(pcm, 7);
TABLE(camera, 7);
CHECK_LAYOUT(XIAOTAI_CAMERA_API_VERSION_MINOR >= 3U && XIAOTAI_CAMERA_CAPTURE == 1U &&
             XIAOTAI_CAMERA_KEYFRAME == 2U && XIAOTAI_CAMERA_ENC_1280X720 == 4U &&
             XIAOTAI_CAMERA_ENC_960X720 == 8U && XIAOTAI_CAMERA_ENC_720X960 == 16U,
             "optional encoded geometry without changing stream operations");
TABLE(camera_csi, 13);
CHECK_LAYOUT(XIAOTAI_CAMERA_API_VERSION_MINOR >= 4U && XIAOTAI_CAMERA_CSI_QUEUE == 32U &&
             offsetof(xiaotai_camera_csi_ops_t, base) == 0 &&
             offsetof(xiaotai_camera_csi_ops_t, prepare_csi) == sizeof(xiaotai_camera_control_ops_t) &&
             offsetof(xiaotai_camera_csi_ops_t, open_csi) == 10 * sizeof(void *) &&
             offsetof(xiaotai_camera_csi_ops_t, start_csi) == 11 * sizeof(void *) &&
             offsetof(xiaotai_camera_csi_ops_t, csi_info) == 12 * sizeof(void *),
             "camera 1.4 keeps all nine existing slots");
CHECK_LAYOUT(sizeof(xiaotai_camera_csi_options_t) == 24 &&
             ALIGN(xiaotai_camera_csi_options_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_camera_csi_options_t, struct_size) == 0 &&
             offsetof(xiaotai_camera_csi_options_t, fps) == 4 &&
             offsetof(xiaotai_camera_csi_options_t, buffers) == 8 &&
             offsetof(xiaotai_camera_csi_options_t, exposure_us) == 12 &&
             offsetof(xiaotai_camera_csi_options_t, flip) == 16 &&
             offsetof(xiaotai_camera_csi_options_t, mirror) == 20 &&
             XIAOTAI_CAMERA_KEEP == 0 && XIAOTAI_CAMERA_OFF == 1 && XIAOTAI_CAMERA_ON == 2 &&
             XIAOTAI_CAMERA_EXPOSURE_AUTO == UINT32_MAX, "CSI mode and sensor controls");
CHECK_LAYOUT(sizeof(xiaotai_camera_csi_info_t) == 20 &&
             ALIGN(xiaotai_camera_csi_info_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_camera_csi_info_t, struct_size) == 0 &&
             offsetof(xiaotai_camera_csi_info_t, sequence) == 4 &&
             offsetof(xiaotai_camera_csi_info_t, skipped) == 8 &&
             offsetof(xiaotai_camera_csi_info_t, errors) == 12 &&
             offsetof(xiaotai_camera_csi_info_t, buffers) == 16, "CSI loan metadata");
TABLE(camera_dvp, 14);
CHECK_LAYOUT(XIAOTAI_CAMERA_API_VERSION_MINOR >= 5U && XIAOTAI_CAMERA_DVP_CAPTURE == 64U &&
             offsetof(xiaotai_camera_dvp_ops_t, base) == 0 &&
             offsetof(xiaotai_camera_dvp_ops_t, open_dvp) == sizeof(xiaotai_camera_csi_ops_t),
             "DVP follows the entire camera 1.4 table");
CHECK_LAYOUT(sizeof(xiaotai_camera_dvp_options_t) == 24 &&
             ALIGN(xiaotai_camera_dvp_options_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_camera_dvp_options_t, struct_size) == 0 &&
             offsetof(xiaotai_camera_dvp_options_t, controller) == 4 &&
             offsetof(xiaotai_camera_dvp_options_t, xclk_hz) == 8 &&
             offsetof(xiaotai_camera_dvp_options_t, buffers) == 12 &&
             offsetof(xiaotai_camera_dvp_options_t, sensor_id) == 16 &&
             offsetof(xiaotai_camera_dvp_options_t, alternate_sensor_id) == 20, "DVP options");
TABLE(display, 7);
TABLE(codec, 7);
TABLE(codec_jpeg, 8);
TABLE(codec_aec, 9);
TABLE(codec_h264, 11);
CHECK_LAYOUT(XIAOTAI_CODEC_API_VERSION_MINOR == 5U, "current codec minor version");
CHECK_LAYOUT(XIAOTAI_CODEC_API_VERSION_MINOR >= 5U &&
             XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT == (1U << 10) &&
             XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT == (1U << 11),
             "codec 1.5 input lifetime guarantees");
CHECK_LAYOUT((XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT & XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT) == 0 &&
             ((XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT | XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT) &
              (XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_DECODE | XIAOTAI_CODEC_H264_ENCODE |
               XIAOTAI_CODEC_H264_DECODE | XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_DENOISE |
               XIAOTAI_CODEC_ROTATE90_COVER | XIAOTAI_CODEC_JPEG_QUALITY |
               XIAOTAI_CODEC_AEC_CONFIG | XIAOTAI_CODEC_H264_CONFIG)) == 0,
             "independent guarantees must not overlap modes or controls");
CHECK_LAYOUT(XIAOTAI_STREAM_API_VERSION_MINOR >= 2U && XIAOTAI_FORMAT_YUV420_PAIRED == 8U &&
             XIAOTAI_CODEC_API_VERSION_MINOR >= 4U && XIAOTAI_CODEC_H264_CONFIG == 512U &&
             XIAOTAI_CODEC_H264_ENCODE == 4U && offsetof(xiaotai_codec_h264_ops_t, base) == 0 &&
             offsetof(xiaotai_codec_h264_ops_t, open_h264) == sizeof(xiaotai_codec_aec_ops_t) &&
             offsetof(xiaotai_codec_h264_ops_t, submit_h264) == 10 * sizeof(void *),
             "codec 1.4 preserves the complete 1.3 prefix");
CHECK_LAYOUT(sizeof(xiaotai_codec_h264_config_t) == 32 &&
             ALIGN(xiaotai_codec_h264_config_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_codec_h264_config_t, struct_size) == 0 &&
             offsetof(xiaotai_codec_h264_config_t, rows) == 4 &&
             offsetof(xiaotai_codec_h264_config_t, fps) == 8 &&
             offsetof(xiaotai_codec_h264_config_t, key_interval) == 12 &&
             offsetof(xiaotai_codec_h264_config_t, bitrate_bps) == 16 &&
             offsetof(xiaotai_codec_h264_config_t, min_qp) == 20 &&
             offsetof(xiaotai_codec_h264_config_t, max_qp) == 24 &&
             offsetof(xiaotai_codec_h264_config_t, full_range) == 28, "H.264 options v1");
CHECK_LAYOUT(XIAOTAI_CODEC_API_VERSION_MINOR >= 3U && XIAOTAI_CODEC_AEC_CONFIG == 256U &&
             XIAOTAI_CODEC_AEC == 16U && offsetof(xiaotai_codec_aec_ops_t, base) == 0 &&
             offsetof(xiaotai_codec_aec_ops_t, open_aec) == sizeof(xiaotai_codec_jpeg_ops_t),
             "codec 1.3 preserves the complete JPEG prefix");
CHECK_LAYOUT(sizeof(xiaotai_codec_aec_config_t) == 16 &&
             ALIGN(xiaotai_codec_aec_config_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_codec_aec_config_t, struct_size) == 0 &&
             offsetof(xiaotai_codec_aec_config_t, filter_blocks) == 4 &&
             offsetof(xiaotai_codec_aec_config_t, high_performance) == 8 &&
             offsetof(xiaotai_codec_aec_config_t, suppression) == 12, "AEC options v1");
CHECK_LAYOUT(XIAOTAI_CHIP_CODEC == 35U && XIAOTAI_CODEC_API_VERSION_MINOR >= 2U &&
             XIAOTAI_CODEC_JPEG_QUALITY == 128U &&
             offsetof(xiaotai_codec_jpeg_ops_t, stream) == 0 &&
             offsetof(xiaotai_codec_jpeg_ops_t, open_jpeg) == sizeof(xiaotai_codec_ops_t),
             "codec 1.2 JPEG extension");
CHECK_LAYOUT(XIAOTAI_CODEC_API_VERSION_MAJOR == 1U && XIAOTAI_CODEC_API_VERSION_MINOR >= 1U &&
             XIAOTAI_CODEC_ROTATE90_COVER == 64U, "optional raw image transform");
CHECK_LAYOUT((XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_DECODE | XIAOTAI_CODEC_H264_ENCODE |
              XIAOTAI_CODEC_H264_DECODE | XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_DENOISE) == 63U,
             "preserve codec v1.0 modes");
CHECK_LAYOUT(sizeof(xiaotai_spi_segment_t) == 2 * sizeof(void *) + 8, "segment stride");
CHECK_LAYOUT(sizeof(xiaotai_gpio_provider_t) == 5 * sizeof(void *), "provider");
CHECK_LAYOUT(ALIGN(xiaotai_buffer_t) == ALIGN(uint64_t), "timestamp alignment");
CHECK_LAYOUT(sizeof(xiaotai_chip_cap_t) == 32 + sizeof(void *), "cap size");
TABLE(ota, 8);
TABLE(ota_slot, 9);
CHECK_LAYOUT(XIAOTAI_OTA_API_VERSION_MAJOR == 1U && XIAOTAI_OTA_API_VERSION_MINOR >= 1U &&
             XIAOTAI_OTA_ROLLBACK == 1U && XIAOTAI_OTA_SLOT_BYTES == 2U &&
             offsetof(xiaotai_ota_slot_ops_t, ota) == 0 &&
             offsetof(xiaotai_ota_slot_ops_t, slot_bytes) == sizeof(xiaotai_ota_ops_t),
             "OTA v1.1 optional capacity suffix");
TABLE(ota_observe, 10);
CHECK_LAYOUT(XIAOTAI_OTA_API_VERSION_MINOR >= 2U && XIAOTAI_OTA_OBSERVE == 4U &&
             offsetof(xiaotai_ota_observe_ops_t, slot) == 0 &&
             offsetof(xiaotai_ota_observe_ops_t, observe) == sizeof(xiaotai_ota_slot_ops_t),
             "OTA v1.2 optional observation suffix");
CHECK_LAYOUT(sizeof(xiaotai_ota_observation_t) == 20 &&
             ALIGN(xiaotai_ota_observation_t) == ALIGN(uint32_t) &&
             offsetof(xiaotai_ota_observation_t, running_id) == 0 &&
             offsetof(xiaotai_ota_observation_t, selected_id) == 4 &&
             offsetof(xiaotai_ota_observation_t, other_id) == 8 &&
             offsetof(xiaotai_ota_observation_t, running_state) == 12 &&
             offsetof(xiaotai_ota_observation_t, other_state) == 16, "OTA observation layout");
CHECK_LAYOUT(XIAOTAI_OTA_SLOT_ID_INVALID == 0U && XIAOTAI_OTA_RAW_READ_FAILED == 0U &&
             XIAOTAI_OTA_RAW_NO_ENTRY == 1U && XIAOTAI_OTA_RAW_UNDEFINED == 2U &&
             XIAOTAI_OTA_RAW_NEW == 3U && XIAOTAI_OTA_RAW_PENDING_VERIFY == 4U &&
             XIAOTAI_OTA_RAW_VALID == 5U && XIAOTAI_OTA_RAW_INVALID == 6U &&
             XIAOTAI_OTA_RAW_ABORTED == 7U, "OTA observation codes");
TABLE(sleep, 2);
TABLE(ble_provision, 4);
TABLE(kws, 2);
TABLE(audio_ready, 3);
CHECK_LAYOUT(sizeof(xiaotai_ble_request_t) == 112, "BLE request size");
CHECK_LAYOUT(ALIGN(xiaotai_ble_request_t) == ALIGN(uint32_t), "BLE request alignment");
CHECK_LAYOUT(sizeof(xiaotai_err_t) == 4, "status");
CHECK_LAYOUT(offsetof(xiaotai_chip_cap_t, ops) == 32, "descriptor prefix");
CHECK_LAYOUT(sizeof(xiaotai_stream_config_t) == 32, "config");
CHECK_LAYOUT(offsetof(xiaotai_buffer_t, timestamp_us) == 8, "timestamp");
CHECK_LAYOUT(sizeof(xiaotai_buffer_t) == 40, "buffer");
CHECK_LAYOUT(XIAOTAI_I2C_API_VERSION_MAJOR == 1U, "i2c major");

static xiaotai_err_t transfer(xiaotai_i2c_t *bus, uint32_t address,
                              const uint8_t *tx, uint32_t written,
                              uint8_t *rx, uint32_t read_len, uint32_t timeout_ms)
{
    (void)bus;
    (void)timeout_ms;
    if (address < 8 || address > 0x77 ||
        (written && !tx) || (read_len && !rx))
        return XIAOTAI_ERR_INVALID_ARG;
    if (!written && !read_len) return XIAOTAI_ERR_INVALID_SIZE;
    return XIAOTAI_OK;
}

#define REQUIRE(expr) do { if (!(expr)) return 1; } while (0)

struct xiaotai_i2c { int active; };
struct xiaotai_spi { uint32_t cs; };
struct xiaotai_stream { uint32_t held; };
struct xiaotai_loan { xiaotai_stream_t *owner; };
struct xiaotai_job { xiaotai_stream_t *owner; };

static xiaotai_err_t i2c_open(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out)
{
    static xiaotai_i2c_t bus;
    if (controller || !hz) return XIAOTAI_ERR_INVALID_ARG;
    bus.active = 1;
    *out = &bus;
    return XIAOTAI_OK;
}

static xiaotai_err_t i2c_close(xiaotai_i2c_t *bus)
{
    bus->active = 0;
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_chip_cap_t discovery = {
        sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DISCOVERY,
        XIAOTAI_CHIP_API_VERSION_MAJOR, XIAOTAI_CHIP_API_VERSION_MINOR,
        XIAOTAI_CHIP_API_VERSION_PATCH, 0, 0, 0, NULL
    };
    return id == XIAOTAI_CHIP_DISCOVERY ? &discovery : NULL;
}

static int test_i2c(void)
{
    xiaotai_i2c_ops_t ops = {i2c_open, transfer, i2c_close};
    struct extended { xiaotai_chip_cap_t cap; uint32_t tail; };
    struct extended item = {{sizeof(struct extended), XIAOTAI_CHIP_I2C, 1, 1, 0,
                             UINT32_MAX & ~XIAOTAI_I2C_SHARED, 256, sizeof(ops), &ops}, 42};
    xiaotai_chip_cap_t *cap = &item.cap;
    REQUIRE(chip_check_cap(NULL, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_OK);
    cap->features |= XIAOTAI_I2C_SHARED;
    cap->minor = 0;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap->minor = 1;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap->features &= ~XIAOTAI_I2C_SHARED;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_SPI, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open = NULL;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.close = NULL;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open = i2c_open;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.close = i2c_close;
    ops.transfer = NULL;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.transfer = transfer;
    cap->major++;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap->major--;
    cap->ops = NULL;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap->ops = &ops;
    cap->ops_size--;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap->ops_size++;
    cap->struct_size = sizeof(*cap) - 1;
    REQUIRE(chip_check_cap(cap, XIAOTAI_CHIP_I2C, 0) == XIAOTAI_ERR_INVALID_SIZE);
    uint8_t reg = 1, value = 0;
    xiaotai_i2c_t *bus = NULL;
    REQUIRE(ops.open(0, 100000, &bus) == XIAOTAI_OK);
    REQUIRE(ops.transfer(bus, 0x20, &reg, 1, &value, 1, 0) == XIAOTAI_OK);
    REQUIRE(ops.transfer(bus, 0x80, &reg, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.transfer(bus, 8, NULL, 1, NULL, 0, UINT32_MAX) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.transfer(bus, 8, NULL, 0, NULL, 0, 0) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(ops.close(bus) == XIAOTAI_OK);
    return 0;
}

static uint32_t clocks, selected;
static int occupied, late_reject;

static uint32_t count_value(void *ctx)
{
    return *(uint32_t *)ctx;
}

static xiaotai_err_t select_pin(void *ctx, uint32_t active)
{
    (void)ctx;
    selected = active;
    return XIAOTAI_OK;
}

static xiaotai_err_t spi_open(uint32_t controller, uint32_t cs, uint32_t mode,
                             uint32_t hz, xiaotai_spi_t **out)
{
    static xiaotai_spi_t bus;
    if (controller || mode || !hz) return XIAOTAI_ERR_INVALID_ARG;
    if (occupied) return XIAOTAI_ERR_BUSY;
    occupied = 1;
    bus.cs = cs;
    *out = &bus;
    return XIAOTAI_OK;
}

static xiaotai_err_t spi_transfer(xiaotai_spi_t *bus, const xiaotai_spi_segment_t *segments,
                                  uint32_t count, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (bus->cs == XIAOTAI_SPI_CS_EXTERNAL && !selected) return XIAOTAI_ERR_INVALID_STATE;
    for (uint32_t i = 0; i < count; ++i) {
        if (segments[i].pulse_cs > 1) return XIAOTAI_ERR_INVALID_ARG;
        if (!segments[i].pulse_cs) continue;
        if (bus->cs == XIAOTAI_SPI_CS_EXTERNAL) {
            if (late_reject) clocks += i;
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
        if (i + 1 == count) return XIAOTAI_ERR_INVALID_ARG;
    }
    for (uint32_t i = 0; i < count; ++i) clocks += segments[i].bytes;
    return XIAOTAI_OK;
}

static xiaotai_err_t spi_close(xiaotai_spi_t *bus)
{
    (void)bus;
    if (selected) return XIAOTAI_ERR_BUSY;
    occupied = 0;
    return XIAOTAI_OK;
}

static int test_spi(void)
{
    const xiaotai_spi_ops_t ops = {spi_open, spi_transfer, spi_close};
    const xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_SPI, 1, 0, 0, 0, 8, sizeof(ops), &ops};
    const chip_spi_fixture_t f = {0, 1, 100000, &clocks, select_pin, count_value};
    REQUIRE(chip_check_spi(&cap, &f) == 0);
    late_reject = 1;
    REQUIRE(chip_check_spi(&cap, &f) != 0);
    occupied = selected = 0;
    return 0;
}

/* A manually completed transfer. The observer counts releases separately
 * from notifications so an early return is detectable even after DMA stops. */
struct xiaotai_spi_panel {
    const uint8_t *loan;
    xiaotai_spi_panel_done_t done;
    void *ctx;
    uint32_t drained, cancelling, closing, releases;
};
static xiaotai_spi_panel_t panel;
static int release_on_timeout;

static xiaotai_err_t panel_open(const xiaotai_spi_panel_config_t *cfg, xiaotai_spi_panel_t **out,
                                uint32_t *alignment)
{
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (occupied) return XIAOTAI_ERR_BUSY;
    occupied = 1;
    *out = &panel;
    *alignment = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, uint32_t ms)
{
    (void)ms;
    if (op > XIAOTAI_SPI_PANEL_BRIGHTNESS || (op == XIAOTAI_SPI_PANEL_RESET && value) ||
        value > (op == XIAOTAI_SPI_PANEL_BRIGHTNESS ? 100U : 1U)) return XIAOTAI_ERR_INVALID_ARG;
    if (p->closing) return XIAOTAI_ERR_INVALID_STATE;
    return p->loan ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t panel_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds,
                                uint32_t count, uint32_t ms)
{
    (void)ms;
    if (count > UINT16_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if ((cmds == NULL) != (count == 0)) return XIAOTAI_ERR_INVALID_ARG;
    for (uint32_t i = 0; i < count; ++i)
        if (cmds[i].bytes && !cmds[i].params) return XIAOTAI_ERR_INVALID_ARG;
    if (p->closing) return XIAOTAI_ERR_INVALID_STATE;
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_binding(xiaotai_spi_panel_t *p, void **device, void **io)
{
    if (p->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (p->loan) return XIAOTAI_ERR_BUSY;
    *device = p;
    *io = &p->done;
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_submit(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_rect_t *r,
                                  const uint8_t *pixels, uint32_t bytes,
                                  xiaotai_spi_panel_done_t done, void *ctx)
{
    if (r->x >= 2 || r->y >= 2 || !r->width || !r->height ||
        r->width > 2 - r->x || r->height > 2 - r->y) return XIAOTAI_ERR_INVALID_ARG;
    if (bytes != 2 * r->width * r->height) return XIAOTAI_ERR_INVALID_SIZE;
    if (p->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (p->loan) return XIAOTAI_ERR_BUSY;
    p->loan = pixels;
    p->done = done;
    p->ctx = ctx;
    p->drained = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_collect(xiaotai_spi_panel_t *p, int cancel)
{
    if (!p->loan || (!cancel && p->cancelling)) return XIAOTAI_ERR_INVALID_STATE;
    if (cancel) p->cancelling = 1;
    if (!p->drained && !release_on_timeout) return XIAOTAI_ERR_TIMEOUT;
    p->loan = NULL;
    p->ctx = NULL;
    p->done = NULL;
    p->cancelling = 0;
    ++p->releases;
    return p->drained ? XIAOTAI_OK : XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t panel_cancel(xiaotai_spi_panel_t *p, uint32_t ms)
{
    (void)ms;
    return panel_collect(p, 1);
}

static xiaotai_err_t panel_wait(xiaotai_spi_panel_t *p, uint32_t ms, xiaotai_err_t *result)
{
    (void)ms;
    xiaotai_err_t err = panel_collect(p, 0);
    if (!err) *result = XIAOTAI_OK;
    return err;
}

static xiaotai_err_t panel_close(xiaotai_spi_panel_t *p, uint32_t ms)
{
    p->closing = 1;
    if (p->loan) return XIAOTAI_ERR_BUSY;
    if (!ms) return XIAOTAI_ERR_TIMEOUT; /* fixture needs one blocking cleanup step */
    occupied = p->closing = 0;
    return XIAOTAI_OK;
}

static void panel_done(void *ctx)
{
    ++*(uint32_t *)ctx;
}

static int check_panel_loan(const xiaotai_spi_panel_ops_t *ops, int cancel)
{
    xiaotai_spi_panel_config_t cfg = {
        sizeof(cfg), XIAOTAI_SPI_PANEL_ST7789, 0, 0, 1000000, 1, 2, 3,
        {4, UINT32_MAX, UINT32_MAX, UINT32_MAX}, UINT32_MAX, 2, 2, 0, 0, 8
    };
    xiaotai_spi_panel_t *p = NULL;
    uint32_t alignment = 0, calls = 0;
    --cfg.struct_size;
    REQUIRE(ops->open_panel(&cfg, &p, &alignment) == XIAOTAI_ERR_INVALID_SIZE && !p && !alignment);
    ++cfg.struct_size;
    REQUIRE(ops->open_panel(&cfg, &p, &alignment) == XIAOTAI_OK && p && alignment == 1);
    xiaotai_spi_t *other = NULL;
    REQUIRE(ops->base.open(0, 2, 0, cfg.hz, &other) == XIAOTAI_ERR_BUSY && !other);
    REQUIRE(ops->control(p, XIAOTAI_SPI_PANEL_RESET, 0, 100) == XIAOTAI_OK);
    const uint8_t format = 0x55;
    xiaotai_spi_panel_cmd_t seq[] = {{0x11, 0, 120, NULL}, {0x3a, 1, 0, NULL}};
    REQUIRE(ops->init(p, seq, UINT32_MAX, 200) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(ops->init(p, seq, 2, 200) == XIAOTAI_ERR_INVALID_ARG);
    seq[1].params = &format;
    REQUIRE(ops->init(p, seq, 2, 200) == XIAOTAI_OK);
    const uint8_t pixels[8] = {0};
    xiaotai_spi_panel_rect_t r = {UINT32_MAX, 0, 2, 2};
    REQUIRE(ops->submit(p, &r, pixels, 8, panel_done, &calls) == XIAOTAI_ERR_INVALID_ARG);
    r.x = 0;
    REQUIRE(ops->submit(p, &r, pixels, 7, panel_done, &calls) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(!p->loan && !calls);
    const uint32_t start = p->releases;
    REQUIRE(ops->submit(p, &r, pixels, 8, panel_done, &calls) == XIAOTAI_OK);
    REQUIRE(ops->submit(p, &r, pixels, 8, panel_done, &calls) == XIAOTAI_ERR_BUSY);
    void *device = NULL, *io = NULL;
    REQUIRE(ops->binding(p, &device, &io) == XIAOTAI_ERR_BUSY && !device && !io);
    REQUIRE(ops->control(p, XIAOTAI_SPI_PANEL_BRIGHTNESS, 101, 0) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops->control(p, XIAOTAI_SPI_PANEL_SLEEP, 1, 0) == XIAOTAI_ERR_BUSY);
    xiaotai_err_t result = XIAOTAI_FAIL;
    REQUIRE(ops->wait(p, 0, &result) == XIAOTAI_ERR_TIMEOUT && result == XIAOTAI_FAIL);
    REQUIRE(p->loan == pixels && p->releases == start);
    if (cancel) {
        REQUIRE(ops->cancel(p, 0) == XIAOTAI_ERR_TIMEOUT);
        REQUIRE(ops->wait(p, 0, &result) == XIAOTAI_ERR_INVALID_STATE && result == XIAOTAI_FAIL);
    }
    REQUIRE(ops->close_panel(p, 0) == XIAOTAI_ERR_BUSY && occupied);
    REQUIRE(ops->control(p, XIAOTAI_SPI_PANEL_DISPLAY, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(!calls && p->loan == pixels && p->releases == start);
    REQUIRE(p->done == panel_done && p->ctx == &calls);
    p->drained = 1;
    p->done(p->ctx);
    REQUIRE(calls == 1 && p->loan == pixels && p->releases == start);
    REQUIRE(ops->close_panel(p, 0) == XIAOTAI_ERR_BUSY);
    if (cancel) REQUIRE(ops->cancel(p, 100) == XIAOTAI_OK);
    else REQUIRE(ops->wait(p, 100, &result) == XIAOTAI_OK && result == XIAOTAI_OK);
    REQUIRE(ops->cancel(p, 0) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(!p->loan && p->releases == start + 1 && calls == 1);
    REQUIRE(ops->close_panel(p, 0) == XIAOTAI_ERR_TIMEOUT && occupied);
    REQUIRE(ops->submit(p, &r, pixels, 8, panel_done, &calls) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(ops->close_panel(p, 100) == XIAOTAI_OK && !occupied);
    return 0;
}

static int test_spi_panel(void)
{
    xiaotai_spi_panel_ops_t ops = {{spi_open, spi_transfer, spi_close}, panel_open, panel_control,
        panel_init, panel_binding, panel_submit, panel_wait, panel_cancel, panel_close};
    const uint32_t id = XIAOTAI_CHIP_SPI;
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 1, 0, 0, 8, sizeof(ops.base), &ops.base};
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    cap.features = XIAOTAI_SPI_PANEL;
    cap.minor = 0;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 1;
    REQUIRE(chip_check_cap(&cap, id, 1) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, id, 1) == XIAOTAI_ERR_INVALID_SIZE);
    ++cap.ops_size;
    REQUIRE(chip_check_cap(&cap, id, 1) == XIAOTAI_OK);
    const xiaotai_spi_panel_ops_t valid = ops;
#define MISSING_PANEL(member) do { ops.member = NULL; \
    REQUIRE(chip_check_cap(&cap, id, 1) == XIAOTAI_ERR_NOT_SUPPORTED); ops = valid; } while (0)
    MISSING_PANEL(base.transfer);
    MISSING_PANEL(open_panel);
    MISSING_PANEL(control);
    MISSING_PANEL(init);
    MISSING_PANEL(binding);
    MISSING_PANEL(submit);
    MISSING_PANEL(wait);
    MISSING_PANEL(cancel);
    MISSING_PANEL(close_panel);
#undef MISSING_PANEL
    REQUIRE(!check_panel_loan(&ops, 0));
    REQUIRE(!check_panel_loan(&ops, 1));
    release_on_timeout = 1;
    REQUIRE(check_panel_loan(&ops, 0) != 0);
    release_on_timeout = 0;
    REQUIRE(ops.close_panel(&panel, 100) == XIAOTAI_OK);
    return 0;
}

enum fault { NORMAL, EARLY_RETURN, DOUBLE_RETURN, EARLY_CLOSE, ON_COMPLETE, JOB_FAILURE, BAD_PRODUCED };
static enum fault fault;
static uint32_t returned;
static int ready;
static uint8_t payload[2];

static void complete(void *ctx)
{
    (void)ctx;
    ready = 1;
    if (fault == ON_COMPLETE) ++returned;
}

static xiaotai_err_t stream_open(const xiaotai_stream_config_t *config, xiaotai_stream_t **out,
                                 uint32_t *alignment)
{
    static xiaotai_stream_t stream;
    (void)config;
    ready = 0;
    stream.held = 0;
    *out = &stream;
    *alignment = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t acquire(xiaotai_stream_t *stream, xiaotai_loan_t **loan,
                             const uint8_t **data, xiaotai_buffer_t *info, uint32_t timeout_ms)
{
    static xiaotai_loan_t token;
    (void)timeout_ms;
    token.owner = stream;
    stream->held = 1;
    *loan = &token;
    *data = payload;
    info->capacity = info->bytes = sizeof(payload);
    return XIAOTAI_OK;
}

static xiaotai_err_t finish(xiaotai_stream_t *stream)
{
    if (!stream->held) return XIAOTAI_ERR_INVALID_STATE;
    stream->held = 0;
    if (fault != ON_COMPLETE) returned += fault == DOUBLE_RETURN ? 2 : 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t release(xiaotai_loan_t *loan)
{
    return finish(loan->owner);
}

static xiaotai_err_t submit(xiaotai_stream_t *stream, const uint8_t *input,
                            const xiaotai_buffer_t *info, const uint8_t *reference,
                            uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    static xiaotai_job_t token;
    if (!input || !info->bytes || reference) return XIAOTAI_ERR_INVALID_ARG;
    if (fault == JOB_FAILURE || fault == BAD_PRODUCED) {
        if (!output || capacity < info->bytes) return XIAOTAI_ERR_INVALID_SIZE;
    } else if (output || capacity) return XIAOTAI_ERR_INVALID_ARG;
    stream->held = 1;
    token.owner = stream;
    *job = &token;
    return XIAOTAI_OK;
}

static xiaotai_err_t wait_job(xiaotai_job_t *job, uint32_t timeout_ms,
                              xiaotai_err_t *result, uint32_t *produced)
{
    (void)timeout_ms;
    if (!ready) {
        if (fault == EARLY_RETURN) finish(job->owner);
        return XIAOTAI_ERR_TIMEOUT;
    }
    *result = (fault == JOB_FAILURE || fault == BAD_PRODUCED) ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_OK;
    *produced = fault == BAD_PRODUCED ? 1 : 0;
    return finish(job->owner);
}

static xiaotai_err_t cancel_job(xiaotai_job_t *job, uint32_t timeout_ms)
{
    (void)timeout_ms;
    return ready ? finish(job->owner) : XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t stream_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    (void)timeout_ms;
    return stream->held && fault != EARLY_CLOSE ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t sample_poll(uint32_t endpoint, xiaotai_touch_sample_t *out)
{
    (void)endpoint;
    (void)out;
    return XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t percent(xiaotai_stream_t *stream, uint32_t value)
{
    (void)stream;
    return value <= 100U ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t control(xiaotai_stream_t *stream)
{
    (void)stream;
    return XIAOTAI_OK;
}

static xiaotai_err_t observe(xiaotai_loan_t *loan, xiaotai_pcm_observation_t *out)
{
    (void)loan;
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t key_flag(xiaotai_loan_t *loan, uint32_t *out)
{
    (void)loan;
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static int test_controls(void)
{
    xiaotai_stream_ops_t v1 = {stream_open, acquire, release, submit, wait_job, cancel_job, stream_close};
    xiaotai_pcm_control_ops_t pcm = {v1, percent, control, observe};
    xiaotai_camera_control_ops_t camera = {v1, control, key_flag};
    xiaotai_display_control_ops_t display = {v1, percent};
    xiaotai_touch_ops_t touch = {sample_poll};
    xiaotai_chip_cap_t caps[] = {
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_PCM, 1, 1, 0,
         XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_VOLUME |
         XIAOTAI_PCM_DISCARD | XIAOTAI_PCM_OBSERVATION, 16, sizeof(pcm), &pcm},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_CAMERA, 1, 2, 0,
         XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_KEYFRAME, 16, sizeof(camera), &camera},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DISPLAY, 1, 2, 0,
         XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_BACKLIGHT, 16, sizeof(display), &display},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_TOUCH, 1, 0, 0,
         XIAOTAI_TOUCH_SINGLE, 1, sizeof(touch), &touch}
    };
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) {
        xiaotai_chip_cap_t cap = caps[i];
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
        cap.ops_size--;
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
        if (!cap.minor) continue;
        /* Advertised extension on a genuine short v1 table: never read its tail. */
        cap.ops = &v1;
        cap.ops_size = sizeof(v1);
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
        cap.minor--;
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    const uint32_t sizes[] = {
        XIAOTAI_CAMERA_ENC_1280X720, XIAOTAI_CAMERA_ENC_960X720, XIAOTAI_CAMERA_ENC_720X960,
        XIAOTAI_CAMERA_ENC_1280X720 | XIAOTAI_CAMERA_ENC_960X720 | XIAOTAI_CAMERA_ENC_720X960,
    };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        xiaotai_chip_cap_t camera_cap = caps[1];
        camera_cap.features |= sizes[i];
        REQUIRE(chip_check_cap(&camera_cap, camera_cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
        camera_cap.minor = 3;
        REQUIRE(chip_check_cap(&camera_cap, camera_cap.id, 0) == XIAOTAI_OK);
        camera_cap.features = XIAOTAI_CAMERA_CAPTURE | sizes[i];
        REQUIRE(chip_check_cap(&camera_cap, camera_cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
        camera_cap.features = XIAOTAI_CAMERA_KEYFRAME | sizes[i];
        REQUIRE(chip_check_cap(&camera_cap, camera_cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    xiaotai_chip_cap_t cap = caps[0];
    cap.features = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_VOLUME;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_PCM_REFERENCE | XIAOTAI_PCM_OBSERVATION;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    pcm.observe = NULL;
    camera.is_keyframe = NULL;
    display.set_backlight = NULL;
    touch.poll = NULL;
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i)
        REQUIRE(chip_check_cap(&caps[i], caps[i].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    /* A higher minor and an unknown bit do not require any extension. */
    cap.features = XIAOTAI_PCM_CAPTURE | (1U << 31);
    cap.ops = &v1;
    cap.ops_size = sizeof(v1);
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    return 0;
}

/* A fixed 8x4 sensor mode. Three requested slots, two granted. */
static xiaotai_stream_t csi_stream;
static xiaotai_loan_t csi_loan = {&csi_stream};
static enum { CSI_IDLE, CSI_READY, CSI_CONFIGURED, CSI_RUNNING, CSI_STOPPING } csi_state;
static xiaotai_err_t csi_start_error, csi_return_error, csi_drain_error;
static uint32_t csi_ready, csi_index;
static int csi_controller_open[2] = {0, 1};
static uint32_t csi_controller;
static xiaotai_err_t csi_cleanup_error;
static int csi_isolated;
static unsigned csi_probes, csi_requested;

static xiaotai_err_t prepare_csi(uint32_t endpoint, uint32_t controller, uint32_t hz)
{
    if (endpoint || controller >= sizeof(csi_controller_open) / sizeof(csi_controller_open[0]))
        return XIAOTAI_ERR_NOT_FOUND;
    if (!csi_controller_open[controller]) return XIAOTAI_ERR_INVALID_STATE;
    if (hz && hz != 100000U) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (csi_state > CSI_READY || (csi_state == CSI_READY && controller != csi_controller))
        return XIAOTAI_ERR_BUSY;
    csi_controller = controller;
    csi_state = CSI_READY;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_csi(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                              xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !a || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CAMERA_CAPTURE || c->rate_hz || c->channels || !c->width || !c->height ||
        ((c->width | c->height) & 1U) || !a->fps || a->fps > 1000000U || a->buffers > 4 ||
        (a->exposure_us != XIAOTAI_CAMERA_EXPOSURE_AUTO && a->exposure_us > 1000000U / a->fps) ||
        a->flip > XIAOTAI_CAMERA_ON || a->mirror > XIAOTAI_CAMERA_ON) return XIAOTAI_ERR_INVALID_ARG;
    if (c->width / 2 > 64U / 3 / c->height) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint) return XIAOTAI_ERR_NOT_FOUND;
    if (c->format != XIAOTAI_FORMAT_YUV420_PAIRED) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (csi_state == CSI_IDLE) return XIAOTAI_ERR_INVALID_STATE;
    if (csi_state != CSI_READY) return XIAOTAI_ERR_BUSY;
    if (csi_isolated) {
        if (csi_cleanup_error) return csi_cleanup_error;
        csi_isolated = 0;
    }
    ++csi_probes;
    if (c->width != 8 || c->height != 4 || a->fps != 45 || a->buffers == 1 ||
        a->mirror != XIAOTAI_CAMERA_KEEP) {
        if (csi_cleanup_error) {
            csi_isolated = 1;
            return csi_cleanup_error;
        }
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    csi_requested = a->buffers ? a->buffers : 3;
    csi_state = CSI_CONFIGURED;
    *out = &csi_stream;
    *alignment = 64;
    return XIAOTAI_OK;
}

static xiaotai_err_t start_csi(xiaotai_stream_t *s)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s != &csi_stream || csi_state != CSI_CONFIGURED) return XIAOTAI_ERR_INVALID_STATE;
    if (csi_start_error) {
        csi_state = CSI_STOPPING;
        return csi_start_error;
    }
    csi_state = CSI_RUNNING;
    return XIAOTAI_OK;
}

static xiaotai_err_t acquire_csi(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                                 xiaotai_buffer_t *info, uint32_t timeout)
{
    alignas(64) static const uint8_t pixels[64] = {1};
    (void)timeout;
    if (!s || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (s != &csi_stream || csi_state != CSI_RUNNING) return XIAOTAI_ERR_INVALID_STATE;
    if (s->held) return XIAOTAI_ERR_BUSY;
    if (!csi_ready) return XIAOTAI_ERR_TIMEOUT;
    if (csi_index >= 2) {
        csi_state = CSI_STOPPING;
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    const xiaotai_buffer_t b = {info->struct_size, sizeof(pixels), 300, 48, 12, 0, 0, 8, 4};
    *info = b;
    *data = pixels;
    *loan = &csi_loan;
    s->held = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t csi_info(xiaotai_loan_t *loan, xiaotai_camera_csi_info_t *out)
{
    if (!loan || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (loan != &csi_loan || !csi_stream.held) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_camera_csi_info_t frame = {out->struct_size, 3, csi_ready - 1, 1, 2};
    *out = frame;
    return XIAOTAI_OK;
}

static xiaotai_err_t release_csi(xiaotai_loan_t *loan)
{
    if (!loan) return XIAOTAI_ERR_INVALID_ARG;
    if (loan != &csi_loan || !csi_stream.held) return XIAOTAI_ERR_INVALID_STATE;
    if (csi_return_error) return csi_return_error;
    csi_stream.held = csi_ready = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t close_csi(xiaotai_stream_t *s, uint32_t timeout)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s != &csi_stream || csi_state < CSI_CONFIGURED) return XIAOTAI_ERR_INVALID_STATE;
    csi_state = CSI_STOPPING;
    if (s->held) return XIAOTAI_ERR_BUSY;
    if (!timeout) return XIAOTAI_ERR_TIMEOUT;
    if (csi_drain_error) return csi_drain_error;
    csi_ready = csi_index = 0;
    csi_state = CSI_READY;
    return XIAOTAI_OK;
}

static int test_camera_csi(void)
{
    const xiaotai_camera_ops_t v1 = {stream_open, acquire_csi, release_csi, NULL, NULL, NULL, close_csi};
    xiaotai_camera_csi_ops_t ops = {{v1, NULL, NULL}, prepare_csi, open_csi, start_csi, csi_info};
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_CAMERA, 1, 4, 0,
                              XIAOTAI_CAMERA_CAPTURE, 64, sizeof(v1), &v1};
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    cap.features |= XIAOTAI_CAMERA_CSI_QUEUE;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size++;
    cap.minor = 3;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor++;
    cap.features = XIAOTAI_CAMERA_CSI_QUEUE;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_CAMERA_CAPTURE;
    const xiaotai_camera_csi_ops_t complete = ops;
    for (unsigned i = 0; i < 4; ++i) {
        ops = complete;
        if (i == 0) ops.prepare_csi = NULL;
        if (i == 1) ops.open_csi = NULL;
        if (i == 2) ops.start_csi = NULL;
        if (i == 3) ops.csi_info = NULL;
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    ops = complete;
    REQUIRE(chip_check_cap(&cap, cap.id, 4) == XIAOTAI_OK);
    const xiaotai_camera_control_ops_t nine = {v1, control, key_flag};
    cap.features |= XIAOTAI_CAMERA_KEYFRAME;
    cap.ops = &nine;
    cap.ops_size = sizeof(nine);
    REQUIRE(chip_check_cap(&cap, cap.id, 4) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops);
    REQUIRE(chip_check_cap(&cap, cap.id, 4) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.base = nine;
    REQUIRE(chip_check_cap(&cap, cap.id, 4) == XIAOTAI_OK);
    const xiaotai_camera_ops_t *io = &ops.base.stream;
    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CAMERA_CAPTURE, XIAOTAI_FORMAT_YUV420_PAIRED, 8, 4, 0, 0};
    xiaotai_camera_csi_options_t a = {sizeof(a), 45, 3, 22222, XIAOTAI_CAMERA_ON, XIAOTAI_CAMERA_KEEP};
    xiaotai_stream_t *s = NULL;
    uint32_t alignment = 7;
    REQUIRE(ops.prepare_csi(1, 0, 0) == XIAOTAI_ERR_NOT_FOUND);
    REQUIRE(ops.prepare_csi(0, 2, 0) == XIAOTAI_ERR_NOT_FOUND);
    REQUIRE(ops.prepare_csi(0, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_STATE);
    c.width = 6; /* Well formed but unsupported by the sensor. */
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_STATE);
    c.format = XIAOTAI_FORMAT_NV12;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED);
    c.format = XIAOTAI_FORMAT_YUV420_PAIRED;
    REQUIRE(!s && alignment == 7 && !csi_probes);
    /* The caller keeps controller 0 open across stream closes until endpoint unbind. */
    csi_controller_open[0] = 1;
    REQUIRE(ops.prepare_csi(0, 0, 400000) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(ops.prepare_csi(0, 0, 0) == XIAOTAI_OK && ops.prepare_csi(0, 0, 100000) == XIAOTAI_OK);
    REQUIRE(ops.prepare_csi(0, 1, 0) == XIAOTAI_ERR_BUSY);
    /* Failed rollback isolates the device. Retry cleanup before another probe. */
    csi_cleanup_error = XIAOTAI_FAIL;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_FAIL && csi_probes == 1);
    csi_cleanup_error = XIAOTAI_ERR_TIMEOUT;
    c.mode |= XIAOTAI_CAMERA_CSI_QUEUE;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    c.mode = XIAOTAI_CAMERA_CAPTURE;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_TIMEOUT && csi_probes == 1);
    csi_cleanup_error = XIAOTAI_OK;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED && csi_probes == 2);
    c.width = 8;
    a.struct_size--;
    a.fps = 0;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_SIZE);
    a.struct_size++;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    a.fps = 45;
    a.exposure_us++;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    a.exposure_us = XIAOTAI_CAMERA_EXPOSURE_AUTO;
    a.flip = 3;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    a.flip = XIAOTAI_CAMERA_OFF;
    a.mirror = XIAOTAI_CAMERA_ON;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED);
    a.mirror = XIAOTAI_CAMERA_KEEP;
    a.fps = 30;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED);
    a.fps = 45;
    c.width = 7;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    c.format = XIAOTAI_FORMAT_NV12;
    c.width = UINT32_MAX - 1U;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_SIZE);
    c.width = 8;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED);
    c.format = XIAOTAI_FORMAT_YUV420_PAIRED;
    a.buffers = 5;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(!s && alignment == 7);
    a.buffers = 0;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_OK && csi_requested == 3);
    REQUIRE(io->close(s, 10) == XIAOTAI_OK);
    REQUIRE(ops.prepare_csi(0, 1, 0) == XIAOTAI_ERR_BUSY);
    REQUIRE(ops.prepare_csi(0, 0, 0) == XIAOTAI_OK);
    a.buffers = 3;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_OK && s && alignment == 64);
    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
    xiaotai_buffer_t b = {sizeof(b), 0, 0, 7, 0, 0, 0, 0, 0};
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(ops.start_csi(s) == XIAOTAI_OK && ops.start_csi(s) == XIAOTAI_ERR_INVALID_STATE);
    const unsigned probes = csi_probes;
    c.width = 6;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_BUSY && csi_probes == probes);
    c.width = 8;
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_TIMEOUT && !loan && !data && b.bytes == 7);
    csi_ready = 2;
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_OK && data && loan);
    REQUIRE((uintptr_t)data % alignment == 0 && b.capacity == 64 && b.bytes == 48 && b.stride == 12);
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_BUSY);
    xiaotai_camera_csi_info_t info = {sizeof(info) - 1, 99, 0, 0, 0};
    REQUIRE(ops.csi_info(loan, &info) == XIAOTAI_ERR_INVALID_SIZE && info.sequence == 99);
    info.struct_size++;
    REQUIRE(ops.csi_info(loan, &info) == XIAOTAI_OK && info.sequence == 3 &&
            info.skipped == 1 && info.errors == 1 && info.buffers == 2);
    info.skipped = info.errors = 0;
    REQUIRE(ops.csi_info(loan, &info) == XIAOTAI_OK && info.skipped == 1 && info.errors == 1);
    REQUIRE(io->close(s, 0) == XIAOTAI_ERR_BUSY);
    csi_return_error = XIAOTAI_FAIL;
    REQUIRE(io->release(loan) == XIAOTAI_FAIL && data[0] == 1 && io->close(s, 0) == XIAOTAI_ERR_BUSY);
    csi_return_error = XIAOTAI_OK;
    REQUIRE(io->release(loan) == XIAOTAI_OK && io->close(s, 0) == XIAOTAI_ERR_TIMEOUT);
    info.sequence = 99;
    REQUIRE(ops.csi_info(loan, &info) == XIAOTAI_ERR_INVALID_STATE && info.sequence == 99);
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_STATE);
    csi_drain_error = XIAOTAI_FAIL;
    REQUIRE(io->close(s, 10) == XIAOTAI_FAIL && ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_ERR_BUSY);
    csi_drain_error = XIAOTAI_OK;
    REQUIRE(io->close(s, 10) == XIAOTAI_OK);
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_OK);
    csi_start_error = XIAOTAI_FAIL;
    REQUIRE(ops.start_csi(s) == XIAOTAI_FAIL);
    REQUIRE(ops.start_csi(s) == XIAOTAI_ERR_INVALID_STATE && io->close(s, 10) == XIAOTAI_OK);
    csi_start_error = XIAOTAI_OK;
    REQUIRE(ops.open_csi(&c, &a, &s, &alignment) == XIAOTAI_OK && ops.start_csi(s) == XIAOTAI_OK);
    csi_ready = 1;
    csi_index = 2; /* Within the request, outside the actual grant. */
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    REQUIRE(io->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(io->close(s, UINT32_MAX) == XIAOTAI_OK);
    return 0;
}

static xiaotai_err_t open_jpeg(const xiaotai_stream_config_t *c, uint32_t quality,
                               xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (quality < 1 || quality > 100 || c->mode != XIAOTAI_CODEC_JPEG_ENCODE ||
        !c->width || c->width % 2 || !c->height || c->rate_hz || c->channels)
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->format != XIAOTAI_FORMAT_YUYV) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (c->width > 1024U / 2 / c->height) return XIAOTAI_ERR_INVALID_SIZE;
    return stream_open(c, out, alignment);
}

static int test_jpeg_quality(void)
{
    xiaotai_codec_jpeg_ops_t ops = {
        {stream_open, NULL, NULL, submit, wait_job, cancel_job, stream_close}, open_jpeg
    };
    const uint32_t id = XIAOTAI_CHIP_CODEC;
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 1, 0, XIAOTAI_CODEC_JPEG_ENCODE,
                              1024, sizeof(ops.stream), &ops};
    REQUIRE(chip_check_cap(NULL, id, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(chip_check_cap(&cap, id, 1) == XIAOTAI_OK);
    REQUIRE(chip_check_cap(&cap, id, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_CODEC_JPEG_QUALITY;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 2;
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, id, 2) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size = sizeof(ops);
    cap.features = XIAOTAI_CODEC_JPEG_QUALITY | XIAOTAI_CODEC_JPEG_DECODE;
    REQUIRE(chip_check_cap(&cap, id, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_CODEC_JPEG_QUALITY | XIAOTAI_CODEC_JPEG_ENCODE | (1U << 31);
    ops.open_jpeg = NULL;
    REQUIRE(chip_check_cap(&cap, id, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open_jpeg = open_jpeg;
    ops.stream.submit = NULL;
    REQUIRE(chip_check_cap(&cap, id, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.stream.submit = submit;
    REQUIRE(chip_check_cap(&cap, id, 2) == XIAOTAI_OK);
    cap.minor = 4;
    cap.features = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 5;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    cap.features = XIAOTAI_CODEC_JPEG_DECODE | XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);

    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CODEC_JPEG_ENCODE,
                                  XIAOTAI_FORMAT_YUYV, 16, 16, 0, 0};
    xiaotai_stream_t *stream = NULL;
    uint32_t alignment = 0;
    REQUIRE(ops.open_jpeg(NULL, 1, &stream, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.open_jpeg(&c, 0, &stream, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.open_jpeg(&c, 101, &stream, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    c.struct_size--;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_ERR_INVALID_SIZE);
    c.struct_size++;
    c.mode |= XIAOTAI_CODEC_JPEG_QUALITY;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    c.mode = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    c.mode = XIAOTAI_CODEC_JPEG_ENCODE;
    c.width = 15;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_ERR_INVALID_ARG);
    c.width = UINT32_MAX - 1;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_ERR_INVALID_SIZE);
    c.width = 16;
    c.format = XIAOTAI_FORMAT_NV12;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(!stream && !alignment);
    c.format = XIAOTAI_FORMAT_YUYV;
    REQUIRE(ops.open_jpeg(&c, 1, &stream, &alignment) == XIAOTAI_OK);
    REQUIRE(stream && alignment == 1 && ops.stream.close(stream, 0) == XIAOTAI_OK);
    REQUIRE(ops.open_jpeg(&c, 100, &stream, &alignment) == XIAOTAI_OK);

    /* Even an unsuccessful encode keeps its buffers until the job is reaped. */
    uint8_t input[512] = {0}, output[512] = {0};
    xiaotai_buffer_t info = {sizeof(info), sizeof(input), 0, sizeof(input), 32, 0, 0, 16, 16};
    xiaotai_job_t *job = NULL;
    fault = JOB_FAILURE;
    REQUIRE(ops.stream.submit(stream, input, &info, NULL, output, sizeof(output), &job) == XIAOTAI_OK);
    REQUIRE(ops.stream.close(stream, 0) == XIAOTAI_ERR_BUSY);
    uint32_t produced = 1;
    xiaotai_err_t result = XIAOTAI_OK;
    REQUIRE(ops.stream.wait(job, 0, &result, &produced) == XIAOTAI_ERR_TIMEOUT);
    REQUIRE(result == XIAOTAI_OK && produced == 1 && stream->held);
    complete(NULL);
    REQUIRE(ops.stream.wait(job, 0, &result, &produced) == XIAOTAI_OK);
    REQUIRE(result == XIAOTAI_ERR_INVALID_RESPONSE && !produced);
    REQUIRE(ops.stream.close(stream, 0) == XIAOTAI_OK);
    fault = NORMAL;
    return 0;
}

enum { AEC_TEST_SAMPLES = 32, AEC_TEST_BYTES = 2 * AEC_TEST_SAMPLES };

static xiaotai_err_t submit_aec(xiaotai_stream_t *stream, const uint8_t *input,
                                const xiaotai_buffer_t *info, const uint8_t *reference,
                                uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    static xiaotai_job_t token;
    if (!input || !reference || !output || !info || !job) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info) || info->bytes != AEC_TEST_BYTES ||
        info->capacity < info->bytes || capacity < info->bytes) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->held) return XIAOTAI_ERR_BUSY;
    stream->held = 1;
    token.owner = stream;
    *job = &token;
    return XIAOTAI_OK;
}

static xiaotai_err_t wait_aec(xiaotai_job_t *job, uint32_t timeout_ms,
                              xiaotai_err_t *result, uint32_t *produced)
{
    const xiaotai_err_t err = wait_job(job, timeout_ms, result, produced);
    if (err == XIAOTAI_OK && *result == XIAOTAI_OK) *produced = AEC_TEST_BYTES;
    return err;
}

static xiaotai_err_t open_aec(const xiaotai_stream_config_t *c, const xiaotai_codec_aec_config_t *a,
                              xiaotai_stream_t **out, uint32_t *alignment, uint32_t *samples)
{
    if (!c || !a || !out || !alignment || !samples) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CODEC_AEC || c->width || c->height || !c->rate_hz || !c->channels ||
        !a->filter_blocks || a->high_performance > 1 || a->suppression > 2)
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->format != XIAOTAI_FORMAT_S16LE || c->channels != 1 || c->rate_hz != 16000 ||
        a->filter_blocks > 8) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t err = stream_open(c, out, alignment);
    if (!err) *samples = AEC_TEST_SAMPLES;
    return err;
}

static int test_aec_config(void)
{
    xiaotai_codec_aec_ops_t ops = {
        {{stream_open, NULL, NULL, submit_aec, wait_aec, cancel_job, stream_close}, NULL}, open_aec
    };
    const uint32_t id = XIAOTAI_CHIP_CODEC;
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 2, 0, XIAOTAI_CODEC_AEC,
                              1024, sizeof(ops.base.stream), &ops};
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    cap.features |= XIAOTAI_CODEC_AEC_CONFIG;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 3;
    const xiaotai_codec_ops_t seven = ops.base.stream;
    const xiaotai_codec_jpeg_ops_t eight = ops.base;
    cap.ops = &seven;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &eight;
    cap.ops_size = sizeof(eight);
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size = sizeof(ops);
    cap.features = XIAOTAI_CODEC_AEC_CONFIG | XIAOTAI_CODEC_DENOISE;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_CODEC_AEC_CONFIG | XIAOTAI_CODEC_AEC;
    ops.open_aec = NULL;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open_aec = open_aec;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_OK);
    cap.features |= XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.base.open_jpeg = open_jpeg;
    REQUIRE(chip_check_cap(&cap, id, 3) == XIAOTAI_OK);

    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1};
    xiaotai_codec_aec_config_t a = {sizeof(a) - 1, 4, 1, 2};
    xiaotai_stream_t *stream = NULL;
    uint32_t alignment = 7, samples = 9;
    REQUIRE(ops.open_aec(&c, &a, &stream, &alignment, &samples) == XIAOTAI_ERR_INVALID_SIZE);
    a.struct_size++;
    a.suppression = 3;
    REQUIRE(ops.open_aec(&c, &a, &stream, &alignment, &samples) == XIAOTAI_ERR_INVALID_ARG);
    a.suppression = 1;
    a.filter_blocks = 0;
    REQUIRE(ops.open_aec(&c, &a, &stream, &alignment, &samples) == XIAOTAI_ERR_INVALID_ARG);
    a.filter_blocks = 4;
    a.high_performance = 2;
    REQUIRE(ops.open_aec(&c, &a, &stream, &alignment, &samples) == XIAOTAI_ERR_INVALID_ARG);
    a.high_performance = 1;
    a.filter_blocks = 9;
    REQUIRE(ops.open_aec(&c, &a, &stream, &alignment, &samples) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(!stream && alignment == 7 && samples == 9);
    a.filter_blocks = 4;
    REQUIRE(ops.open_aec(&c, &a, &stream, &alignment, &samples) == XIAOTAI_OK);
    REQUIRE(stream && alignment == 1 && samples == AEC_TEST_SAMPLES);
    uint8_t mic[AEC_TEST_BYTES] = {0}, ref[AEC_TEST_BYTES] = {0}, clean[AEC_TEST_BYTES] = {0};
    xiaotai_buffer_t info = {sizeof(info), sizeof(mic), 0, 2 * samples, 0, 0, 0, 0, 0};
    xiaotai_job_t *job = NULL;
    const xiaotai_stream_ops_t *io = &ops.base.stream;
    REQUIRE(io->submit(stream, mic, &info, NULL, clean, sizeof(clean), &job) == XIAOTAI_ERR_INVALID_ARG);
    info.bytes -= 2;
    REQUIRE(io->submit(stream, mic, &info, ref, clean, sizeof(clean), &job) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(!job && !stream->held);
    info.bytes += 2;
    REQUIRE(io->submit(stream, mic, &info, ref, clean, sizeof(clean), &job) == XIAOTAI_OK);
    REQUIRE(io->close(stream, 0) == XIAOTAI_ERR_BUSY);
    uint32_t produced = 0;
    xiaotai_err_t result = XIAOTAI_FAIL;
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_ERR_TIMEOUT);
    REQUIRE(io->cancel(job, 0) == XIAOTAI_ERR_TIMEOUT);
    REQUIRE(stream->held && !produced && result == XIAOTAI_FAIL);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK);
    REQUIRE(result == XIAOTAI_OK && produced == sizeof(clean) && !stream->held);
    REQUIRE(ops.base.stream.close(stream, 0) == XIAOTAI_OK);
    return 0;
}

/* One endpoint, one job. Model ownership and completion, not compression. */
enum { H264_LIMIT = 1024 };
static struct {
    xiaotai_stream_t *stream;
    uint8_t *output;
    uint32_t width, height, bytes, force_idr, capacity;
    uint32_t key_interval, remaining;
    int stopping;
    xiaotai_err_t close_error;
} h264;

static xiaotai_err_t open_video(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    if (h264.stream) return XIAOTAI_ERR_BUSY;
    const xiaotai_err_t err = stream_open(c, out, alignment);
    if (err != XIAOTAI_OK) return err;
    h264.stream = *out;
    h264.stopping = 0;
    h264.key_interval = h264.remaining = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_h264(const xiaotai_stream_config_t *c, const xiaotai_codec_h264_config_t *a,
                               xiaotai_stream_t **out, uint32_t *input_alignment, uint32_t *output_alignment)
{
    if (!c || !a || !out || !input_alignment || !output_alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CODEC_H264_ENCODE || c->rate_hz || c->channels || !c->width || !c->height ||
        c->width % 2 || c->height % 2 || a->rows < c->height || a->rows % 2 || !a->fps ||
        !a->key_interval || !a->bitrate_bps || a->min_qp > a->max_qp || a->max_qp > 51 || a->full_range > 1)
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->format != XIAOTAI_FORMAT_YUV420_PAIRED || a->full_range) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (c->width / 2 > H264_LIMIT / 3 / a->rows) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_err_t err = open_video(c, out, input_alignment);
    if (err != XIAOTAI_OK) return err;
    h264.width = c->width;
    h264.height = c->height;
    h264.bytes = c->width / 2 * 3 * a->rows;
    h264.key_interval = a->key_interval;
    *input_alignment = *output_alignment = 2;
    return XIAOTAI_OK;
}

static xiaotai_err_t submit_h264(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *info,
                                 uint32_t force_idr, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    static xiaotai_job_t token;
    if (!s || !input || !info || !output || !job || force_idr > 1) return XIAOTAI_ERR_INVALID_ARG;
    if (s != h264.stream || !h264.key_interval || h264.stopping) return XIAOTAI_ERR_INVALID_STATE;
    if (info->struct_size < sizeof(*info) || info->bytes != h264.bytes || info->capacity < info->bytes ||
        info->capacity > H264_LIMIT || !capacity || capacity > H264_LIMIT || capacity % 2)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (info->width != h264.width || info->height != h264.height || info->x || info->y ||
        info->stride != h264.width / 2 * 3 || (uintptr_t)input % 2 || (uintptr_t)output % 2)
        return XIAOTAI_ERR_INVALID_ARG;
    if (s->held) return XIAOTAI_ERR_BUSY;
    ready = 0;
    h264.force_idr = force_idr;
    h264.output = output;
    h264.capacity = capacity;
    s->held = 1;
    token.owner = s;
    *job = &token;
    return XIAOTAI_OK;
}

static xiaotai_err_t submit_video(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *info,
                                  const uint8_t *reference, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    if (reference) return XIAOTAI_ERR_INVALID_ARG;
    return submit_h264(s, input, info, 0, output, capacity, job);
}

static xiaotai_err_t wait_h264(xiaotai_job_t *job, uint32_t timeout_ms,
                               xiaotai_err_t *result, uint32_t *produced)
{
    /* Synthetic Annex B markers only. No frame data is encoded by this fixture. */
    static const uint8_t key[] = {0, 0, 0, 1, 0x67, 1, 1, 0x80,
                                  0, 0, 0, 1, 0x68, 1, 1, 0x80,
                                  0, 0, 0, 1, 0x65, 1, 1, 0x80};
    static const uint8_t delta[] = {0, 0, 0, 1, 0x41, 1, 1, 0x80};
    const xiaotai_err_t err = wait_job(job, timeout_ms, result, produced);
    if (err != XIAOTAI_OK) return err;
    const int idr = h264.force_idr || !h264.remaining;
    const uint8_t *unit = idr ? key : delta;
    const uint32_t bytes = idr ? sizeof(key) : sizeof(delta);
    if (*result == XIAOTAI_OK && bytes > h264.capacity) *result = XIAOTAI_ERR_INVALID_SIZE;
    if (*result == XIAOTAI_OK) {
        for (uint32_t i = 0; i < bytes; ++i) h264.output[i] = unit[i];
        *produced = bytes;
        h264.remaining = (idr ? h264.key_interval : h264.remaining) - 1;
    } else {
        h264.remaining = 0;
        *produced = 0;
    }
    h264.output = NULL;
    return XIAOTAI_OK;
}

static xiaotai_err_t cancel_h264(xiaotai_job_t *job, uint32_t timeout_ms)
{
    const xiaotai_err_t err = cancel_job(job, timeout_ms);
    if (err == XIAOTAI_OK) {
        h264.remaining = 0;
        h264.output = NULL;
    }
    return err;
}

static xiaotai_err_t close_h264(xiaotai_stream_t *s, uint32_t timeout_ms)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s != h264.stream) return XIAOTAI_ERR_INVALID_STATE;
    h264.stopping = 1;
    if (stream_close(s, timeout_ms) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
    if (h264.close_error) return h264.close_error;
    h264.stream = NULL;
    return XIAOTAI_OK;
}

/* Check start codes and NAL types in the fixture's fixed-size slots. */
static int check_h264_unit(const uint8_t *data, uint32_t bytes, int idr)
{
    static const uint8_t key_types[] = {7, 8, 5}; /* SPS, PPS, IDR */
    REQUIRE(bytes == (idr ? 24U : 8U));
    for (uint32_t i = 0; i < bytes; i += 8) {
        REQUIRE(!data[i] && !data[i + 1] && !data[i + 2] && data[i + 3] == 1);
        const uint32_t type = data[i + 4] & 31U;
        REQUIRE(type == (idr ? key_types[i / 8] : 1U));
    }
    return 0;
}

static int test_h264_cadence(const xiaotai_codec_h264_ops_t *ops, uint32_t interval)
{
    const xiaotai_stream_ops_t *io = &ops->base.base.stream;
    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CODEC_H264_ENCODE, XIAOTAI_FORMAT_YUV420_PAIRED,
                                  16, 14, 0, 0};
    xiaotai_codec_h264_config_t a = {sizeof(a), 16, 15, interval, 400000, 0, 51, 0};
    xiaotai_stream_t *s = NULL;
    uint32_t in = 0, out = 0;
    REQUIRE(ops->open_h264(&c, &a, &s, &in, &out) == XIAOTAI_OK);
    a.key_interval = 0;
    uint16_t raw[192] = {0};
    const xiaotai_buffer_t info = {sizeof(info), sizeof(raw), 1000, sizeof(raw), 24, 0, 0, 16, 14};
    /* Interval 3: periodic at 3, forced at 5, then 8 instead of 6. */
    for (unsigned frame = 0; frame <= 8; ++frame) {
        uint16_t storage[16] = {0};
        uint8_t *coded = (uint8_t *)storage;
        xiaotai_job_t *job = NULL;
        REQUIRE(ops->submit_h264(s, (const uint8_t *)raw, &info, frame == 5, coded, sizeof(storage), &job)
                == XIAOTAI_OK);
        complete(NULL);
        xiaotai_err_t result = XIAOTAI_FAIL;
        uint32_t produced = 0;
        REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
        const int idr = interval == 1 || frame == 0 || frame == 3 || frame == 5 || frame == 8;
        REQUIRE(check_h264_unit(coded, produced, idr) == 0);
    }
    REQUIRE(io->close(s, 0) == XIAOTAI_OK);
    return 0;
}

static int test_h264_config(void)
{
    xiaotai_codec_h264_ops_t ops = {
        {{{open_video, NULL, NULL, submit_video, wait_h264, cancel_h264, close_h264}, NULL}, NULL},
        open_h264, submit_h264
    };
    const xiaotai_stream_ops_t *io = &ops.base.base.stream;
    const xiaotai_codec_ops_t seven = *io;
    const xiaotai_codec_jpeg_ops_t eight = ops.base.base;
    const xiaotai_codec_aec_ops_t nine = ops.base;
    const uint32_t id = XIAOTAI_CHIP_CODEC;
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 3, 0, XIAOTAI_CODEC_H264_ENCODE,
                              H264_LIMIT, sizeof(seven), &seven};
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    cap.features |= XIAOTAI_CODEC_H264_CONFIG;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 4;
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &eight;
    cap.ops_size = sizeof(eight);
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &nine;
    cap.ops_size = sizeof(nine);
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size++;
    cap.features = XIAOTAI_CODEC_H264_CONFIG | XIAOTAI_CODEC_H264_DECODE;
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_CODEC_H264_CONFIG | XIAOTAI_CODEC_H264_ENCODE;
    ops.open_h264 = NULL;
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open_h264 = open_h264;
    ops.submit_h264 = NULL;
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.submit_h264 = submit_h264;
    REQUIRE(chip_check_cap(&cap, id, 4) == XIAOTAI_OK);
    cap.features |= XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 5;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    cap.features &= ~XIAOTAI_CODEC_H264_CONFIG;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_CODEC_H264_CONFIG;
    ops.submit_h264 = NULL;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.submit_h264 = submit_h264;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    REQUIRE(test_h264_cadence(&ops, 3) == 0);
    REQUIRE(test_h264_cadence(&ops, 1) == 0);

    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CODEC_H264_ENCODE, XIAOTAI_FORMAT_YUV420_PAIRED,
                                  16, 14, 0, 0};
    xiaotai_codec_h264_config_t a = {sizeof(a) - 1, 16, 15, 30, 400000, 0, 51, 0};
    xiaotai_stream_t *s = NULL;
    uint32_t in = 7, out = 9;
    REQUIRE(ops.open_h264(&c, NULL, &s, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_SIZE);
    a.struct_size++;
    c.mode |= XIAOTAI_CODEC_H264_CONFIG;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    c.mode = XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    c.mode = XIAOTAI_CODEC_H264_ENCODE;
    a.fps = 0;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    a.fps = 15;
    a.rows = 12;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    a.rows = UINT32_MAX - 1;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_SIZE);
    a.rows = 16;
    a.max_qp++;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    a.max_qp--;
    a.full_range = 1;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(!s && in == 7 && out == 9);
    a.full_range = 0;
    REQUIRE(ops.open_h264(&c, &a, &s, &in, &out) == XIAOTAI_OK && s && in == 2 && out == 2);
    xiaotai_stream_t *other = NULL;
    REQUIRE(ops.open_h264(&c, &a, &other, &in, &out) == XIAOTAI_ERR_BUSY && !other);
    a.rows = c.width = 0; /* Caller can discard configs immediately. */
    uint16_t pixels[193] = {0};
    const uint8_t *raw = (const uint8_t *)pixels;
    uint16_t storage[16] = {0};
    uint8_t *coded = (uint8_t *)storage;
    xiaotai_buffer_t info = {sizeof(info), 384, 1000, 383, 24, 0, 0, 16, 14};
    xiaotai_job_t *job = NULL;
    REQUIRE(ops.submit_h264(s, raw, &info, 0, coded, 32, &job) == XIAOTAI_ERR_INVALID_SIZE);
    info.bytes++;
    REQUIRE(ops.submit_h264(s, raw + 1, &info, 0, coded, 32, &job) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.submit_h264(s, raw, &info, 0, coded, 31, &job) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(ops.submit_h264(s, raw, &info, 0, coded + 1, 30, &job) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.submit_h264(s, raw, &info, 2, coded, 32, &job) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(!job && !s->held);
    xiaotai_err_t result = XIAOTAI_OK;
    uint32_t produced = 1;
    REQUIRE(io->submit(s, raw, &info, NULL, coded, 32, &job) == XIAOTAI_OK);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
    REQUIRE(check_h264_unit(coded, produced, 1) == 0);
    REQUIRE(ops.submit_h264(s, raw, &info, 1, coded, 16, &job) == XIAOTAI_OK);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK);
    REQUIRE(result == XIAOTAI_ERR_INVALID_SIZE && !produced);
    coded[4] = 0;
    REQUIRE(io->submit(s, raw, &info, NULL, coded, 32, &job) == XIAOTAI_OK);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
    REQUIRE(check_h264_unit(coded, produced, 1) == 0);
    REQUIRE(io->submit(s, raw, &info, NULL, coded, 32, &job) == XIAOTAI_OK);
    complete(NULL);
    REQUIRE(io->cancel(job, 0) == XIAOTAI_OK);
    coded[4] = 0;
    REQUIRE(io->submit(s, raw, &info, NULL, coded, 32, &job) == XIAOTAI_OK);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
    REQUIRE(check_h264_unit(coded, produced, 1) == 0);
    REQUIRE(io->submit(s, raw, &info, NULL, coded, 32, &job) == XIAOTAI_OK);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK);
    REQUIRE(check_h264_unit(coded, produced, 0) == 0);
    REQUIRE(ops.submit_h264(s, raw, &info, 1, coded, 32, &job) == XIAOTAI_OK);
    xiaotai_job_t *other_job = NULL;
    REQUIRE(ops.submit_h264(s, raw, &info, 0, coded, 32, &other_job) == XIAOTAI_ERR_BUSY && !other_job);
    REQUIRE(io->close(s, 0) == XIAOTAI_ERR_BUSY);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_ERR_TIMEOUT);
    REQUIRE(io->cancel(job, 0) == XIAOTAI_ERR_TIMEOUT && s->held && produced == 8);
    complete(NULL);
    REQUIRE(io->wait(job, 0, &result, &produced) == XIAOTAI_OK && result == XIAOTAI_OK && produced == 24);
    h264.close_error = XIAOTAI_ERR_TIMEOUT;
    REQUIRE(io->close(s, 0) == XIAOTAI_ERR_TIMEOUT && h264.stream == s);
    h264.close_error = XIAOTAI_FAIL;
    REQUIRE(io->close(s, 0) == XIAOTAI_FAIL && h264.stream == s);
    REQUIRE(ops.submit_h264(s, raw, &info, 0, coded, 32, &job) == XIAOTAI_ERR_INVALID_STATE);
    h264.close_error = XIAOTAI_OK;
    REQUIRE(io->close(s, 0) == XIAOTAI_OK && !h264.stream);
    c.width = 16;
    c.format = XIAOTAI_FORMAT_YUYV;
    REQUIRE(io->open(&c, &s, &in) == XIAOTAI_OK);
    job = NULL;
    REQUIRE(ops.submit_h264(s, raw, &info, 1, coded, 32, &job) == XIAOTAI_ERR_INVALID_STATE);
    REQUIRE(!job && !s->held);
    REQUIRE(io->close(s, 0) == XIAOTAI_OK);
    return 0;
}

static int test_stream(void)
{
    xiaotai_stream_ops_t ops = {stream_open, acquire, release, submit, wait_job, cancel_job, stream_close};
    const uint32_t id = XIAOTAI_CHIP_PCM;
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 0, 0, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK,
                              16, sizeof(ops), &ops};
    chip_stream_fixture_t f = {
        {sizeof(f.config), 0, XIAOTAI_PCM_CAPTURE, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1},
        {sizeof(f.info), 2, 0, 2, 0, 0, 0, 0, 0}, payload, NULL, NULL, 0, &returned, count_value, complete, XIAOTAI_OK
    };
    REQUIRE(chip_check_stream(&cap, id, &f, 0) == 0);
    fault = EARLY_CLOSE;
    REQUIRE(chip_check_stream(&cap, id, &f, 0) != 0);
    fault = NORMAL;
    f.config.mode = XIAOTAI_PCM_PLAYBACK;
    REQUIRE(chip_check_stream(&cap, id, &f, 0) == 0);
    REQUIRE(chip_check_stream(&cap, id, &f, 1) == 0);
    uint8_t output[sizeof(payload)] = {0};
    chip_stream_fixture_t transform = f;
    transform.config.mode = XIAOTAI_CODEC_DENOISE;
    transform.output = output;
    transform.capacity = sizeof(output);
    transform.expected_result = XIAOTAI_ERR_INVALID_RESPONSE;
    xiaotai_chip_cap_t codec = cap;
    codec.id = XIAOTAI_CHIP_CODEC;
    codec.features = XIAOTAI_CODEC_ROTATE90_COVER;
    REQUIRE(chip_check_cap(&codec, codec.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    codec.minor = 1;
    REQUIRE(chip_check_cap(&codec, codec.id, 1) == XIAOTAI_OK);
    ops.cancel = NULL;
    REQUIRE(chip_check_cap(&codec, codec.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.cancel = cancel_job;
    codec.minor = 2;
    codec.features = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY;
    REQUIRE(chip_check_cap(&codec, codec.id, 2) == XIAOTAI_ERR_INVALID_SIZE);
    codec.minor = 0;
    codec.features = XIAOTAI_CODEC_DENOISE;
    REQUIRE(chip_check_cap(&codec, codec.id, 0) == XIAOTAI_OK);
    REQUIRE(chip_check_cap(&codec, codec.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    fault = JOB_FAILURE;
    REQUIRE(chip_check_stream(&codec, codec.id, &transform, 0) == 0);
    fault = BAD_PRODUCED;
    REQUIRE(chip_check_stream(&codec, codec.id, &transform, 0) != 0);
    fault = ON_COMPLETE;
    REQUIRE(chip_check_stream(&cap, id, &f, 0) != 0);
    REQUIRE(chip_check_stream(&cap, id, &f, 1) != 0);
    fault = EARLY_RETURN;
    REQUIRE(chip_check_stream(&cap, id, &f, 0) != 0);
    fault = DOUBLE_RETURN;
    REQUIRE(chip_check_stream(&cap, id, &f, 1) != 0);
    cap.features = 0;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK;
    ops.release = NULL;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_PCM_PLAYBACK;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    ops.cancel = NULL;
    REQUIRE(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.id = XIAOTAI_CHIP_DISPLAY;
    cap.features = XIAOTAI_DISPLAY_REGION;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.id = XIAOTAI_CHIP_CAMERA;
    cap.features = XIAOTAI_CAMERA_CAPTURE;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.id = XIAOTAI_CHIP_CODEC;
    cap.features = XIAOTAI_CODEC_AEC;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}

/* Signature fixtures only. No radio, microphone or memory is claimed. */
static xiaotai_err_t ble_open(xiaotai_ble_provision_t **out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ble_receive(xiaotai_ble_provision_t *ble, xiaotai_ble_request_t *request,
                                 uint32_t timeout_ms)
{
    (void)ble; (void)request; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ble_reply(xiaotai_ble_provision_t *ble, uint32_t request_id,
                               uint32_t result, uint32_t timeout_ms)
{
    (void)ble; (void)request_id; (void)result; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ble_close(xiaotai_ble_provision_t *ble, uint32_t timeout_ms)
{
    (void)ble; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t kws_start(uint32_t endpoint, uint32_t generation, xiaotai_kws_detected_t detected,
                               void *ctx, xiaotai_kws_t **out)
{
    (void)endpoint; (void)generation; (void)detected; (void)ctx; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t kws_stop(xiaotai_kws_t *kws, uint32_t timeout_ms)
{
    (void)kws; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t snapshot(uint32_t endpoint, uint32_t mask, uint32_t *ready)
{
    (void)endpoint; (void)mask; (void)ready;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t watch(uint32_t endpoint, uint32_t mask, uint32_t generation,
                           xiaotai_audio_ready_fn_t notify, void *ctx, xiaotai_audio_watch_t **out)
{
    (void)endpoint; (void)mask; (void)generation; (void)notify; (void)ctx; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t unwatch(xiaotai_audio_watch_t *handle, uint32_t timeout_ms)
{
    (void)handle; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t dsi_open(uint32_t endpoint, xiaotai_dsi_t **out)
{
    (void)endpoint; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t dsi_write(xiaotai_dsi_t *bus, uint8_t command, const uint8_t *params,
                               uint32_t bytes, uint32_t timeout_ms)
{
    (void)bus; (void)command; (void)params; (void)bytes; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t dsi_close(xiaotai_dsi_t *bus)
{
    (void)bus;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t gpio_open(uint32_t pin, uint32_t direction, uint32_t initial,
                               uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)pin; (void)direction; (void)initial; (void)timeout_ms; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t gpio_read(xiaotai_gpio_t *pin, uint32_t *level, uint32_t timeout_ms)
{
    (void)pin; (void)level; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t gpio_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t timeout_ms)
{
    (void)pin; (void)level; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t gpio_close(xiaotai_gpio_t *pin)
{
    (void)pin;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static int test_gpio_pull(void)
{
    const xiaotai_gpio_ops_t ops = {gpio_open, gpio_read, gpio_write, NULL, NULL, gpio_close, NULL, NULL};
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_GPIO, 1, 0, 0, 0, 0, sizeof(ops), &ops};
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    cap.features = XIAOTAI_GPIO_PULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = XIAOTAI_GPIO_API_VERSION_MINOR;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_OK);
    cap.features = 0;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_OK);
    return 0;
}

static xiaotai_err_t get_str(const char *partition, const char *space, const char *key,
                             char *out, size_t capacity, uint32_t timeout_ms)
{
    (void)partition; (void)space; (void)key; (void)out; (void)capacity; (void)timeout_ms;
    return XIAOTAI_ERR_NOT_FOUND;
}

/* Type and discovery fixtures only. No platform digest implementation here. */
static xiaotai_err_t hash_handle(xiaotai_hash_t **owner)
{
    (void)owner;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t hash_update(xiaotai_hash_t *handle, const void *data, uint32_t bytes)
{
    (void)handle; (void)data; (void)bytes;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t hash_finish(xiaotai_hash_t **owner, uint8_t out[XIAOTAI_SHA256_BYTES])
{
    (void)owner; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t cache_clean(const void *data, uint32_t bytes)
{
    return data && bytes ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t cache_invalidate(void *data, uint32_t bytes)
{
    return data && bytes ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static int test_cache_cap(void)
{
    xiaotai_cache_ops_t ops = {cache_clean, cache_invalidate};
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_CACHE, 1, 0, 0,
                              XIAOTAI_CACHE_BULK, 64, sizeof(ops), &ops};
    REQUIRE(query(cap.id) == NULL);
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_CACHE_PARTIAL_CLEAN;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_CACHE_BULK;
    cap.limit = 0;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 96;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 128;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    --cap.ops_size;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    ++cap.ops_size;
    ops.clean = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.clean = cache_clean;
    ops.invalidate = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}

static int test_hash_cap(void)
{
    const xiaotai_hash_ops_t full = {hash_handle, hash_update, hash_finish, hash_handle};
    xiaotai_hash_ops_t ops = full;
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_HASH, 1, 0, 0,
                              XIAOTAI_HASH_SHA256, 4096, sizeof(ops), &ops};
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    --cap.ops_size;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    ++cap.ops_size;
    cap.features = 0;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_HASH_SHA256;
    cap.limit = 0;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 1;
    for (unsigned i = 0; i < 4; ++i) {
        ops = full;
        if (i == 0) ops.begin = NULL;
        if (i == 1) ops.update = NULL;
        if (i == 2) ops.finish = NULL;
        if (i == 3) ops.abort = NULL;
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    return 0;
}

static xiaotai_err_t ota_begin(uint32_t bytes, const uint8_t digest[32], xiaotai_ota_t **out)
{
    (void)bytes; (void)digest; (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ota_write(xiaotai_ota_t *h, uint32_t off, const uint8_t *data, uint32_t n, uint32_t ms)
{
    (void)h; (void)off; (void)data; (void)n; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ota_verify(xiaotai_ota_t *h, uint32_t ms)
{
    (void)h; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ota_end(xiaotai_ota_t *h)
{
    (void)h;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ota_query(uint32_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t ota_observe(xiaotai_ota_observation_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static int test_ota_observe_cap(void)
{
    xiaotai_ota_observe_ops_t ops = {
        {{ota_begin, ota_write, ota_verify, ota_end, ota_end, ota_query, NULL, NULL}, NULL},
        ota_observe
    };
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_OTA, 1, 1, 0, XIAOTAI_OTA_OBSERVE,
                              4096, sizeof(ops), &ops};
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 2;
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size = sizeof(ops);
    REQUIRE(chip_check_cap(&cap, cap.id, 2) == XIAOTAI_OK);
    cap.features |= XIAOTAI_OTA_SLOT_BYTES;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.slot.slot_bytes = ota_query;
    REQUIRE(chip_check_cap(&cap, cap.id, 2) == XIAOTAI_OK);
    ops.observe = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_OTA_SLOT_BYTES;
    cap.ops_size = sizeof(ops.slot);
    cap.ops = &ops.slot;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    return 0;
}

static int test_ota_slot_cap(void)
{
    xiaotai_ota_slot_ops_t ops = {{ota_begin, ota_write, ota_verify, ota_end, ota_end, ota_query, NULL, NULL},
                                  ota_query};
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_OTA, 1, 0, 0, 0, 4096, sizeof(ops.ota), &ops.ota};
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    cap.features = XIAOTAI_OTA_SLOT_BYTES;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 1;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops);
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_OK);
    ops.slot_bytes = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = 0;
    cap.ops_size = sizeof(ops.ota);
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    return 0;
}

static int test_optional_caps(void)
{
    xiaotai_ble_provision_ops_t ble = {ble_open, ble_receive, ble_reply, ble_close};
    xiaotai_kws_ops_t kws = {kws_start, kws_stop};
    xiaotai_audio_ready_ops_t ready = {snapshot, watch, unwatch};
    xiaotai_dsi_ops_t dsi = {dsi_open, dsi_write, dsi_close};
    xiaotai_kv_ro_ops_t kv_ro = {get_str};
    xiaotai_chip_cap_t caps[] = {
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_BLE_PROVISION, 1, 0, 0, 0, 1, sizeof(ble), &ble},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_KWS, 1, 0, 0, 0, 1, sizeof(kws), &kws},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_AUDIO_READY, 1, 0, 0,
         XIAOTAI_AUDIO_READY_CAPTURE, 1, sizeof(ready), &ready},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DSI, 1, 0, 0, 0, 64, sizeof(dsi), &dsi},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_KV_RO, 1, 0, 0, 0, 64, sizeof(kv_ro), &kv_ro}
    };
    for (unsigned i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) {
        xiaotai_chip_cap_t cap = caps[i];
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
        REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
        cap.limit = 0;
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
        cap.limit = 1;
        --cap.ops_size;
        REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    }
    kv_ro.get_str = NULL;
    REQUIRE(chip_check_cap(&caps[4], caps[4].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    dsi.write_dcs = NULL;
    REQUIRE(chip_check_cap(&caps[3], caps[3].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ble.reply = NULL;
    kws.stop = NULL;
    caps[2].features = 0;
    REQUIRE(chip_check_cap(&caps[0], caps[0].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(chip_check_cap(&caps[1], caps[1].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(chip_check_cap(&caps[2], caps[2].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    caps[2].features = XIAOTAI_AUDIO_READY_PLAYBACK | XIAOTAI_AUDIO_READY_MEMORY;
    ready.unwatch = NULL;
    REQUIRE(chip_check_cap(&caps[2], caps[2].id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}

struct xiaotai_tensor { uint8_t value; };

static xiaotai_err_t tensor_open(uint32_t endpoint, xiaotai_tensor_t **out, xiaotai_tensor_layout_t *layout)
{
    if (!out || !layout) return XIAOTAI_ERR_INVALID_ARG;
    if (layout->struct_size < XIAOTAI_TENSOR_LAYOUT_V1_SIZE) return XIAOTAI_ERR_INVALID_SIZE;
    if (endpoint) return XIAOTAI_ERR_NOT_FOUND;
    static struct xiaotai_tensor model;
    static const xiaotai_tensor_desc_t desc = {XIAOTAI_TENSOR_U8, {1, 0, 0, 0}, 0, 1, 0, 0};
    layout->input = desc;
    layout->outputs = &desc;
    layout->writable = &model.value;
    layout->output_count = 1;
    *out = &model;
    return XIAOTAI_OK;
}

static xiaotai_err_t tensor_run(xiaotai_tensor_t *model, const void **outputs, uint32_t count)
{
    if (!model || !outputs) return XIAOTAI_ERR_INVALID_ARG;
    if (count != 1) return XIAOTAI_ERR_INVALID_SIZE;
    outputs[0] = &model->value;
    return XIAOTAI_OK;
}

static xiaotai_err_t tensor_close(xiaotai_tensor_t *model)
{
    return model ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static int test_tensor(void)
{
    xiaotai_tensor_ops_t ops = {tensor_open, tensor_run, tensor_close};
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_TENSOR, 1, 0, 0, 0, 2, sizeof(ops), &ops};
    xiaotai_tensor_t *model = NULL;
    static struct extended_layout {
        xiaotai_tensor_layout_t layout;
        uint32_t tail;
    } storage;
    xiaotai_tensor_layout_t *layout = &storage.layout;
    storage.tail = 0x12345678U;
    layout->struct_size = XIAOTAI_TENSOR_LAYOUT_V1_SIZE - 1;
    layout->output_count = 73;
    REQUIRE(ops.open(0, NULL, layout) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.open(0, &model, NULL) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.open(0, &model, layout) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(!model && layout->output_count == 73 && layout->struct_size == XIAOTAI_TENSOR_LAYOUT_V1_SIZE - 1);
    layout->struct_size = sizeof(uint32_t);
    REQUIRE(ops.open(1, &model, layout) == XIAOTAI_ERR_INVALID_SIZE);
    REQUIRE(!model && layout->output_count == 73 && layout->struct_size == sizeof(uint32_t));
    layout->struct_size = sizeof(storage);
    REQUIRE(ops.open(1, &model, layout) == XIAOTAI_ERR_NOT_FOUND);
    REQUIRE(!model && layout->output_count == 73);
    REQUIRE(ops.open(0, &model, layout) == XIAOTAI_OK);
    REQUIRE(model && layout->output_count == 1 && layout->writable && layout->outputs);
    REQUIRE(!layout->reserved && !layout->work_used && !layout->work_capacity);
    const void *values[1] = {NULL};
    REQUIRE(ops.run(model, values, 0) == XIAOTAI_ERR_INVALID_SIZE && !values[0]);
    REQUIRE(ops.run(model, values, 1) == XIAOTAI_OK && values[0]);
    REQUIRE(ops.close(model) == XIAOTAI_OK);
    REQUIRE(layout->struct_size == sizeof(storage) && storage.tail == 0x12345678U);
    REQUIRE(query(XIAOTAI_CHIP_TENSOR) == NULL); /* Optional for existing chips. */
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    --cap.ops_size;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    ++cap.ops_size;
    cap.limit = 0;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 2;
    ops.open = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open = tensor_open;
    ops.run = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.run = tensor_run;
    ops.close = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}

static xiaotai_err_t pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    (void)pin;
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t pwm_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty,
                             uint32_t *actual_hz, uint32_t *actual_ppm)
{
    (void)d;
    (void)hz;
    (void)duty;
    (void)actual_hz;
    (void)actual_ppm;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t pwm_close(xiaotai_pwm_t *d)
{
    (void)d;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t pwm_open_config(uint32_t pin, const xiaotai_pwm_config_t *cfg, xiaotai_pwm_t **out)
{
    (void)cfg;
    return pwm_open(pin, out);
}
static xiaotai_err_t pwm_close_at(xiaotai_pwm_t *d, uint32_t level)
{
    (void)level;
    return pwm_close(d);
}

static int test_pwm_cap(void)
{
    const xiaotai_pwm_ops_t legacy = {pwm_open, pwm_set, pwm_close};
    xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_PWM, 1, 0, 0, 0, 40000, sizeof(legacy), &legacy};
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_OK);
    cap.minor = 1;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_OK);
    cap.minor = 0;
    cap.features = XIAOTAI_PWM_CONFIG;
    REQUIRE(chip_check_cap(&cap, cap.id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 1;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_INVALID_SIZE);
    xiaotai_pwm_config_ops_t ops = {legacy, pwm_open_config, pwm_close_at};
    cap.ops = &ops;
    cap.ops_size = sizeof(legacy) + sizeof(void *);
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size = sizeof(ops) - 1;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size = sizeof(ops);
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_OK);
    cap.limit = 0;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 40000;
    ops.base.open = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.base.open = pwm_open;
    ops.base.set = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.base.set = pwm_set;
    ops.base.close = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.base.close = pwm_close;
    ops.open_config = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open_config = pwm_open_config;
    ops.close_at = NULL;
    REQUIRE(chip_check_cap(&cap, cap.id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}

int main(void)
{
    xiaotai_chip_query_t lookup = query;
    REQUIRE(chip_check_cap(lookup(XIAOTAI_CHIP_DISCOVERY), XIAOTAI_CHIP_DISCOVERY, 0) == XIAOTAI_OK);
    REQUIRE(lookup(UINT32_MAX) == NULL);
    REQUIRE(lookup(XIAOTAI_CHIP_SLEEP) == NULL);
    REQUIRE(lookup(XIAOTAI_CHIP_KV_RO) == NULL);
    REQUIRE(lookup(XIAOTAI_CHIP_HASH) == NULL);
    REQUIRE(test_cache_cap() == 0);
    REQUIRE(test_hash_cap() == 0);
    REQUIRE(test_gpio_pull() == 0);
    REQUIRE(test_pwm_cap() == 0);
    REQUIRE(test_optional_caps() == 0);
    REQUIRE(test_ota_slot_cap() == 0);
    REQUIRE(test_ota_observe_cap() == 0);
    REQUIRE(test_i2c() == 0);
    REQUIRE(test_spi() == 0);
    REQUIRE(test_spi_panel() == 0);
    REQUIRE(test_jpeg_quality() == 0);
    REQUIRE(test_aec_config() == 0);
    REQUIRE(test_h264_config() == 0);
    REQUIRE(test_stream() == 0);
    REQUIRE(test_controls() == 0);
    REQUIRE(test_camera_csi() == 0);
    REQUIRE(test_tensor() == 0);
    return 0;
}
