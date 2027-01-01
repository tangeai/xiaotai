// SPDX-License-Identifier: MIT
#pragma once

void dsi_test_record_log_error(const char *tag, const char *fmt, ...);
void dsi_test_record_warning(const char *tag, const char *fmt, ...);
#define ESP_LOGW(tag, ...) dsi_test_record_warning((tag), __VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) dsi_test_record_log_error((tag), (fmt), ##__VA_ARGS__)
