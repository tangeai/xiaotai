// SPDX-License-Identifier: MIT
#pragma once
#include <stdarg.h>
#include <stdint.h>

typedef void *tgtrp_connection;
enum { TGTRP_LOG_FLAG_STAT = 0x100 };
void tgtrp_set_log_callback(void (*)(const char *, va_list));
void tgtrp_set_log_level(int);
