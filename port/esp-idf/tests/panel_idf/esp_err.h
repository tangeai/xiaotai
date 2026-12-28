// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef int esp_err_t;
enum {
    ESP_FAIL = -1,
    ESP_OK = 0,
    ESP_ERR_NO_MEM,
    ESP_ERR_INVALID_ARG,
    ESP_ERR_INVALID_STATE,
    ESP_ERR_TIMEOUT,
    ESP_ERR_NOT_FOUND,
    ESP_ERR_NOT_SUPPORTED,
    ESP_ERR_INVALID_RESPONSE,
};
