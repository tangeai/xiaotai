// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "driver/gpio.h"

enum {
    LEDC_LOW_SPEED_MODE = 0,
    LEDC_TIMER_8_BIT = 8,
    LEDC_TIMER_10_BIT = 10,
    LEDC_AUTO_CLK = 0,
};

typedef struct {
    int speed_mode;
    int duty_resolution;
    int timer_num;
    uint32_t freq_hz;
    int clk_cfg;
} ledc_timer_config_t;

typedef struct {
    int gpio_num;
    int speed_mode;
    int channel;
    int timer_sel;
    uint32_t duty;
    int hpoint;
    struct {
        unsigned int output_invert : 1;
    } flags;
} ledc_channel_config_t;

esp_err_t ledc_timer_config(const ledc_timer_config_t *config);
esp_err_t ledc_channel_config(const ledc_channel_config_t *config);
esp_err_t ledc_set_duty(int speed_mode, int channel, uint32_t duty);
esp_err_t ledc_update_duty(int speed_mode, int channel);
esp_err_t ledc_stop(int speed_mode, int channel, uint32_t idle_level);
