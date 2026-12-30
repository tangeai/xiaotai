// SPDX-License-Identifier: MIT
/* MinGW: gcc -std=gnu11 -pthread -include port/win32/include/xiaotai_win32_compat.h
 *        port/host/tests/cond_wait_test.c -o cond_wait_test.exe
 * Run with a process timeout: a second clock conversion can hang for years. */
#define _DARWIN_C_SOURCE
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "../monotonic_cond.h"
#include <assert.h>
#include <stdio.h>

#ifdef _WIN32
struct monitor {
    pthread_mutex_t *mutex;
    pthread_cond_t *cond;
};

static void *signal_waiter(void *arg)
{
    struct monitor *m = arg;
    assert(pthread_mutex_lock(m->mutex) == 0);
    assert(pthread_cond_signal(m->cond) == 0);
    assert(pthread_mutex_unlock(m->mutex) == 0);
    return NULL;
}
#endif

static void check_wait(int monotonic)
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    if (monotonic) {
        assert(host_monitor_init(&mutex, &cond) == 0);
    } else {
        assert(pthread_mutex_init(&mutex, NULL) == 0);
        assert(pthread_cond_init(&cond, NULL) == 0);
    }
    assert(pthread_mutex_lock(&mutex) == 0);
    struct timespec start, until, end;
    assert(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
    assert(clock_gettime(monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME, &until) == 0);
    until.tv_nsec += 20000000L;
    if (until.tv_nsec >= 1000000000L) {
        ++until.tv_sec;
        until.tv_nsec -= 1000000000L;
    }
    int rc = monotonic ? host_cond_wait_until(&cond, &mutex, &until)
                       : pthread_cond_timedwait(&cond, &mutex, &until);
    assert(clock_gettime(CLOCK_MONOTONIC, &end) == 0);
    double ms = (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) / 1e6;
    fprintf(stderr, "%s: rc=%d, %.2f ms\n", monotonic ? "monotonic" : "realtime", rc, ms);
    assert(rc == ETIMEDOUT && ms >= 5 && ms < 1000);
    if (monotonic) {
        const struct timespec expired = {0};
        assert(host_cond_wait_until(&cond, &mutex, &expired) == ETIMEDOUT);
#ifdef _WIN32
        /* Overflow must not turn the furthest deadline into an immediate timeout. */
        const struct timespec far = {sizeof(time_t) == 4 ? INT32_MAX : INT64_MAX, 999999999L};
        struct monitor m = {&mutex, &cond};
        pthread_t thread;
        assert(pthread_create(&thread, NULL, signal_waiter, &m) == 0);
        assert(host_cond_wait_until(&cond, &mutex, &far) == 0);
        assert(pthread_mutex_unlock(&mutex) == 0);
        assert(pthread_join(thread, NULL) == 0);
        assert(pthread_mutex_lock(&mutex) == 0);
#endif
    }
    assert(pthread_mutex_unlock(&mutex) == 0);
    assert(pthread_cond_destroy(&cond) == 0);
    assert(pthread_mutex_destroy(&mutex) == 0);
}

int main(void)
{
    check_wait(1);
    check_wait(0);
#ifdef _WIN32
    const char *key = "XIAOTAI_TEST_SETENV";
    assert(_putenv_s(key, "") == 0);
    assert(setenv(key, "first", 0) == 0);
    assert(setenv(key, "second", 0) == 0);
    assert(strcmp(getenv(key), "first") == 0);
    assert(setenv(key, "second", 1) == 0);
    assert(strcmp(getenv(key), "second") == 0);
    assert(setenv(NULL, "value", 1) == -1 && errno == EINVAL);
    assert(setenv(key, NULL, 0) == -1 && errno == EINVAL);
#endif
    return 0;
}
