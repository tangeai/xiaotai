#ifndef XIAOTAI_TIME_H
#define XIAOTAI_TIME_H

#include <time.h>

time_t xiaotai_time_now(void);
/* Set the monotonic UTC clock from a synchronized Unix epoch. */
int xiaotai_time_set_unix(time_t seconds);
unsigned xiaotai_time_retry_after_seconds(const char *value, time_t now);

#endif
