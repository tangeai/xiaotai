#ifndef XIAOTAI_TIME_H
#define XIAOTAI_TIME_H

#include <time.h>

time_t xiaotai_time_now(void);
/* Write the RTC from a Unix epoch (UTC). Returns 0 on success. */
int xiaotai_time_set_unix(time_t seconds);

#endif
