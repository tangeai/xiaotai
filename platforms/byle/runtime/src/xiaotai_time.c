/* Wall clock on Byle: BR28 RTC (struct sys_time) <-> Unix epoch (UTC). */
#include "xiaotai_time.h"
#include "byle_compat.h"

#include "driver/cpu/br28/asm/rtc.h"

#include <stdint.h>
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

static void civil_from_days(int64_t z, int *year, unsigned *month, unsigned *day)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    const int y = (int)yoe + (int)era * 400;
    const unsigned doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    const unsigned mp = (5U * doy + 2U) / 153U;
    const unsigned d = doy - (153U * mp + 2U) / 5U + 1U;
    const unsigned m = mp + (mp < 10U ? 3U : (unsigned)-9);
    *year = y + (m <= 2U);
    *month = m;
    *day = d;
}

time_t xiaotai_time_now(void)
{
    struct sys_time now = {0};
    read_sys_time(&now);
    if (now.year < 1970U) return (time_t)0;
    int64_t days = days_from_civil((int)now.year, now.month, now.day);
    return (time_t)(days * 86400 + (int64_t)now.hour * 3600 +
                    (int64_t)now.min * 60 + now.sec);
}

int xiaotai_time_set_unix(time_t seconds)
{
    if (seconds <= 0) return -1;
    int64_t days = (int64_t)seconds / 86400;
    int64_t rem = (int64_t)seconds % 86400;
    if (rem < 0) {
        rem += 86400;
        --days;
    }
    struct sys_time value = {0};
    int year = 0;
    unsigned month = 0, day = 0;
    civil_from_days(days, &year, &month, &day);
    value.year = (u16)year;
    value.month = (u8)month;
    value.day = (u8)day;
    value.hour = (u8)(rem / 3600);
    value.min = (u8)((rem % 3600) / 60);
    value.sec = (u8)(rem % 60);
    write_sys_time(&value);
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
