// SPDX-License-Identifier: MIT
#include "xiaotai_mqtt_host.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai/port/os.h"

/* Reserve exactly one freed client for the next creation on this thread.
 * Other allocations and all worker frees still go to the real allocator. */
static _Thread_local void *reserved;
static _Thread_local size_t reserved_size;
static _Thread_local bool reuse, released;
static bool fail_executor;

/* Only the calling test thread sees the signed clock boundary. */
static _Thread_local unsigned clock_step;
int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    if (!clock_step) return __real_xiaotai_time_us();
    return clock_step++ == 1 ? INT64_MAX - 499 : INT64_MIN + 500;
}

/* Hold a notified waiter before it can reacquire the admission mutex. */
static _Thread_local pthread_barrier_t *notified;
uint32_t __real_xiaotai_events_wait(xiaotai_events_t *, uint32_t, bool, bool, uint32_t);
uint32_t __wrap_xiaotai_events_wait(xiaotai_events_t *events, uint32_t bits, bool all,
                                    bool clear, uint32_t ms)
{
    uint32_t result = __real_xiaotai_events_wait(events, bits, all, clear, ms);
    if (notified && result) {
        pthread_barrier_wait(notified);
        pthread_barrier_wait(notified);
    }
    return result;
}

void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t n, size_t bytes);
void __real_xiaotai_mem_free(void *ptr);
int __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);

void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t n, size_t bytes)
{
    if (!reuse) return __real_xiaotai_mem_calloc(kind, n, bytes);
    reuse = false;
    if (released) {
        assert(reserved_size == bytes && n == 1);
        released = false;
        void *p = reserved;
        reserved = NULL;
        return memset(p, 0, bytes);
    }
    assert(n == 1);
    reserved_size = bytes;
    reserved = __real_xiaotai_mem_calloc(kind, n, bytes);
    return reserved;
}

void __wrap_xiaotai_mem_free(void *ptr)
{
    if (ptr && ptr == reserved) {
        assert(!released);
        released = true;
    } else __real_xiaotai_mem_free(ptr);
}

int __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    return fail_executor ? XIAOTAI_ERR_NO_MEM : __real_xiaotai_task_create(cfg, task);
}

#define OK(expr) assert((expr) == XIAOTAI_OK)
#define STATE(expr) assert((expr) == XIAOTAI_ERR_INVALID_STATE)
#define ARG(expr) assert((expr) == XIAOTAI_ERR_INVALID_ARG)
#define EMPTY(expr) assert((expr) == XIAOTAI_ERR_NO_MEM)

typedef struct {
    xiaotai_mqtt_t *c;
    xiaotai_mqtt_stop_ticket_t ticket;
    unsigned wake, ack, data, before_wake;
    bool rearm;
    int32_t id;
    pthread_barrier_t *gate;
} fixture_t;

static void handler(void *ctx, const xiaotai_mqtt_event_t *e)
{
    fixture_t *f = ctx;
    if (e->kind == XIAOTAI_MQTT_CONNECTED && f->gate) {
        xiaotai_mqtt_stop_ticket_t t;
        STATE(xiaotai_mqtt_start(f->c));
        STATE(xiaotai_mqtt_request_stop(f->c, &t));
        pthread_barrier_wait(f->gate);
        pthread_barrier_wait(f->gate);
        if (f->ticket) STATE(xiaotai_mqtt_wait_stopped(f->c, f->ticket, 0));
    }
    if (e->kind == XIAOTAI_MQTT_DATA) ++f->data;
    if (e->kind == XIAOTAI_MQTT_WAKE) {
        if (!f->wake) f->before_wake = f->data;
        if (++f->wake == 1 && f->rearm) OK(xiaotai_mqtt_wake(f->c));
    }
    if (e->kind == XIAOTAI_MQTT_PUBLISHED) {
        ++f->ack;
        f->id = e->message_id;
    }
}

static xiaotai_mqtt_config_t config(fixture_t *f)
{
    return (xiaotai_mqtt_config_t){.client_id = "test", .uri = "mqtt://host", .handler = handler, .ctx = f};
}

static const xiaotai_mqtt_create_options_t disabled = {sizeof(disabled), XIAOTAI_MQTT_RECONNECT_DISABLED};

static void create(fixture_t *f)
{
    xiaotai_mqtt_config_t cfg = config(f);
    OK(xiaotai_mqtt_create_with_options(&cfg, &disabled, &f->c));
}

