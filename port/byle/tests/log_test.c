// SPDX-License-Identifier: MIT
#include "host_barrier.h"
#include "mock_log.h"
#include "xiaotai/port/log.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

static xiaotai_task_fn_t entry;
static xiaotai_task_t *worker;
static unsigned starts, emitted;
static char output[10][256];
static host_barrier_t uart;
static pthread_mutex_t wake = PTHREAD_MUTEX_INITIALIZER;
static bool notified;
static _Thread_local bool consumer;

int64_t xiaotai_time_us(void) { return 4294967296999LL; }
void xiaotai_delay_ms(uint32_t ms) { (void)ms; assert(false); }

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *c, xiaotai_task_t *task)
{
    assert(task && c->entry && !c->arg && c->stack == XIAOTAI_MEM_INTERNAL);
    if (!starts++) return XIAOTAI_ERR_NO_MEM;
    worker = task;
    entry = c->entry;
    return XIAOTAI_OK;
}

void xiaotai_task_notify(xiaotai_task_t *task)
{
    assert(task == worker);
    assert(!pthread_mutex_lock(&wake));
    notified = true;
    assert(!pthread_mutex_unlock(&wake));
}

bool xiaotai_task_wait_notify(uint32_t ms)
{
    assert(consumer && ms == XIAOTAI_WAIT_FOREVER);
    assert(!pthread_mutex_lock(&wake));
    bool pending = notified;
    notified = false;
    assert(!pthread_mutex_unlock(&wake));
    if (!pending) pthread_exit(NULL); /* Pause the fixture after draining. */
    return true;
}

static void rendezvous(void)
{
    int rc = host_barrier_wait(&uart);
    assert(!rc || rc == HOST_BARRIER_SERIAL_THREAD);
}

int __wrap_puts(const char *s);
int __wrap_puts(const char *s)
{
    assert(consumer && emitted < 10);
    if (!emitted) {
        rendezvous(); /* Keep the first slot in use while other tasks fill the ring. */
        rendezvous();
    }
    assert(strlen(s) < sizeof(output[0]));
    strcpy(output[emitted++], s);
    return 0; /* The pinned SDK does not append a newline. */
}

static void *drain(void *unused)
{
    consumer = true;
    entry(NULL);
    assert(false);
    return unused;
}

static void *publish(void *arg)
{
    XIAOTAI_LOGW("net", "progress %s 50%%", (char *)arg);
    return NULL;
}

int main(void)
{
    int evaluated = 0;
    XIAOTAI_LOGI("boot", "%d", ++evaluated);
    assert(!evaluated && !byle_log_ready());
    assert(xiaotai_log_system_level() == XIAOTAI_LOG_LEVEL_WARN);
    xiaotai_log_start();
    assert(!byle_log_ready() && starts == 1 && mock_threshold == __LOG_WARN);
    xiaotai_log_start();
    xiaotai_log_start();
    assert(byle_log_ready() && starts == 2);
    assert(xiaotai_log_system_level_max() == 4);
    for (uint8_t i = 0; i <= 4; ++i) {
        assert(xiaotai_log_set_system_level(i) == XIAOTAI_OK);
        assert(xiaotai_log_system_level() == i && mock_threshold == 5 - i);
    }
    assert(xiaotai_log_set_system_level(5) == XIAOTAI_ERR_INVALID_ARG && mock_threshold == 1);
    assert(xiaotai_log_set_system_level(0) == XIAOTAI_OK && mock_threshold > __LOG_ERROR);
    int *guards[] = {&OSRunning, &mock_isr, &mock_masked, &irq_lock_cnt[0], &cpu_lock_cnt[0]};
    for (size_t i = 0; i < sizeof(guards) / sizeof(*guards); ++i) {
        *guards[i] = 1;
        XIAOTAI_LOGE("net", "%d", ++evaluated);
        *guards[i] = 0;
    }
    XIAOTAI_LOGD("net", "%d", ++evaluated);
    assert(!evaluated && !notified);
    assert(xiaotai_log_set_module_level("net", 4) == XIAOTAI_OK);
    XIAOTAI_LOGD("net", "test\r\n%d", ++evaluated);
    assert(evaluated == 1 && notified && !emitted);

    pthread_t reader, a, b;
    assert(host_barrier_init(&uart, 0) == EINVAL);
    assert(!host_barrier_init(&uart, 2));
    assert(!pthread_create(&reader, NULL, drain, NULL));
    rendezvous();
    assert(!pthread_create(&a, NULL, publish, "a"));
    assert(!pthread_create(&b, NULL, publish, "b"));
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
    XIAOTAI_LOGI("boot", "%0300d", 1);
    XIAOTAI_LOGE("net", "overflow");
    assert(byle_log_dropped() == 1);
    rendezvous();
    assert(!pthread_join(reader, NULL));
    assert(!host_barrier_destroy(&uart));
    assert(emitted == 4 && !strcmp(output[0], "D (4294967296) net: test  1\n"));
    const char *one = "W (4294967296) net: progress a 50%\n";
    const char *two = "W (4294967296) net: progress b 50%\n";
    assert((!strcmp(output[1], one) && !strcmp(output[2], two)) ||
           (!strcmp(output[1], two) && !strcmp(output[2], one)));
    assert(strlen(output[3]) == 255 && !strcmp(output[3] + 251, "...\n"));

    /* The prefix is 21 bytes. Check the exact limit and avoid splitting
     * a multibyte character at the ellipsis. */
    mock_format_failure = true;
    XIAOTAI_LOGI("boot", "failed");
    mock_format_failure = false;
    XIAOTAI_LOGI("boot", "%0233d", 7);
    XIAOTAI_LOGI("boot", "%0229d%s", 2, "\xe4\xb8\xad" "xyz");
    XIAOTAI_LOGI("boot", "embedded%cnull", 0);
    assert(!pthread_create(&reader, NULL, drain, NULL) && !pthread_join(reader, NULL));
    assert(byle_log_dropped() == 2 && emitted == 7);
    assert(strlen(output[4]) == 255 && !strcmp(output[4] + 253, "7\n"));
    assert(!strcmp(output[5] + 249, "2...\n"));
    assert(!strcmp(output[6], "I (4294967296) boot: embedded null\n"));

    assert(xiaotai_log_set_system_level(2) == XIAOTAI_OK);
    xiaotai_log_quiet_for_restart();
    assert(xiaotai_log_level() == 1 && mock_threshold > __LOG_ERROR);
    XIAOTAI_LOGW("boot", "%d", ++evaluated);
    XIAOTAI_LOGE("boot", "again");
    assert(evaluated == 1);
    assert(!pthread_create(&reader, NULL, drain, NULL) && !pthread_join(reader, NULL));
    assert(emitted == 8 && !strcmp(output[7], "E (4294967296) boot: again\n"));
    assert(xiaotai_log_set_level(4) == XIAOTAI_OK);
    assert(xiaotai_log_set_system_level(3) == XIAOTAI_OK);
    xiaotai_log_quiet_for_restart();
    assert(xiaotai_log_level() == 4 && xiaotai_log_system_level() == 3 && mock_threshold == __LOG_INFO);
}
