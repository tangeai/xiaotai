// SPDX-License-Identifier: MIT
/* One worker owns the sole connection. Owner callbacks publish desired state,
 * including cancellation while start, connect or room join is in flight. */
#include "cloud_link.h"
#include "xiaotai/task_scope.h"
#include "xiaotai/port/atomic.h"

static xiaotai_critical_t generation_lock;

/* Publish an initialized latch before entering the one-time setup. The
 * winner opens it, then each cold caller passes the token to the next.
 * Only simultaneous construction of the latch itself needs a second
 * candidate. Never publish a caller's stack or wait on its notification. */
static bool ensure_lock(void)
{
    static atomic_bool ready, claimed;
    static xiaotai_signal_t storage;
    static _Atomic(xiaotai_signal_t *) gate;
    if (atomic_load(&ready)) return true;
    xiaotai_signal_t *signal = atomic_load(&gate);
    if (!signal) {
        xiaotai_signal_t *candidate = !atomic_exchange(&claimed, true) ? &storage :
                                      xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, sizeof *candidate);
        if (candidate && !xiaotai_signal_init(candidate)) {
            if (atomic_compare_exchange_strong(&gate, &signal, candidate)) {
                xiaotai_critical_init(&generation_lock);
                atomic_store(&ready, true);
                xiaotai_signal_give(candidate);
                return true;
            }
            xiaotai_signal_deinit(candidate);
        }
        if (candidate == &storage) atomic_store(&claimed, false);
        else xiaotai_mem_free(candidate);
        signal = atomic_load(&gate);
        if (!signal) return false;
    }
    (void)xiaotai_signal_take(signal, XIAOTAI_WAIT_FOREVER);
    xiaotai_signal_give(signal);
    return true;
}

uint64_t business_generation(uint64_t floor)
{
    static uint64_t last;
    if (!ensure_lock()) return 0;
    xiaotai_critical_enter(&generation_lock);
    const uint64_t next = last < floor ? floor : last + 1;
    last = next;
    xiaotai_critical_exit(&generation_lock);
    return next;
}

#if !defined(XIAOTAI_CALL_CLOUD_LINK) || defined(XIAOTAI_DESK_OFFLINE)
/* Standalone builds with only api_loopback use cloud_sim exclusively. */
xiaotai_err_t cloud_link_begin(cloud_link *link)
{
    (void)link;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void cloud_link_update(const cloud_link *link) { (void)link; }
void cloud_link_end(cloud_link *link) { *link = (cloud_link){0}; }
#else
#define RTC(x) XIAOTAI_CLOUD_SERVICE_RTC_##x
static xiaotai_critical_t lock;
/* The owner creates this once. Framework reset joins the scope but
 * supplies no shutdown callback, so idle waits also check liveness. */
static xiaotai_signal_t changed;
enum { RESET_CHECK_MS = 20, BUSY_RETRY_MS = 10 };
static bool initialized;
static xiaotai_task_scope_t *scope;
static cloud_link desired;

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
        (void)xiaotai_signal_take(&changed, BUSY_RETRY_MS);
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
        } else {
            (void)xiaotai_signal_take(&changed, RESET_CHECK_MS);
            continue;
        }
        if (err) {
            report(LINK_FAILED, gen, err);
            break;
        }
    }
    if (joined) (void)xiaotai_cloud_service_room_rtc_leave(session, gen);
    while (xiaotai_cloud_service_rtc_start(session, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY)
        (void)xiaotai_signal_take(&changed, BUSY_RETRY_MS);
}

static void worker(void *arg)
{
    (void)arg;
    while (xiaotai_framework_active()) {
        const cloud_link link = snapshot();
        if (!link.generation) {
            (void)xiaotai_signal_take(&changed, RESET_CHECK_MS);
            continue;
        }
        serve(link);
        xiaotai_critical_enter(&lock);
        if (desired.generation == link.generation) desired = (cloud_link){0};
        xiaotai_critical_exit(&lock);
    }
    /* Reset has stopped the owner. Discard even a queued successor. */
    xiaotai_critical_enter(&lock);
    desired = (cloud_link){0};
    xiaotai_critical_exit(&lock);
}

xiaotai_err_t cloud_link_begin(cloud_link *link)
{
    if (!initialized) {
        const xiaotai_err_t err = xiaotai_signal_init(&changed);
        if (err) return err;
        xiaotai_critical_init(&lock);
        initialized = true;
    }
    xiaotai_critical_enter(&lock);
    if (desired.generation) {
        xiaotai_critical_exit(&lock);
        return XIAOTAI_ERR_BUSY;
    }
    desired = *link;
    xiaotai_critical_exit(&lock);
    if (scope) {
        xiaotai_signal_give(&changed);
        return XIAOTAI_OK;
    }
    const xiaotai_task_config_t cfg = {.name = "cloud_link", .entry = worker, .priority = 4,
        .core = XIAOTAI_CORE_ANY, .stack_bytes = 8192, .stack = XIAOTAI_MEM_INTERNAL};
    xiaotai_err_t err = xiaotai_scope_start(&scope, &cfg);
    if (err) {
        xiaotai_critical_enter(&lock);
        desired = (cloud_link){0};
        xiaotai_critical_exit(&lock);
    }
    return err;
}

void cloud_link_update(const cloud_link *link)
{
    if (!initialized) return;
    xiaotai_critical_enter(&lock);
    const bool current = desired.generation == link->generation;
    if (current) {
        desired.ready = link->ready;
        desired.connected = link->connected;
        desired.mic = link->mic;
        desired.key |= link->key;
    }
    xiaotai_critical_exit(&lock);
    if (current) xiaotai_signal_give(&changed);
}

void cloud_link_end(cloud_link *link)
{
    if (initialized && link->generation && link->session) {
        xiaotai_critical_enter(&lock);
        const bool current = desired.generation == link->generation;
        if (current) desired = (cloud_link){0};
        xiaotai_critical_exit(&lock);
        if (current) xiaotai_signal_give(&changed);
    }
    *link = (cloud_link){0};
}
#endif