static void flush(xiaotai_mqtt_t *c) { OK(xiaotai_mqtt_host_flush(c, 2000)); }

static void options(void)
{
    fixture_t f = {0};
    xiaotai_mqtt_config_t cfg = config(&f);
    xiaotai_mqtt_t *c = (void *)1;
    ARG(xiaotai_mqtt_create_with_options(&cfg, NULL, &c));
    assert(!c);
    const size_t lengths[] = {0, sizeof(disabled)-1, sizeof(disabled)+1};
    for (unsigned i = 0; i < 3; ++i) {
        size_t *short_input = malloc(sizeof(size_t));
        assert(short_input);
        *short_input = lengths[i];
        c = (void *)1;
        ARG(xiaotai_mqtt_create_with_options(&cfg, (void *)short_input, &c));
        assert(!c);
        free(short_input);
    }
    xiaotai_mqtt_create_options_t opt = {sizeof(opt), 99};
    ARG(xiaotai_mqtt_create_with_options(&cfg, &opt, &c));
    assert(!c);
    xiaotai_mqtt_host_support_disabled(false);
    xiaotai_mqtt_config_t bad = cfg;
    bad.uri = "mqtt://";
    c = (void *)1;
    ARG(xiaotai_mqtt_create_with_options(&bad, &disabled, &c));
    assert(!c);
    bad = cfg;
    bad.handler = NULL;
    c = (void *)1;
    ARG(xiaotai_mqtt_create_with_options(&bad, &disabled, &c));
    assert(!c);
    c = (void *)1;
    assert(xiaotai_mqtt_create_with_options(&cfg, &disabled, &c) == XIAOTAI_ERR_NOT_SUPPORTED && !c);
    OK(xiaotai_mqtt_create(&cfg, &c));
    xiaotai_mqtt_host_support_disabled(true);
    create(&f);
    OK(xiaotai_mqtt_destroy(f.c));
    OK(xiaotai_mqtt_destroy(c));
    const uint32_t ms[] = {0, 1, INT32_MAX, INT32_MAX + 1U, UINT32_MAX};
    for (unsigned i = 0; i < 5; ++i) {
        cfg.reconnect_ms = ms[i];
        for (unsigned mode = 0; mode < 3; ++mode) {
            opt.reconnect = mode == 1 ? XIAOTAI_MQTT_RECONNECT_AUTO : XIAOTAI_MQTT_RECONNECT_DISABLED;
            c = (void *)1;
            int rc = mode ? xiaotai_mqtt_create_with_options(&cfg, &opt, &c) : xiaotai_mqtt_create(&cfg, &c);
            if (i >= 3) assert(rc == XIAOTAI_ERR_INVALID_ARG && !c);
            else {
                assert(!rc && c);
                OK(xiaotai_mqtt_destroy(c));
            }
        }
    }
}

static void offline(void)
{
    fixture_t f = {0};
    create(&f);
    xiaotai_mqtt_t *c = f.c;
    xiaotai_mqtt_host_pause(NULL, MQTT_HOST_START, true);
    xiaotai_mqtt_host_await_pause(NULL, MQTT_HOST_START);
    xiaotai_mqtt_host_fail_stop(NULL, true);
    xiaotai_mqtt_host_allow_retry(NULL);
    xiaotai_mqtt_host_await_waiters(NULL, 1);
    assert(!xiaotai_mqtt_host_pending(NULL));
    for (int i = -1; i <= 2; i += 3) {
        xiaotai_mqtt_host_pause(c, (mqtt_host_point_t)i, true);
        xiaotai_mqtt_host_await_pause(c, (mqtt_host_point_t)i);
    }
    ARG(xiaotai_mqtt_wake(NULL));
    STATE(xiaotai_mqtt_wake(c));
    xiaotai_mqtt_host_connack(c, XIAOTAI_MQTT_ERROR_REFUSED, 1);
    OK(xiaotai_mqtt_start(c));
    flush(c);
    xiaotai_mqtt_host_connack(c, XIAOTAI_MQTT_ERROR_NONE, 0);
    xiaotai_mqtt_stats_t s;
    for (unsigned phase = 0; phase < 2; ++phase) {
        for (unsigned i = 0; i < 3; ++i) {
            xiaotai_mqtt_host_advance_ms(c, 3001);
            OK(xiaotai_mqtt_wake(c));
            flush(c);
            xiaotai_mqtt_stats(c, &s);
            assert(!s.connected && s.connects == phase && s.errors == 1 && s.published == phase);
            assert(xiaotai_mqtt_host_pending(c) == phase && !f.ack);
        }
        OK(xiaotai_mqtt_stop(c));
        assert(!xiaotai_mqtt_host_pending(c));
        OK(xiaotai_mqtt_start(c));
        flush(c);
        xiaotai_mqtt_host_puback(c, false);
        xiaotai_mqtt_host_next_id(c, 42);
        int32_t id;
        OK(xiaotai_mqtt_publish(c, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id));
        assert(id == 42);
        if (!phase) {
            OK(xiaotai_mqtt_host_disconnect(c));
            flush(c);
            STATE(xiaotai_mqtt_host_ack(c, 42));
        }
    }
    assert(f.wake == 6 && !f.ack);
    OK(xiaotai_mqtt_host_ack(c, 42));
    flush(c);
    assert(f.ack == 1 && f.id == 42);
    OK(xiaotai_mqtt_stop(c));
    OK(xiaotai_mqtt_destroy(c));
}

