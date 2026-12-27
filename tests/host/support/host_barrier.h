// SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <pthread.h>

// Darwin lacks POSIX barriers. A generation separates consecutive rounds
// even when the last arrival re-enters before its peers wake up.
#define HOST_BARRIER_SERIAL_THREAD (-1)
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    unsigned count, arrived, generation;
} host_barrier_t;

static inline int host_barrier_init(host_barrier_t *b, unsigned count)
{
    if (!count) return EINVAL;
    b->count = count;
    b->arrived = b->generation = 0;
    int rc = pthread_mutex_init(&b->lock, NULL);
    if (rc) return rc;
    rc = pthread_cond_init(&b->changed, NULL);
    if (rc) pthread_mutex_destroy(&b->lock);
    return rc;
}

static inline int host_barrier_wait(host_barrier_t *b)
{
    int rc = pthread_mutex_lock(&b->lock);
    if (rc) return rc;
    const unsigned round = b->generation;
    if (++b->arrived == b->count) {
        b->arrived = 0;
        ++b->generation;
        rc = pthread_cond_broadcast(&b->changed);
        if (!rc) rc = HOST_BARRIER_SERIAL_THREAD;
    } else {
        while (!rc && round == b->generation)
            rc = pthread_cond_wait(&b->changed, &b->lock);
    }
    int unlock = pthread_mutex_unlock(&b->lock);
    return unlock ? unlock : rc;
}

/* All participants must have left the barrier and stopped using it. */
static inline int host_barrier_destroy(host_barrier_t *b)
{
    int rc = pthread_cond_destroy(&b->changed);
    return rc ? rc : pthread_mutex_destroy(&b->lock);
}
