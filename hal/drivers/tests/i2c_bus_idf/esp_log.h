// SPDX-License-Identifier: MIT
#pragma once
typedef int esp_log_level_t;
#define ESP_LOG_ERROR 1
#define esp_log_level_get(tag) ((void)(tag), ESP_LOG_ERROR)
#define esp_log_level_set(tag, level) ((void)(tag), (void)(level))
void test_esp_log_error_note(const char *tag);
#define ESP_LOGE(tag, ...) test_esp_log_error_note(tag)
