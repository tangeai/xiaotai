#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "xiaotai_board_audio.h"

const xiaotai_board_audio_adapter_t *phone_board_audio_adapter(void);

/* Existing S3 media board hook names. OLED owns its I2C bus separately. */
#define szpi_board_audio_adapter phone_board_audio_adapter

static inline esp_err_t szpi_board_init(void) { return ESP_OK; }
static inline i2c_master_bus_handle_t szpi_board_i2c_bus(void) { return NULL; }
static inline esp_err_t szpi_board_select_lcd(bool selected)
{
    (void)selected;
    return ESP_ERR_NOT_SUPPORTED;
}

/* The PR wiring exposes no controllable amplifier enable. */
static inline esp_err_t szpi_board_power_amplifier(bool enabled)
{
    (void)enabled;
    return ESP_OK;
}
