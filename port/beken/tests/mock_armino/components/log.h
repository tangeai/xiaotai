// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>

#define BK_LOG_RAW(fmt, ...) do { (void)fprintf(stderr, fmt, ##__VA_ARGS__); } while (0)
#define BK_LOGI(tag, fmt, ...) do { (void)fprintf(stderr, "[I][%s] " fmt, tag, ##__VA_ARGS__); } while (0)
#define BK_LOGW(tag, fmt, ...) do { (void)fprintf(stderr, "[W][%s] " fmt, tag, ##__VA_ARGS__); } while (0)
#define BK_LOGE(tag, fmt, ...) do { (void)fprintf(stderr, "[E][%s] " fmt, tag, ##__VA_ARGS__); } while (0)