static void publish_matrix(void)
{
    for (unsigned mode = 0; mode < 2; ++mode) for (unsigned qos = 0; qos < 2; ++qos) {
        fixture_t f = {0};
        xiaotai_mqtt_config_t cfg = config(&f);
        cfg.outbox_limit_bytes = 8;
        OK(xiaotai_mqtt_create(&cfg, &f.c));
        xiaotai_mqtt_t *c = f.c;
        int32_t id = -1;
        STATE(xiaotai_mqtt_publish(c, "offline", NULL, 0, qos, mode, &id));
        assert(!id);
        OK(xiaotai_mqtt_start(c));
        flush(c);
        id = -1;
        ARG(xiaotai_mqtt_publish(c, "#", NULL, 0, qos, mode, &id));
        assert(!id);
        if (mode || qos) {
            id = -1;
            EMPTY(xiaotai_mqtt_publish(c, "oversize", NULL, 0, qos, mode, &id));
            assert(!id);
        }
        xiaotai_mem_host_fail_nth(1);
        id = -1;
        EMPTY(xiaotai_mqtt_publish(c, "p", NULL, 0, qos, mode, &id));
        assert(!id && !xiaotai_mem_host_fail_pending());
        flush(c);
        assert(!xiaotai_mqtt_host_pending(c));
        OK(xiaotai_mqtt_host_disconnect(c));
        flush(c);
        xiaotai_mqtt_host_advance_ms(c, 3000);
        flush(c);
        xiaotai_mqtt_stats_t s;
        xiaotai_mqtt_stats(c, &s);
        assert(s.connects == 2 && !s.published && !f.ack);
        xiaotai_mqtt_host_publication_t seen;
        char topic[16];
        assert(xiaotai_mqtt_host_take(c, &seen, topic, sizeof(topic), NULL, 0) == XIAOTAI_ERR_NOT_FOUND);
        OK(xiaotai_mqtt_publish(c, "p", NULL, 0, qos, mode, &id));
        flush(c);
        assert((qos ? id > 0 : !id) && f.ack == qos && f.id == id);
        OK(xiaotai_mqtt_host_take(c, &seen, topic, sizeof(topic), NULL, 0));
        assert(!seen.duplicate && seen.message_id == id);
        xiaotai_mqtt_host_fail_write(c);
        id = -1;
        int rc = xiaotai_mqtt_publish(c, "p", NULL, 0, qos, mode, &id);
        assert(mode ? rc == XIAOTAI_OK : rc == XIAOTAI_FAIL && !id);
        flush(c);
        xiaotai_mqtt_stats(c, &s);
        assert(s.published == 1 && f.ack == qos);
        assert(s.publish_failures == (mode || qos ? 4U : 3U));
        assert(s.disconnects == (mode ? 2U : 1U));
        OK(xiaotai_mqtt_stop(c));
        OK(xiaotai_mqtt_destroy(c));
    }
}

static void *waiter(void *arg)
{
    fixture_t *f = arg;
    OK(xiaotai_mqtt_wait_stopped(f->c, f->ticket, 5000));
    return NULL;
}

static void *start(void *arg)
{
    OK(xiaotai_mqtt_start(arg));
    return NULL;
}

static void *write_now(void *arg)
{
    int32_t id = -1;
    assert(xiaotai_mqtt_publish(arg, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id) == XIAOTAI_FAIL);
    assert(!id);
    return NULL;
}

