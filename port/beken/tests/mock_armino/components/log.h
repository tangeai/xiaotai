// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>

#define BK_LOG_RAW(fmt, ...) do { (void)fprintf(stderr, fmt, ##__VA_ARGS__); } while (0)
#define BK_LOGI(tag, fmt, ...) do { (void)fprintf(stderr, "[I][%s] " fmt, tag, ##__VA_ARGS__); } while (0)
#ifdef XIAOTAI_BK_MOCK_SOCK_IO
void bk_mock_log_warn(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define BK_LOGW bk_mock_log_warn
#else
#define BK_LOGW(tag, fmt, ...) do { (void)fprintf(stderr, "[W][%s] " fmt, tag, ##__VA_ARGS__); } while (0)
#endif
#define BK_LOGE(tag, fmt, ...) do { (void)fprintf(stderr, "[E][%s] " fmt, tag, ##__VA_ARGS__); } while (0)
