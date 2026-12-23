// SPDX-License-Identifier: MIT
#pragma once
typedef int esp_log_level_t;
#define ESP_LOG_ERROR 1
#define esp_log_level_get(tag) ESP_LOG_ERROR
#define esp_log_level_set(tag, level) ((void)(level))
#define ESP_LOGE(tag, ...) ((void)(tag))
