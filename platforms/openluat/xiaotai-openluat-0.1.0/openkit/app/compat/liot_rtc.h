#pragma once
#include "liot_os.h"
#define LIOT_RTC_SUCCESS 0
typedef struct {int tm_year,tm_mon,tm_mday,tm_wday,tm_hour,tm_min,tm_sec;} liot_rtc_time_s;
int liot_rtc_get_time(liot_rtc_time_s *);
int liot_rtc_get_localtime(liot_rtc_time_s *);
