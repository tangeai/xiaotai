#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum { LOG_OFF, LOG_FAILURE, LOG_WARNING_EVENT, LOG_BUSINESS, LOG_DEVELOPMENT };
#define XT_PLATFORM "platform_client"
#define XT_RUNTIME "starter_runtime"
#define XT_RTC "starter_tirtc"
#define XT_MEDIA "starter_media"
#define XT_PRODUCT "starter_product"

/* Install once before starting workers. Only fixed event formats, local labels
 * and numeric results belong here. Never forward vendor or network text. */
typedef void (*xiaotai_log_sink_t)(int level, const char *message);
void xiaotai_log_install(xiaotai_log_sink_t sink);
void xiaotai_log_level(int level);
void xiaotai_log(int level, const char *tag, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

#ifdef __cplusplus
}
#endif
