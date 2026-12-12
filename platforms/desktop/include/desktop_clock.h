#pragma once
#include <time.h>
void desktop_clock_start(const char *server);
void desktop_clock_stop(void);
time_t desktop_clock_now(void);
const char *desktop_clock_status(void);
