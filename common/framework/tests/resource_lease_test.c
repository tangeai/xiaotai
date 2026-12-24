// SPDX-License-Identifier: MIT
#include <assert.h>
#include <pthread.h>
#include <string.h>
#include "xiaotai/resource_lease.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"
#include "xiaotai_os_host.h"

enum {
    MIC = XIAOTAI_RESOURCE_AUDIO_IN, SPEAKER = XIAOTAI_RESOURCE_AUDIO_OUT,
    LINK = XIAOTAI_RESOURCE_LINK, CAMERA = XIAOTAI_RESOURCE_CAMERA, SCREEN = XIAOTAI_RESOURCE_SCREEN,
    WAIT_MS = 5000,
};
typedef xiaotai_lease_key_t lease_key_t;
static const uint64_t generation = UINT64_C(0x12345678abcdef01);
static xiaotai_signal_t done, reclaimed, idle, edges_drained;
static xiaotai_lease_event_t events[256];
static unsigned count, edges;
static lease_key_t old, incoming;

static void observe(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner());
    if (!strcmp(event->name, XIAOTAI_EVENT_LEASE_IDLE)) {
        assert(!event->data && !event->size && event->args.value == (int)(edges % 2));
        ++edges;
        if (event->args.value) xiaotai_signal_give(&idle);
        if (edges == 4 + 128) xiaotai_signal_give(&edges_drained);
        return;
    }
    assert(!strcmp(event->name, XIAOTAI_EVENT_LEASE_CHANGED));
    assert(event->size == sizeof(events[0]) && count < sizeof(events) / sizeof(events[0]));
    events[count++] = *(const xiaotai_lease_event_t *)event->data;
    if (events[count - 1].change == XIAOTAI_LEASE_RECLAIMED) xiaotai_signal_give(&reclaimed);
}

static void expect(unsigned i, lease_key_t key, uint32_t mask, xiaotai_lease_change_t change)
{
    assert(i < count && events[i].change == change && events[i].resources == mask);
    assert(events[i].key.id == key.id && events[i].key.generation == key.generation);
}

static void reject(xiaotai_lease_request_t request, xiaotai_err_t error)
{
    lease_key_t key = {1, 2};
    assert(xiaotai_lease_request(&request, &key) == error && !key.id && !key.generation);
}

static lease_key_t take(const char *name, uint32_t mask, int64_t deadline)
{
    xiaotai_lease_request_t request = {name, generation, mask, true, deadline};
    lease_key_t key;
    assert(xiaotai_lease_request(&request, &key) == XIAOTAI_OK);
    assert(key.id && key.generation == generation && !xiaotai_lease_idle());
    return key;
}

static void state(lease_key_t key, uint32_t pending, uint32_t held, uint32_t returning, uint32_t recovering)
{
    xiaotai_lease_snapshot_t view;
    assert(xiaotai_lease_snapshot(key, &view) == XIAOTAI_OK);
    assert(view.pending == pending && view.held == held && view.returning == returning && view.recovering == recovering);
}

static void invalid(lease_key_t key, xiaotai_err_t error)
{
    xiaotai_lease_snapshot_t view = {1, 2, 3, 4};
    assert(xiaotai_lease_snapshot(key, &view) == error);
    assert(!view.pending && !view.held && !view.returning && !view.recovering);
    assert(xiaotai_lease_cancel(key) == error);
    assert(xiaotai_lease_confirm_return(key, MIC) == error);
    assert(xiaotai_lease_confirm_recovery(key, MIC) == error);
}

static void off_owner(void)
{
    reject((xiaotai_lease_request_t){"low", generation, MIC, false, INT64_MAX}, XIAOTAI_ERR_INVALID_STATE);
    invalid(old, XIAOTAI_ERR_INVALID_STATE);
}

static xiaotai_err_t init(void)
{
    assert(!xiaotai_lease_idle());
    off_owner(); /* Even the owner cannot request during init. */
    assert(xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_CHANGED, observe, NULL) == XIAOTAI_OK);
    return xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_IDLE, observe, NULL);
}

