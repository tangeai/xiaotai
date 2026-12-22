#ifndef XIAOTAI_LOG_H
#define XIAOTAI_LOG_H

#include <stdarg.h>

/* Log levels mirror the Beken values used by the product code. */
#define XIAOTAI_LOG_NONE 0
#define XIAOTAI_LOG_ERROR 1
#define XIAOTAI_LOG_WARN 2
#define XIAOTAI_LOG_INFO 3
#define XIAOTAI_LOG_DEBUG 4

#ifndef BK_LOG_NONE
#define BK_LOG_NONE XIAOTAI_LOG_NONE
#define BK_LOG_ERROR XIAOTAI_LOG_ERROR
#define BK_LOG_WARN XIAOTAI_LOG_WARN
#define BK_LOG_INFO XIAOTAI_LOG_INFO
#define BK_LOG_DEBUG XIAOTAI_LOG_DEBUG
#endif

int xiaotai_log_set_level(int level);
int xiaotai_log_get_level(void);
void xiaotai_log_write(int level, const char *tag, const char *fmt, ...);
/* Initialize once before SDK workers start. Runtime producers publish fixed
 * slots with try-CAS; only the control task flushes at most two slots per turn. */
void xiaotai_log_init_deferred(void);
void xiaotai_log_flush(void);
unsigned xiaotai_log_dropped(void);
/* 1: accepted (or disabled by level); 0: slots busy, caller retains its line.
 * No spin, allocation, wait or drop increment on retryable backpressure. */
int xiaotai_log_try_write(int level, const char *tag, const char *fmt, ...);
void bk_printf_raw_nonblock(int level, const char *tag, const char *fmt, ...);

#define BK_LOGE(tag, fmt, ...) xiaotai_log_write(XIAOTAI_LOG_ERROR, tag, fmt, ##__VA_ARGS__)
#define BK_LOGW(tag, fmt, ...) xiaotai_log_write(XIAOTAI_LOG_WARN, tag, fmt, ##__VA_ARGS__)
#define BK_LOGI(tag, fmt, ...) xiaotai_log_write(XIAOTAI_LOG_INFO, tag, fmt, ##__VA_ARGS__)
#define BK_LOGD(tag, fmt, ...) xiaotai_log_write(XIAOTAI_LOG_DEBUG, tag, fmt, ##__VA_ARGS__)
#define BK_LOGV(tag, fmt, ...) ((void)0)

#endif
