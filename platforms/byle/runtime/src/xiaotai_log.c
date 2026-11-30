/* XiaoTai application log on Byle: PA6 UART, level-filtered. */
#include "xiaotai_log.h"

#include <stdio.h>

static int s_level = XIAOTAI_LOG_INFO;

int xiaotai_log_set_level(int level)
{
    if (level < XIAOTAI_LOG_NONE || level > XIAOTAI_LOG_DEBUG) return -2;
    s_level = level;
    return 0;
}

int xiaotai_log_get_level(void)
{
    return s_level;
}

void xiaotai_log_write(int level, const char *tag, const char *fmt, ...)
{
    if (level > s_level) return;
    va_list args;
    char message[512];
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    printf("[%s] %s", tag == NULL ? "xiaotai" : tag, message);
}

void bk_printf_raw_nonblock(int level, const char *tag, const char *fmt, ...)
{
    if (level > s_level) return;
    va_list args;
    char message[512];
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    printf("[%s] %s", tag == NULL ? "tirtc" : tag, message);
}
