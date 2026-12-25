// SPDX-License-Identifier: MIT
/* BR28 libc supplies gmtime_r but no TZ environment. Only the BR28 build
 * of clock_gate.c redirects its three calls here. The gate serializes
 * staging, publishing and conversion under its existing state lock. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "timezone_internal.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int month; /* M1..12, 0 for zero-based day, -1 for J (skip Feb 29) */
    int week, day, seconds;
} change_t;

typedef struct {
    int standard, daylight; /* seconds east of UTC */
    bool has_dst;
    change_t start, end;
} zone_t;

static zone_t pending, current;

static bool take(const char **p, char c)
{
    if (**p != c) return false;
    ++*p;
    return true;
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool name(const char **p)
{
    const bool quoted = take(p, '<');
    const char *start = *p;
    for (;;) {
        char c = **p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (quoted && (digit(c) || c == '+' || c == '-')))) break;
        ++*p;
    }
    return *p - start >= 3 && (!quoted || take(p, '>'));
}

static bool number(const char **p, int min, int max, int *out)
{
    if (!digit(**p)) return false;
    int value = 0;
    do {
        value = value * 10 + (**p - '0');
        ++*p;
        if (value > max) return false; /* max <= 365 */
    } while (digit(**p));
    *out = value;
    return value >= min;
}

static bool component(const char **p, int *out)
{
    const char *start = *p;
    return number(p, 0, 59, out) && *p - start == 2;
}

static bool hms(const char **p, int *out)
{
    int h, m = 0, s = 0;
    if (!number(p, 0, 24, &h)) return false;
    if (take(p, ':') && (!component(p, &m) || (take(p, ':') && !component(p, &s))))
        return false;
    *out = h * 3600 + m * 60 + s;
    return true;
}

static bool offset(const char **p, int *east)
{
    const bool negative = take(p, '-');
    if (!negative) take(p, '+');
    if (!hms(p, east)) return false;
    if (!negative) *east = -*east; /* POSIX adds the specified offset to local time to get UTC. */
    return true;
}

static bool change(const char **p, change_t *c)
{
    if (!take(p, ',')) return false;
    if (take(p, 'M')) {
        if (!number(p, 1, 12, &c->month) || !take(p, '.') || !number(p, 1, 5, &c->week) ||
            !take(p, '.') || !number(p, 0, 6, &c->day)) return false;
    } else {
        c->month = take(p, 'J') ? -1 : 0;
        if (!number(p, -c->month, 365, &c->day)) return false;
    }
    c->seconds = 2 * 3600;
    return !take(p, '/') || hms(p, &c->seconds);
}

int byle_zone_setenv(const char *key, const char *p, int overwrite)
{
    /* A failed setenv must leave the last valid rule available to tzset. */
    zone_t next = {.has_dst = false};
    if (strcmp(key, "TZ") || !overwrite || !name(&p) || !offset(&p, &next.standard))
        return -1;
    if (*p) {
        if (!name(&p)) return -1;
        next.has_dst = true;
        next.daylight = next.standard + 3600;
        if (*p != ',' && !offset(&p, &next.daylight)) return -1;
        if (!change(&p, &next.start) || !change(&p, &next.end) || *p) return -1;
    }
    pending = next;
    return 0;
}

void byle_zone_apply(void)
{
    current = pending;
}

/* All candidate years are between 1968 and 2039 for signed 32-bit time_t. */
static int year_day(const change_t *c, int jan1, bool leap)
{
    if (!c->month) return c->day;
    if (c->month < 0) return c->day - 1 + (leap && c->day >= 60);
    static const int first[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};
    const int begin = first[c->month - 1] + (leap && c->month > 2);
    const int end = first[c->month] + (leap && c->month >= 2);
    int day = begin + (c->day + 7 - (jan1 + begin) % 7) % 7 + (c->week - 1) * 7;
    return day >= end ? day - 7 : day; /* week 5 means last */
}

static bool daylight_at(const struct tm *utc)
{
    /* Find the last transition in UTC, including rules that cross New Year
     * after applying the offset in force just before the transition. */
    int year = utc->tm_year + 1900;
    int jan = -utc->tm_yday; /* Jan 1 relative to UTC midnight today, in days */
    for (int y = year - 2; y < year; ++y) jan -= 365 + (y % 4 == 0);
    const int now = utc->tm_hour * 3600 + utc->tm_min * 60 + utc->tm_sec;
    int latest = INT32_MIN;
    bool dst = false;
    for (int y = year - 2; y <= year + 1; ++y) {
        const bool leap = y % 4 == 0;
        const int weekday = (utc->tm_wday + jan % 7 + 7) % 7;
        int start = (jan + year_day(&current.start, weekday, leap)) * 86400 +
                    current.start.seconds - current.standard;
        int end = (jan + year_day(&current.end, weekday, leap)) * 86400 +
                  current.end.seconds - current.daylight;
        /* Visit years in order. At equal instants the later rule year
         * wins, and within one year the end closes the interval. */
        if (start <= now && start >= latest) { latest = start; dst = true; }
        if (end <= now && end >= latest) { latest = end; dst = false; }
        jan += 365 + leap;
    }
    return dst;
}

struct tm *byle_zone_localtime_r(const time_t *instant, struct tm *out)
{
    const int64_t utc = *instant;
    if (utc < 0 || utc > INT32_MAX) return NULL;
    if (current.has_dst && !gmtime_r(instant, out)) return NULL;
    const bool dst = current.has_dst && daylight_at(out);
    const int64_t local = utc + (dst ? current.daylight : current.standard);
    if (local < 0 || local > INT32_MAX) return NULL;
    const time_t shifted = (time_t)local;
    if (!gmtime_r(&shifted, out)) return NULL;
    out->tm_isdst = dst;
    return out;
}
