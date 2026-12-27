// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef int esp_err_t;
enum { ESP_FAIL = -1, ESP_OK = 0, ESP_ERR_NO_MEM = 0x101, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE,
       ESP_ERR_TIMEOUT = 0x107, ESP_ERR_NOT_SUPPORTED = 0x106 };
enum { GPIO_MODE_OUTPUT = 1 };
typedef struct { uint64_t pin_bit_mask; int mode; } gpio_config_t;
esp_err_t gpio_config(const gpio_config_t *config);
esp_err_t gpio_set_level(int pin, uint32_t level);
