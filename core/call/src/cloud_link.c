// SPDX-License-Identifier: MIT
/* One worker owns the sole connection. Owner callbacks publish desired state,
 * including cancellation while start, connect or room join is in flight. */
#include "cloud_link.h"
#include "xiaotai/port/os.h"
#include <stdatomic.h>

#define RTC(x) XIAOTAI_CLOUD_SERVICE_RTC_##x
static xiaotai_critical_t lock;
static bool initialized, running;
static cloud_link desired;

uint64_t business_generation(uint64_t floor)
{
    static atomic_uint_fast64_t last;
    uint_fast64_t old = atomic_load(&last), next;
    do {
        next = old < floor ? floor : old + 1;
    } while (!atomic_compare_exchange_weak(&last, &old, next));
    return next;
}

static cloud_link snapshot(void)
{
    xiaotai_critical_enter(&lock);
    cloud_link link = desired;
    xiaotai_critical_exit(&lock);
    return link;
}

static void report(const char *name, uint64_t gen, xiaotai_err_t err)
{
    const xiaotai_cloud_service_rtc_event ev = {gen, err ? RTC(ENDED) : RTC(CONNECTED), err};
    while (snapshot().generation == gen && xiaotai_framework_active() &&
           xiaotai_event_emit(name, NULL, &ev, sizeof ev) != XIAOTAI_OK)
        xiaotai_delay_ms(10);
}

static void serve(cloud_link link)
{
    const uint64_t gen = link.generation;
    xiaotai_cloud_service_session *session = link.session;
    xiaotai_err_t err = xiaotai_cloud_service_rtc_start(session, link.dial ? RTC(DIAL) : RTC(LISTEN), gen);
    if (err) {
        report(LINK_FAILED, gen, err);
        return;
    }
    bool submitted = false, joined = false, speaking = false;
    while (xiaotai_framework_active()) {
        link = snapshot();
        if (link.generation != gen) break;
        if (link.dial && link.ready && !submitted) {
            submitted = true;
            err = xiaotai_cloud_service_rtc_connect(session, gen, link.ref);
        } else if (link.room && link.connected && !joined) {
            err = xiaotai_cloud_service_room_rtc_join(session, gen);
            joined = !err;
            if (joined) report(ROOM_JOINED, gen, XIAOTAI_OK);
        } else if (joined && speaking != link.mic) {
            speaking = link.mic;
            err = xiaotai_cloud_service_room_rtc_mic(session, gen, speaking);
        } else if (link.key) {
            xiaotai_critical_enter(&lock);
            if (desired.generation == gen) desired.key = false;
            xiaotai_critical_exit(&lock);
            (void)xiaotai_cloud_service_rtc_request_key(session, gen, 1);
        }
        if (err) {
            report(LINK_FAILED, gen, err);
            break;
        }
        xiaotai_delay_ms(10);
    }
    if (joined) (void)xiaotai_cloud_service_room_rtc_leave(session, gen);
    while (xiaotai_cloud_service_rtc_start(session, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY)
        xiaotai_delay_ms(10);
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        xiaotai_critical_enter(&lock);
        cloud_link link = desired;
        if (!link.generation) running = false;
        xiaotai_critical_exit(&lock);
        if (!link.generation) break;
        serve(link);
        xiaotai_critical_enter(&lock);
        if (desired.generation == link.generation) desired = (cloud_link){0};
        xiaotai_critical_exit(&lock);
    }
    xiaotai_task_exit();
}

xiaotai_err_t cloud_link_begin(cloud_link *link)
{
    if (!initialized) {
        xiaotai_critical_init(&lock);
        initialized = true;
    }
    xiaotai_critical_enter(&lock);
    if (desired.generation) {
        xiaotai_critical_exit(&lock);
        return XIAOTAI_ERR_BUSY;
    }
    desired = *link;
    bool launch = !running;
    running = true;
    xiaotai_critical_exit(&lock);
    if (!launch) return XIAOTAI_OK;
    const xiaotai_task_config_t cfg = {.name = "cloud_link", .entry = worker, .priority = 4,
        .core = XIAOTAI_CORE_ANY, .stack_bytes = 8192, .stack = XIAOTAI_MEM_INTERNAL};
    xiaotai_task_t task;
    xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err) {
        running = false;
        desired = (cloud_link){0};
    }
    return err;
}

void cloud_link_update(const cloud_link *link)
{
    xiaotai_critical_enter(&lock);
    if (desired.generation == link->generation) {
        desired.ready = link->ready;
        desired.connected = link->connected;
        desired.mic = link->mic;
        desired.key |= link->key;
    }
    xiaotai_critical_exit(&lock);
}

void cloud_link_end(cloud_link *link)
{
    if (link->generation && link->session) {
        xiaotai_critical_enter(&lock);
        if (desired.generation == link->generation) desired = (cloud_link){0};
        xiaotai_critical_exit(&lock);
    }
    *link = (cloud_link){0};
}
