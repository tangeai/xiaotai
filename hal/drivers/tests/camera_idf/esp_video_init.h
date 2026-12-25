// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    struct {
        bool init_sccb;
        i2c_master_bus_handle_t i2c_handle;
        uint32_t freq;
    } sccb_config;
    int reset_pin;
    int pwdn_pin;
} esp_video_init_csi_config_t;

typedef struct {
    const esp_video_init_csi_config_t *csi;
} esp_video_init_config_t;

esp_err_t esp_video_init(const esp_video_init_config_t *config);
