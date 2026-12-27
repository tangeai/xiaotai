// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define CONFIG_XTAL_FREQ 40
#define LEDC_TIMER_MAX 4
#define LEDC_CHANNEL_MAX 8
#define SOC_LEDC_TIMER_BIT_WIDTH 14

typedef enum {
    LEDC_LOW_SPEED_MODE = 0,
} ledc_mode_t;

typedef enum {
    LEDC_USE_XTAL_CLK = 0,
} ledc_clk_cfg_t;

typedef struct {
    ledc_mode_t speed_mode;
    uint32_t timer_num;
    uint32_t freq_hz;
    uint32_t duty_resolution;
    ledc_clk_cfg_t clk_cfg;
    bool deconfigure;
} ledc_timer_config_t;

typedef struct {
    ledc_mode_t speed_mode;
    uint32_t timer_sel;
    uint32_t channel;
    int gpio_num;
    uint32_t duty;
    struct { unsigned output_invert : 1; } flags;
    bool deconfigure;
} ledc_channel_config_t;

esp_err_t ledc_timer_pause(ledc_mode_t speed_mode, uint32_t timer_sel);
esp_err_t ledc_timer_config(const ledc_timer_config_t *timer_conf);
esp_err_t ledc_channel_config(const ledc_channel_config_t *ledc_conf);
esp_err_t ledc_set_duty(ledc_mode_t speed_mode, uint32_t channel, uint32_t duty);
esp_err_t ledc_update_duty(ledc_mode_t speed_mode, uint32_t channel);
esp_err_t ledc_stop(ledc_mode_t speed_mode, uint32_t channel, uint32_t idle_level);
uint32_t ledc_get_freq(ledc_mode_t speed_mode, uint32_t timer_num);
