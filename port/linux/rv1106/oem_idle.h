// SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <time.h>

/* One timer per device. The driver lock serializes expiration with ownership
 * transfer. The timer owns no capture/playback streams and no sample buffers. */
typedef struct {
    pthread_cond_t changed;
    pthread_mutex_t *lock;
    pthread_t thread;
    struct timespec until;
    void (*expire)(void);
    bool pending, stopping;
} xt_oem_idle_t;

static void *xt_oem_timer(void *arg)
{
    xt_oem_idle_t *idle = arg;
    pthread_mutex_lock(idle->lock);
    while (!idle->stopping) {
        if (!idle->pending) {
            pthread_cond_wait(&idle->changed, idle->lock);
            continue;
        }
        /* A timeout can race with a cancel followed by a new close. Use a
         * local deadline, and expire only the request we actually waited on. */
        struct timespec until = idle->until;
        int rc = pthread_cond_timedwait(&idle->changed, idle->lock, &until);
        if (rc && idle->pending && until.tv_sec == idle->until.tv_sec &&
            until.tv_nsec == idle->until.tv_nsec) {
            idle->pending = false;
            idle->expire();
        }
    }
    if (idle->pending) {
        idle->pending = false;
        idle->expire();
    }
    pthread_mutex_unlock(idle->lock);
    return NULL;
}

/* Start/arm/cancel are called with the lifecycle lock held. On setup
 * failure the caller must perform the original synchronous release. */
static int xt_oem_timer_start(xt_oem_idle_t *idle, pthread_mutex_t *lock, void (*expire)(void))
{
    pthread_condattr_t attr;
    int rc = pthread_condattr_init(&attr);
    if (rc) return rc;
    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!rc) rc = pthread_cond_init(&idle->changed, &attr);
    pthread_condattr_destroy(&attr);
    if (rc) return rc;
    idle->lock = lock;
    idle->expire = expire;
    rc = pthread_create(&idle->thread, NULL, xt_oem_timer, idle);
    if (rc) {
        idle->lock = NULL;
        pthread_cond_destroy(&idle->changed);
    }
    return rc;
}

static bool xt_oem_idle_arm(xt_oem_idle_t *idle, unsigned ms)
{
    if (!idle->lock || idle->stopping || clock_gettime(CLOCK_MONOTONIC, &idle->until)) return false;
    idle->until.tv_sec += ms / 1000;
    idle->until.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (idle->until.tv_nsec >= 1000000000L) {
        idle->until.tv_sec++;
        idle->until.tv_nsec -= 1000000000L;
    }
    idle->pending = true;
    pthread_cond_signal(&idle->changed);
    return true;
}

static bool xt_oem_idle_cancel(xt_oem_idle_t *idle)
{
    if (!idle->pending) return false;
    idle->pending = false;
    pthread_cond_signal(&idle->changed);
    return true;
}

/* After all clients have stopped. Flush an outstanding handoff before the
 * driver library and its vendor dependencies are unloaded. */
static void xt_oem_timer_finish(xt_oem_idle_t *idle)
{
    if (!idle->lock) return;
    pthread_mutex_lock(idle->lock);
    idle->stopping = true;
    pthread_cond_signal(&idle->changed);
    pthread_mutex_unlock(idle->lock);
    pthread_join(idle->thread, NULL);
    pthread_cond_destroy(&idle->changed);
    idle->lock = NULL;
}
