// SPDX-License-Identifier: MIT
/* A failed start must not reclaim the command buffer or overwrite wake_ctx
 * while callbacks from that start still own pins. */
#include <assert.h>
#include <pthread.h>
#include <string.h>

#include "xiaotai/port/os.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai_mem_host.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_t owner, threads[2];
static unsigned entered, exited, waits;
static bool release, timeout;
static void (*produce)(void);
static int64_t baseline;

static void wake(void *ctx)
{
    if (pthread_equal(owner, pthread_self())) return; /* inline STARTED */
    pthread_mutex_lock(&lock);
    ++entered;
    pthread_cond_broadcast(&changed);
    while (!release) pthread_cond_wait(&changed, &lock);
    assert(ctx == &exited);
    ++*(unsigned *)ctx;
    pthread_mutex_unlock(&lock);
}

static void *producer(void *unused)
{
    (void)unused;
    produce();
    return NULL;
}

/* Invoked inside the adapter's test build, before start reports failure. */
int rtc_test_fail_start(void (*command)(void))
{
    if (entered) return -42; /* subsequent attempt, no callbacks */
    produce = command;
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_create(&threads[i], NULL, producer, NULL));
    pthread_mutex_lock(&lock);
    while (entered < 2) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
    return -42;
}

static void release_producers(void)
{
    pthread_mutex_lock(&lock);
    release = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    assert(ms && ms != XIAOTAI_WAIT_FOREVER);
    assert(xiaotai_mem_host_outstanding() > baseline);
    ++waits;
    if (!timeout) release_producers();
    return __real_xiaotai_signal_take(signal, ms);
}

int main(int argc, char **argv)
{
    owner = pthread_self();
    timeout = argc == 2 && !strcmp(argv[1], "timeout");
    const xiaotai_rtc_start_t options = {.device_id = "device", .device_secret = "secret", .links = 1};
    const xiaotai_rtc_upcalls_t up = {0};
    const xiaotai_rtc_tirtc_config_t cfg = {.wake = wake, .wake_ctx = &exited};
    xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    baseline = xiaotai_mem_host_outstanding();
    int detail = 0;
    const xiaotai_err_t rc = b.ops->start(b.self, &options, &up, &detail);
    assert(waits && entered == 2);
    if (timeout) {
        assert(rc == XIAOTAI_ERR_TIMEOUT);
        b.ops->uninit(b.self);
        assert(xiaotai_mem_host_outstanding() > baseline);
        b = xiaotai_rtc_tirtc(NULL);
        assert(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_ERR_INVALID_STATE);
        release_producers();
    } else {
        assert(rc == XIAOTAI_FAIL && detail == -42);
        assert(exited == 2 && xiaotai_mem_host_outstanding() == baseline);
    }
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_join(threads[i], NULL));
    assert(exited == 2 && !b.ops->poll(b.self));
    b = xiaotai_rtc_tirtc(NULL);
    if (timeout) {
        assert(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_mem_host_outstanding() > baseline);
    } else {
        assert(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_FAIL && detail == -42);
        assert(xiaotai_mem_host_outstanding() == baseline);
    }
    return 0;
}