static void arguments(void *ctx)
{
    (void)ctx;
    lease_key_t key = {1, 2};
    xiaotai_lease_request_t request = {"low", generation, MIC, true, INT64_MAX};
    assert(xiaotai_lease_request(NULL, &key) == XIAOTAI_ERR_INVALID_ARG && !key.id && !key.generation);
    assert(xiaotai_lease_request(&request, NULL) == XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){NULL, 1, MIC, true, 1}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"", 1, MIC, true, 1}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"low", 0, MIC, true, 1}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"low", 1, MIC, true, 0}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"low", 1, MIC, true, -1}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"low", 1, 0, true, 1}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"low", 1, MIC | 32, true, 1}, XIAOTAI_ERR_INVALID_ARG);
    reject((xiaotai_lease_request_t){"low", 1, MIC, true, xiaotai_time_us()}, XIAOTAI_ERR_TIMEOUT);
    invalid((lease_key_t){0, generation}, XIAOTAI_ERR_INVALID_ARG);
    invalid((lease_key_t){1, 0}, XIAOTAI_ERR_INVALID_ARG);
    invalid((lease_key_t){UINT64_MAX, generation}, XIAOTAI_ERR_INVALID_STATE);
    old = take("low", MIC, INT64_MAX);
    invalid((lease_key_t){old.id, (uint32_t)generation}, XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_lease_snapshot(old, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_lease_confirm_return(old, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_lease_confirm_recovery(old, UINT32_MAX) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_lease_confirm_return(old, MIC | SCREEN) == XIAOTAI_ERR_INVALID_STATE);
    state(old, 0, MIC, 0, 0);
    xiaotai_signal_give(&done);
}

static void duplicate(void *ctx)
{
    (void)ctx;
    static unsigned attempts;
    assert(xiaotai_lease_confirm_return(old, MIC) == (attempts ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK));
    if (++attempts == 4) xiaotai_signal_give(&done);
}

static void *producer(void *ctx)
{
    (void)ctx;
    off_owner();
    (void)xiaotai_lease_idle();
    assert(xiaotai_run(duplicate, NULL) == XIAOTAI_OK);
    return NULL;
}

static void independent(void *ctx)
{
    (void)ctx;
    invalid(old, XIAOTAI_ERR_INVALID_STATE);
    lease_key_t holders[5], waiters[5];
    for (unsigned i = 0; i < 5; ++i) {
        holders[i] = take("low", 1U << i, INT64_MAX);
        reject((xiaotai_lease_request_t){"equal", 1, 1U << i, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
        reject((xiaotai_lease_request_t){"high", 1, 1U << i, false, INT64_MAX}, XIAOTAI_ERR_BUSY);
    }
    for (unsigned i = 0; i < 5; ++i) waiters[i] = take("high", 1U << i, INT64_MAX);
    for (unsigned i = 0; i < 5; ++i) {
        uint32_t bit = 1U << i;
        state(holders[i], 0, bit, bit, 0);
        state(waiters[i], bit, 0, 0, 0);
        assert(xiaotai_lease_confirm_return(holders[i], bit) == XIAOTAI_OK);
        state(waiters[i], 0, bit, 0, 0);
        assert(xiaotai_lease_cancel(waiters[i]) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_lease_confirm_return(waiters[i], bit) == XIAOTAI_OK);
    }
    assert(xiaotai_lease_idle());
    xiaotai_signal_give(&done);
}

static void transfer(void *ctx)
{
    (void)ctx;
    old = take("low", MIC | SCREEN, INT64_MAX);
    lease_key_t other = take("protected", LINK | CAMERA, INT64_MAX);
    const uint32_t mask = MIC | LINK | SPEAKER;
    reject((xiaotai_lease_request_t){"high", 1, mask, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    state(old, 0, MIC | SCREEN, 0, 0);
    state(other, 0, LINK | CAMERA, 0, 0);
    /* SPEAKER was free. A rejected request cannot have reserved it. */
    incoming = take("override", mask, INT64_MAX);
    state(incoming, mask, 0, 0, 0);
    state(old, 0, MIC | SCREEN, MIC, 0);
    state(other, 0, LINK | CAMERA, LINK, 0);
    assert(!xiaotai_activity_active() && !xiaotai_activity_current(NULL));
    assert(xiaotai_lease_confirm_return(other, LINK) == XIAOTAI_OK);
    state(incoming, mask, 0, 0, 0);
    reject((xiaotai_lease_request_t){"high", 1, LINK, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    uint32_t id;
    assert(xiaotai_activity_begin(&(xiaotai_activity_t){.name="high", .resources=SPEAKER}, &id) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_lease_confirm_return(old, MIC) == XIAOTAI_OK);
    state(incoming, 0, mask, 0, 0);
    state(old, 0, SCREEN, 0, 0);
    state(other, 0, CAMERA, 0, 0);
    assert(xiaotai_lease_confirm_return(old, SCREEN) == XIAOTAI_OK);
    assert(xiaotai_lease_confirm_return(other, CAMERA) == XIAOTAI_OK);
    assert(xiaotai_lease_confirm_return(incoming, mask) == XIAOTAI_OK);
    xiaotai_signal_give(&done);
}

static void expiry(void *ctx)
{
    (void)ctx;
    const int64_t due = xiaotai_time_us() + 10000000;
    old = take("low", XIAOTAI_LEASE_ALL, due);
    incoming = take("high", MIC | LINK | CAMERA, due);
    lease_key_t late = take("high", SPEAKER, INT64_MAX);
    lease_key_t canceled = take("high", SCREEN, due + 10000000);
    assert(xiaotai_lease_cancel(canceled) == XIAOTAI_OK);
    invalid(canceled, XIAOTAI_ERR_INVALID_STATE);
    reject((xiaotai_lease_request_t){"high", 1, SCREEN, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    assert(xiaotai_lease_confirm_return(old, LINK) == XIAOTAI_OK);
    xiaotai_os_host_advance_us(11000000);
    /* Same owner turn, before the next timer pass. Expiry must beat grant. */
    assert(xiaotai_lease_confirm_return(old, MIC | CAMERA) == XIAOTAI_ERR_INVALID_STATE);
    invalid(incoming, XIAOTAI_ERR_INVALID_STATE);
    state(old, 0, SCREEN | SPEAKER, SCREEN | SPEAKER, MIC | CAMERA);
    state(late, SPEAKER, 0, 0, 0);
    reject((xiaotai_lease_request_t){"high", 1, MIC, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    assert(xiaotai_lease_confirm_recovery(old, MIC | SCREEN) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_lease_confirm_return(old, MIC | SPEAKER) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_lease_confirm_recovery(old, MIC) == XIAOTAI_OK);
    assert(xiaotai_lease_confirm_recovery(old, MIC) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_lease_confirm_return(old, SPEAKER) == XIAOTAI_OK);
    state(late, 0, SPEAKER, 0, 0);
    assert(xiaotai_lease_confirm_return(late, SPEAKER) == XIAOTAI_OK);
    lease_key_t fresh = take("low", LINK | MIC, INT64_MAX);
    xiaotai_os_host_advance_us(11000000);
    assert(xiaotai_lease_confirm_return(old, SCREEN) == XIAOTAI_ERR_INVALID_STATE);
    state(old, 0, 0, 0, SCREEN | CAMERA);
    assert(xiaotai_lease_confirm_recovery(old, SCREEN | CAMERA) == XIAOTAI_OK);
    invalid(old, XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_lease_confirm_return(fresh, LINK | MIC) == XIAOTAI_OK);
    xiaotai_signal_give(&done);
}

static void cleanup(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)ctx;
    assert(id && reason == XIAOTAI_REVOKE_PREEMPTED && !xiaotai_activity_current(NULL));
    assert(xiaotai_activity_active() && !xiaotai_lease_idle());
    reject((xiaotai_lease_request_t){"high", 1, MIC, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    reject((xiaotai_lease_request_t){"high", 1, LINK, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
}

static void legacy(void *ctx)
{
    (void)ctx;
    uint32_t id;
    xiaotai_activity_t activity = {.name = "low", .resources = MIC, .revoked = cleanup};
    assert(xiaotai_activity_begin(&activity, &id) == XIAOTAI_OK);
    assert(!xiaotai_lease_idle());
    reject((xiaotai_lease_request_t){"high", 1, MIC, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    activity = (xiaotai_activity_t){.name = "high", .resources = LINK};
    assert(xiaotai_activity_begin(&activity, &id) == XIAOTAI_OK);
    old = take("low", MIC, INT64_MAX);
    assert(xiaotai_activity_current(NULL) == id);
    xiaotai_activity_end(id);
    assert(!xiaotai_lease_idle() && !xiaotai_activity_active());
    const uint32_t masks[] = {0, 32 | LINK, MIC};
    for (unsigned i = 0; i < 3; ++i) {
        activity.resources = masks[i];
        assert(xiaotai_activity_begin(&activity, &id) == XIAOTAI_ERR_BUSY);
    }
    assert(xiaotai_lease_confirm_return(old, MIC) == XIAOTAI_OK);
    assert(xiaotai_activity_begin(&activity, &id) == XIAOTAI_OK);
    xiaotai_activity_end(id);
    activity.resources = 0;
    assert(xiaotai_activity_begin(&activity, &id) == XIAOTAI_OK);
    reject((xiaotai_lease_request_t){"high", 1, SCREEN, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    xiaotai_activity_end(id);
    assert(xiaotai_lease_idle());
    xiaotai_signal_give(&done);
}

static void quiesce(void *ctx)
{
    (void)ctx;
    old = take("low", MIC | SPEAKER, INT64_MAX);
    incoming = take("high", MIC | SCREEN, xiaotai_time_us() + 100000);
    uint32_t ticket;
    bool ready = true;
    assert(xiaotai_quiesce_begin("test", &ticket) == XIAOTAI_OK);
    invalid(incoming, XIAOTAI_ERR_INVALID_STATE);
    state(old, 0, MIC | SPEAKER, MIC | SPEAKER, 0);
    assert(xiaotai_quiesce_check(ticket, &ready) == XIAOTAI_OK && !ready);
    reject((xiaotai_lease_request_t){"high", 1, SCREEN, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    xiaotai_os_host_advance_us(200000);
    assert(xiaotai_lease_confirm_return(old, MIC) == XIAOTAI_ERR_INVALID_STATE);
    state(old, 0, SPEAKER, SPEAKER, MIC);
    xiaotai_os_host_advance_us(60000000);
    assert(xiaotai_lease_confirm_return(old, SPEAKER) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_quiesce_check(ticket, &ready) == XIAOTAI_OK && !ready);
    assert(xiaotai_lease_confirm_recovery(old, MIC | SPEAKER) == XIAOTAI_OK);
    assert(xiaotai_quiesce_check(ticket, &ready) == XIAOTAI_OK && ready);
    xiaotai_quiesce_end(ticket);
    xiaotai_signal_give(&done);
}

static void noop(void *ctx) { (void)ctx; }

static void pressure(void *ctx)
{
    (void)ctx;
    uint32_t id;
    for (unsigned i = 0; i < XIAOTAI_FRAMEWORK_MAX_TIMERS; ++i)
        assert(xiaotai_timer_start(60000, noop, NULL, &id) == XIAOTAI_OK);
    assert(xiaotai_timer_start(60000, noop, NULL, &id) == XIAOTAI_ERR_NO_MEM);
    assert(xiaotai_run(noop, NULL) == XIAOTAI_OK);
    assert(xiaotai_run(noop, NULL) == XIAOTAI_ERR_NO_MEM);
    const uint32_t allocations = xiaotai_mem_host_allocations();
    old = take("low", MIC, INT64_MAX);
    incoming = take("high", MIC, xiaotai_time_us() + 50000);
    assert(!count && !edges && xiaotai_mem_host_allocations() == allocations);
    xiaotai_signal_give(&done);
}

static void recover(void *ctx)
{
    (void)ctx;
    state(old, 0, 0, 0, MIC);
    invalid(incoming, XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_lease_confirm_recovery(old, MIC) == XIAOTAI_OK);
    xiaotai_signal_give(&done);
}

static void exhaust(void *ctx)
{
    (void)ctx;
    old = take("low", MIC, INT64_MAX);
    for (unsigned i = 0; i < 100; ++i) {
        xiaotai_lease_request_t req = {"high", generation, LINK, true, INT64_MAX};
        lease_key_t key = {1, 2};
        xiaotai_err_t result = xiaotai_lease_request(&req, &key);
        if (result == XIAOTAI_ERR_NO_MEM) {
            assert(!key.id && !key.generation);
            req.resources |= MIC;
            reject(req, XIAOTAI_ERR_NO_MEM);
            state(old, 0, MIC, 0, 0);
            assert(xiaotai_lease_confirm_return(old, MIC) == XIAOTAI_OK);
            xiaotai_signal_give(&done);
            return;
        }
        assert(result == XIAOTAI_OK && xiaotai_lease_confirm_return(key, LINK) == XIAOTAI_OK);
    }
    assert(!"expected bounded notification capacity");
}

static void legacy_pressure(void *ctx)
{
    (void)ctx;
    uint32_t id;
    const xiaotai_activity_t activity = {.name = "low"};
    assert(xiaotai_run(noop, NULL) == XIAOTAI_OK);
    for (unsigned i = 0; i < 64; ++i) {
        assert(xiaotai_activity_begin(&activity, &id) == XIAOTAI_OK);
        xiaotai_activity_end(id);
    }
    xiaotai_signal_give(&done);
}

static void pending_reset(void *ctx)
{
    (void)ctx;
    old = take("low", MIC, INT64_MAX);
    incoming = take("high", MIC, INT64_MAX);
    xiaotai_signal_give(&done);
}

static void restarted(void *ctx)
{
    (void)ctx;
    invalid(old, XIAOTAI_ERR_INVALID_STATE);
    invalid(incoming, XIAOTAI_ERR_INVALID_STATE);
    lease_key_t next = take("low", MIC, INT64_MAX);
    assert(next.id != old.id && next.id != incoming.id);
    assert(xiaotai_restart_request("test", 0) == XIAOTAI_OK);
    reject((xiaotai_lease_request_t){"high", 1, LINK, true, INT64_MAX}, XIAOTAI_ERR_BUSY);
    xiaotai_signal_give(&done);
}

static void start(unsigned depth)
{
    static const xiaotai_priority_t priorities[] = {{"high", 9}, {"protected", 2}, {"override", 0}, {0}};
    static const xiaotai_preemption_t rules[] = {
        {"high", "protected", false}, {"override", "low", true}, {"override", "protected", true}, {0}
    };
    static const xiaotai_module_t module = {.name = "fixture", .init = init};
    static const xiaotai_module_t *const modules[] = {&module};
    count = edges = 0;
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = modules, .module_count = 1, .priorities = priorities, .preemptions = rules,
        .queue_depth = depth, .reserve_owner_terminal = true,
    }) == XIAOTAI_OK);
    assert(xiaotai_lease_idle());
}

static void run(void (*fn)(void *))
{
    assert(xiaotai_run(fn, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&done, WAIT_MS));
}

int main(void)
{
    old = (lease_key_t){1, generation};
    assert(!xiaotai_lease_idle());
    off_owner();
    assert(xiaotai_kv_init() == XIAOTAI_OK);
    const int64_t baseline = xiaotai_mem_host_outstanding();
    assert(xiaotai_signal_init(&done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&edges_drained) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&idle) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&reclaimed) == XIAOTAI_OK);
    start(64);
    run(arguments);
    assert(!xiaotai_lease_idle());
    pthread_t threads[4];
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, producer, NULL));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
    assert(xiaotai_signal_take(&done, WAIT_MS));
    run(independent);
    run(transfer);
    xiaotai_framework_reset();
    assert(count == 2 + 25 + 10 && edges == 6);
    expect(29, old, MIC, XIAOTAI_LEASE_RETURN_REQUESTED);
    expect(33, incoming, MIC | LINK | SPEAKER, XIAOTAI_LEASE_GRANTED);
    assert(!xiaotai_lease_idle());
    (void)xiaotai_signal_take(&idle, 0);

    start(2);
    run(pressure);
    assert(xiaotai_signal_take(&reclaimed, WAIT_MS));
    run(recover);
    assert(xiaotai_signal_take(&idle, WAIT_MS));
    assert(count == 5 && edges == 2);
    expect(0, old, MIC, XIAOTAI_LEASE_GRANTED);
    expect(1, old, MIC, XIAOTAI_LEASE_RETURN_REQUESTED);
    expect(2, incoming, MIC, XIAOTAI_LEASE_TIMED_OUT);
    expect(3, old, MIC, XIAOTAI_LEASE_RECLAIMED);
    expect(4, old, MIC, XIAOTAI_LEASE_RECOVERED);
    run(exhaust);
    assert(xiaotai_signal_take(&idle, WAIT_MS));
    assert(edges == 4);
    run(legacy_pressure);
    assert(xiaotai_signal_take(&edges_drained, WAIT_MS));
    assert(edges == 4 + 128);
    xiaotai_framework_reset();

    start(64);
    run(expiry);
    run(legacy);
    run(quiesce);
    xiaotai_framework_reset();
    assert(edges == 10);
    expect(count - 5, incoming, MIC | SCREEN, XIAOTAI_LEASE_CANCELED);
    expect(count - 4, old, SPEAKER, XIAOTAI_LEASE_RETURN_REQUESTED);
    expect(count - 1, old, MIC | SPEAKER, XIAOTAI_LEASE_RECOVERED);
    start(64);
    run(pending_reset);
    xiaotai_framework_reset();
    start(64);
    run(restarted);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&reclaimed);
    xiaotai_signal_deinit(&edges_drained);
    xiaotai_signal_deinit(&idle);
    xiaotai_signal_deinit(&done);
    assert(!xiaotai_lease_idle() && xiaotai_mem_host_outstanding() == baseline);
    return 0;
}
