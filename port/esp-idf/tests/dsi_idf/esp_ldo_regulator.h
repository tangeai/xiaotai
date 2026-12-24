// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "esp_err.h"

typedef struct ldo_regulator_channel_t *esp_ldo_channel_handle_t;

typedef struct {
    int chan_id;
    int voltage_mv;
    uint32_t voltage_stable_delay_us;
    struct {
        uint32_t adjustable : 1;
        uint32_t owned_by_hw : 1;
    } flags;
} esp_ldo_channel_config_t;

esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *out_handle);
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t chan);