static void blocked_write(void)
{
    fixture_t f = {0};
    create(&f);
    xiaotai_mqtt_t *c = f.c;
    pthread_t task;
    xiaotai_mqtt_host_pause(c, MQTT_HOST_START, true);
    OK(pthread_create(&task, NULL, start, c));
    xiaotai_mqtt_host_await_pause(c, MQTT_HOST_START);
    STATE(xiaotai_mqtt_wake(c));
    STATE(xiaotai_mqtt_stop(c));
    STATE(xiaotai_mqtt_request_stop(c, &f.ticket));
    STATE(xiaotai_mqtt_destroy(c));
    xiaotai_mqtt_host_pause(c, MQTT_HOST_START, false);
    OK(pthread_join(task, NULL));
    flush(c);
    xiaotai_mqtt_host_pause(c, MQTT_HOST_WRITE, true);
    OK(pthread_create(&task, NULL, write_now, c));
    xiaotai_mqtt_host_await_pause(c, MQTT_HOST_WRITE);
    OK(xiaotai_mqtt_host_disconnect(c));
    flush(c);
    OK(xiaotai_mqtt_request_stop(c, &f.ticket));
    assert(xiaotai_mqtt_wait_stopped(c, f.ticket, 1) == XIAOTAI_ERR_TIMEOUT);
    STATE(xiaotai_mqtt_destroy(c));
    STATE(xiaotai_mqtt_stop(c));
    xiaotai_mqtt_host_pause(c, MQTT_HOST_WRITE, false);
    OK(pthread_join(task, NULL));
    waiter(&f);
    OK(xiaotai_mqtt_destroy(c));
}

static void mailbox(void)
{
    pthread_barrier_t gate;
    OK(pthread_barrier_init(&gate, NULL, 2));
    fixture_t f = {.gate = &gate, .rearm = true};
    create(&f);
    OK(xiaotai_mqtt_start(f.c));
    pthread_barrier_wait(&gate);
    for (unsigned i = 0; i < 32; ++i)
        OK(xiaotai_mqtt_host_message(f.c, "p", NULL, 0, 0, 0, false, false, NULL, 0));
    EMPTY(xiaotai_mqtt_host_message(f.c, "p", NULL, 0, 0, 0, false, false, NULL, 0));
    for (unsigned i = 0; i < 64; ++i) OK(xiaotai_mqtt_wake(f.c));
    pthread_barrier_wait(&gate);
    flush(f.c);
    assert(f.wake == 2 && f.before_wake < 32 && f.data == 32);
    OK(xiaotai_mqtt_stop(f.c));
    OK(xiaotai_mqtt_destroy(f.c));
    OK(pthread_barrier_destroy(&gate));
}

