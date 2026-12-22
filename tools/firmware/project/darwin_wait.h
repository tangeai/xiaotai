// SPDX-License-Identifier: MIT
/* Darwin has relative condition waits instead of pthread_condattr_setclock.
 * The simulator's POSIX backend uses monotonic deadlines exclusively. */
#pragma once
#include <errno.h>
#include <pthread.h>
#include <time.h>

static inline int sim_monotonic_wait(pthread_cond_t *condition, pthread_mutex_t *lock,
                                     const struct timespec *deadline)
{
    struct timespec left;
    clock_gettime(CLOCK_MONOTONIC, &left);
    left.tv_sec = deadline->tv_sec - left.tv_sec;
    left.tv_nsec = deadline->tv_nsec - left.tv_nsec;
    if (left.tv_nsec < 0) {
        --left.tv_sec;
        left.tv_nsec += 1000000000L;
    }
    if (left.tv_sec < 0) return ETIMEDOUT;
    return pthread_cond_timedwait_relative_np(condition, lock, &left);
}
#define pthread_condattr_setclock(attr, clock_id) ((clock_id) == CLOCK_MONOTONIC ? 0 : EINVAL)
#define pthread_cond_timedwait sim_monotonic_wait
/* Avoid the collision between the private KV wait helper and POSIX wait. */
#include <sys/wait.h>
#define wait sim_kv_wait
