// SPDX-License-Identifier: MIT
#include "xiaotai/port/console.h"

/* Link probe only. Do not flash this image over a board's factory layout. */
void app_main(void)
{
    if (xiaotai_console_open(NULL) != XIAOTAI_OK) return;
    char data[32];
    size_t n = xiaotai_console_read(data, sizeof(data), 10);
    (void)xiaotai_console_write(n ? data : "ready\n", n ? n : 6);
}
