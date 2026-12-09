#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_bus.h"
#include "esp_err.h"
#include "xiaotai_board_audio.h"
#include "xiaotai_board_camera.h"

/* Media-specific board operations; I2C/selection controls live in board_bus.h. */
esp_err_t cores3_camera_init(void);
void cores3_camera_stop(void);
esp_err_t cores3_audio_init(void);
bool cores3_audio_ready(void);
xiaotai_board_audio_format_t cores3_audio_format(void);
esp_err_t cores3_audio_capture(int16_t *samples, size_t bytes);
esp_err_t cores3_audio_play(const int16_t *samples, size_t bytes);
esp_err_t cores3_audio_set_volume(unsigned percent);
esp_err_t cores3_audio_set_muted(bool muted);
const xiaotai_board_audio_adapter_t *cores3_audio_adapter(void);
const xiaotai_board_camera_adapter_t *cores3_camera_adapter(void);

/* Compatibility names consumed by the existing shared S3 components. */
#define szpi_board_audio_adapter cores3_audio_adapter
#define szpi_board_audio_capture cores3_audio_capture
#define szpi_board_audio_format cores3_audio_format
#define szpi_board_audio_init cores3_audio_init
#define szpi_board_audio_play cores3_audio_play
#define szpi_board_audio_ready cores3_audio_ready
#define szpi_board_audio_set_muted cores3_audio_set_muted
#define szpi_board_audio_set_volume cores3_audio_set_volume
#define szpi_board_camera_adapter cores3_camera_adapter
#define szpi_board_camera_init cores3_camera_init
#define szpi_board_camera_stop cores3_camera_stop
