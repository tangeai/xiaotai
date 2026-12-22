/* Byle network time is UTC even when the vendor sets the RTC to local time. */
#include "xiaotai_time.h"
#include "byle_compat.h"
#include "byle_osal.h"

#include "driver/cpu/br28/asm/rtc.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

/* Howard Hinnant's civil-date algorithms. */
static int64_t days_from_civil(int year, unsigned month, unsigned day)
{
    year -= month <= 2U;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = (unsigned)(year - era * 400);
    const unsigned doy = (153U * (month + (month > 2U ? (unsigned)-3 : 9U)) + 2U) / 5U
                         + day - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

unsigned xiaotai_time_retry_after_seconds(const char *value, time_t now)
{
    if (value == NULL) return 0U;
    if (isdigit((unsigned char)*value)) {
        unsigned seconds = 0U;
        do {
            unsigned digit = (unsigned)(*value++ - '0');
            if (seconds > (UINT_MAX - digit) / 10U) return UINT_MAX;
            seconds = seconds * 10U + digit;
        } while (isdigit((unsigned char)*value));
        return value[strspn(value, " \t")] == '\0' ? seconds : 0U;
    }

    unsigned day, year, hour, minute, second;
    char month[4], zone[4];
    if (now <= 0 || strlen(value) != 29U ||
        sscanf(value, "%*3s, %2u %3s %4u %2u:%2u:%2u %3s",
               &day, month, &year, &hour, &minute, &second, zone) != 7 ||
        strcmp(zone, "GMT") != 0 || year < 1970U || day < 1U || day > 31U ||
        hour > 23U || minute > 59U || second > 59U) return 0U;
    static const char months[][4] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    unsigned index = 0U;
    while (index < 12U && strcmp(month, months[index]) != 0) ++index;
    if (index == 12U) return 0U;
    int64_t date = days_from_civil((int)year, index + 1U, day);
    int64_t delay = date * 86400 + hour * 3600U + minute * 60U + second - (int64_t)now;
    if (delay <= 0) return 0U;
    return delay > (int64_t)UINT_MAX ? UINT_MAX : (unsigned)delay;
}

static time_t s_utc_seconds;
static uint32_t s_utc_tick_ms;

time_t xiaotai_time_now(void)
{
    CPU_CRITICAL_ENTER();
    if (s_utc_seconds != 0) {
        uint32_t elapsed = rtos_get_time() - s_utc_tick_ms;
        uint32_t whole_seconds = elapsed / 1000U;
        s_utc_seconds += (time_t)whole_seconds;
        s_utc_tick_ms += whole_seconds * 1000U;
    }
    time_t utc = s_utc_seconds;
    CPU_CRITICAL_EXIT();
    if (utc != 0) return utc;

    /* Only before SNTP, retain the RTC fallback for SDK boot-time callers. */
    struct sys_time now = {0};
    read_sys_time(&now);
    if (now.year < 1970U || now.month < 1U || now.month > 12U ||
        now.day < 1U || now.day > 31U || now.hour > 23U ||
        now.min > 59U || now.sec > 59U) return (time_t)0;
    int64_t days = days_from_civil((int)now.year, now.month, now.day);
    return (time_t)(days * 86400 + (int64_t)now.hour * 3600 +
                    (int64_t)now.min * 60 + now.sec);
}

/* The vendor's weak time() reads the RTC through its local-time device API.
 * TiRTC's prebuilt signing code calls time() directly, so keep it on the
 * same UTC clock as SNTP and the platform's device-token signatures. */
time_t time(time_t *result)
{
    time_t now = xiaotai_time_now();
    if (result != NULL) *result = now;
    return now;
}

int xiaotai_time_set_unix(time_t seconds)
{
    if (seconds <= 0) return -1;
    /* The vendor's asynchronous NTP task owns the physical RTC and stores
     * local civil time there. Anchor product UTC to the monotonic tick. */
    CPU_CRITICAL_ENTER();
    s_utc_tick_ms = rtos_get_time();
    s_utc_seconds = seconds;
    CPU_CRITICAL_EXIT();
    return 0;
}

/* Newlib time() uses this if the SDK libc does not provide a strong one. */
__attribute__((weak)) int _gettimeofday(struct timeval *tv, void *timezone)
{
    (void)timezone;
    if (tv == NULL) return -1;
    tv->tv_sec = xiaotai_time_now();
    tv->tv_usec = 0;
    return 0;
}
