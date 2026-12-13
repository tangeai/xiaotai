#include "xiaotai_log.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

static atomic_int threshold = LOG_BUSINESS;
static xiaotai_log_sink_t output;

void xiaotai_log_install(xiaotai_log_sink_t sink)
{
    output = sink;
}

void xiaotai_log_level(int level)
{
    threshold = level;
}

void xiaotai_log(int level, const char *tag, const char *format, ...)
{
    if (!output || level <= LOG_OFF || level > threshold) return;
    char text[192];
    int n = snprintf(text, sizeof(text), "%s: ", tag);
    if (n < 0 || n >= (int)sizeof(text)) return;
    va_list args;
    va_start(args, format);
    vsnprintf(text + n, sizeof(text) - n, format, args);
    va_end(args);
    output(level, text);
}
