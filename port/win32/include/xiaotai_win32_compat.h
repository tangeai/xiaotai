// SPDX-License-Identifier: MIT
#pragma once
/* What Windows (MinGW-w64 C runtime + winpthreads) lacks for the POSIX host
 * port in port/host/. The Windows build force-includes this header into the
 * port and framework sources (`-include xiaotai_win32_compat.h`); no public
 * header includes it, so nothing above the port ever sees it.
 *
 * Two differences matter:
 *  - The host port allocates aligned blocks with posix_memalign and frees them
 *    with free(); the Windows runtime needs _aligned_free for those, so every
 *    allocation of these sources goes through the _aligned_* family.
 *  - winpthreads condition variables time out against CLOCK_REALTIME and reject
 *    pthread_condattr_setclock(CLOCK_MONOTONIC). The host port computes its
 *    deadlines on the monotonic clock, so a wait would end at the wrong time.
 *    xiaotai_win32_cond_timedwait converts the monotonic deadline to a
 *    realtime one just before each wait. */
#include <malloc.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* winpthreads declares pthread_exit without noreturn; the host port's
 * xiaotai_task_exit relies on it never returning. */
void pthread_exit(void *value) __attribute__((noreturn));

#define _SC_NPROCESSORS_ONLN 0
static inline long xiaotai_win32_sysconf(int name)
{
    (void)name;
    const char *count = getenv("NUMBER_OF_PROCESSORS");
    return count ? atol(count) : 1;
}
#define sysconf xiaotai_win32_sysconf

static inline int xiaotai_win32_setenv(const char *name, const char *value, int overwrite)
{
    (void)overwrite;
    return _putenv_s(name, value);
}
#define setenv xiaotai_win32_setenv

static inline struct tm *xiaotai_win32_localtime_r(const time_t *time, struct tm *out)
{
    return localtime_s(out, time) ? NULL : out;
}
static inline struct tm *xiaotai_win32_gmtime_r(const time_t *time, struct tm *out)
{
    return gmtime_s(out, time) ? NULL : out;
}
#define localtime_r xiaotai_win32_localtime_r
#define gmtime_r xiaotai_win32_gmtime_r

#define XIAOTAI_WIN32_ALIGN 16
static inline int xiaotai_win32_posix_memalign(void **out, size_t alignment, size_t size)
{
    *out = _aligned_malloc(size ? size : 1, alignment < XIAOTAI_WIN32_ALIGN ? XIAOTAI_WIN32_ALIGN : alignment);
    return *out ? 0 : 12 /* ENOMEM */;
}
static inline void *xiaotai_win32_calloc(size_t count, size_t size)
{
    if (size && count > (size_t)-1 / size) return NULL;
    void *block = _aligned_malloc(count * size ? count * size : 1, XIAOTAI_WIN32_ALIGN);
    if (block) memset(block, 0, count * size);
    return block;
}
#define posix_memalign xiaotai_win32_posix_memalign
#define malloc(size) _aligned_malloc((size) ? (size) : 1, XIAOTAI_WIN32_ALIGN)
#define calloc(count, size) xiaotai_win32_calloc((count), (size))
#define realloc(block, size) _aligned_realloc((block), (size), XIAOTAI_WIN32_ALIGN)
#define free(block) _aligned_free(block)

static inline int xiaotai_win32_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                                               const struct timespec *monotonic_deadline)
{
    struct timespec now, real;
    clock_gettime(CLOCK_MONOTONIC, &now);
    clock_gettime(CLOCK_REALTIME, &real);
    long long left = (long long)(monotonic_deadline->tv_sec - now.tv_sec) * 1000000000LL +
                     (monotonic_deadline->tv_nsec - now.tv_nsec);
    if (left < 0) left = 0;
    const long long at = real.tv_nsec + left;
    real.tv_sec += (time_t)(at / 1000000000LL);
    real.tv_nsec = (long)(at % 1000000000LL);
    return pthread_cond_timedwait(cond, mutex, &real);
}
#define pthread_cond_timedwait xiaotai_win32_cond_timedwait
#define XIAOTAI_HOST_COND_CLOCK CLOCK_REALTIME