static void blocked_callback(bool cold)
{
    pthread_barrier_t gate;
    OK(pthread_barrier_init(&gate, NULL, 2));
    fixture_t f = {.gate = &gate};
    create(&f);
    xiaotai_mqtt_t *c = f.c;
    ARG(xiaotai_mqtt_request_stop(NULL, &f.ticket));
    ARG(xiaotai_mqtt_request_stop(c, NULL));
    ARG(xiaotai_mqtt_wait_stopped(NULL, 1, 1));
    ARG(xiaotai_mqtt_wait_stopped(c, 0, 1));
    STATE(xiaotai_mqtt_request_stop(c, &f.ticket));
    OK(xiaotai_mqtt_start(c));
    pthread_barrier_wait(&gate);
    if (cold) {
        int64_t before = xiaotai_mem_host_outstanding();
        fail_executor = true;
        EMPTY(xiaotai_mqtt_request_stop(c, &f.ticket));
        fail_executor = false;
        assert(!f.ticket && before == xiaotai_mem_host_outstanding());
        xiaotai_mem_host_fail_nth(1);
        EMPTY(xiaotai_mqtt_request_stop(c, &f.ticket));
        assert(!f.ticket && !xiaotai_mem_host_fail_pending());
    }
    OK(xiaotai_mqtt_wake(c));
    OK(xiaotai_mqtt_request_stop(c, &f.ticket));
    assert(f.ticket);
    uint64_t second = 1;
    STATE(xiaotai_mqtt_request_stop(c, &second));
    assert(!second);
    STATE(xiaotai_mqtt_stop(c));
    STATE(xiaotai_mqtt_start(c));
    STATE(xiaotai_mqtt_destroy(c));
    STATE(xiaotai_mqtt_wake(c));
    assert(xiaotai_mqtt_wait_stopped(c, f.ticket, 0) == XIAOTAI_ERR_TIMEOUT);
    clock_step = 1;
    assert(xiaotai_mqtt_wait_stopped(c, f.ticket, 1) == XIAOTAI_ERR_TIMEOUT);
    assert(clock_step == 3);
    clock_step = 0;
    pthread_t a, b;
    OK(pthread_create(&a, NULL, waiter, &f));
    OK(pthread_create(&b, NULL, waiter, &f));
    xiaotai_mqtt_host_await_waiters(c, 2);
    fixture_t peers[8] = {0};
    unsigned n = 0;
    for (;; ++n) {
        assert(n < 8);
        fixture_t *p = &peers[n];
        create(p);
        OK(xiaotai_mqtt_start(p->c));
        flush(p->c); /* Count the session allocation before racing stop. */
        int rc = xiaotai_mqtt_request_stop(p->c, &p->ticket);
        if (rc == XIAOTAI_ERR_NO_MEM) {
            assert(n && !p->ticket);
            OK(xiaotai_mqtt_wake(p->c));
            OK(xiaotai_mqtt_stop(p->c));
            OK(xiaotai_mqtt_destroy(p->c));
            break;
        }
        assert(!rc && p->ticket != f.ticket);
        STATE(xiaotai_mqtt_wait_stopped(p->c, f.ticket, 0));
        assert(xiaotai_mqtt_wait_stopped(p->c, p->ticket, 0) == XIAOTAI_ERR_TIMEOUT);
    }
    pthread_barrier_wait(&gate);
    OK(pthread_join(a, NULL));
    OK(pthread_join(b, NULL));
    OK(xiaotai_mqtt_wait_stopped(c, f.ticket, 0));
    for (unsigned i = 0; i < n; ++i) {
        waiter(&peers[i]);
        OK(xiaotai_mqtt_destroy(peers[i].c));
    }
    f.gate = NULL;
    OK(xiaotai_mqtt_start(c));
    STATE(xiaotai_mqtt_wait_stopped(c, f.ticket, 0));
    flush(c);
    assert(!f.wake);
    OK(xiaotai_mqtt_stop(c));
    OK(xiaotai_mqtt_destroy(c));
    OK(pthread_barrier_destroy(&gate));
}

static uint64_t retry(uint64_t previous)
{
    fixture_t f = {0};
    create(&f);
    OK(xiaotai_mqtt_start(f.c));
    flush(f.c);
    xiaotai_mqtt_host_puback(f.c, false);
    OK(xiaotai_mqtt_publish(f.c, "pending", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, NULL));
    xiaotai_mqtt_host_fail_stop(f.c, false);
    OK(xiaotai_mqtt_request_stop(f.c, &f.ticket));
    if (previous) STATE(xiaotai_mqtt_wait_stopped(f.c, previous, 0));
    assert(xiaotai_mqtt_wait_stopped(f.c, f.ticket, 2000) == XIAOTAI_FAIL);
    STATE(xiaotai_mqtt_start(f.c));
    STATE(xiaotai_mqtt_destroy(f.c));
    STATE(xiaotai_mqtt_stop(f.c));
    STATE(xiaotai_mqtt_wake(f.c));
    uint64_t t;
    STATE(xiaotai_mqtt_request_stop(f.c, &t));
    assert(xiaotai_mqtt_wait_stopped(f.c, f.ticket, 0) == XIAOTAI_FAIL);
    assert(xiaotai_mqtt_host_pending(f.c) == 1);
    xiaotai_mqtt_host_allow_retry(f.c);
    OK(xiaotai_mqtt_request_stop(f.c, &t));
    assert(t != f.ticket);
    STATE(xiaotai_mqtt_wait_stopped(f.c, f.ticket, 0));
    OK(xiaotai_mqtt_wait_stopped(f.c, t, 2000));
    assert(!xiaotai_mqtt_host_pending(f.c));
    OK(xiaotai_mqtt_destroy(f.c));
    return t;
}

static void *failed_waiter(void *arg)
{
    fixture_t *f = arg;
    notified = f->gate;
    assert(xiaotai_mqtt_wait_stopped(f->c, f->ticket, 5000) == XIAOTAI_FAIL);
    return NULL;
}

