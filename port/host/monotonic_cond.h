// SPDX-License-Identifier: MIT
#ifndef XIAOTAI_HOST_MONOTONIC_COND_H
#define XIAOTAI_HOST_MONOTONIC_COND_H

/* On Darwin, callers must define _DARWIN_C_SOURCE before any system header
 * to expose pthread_cond_timedwait_relative_np alongside _POSIX_C_SOURCE. */
#include <errno.h>
#include <pthread.h>
#include <time.h>

#ifndef XIAOTAI_HOST_COND_CLOCK
#define XIAOTAI_HOST_COND_CLOCK CLOCK_MONOTONIC
#endif

/* Create the pair together so every failure leaves both uninitialized. */
static inline int host_monitor_init(pthread_mutex_t *mutex, pthread_cond_t *cond)
{
    int rc = pthread_mutex_init(mutex, NULL);
    if (rc) return rc;
#ifdef __APPLE__
    rc = pthread_cond_init(cond, NULL);
#else
    pthread_condattr_t attr;
    rc = pthread_condattr_init(&attr);
    if (!rc) {
        rc = pthread_condattr_setclock(&attr, XIAOTAI_HOST_COND_CLOCK);
        if (!rc) rc = pthread_cond_init(cond, &attr);
        pthread_condattr_destroy(&attr);
    }
#endif
    if (rc) pthread_mutex_destroy(mutex);
    return rc;
}

/* Recompute the remaining interval after every wake, including spurious ones. */
static inline int host_cond_wait_until(pthread_cond_t *cond, pthread_mutex_t *mutex,
                                       const struct timespec *deadline)
{
#ifdef __APPLE__
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return errno;
    if (deadline->tv_sec < now.tv_sec ||
        (deadline->tv_sec == now.tv_sec && deadline->tv_nsec <= now.tv_nsec)) {
        /* POSIX timed waits release and reacquire the mutex even at expiry.
         * Darwin short-circuits a zero interval. Use its smallest positive
         * interval once, then let the caller recheck the predicate. */
        const struct timespec expired = {.tv_nsec = 1};
        int rc = pthread_cond_timedwait_relative_np(cond, mutex, &expired);
        return rc ? rc : ETIMEDOUT;
    }
    struct timespec left = {.tv_sec = deadline->tv_sec - now.tv_sec,
                            .tv_nsec = deadline->tv_nsec - now.tv_nsec};
    if (left.tv_nsec < 0) {
        --left.tv_sec;
        left.tv_nsec += 1000000000L;
    }
    return pthread_cond_timedwait_relative_np(cond, mutex, &left);
#else
    return pthread_cond_timedwait(cond, mutex, deadline);
#endif
}

#endif
