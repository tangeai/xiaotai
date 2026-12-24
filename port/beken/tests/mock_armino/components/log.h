// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>

void bk_set_printf_enable(int enable);
void bk_set_printf_sync(int enable);

#define BK_LOG_RAW(fmt, ...) do { (void)fprintf(stderr, fmt, ##__VA_ARGS__); } while (0)