static void sync_retry(void)
{
    pthread_barrier_t gate;
    OK(pthread_barrier_init(&gate, NULL, 2));
    fixture_t f = {.gate = &gate};
    create(&f);
    OK(xiaotai_mqtt_start(f.c));
    pthread_barrier_wait(&gate);
    xiaotai_mqtt_host_fail_stop(f.c, true);
    OK(xiaotai_mqtt_request_stop(f.c, &f.ticket));
    pthread_t task;
    OK(pthread_create(&task, NULL, failed_waiter, &f));
    xiaotai_mqtt_host_await_waiters(f.c, 1);
    pthread_barrier_wait(&gate); /* Release callback so cleanup can fail. */
    pthread_barrier_wait(&gate); /* Terminal result published, waiter still admitted. */
    uint64_t t = 1;
    STATE(xiaotai_mqtt_request_stop(f.c, &t));
    assert(!t);
    STATE(xiaotai_mqtt_stop(f.c));
    pthread_barrier_wait(&gate);
    OK(pthread_join(task, NULL));
    assert(xiaotai_mqtt_wait_stopped(f.c, f.ticket, 0) == XIAOTAI_FAIL);
    OK(xiaotai_mqtt_stop(f.c));
    STATE(xiaotai_mqtt_wait_stopped(f.c, f.ticket, 0));
    OK(xiaotai_mqtt_destroy(f.c));
    OK(pthread_barrier_destroy(&gate));
}

static void reuse_address(void)
{
    fixture_t f = {0};
    uint64_t old = 0;
    for (unsigned i = 0; i < 2; ++i) {
        reuse = true;
        create(&f);
        assert(!reuse);
        OK(xiaotai_mqtt_start(f.c));
        OK(xiaotai_mqtt_request_stop(f.c, &f.ticket));
        waiter(&f);
        if (old) STATE(xiaotai_mqtt_wait_stopped(f.c, old, 0));
        old = f.ticket;
        OK(xiaotai_mqtt_destroy(f.c));
        assert(released == (i == 0));
    }
}

static void stale_ack(void)
{
    pthread_barrier_t gate;
    OK(pthread_barrier_init(&gate, NULL, 2));
    fixture_t f = {.gate = &gate};
    create(&f);
    xiaotai_mqtt_host_puback(f.c, false);
    OK(xiaotai_mqtt_start(f.c));
    pthread_barrier_wait(&gate);
    int32_t id;
    xiaotai_mqtt_host_next_id(f.c, 42);
    OK(xiaotai_mqtt_publish(f.c, "old", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id));
    OK(xiaotai_mqtt_host_ack(f.c, 42));
    OK(xiaotai_mqtt_request_stop(f.c, &f.ticket));
    pthread_barrier_wait(&gate);
    waiter(&f);
    f.gate = NULL;
    OK(xiaotai_mqtt_start(f.c));
    flush(f.c);
    xiaotai_mqtt_host_next_id(f.c, 42);
    OK(xiaotai_mqtt_publish(f.c, "new", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id));
    flush(f.c);
    assert(id == 42 && !f.ack && xiaotai_mqtt_host_pending(f.c) == 1);
    OK(xiaotai_mqtt_host_ack(f.c, 42));
    flush(f.c);
    assert(f.ack == 1 && f.id == 42);
    OK(xiaotai_mqtt_stop(f.c));
    OK(xiaotai_mqtt_destroy(f.c));
    OK(pthread_barrier_destroy(&gate));
}

int main(void)
{
    options();
    offline();
    publish_matrix();
    mailbox();
    assert(!xiaotai_mem_host_outstanding());
    blocked_callback(true);
    int64_t persistent = xiaotai_mem_host_outstanding();
    assert(persistent == 1); /* one shared queue */
    reuse_address();
    stale_ack();
    assert(xiaotai_mem_host_outstanding() == persistent);
    uint64_t ticket = 0;
    uint32_t baseline = 0;
    for (unsigned i = 0; i < 10; ++i) {
        xiaotai_mem_host_clear();
        blocked_callback(false);
        blocked_write();
        sync_retry();
        ticket = retry(ticket);
        assert(!xiaotai_mem_host_outstanding());
        if (!i) baseline = xiaotai_mem_host_allocations();
        assert(baseline && baseline == xiaotai_mem_host_allocations());
        printf("cycle %u: %u allocations, 0 outstanding above shared queue\n",
               i + 1, xiaotai_mem_host_allocations());
    }
    return 0;
}
