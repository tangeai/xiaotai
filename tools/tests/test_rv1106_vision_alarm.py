"""Run the RV1106 alarm state machine from its public C interface."""
import unittest

from test_s3_product_regressions import ROOT, function, run_c


PROJECT = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"


class VisionAlarmTest(unittest.TestCase):
    def test_confirmed_alarm_admission_and_rearm(self):
        run_c(r'''
#include "vision_alarm.h"
#include <assert.h>

static uint64_t sample(VisionAlarm *alarm, uint64_t now, unsigned candidates,
                       unsigned confirmed)
{
    return vision_alarm_observe(alarm, now, now, candidates, confirmed);
}

int main(void)
{
    VisionAlarm alarm = {0};
    assert(!sample(&alarm, 100, VISION_ALARM_FIRE, VISION_ALARM_FIRE));
    vision_alarm_arm(&alarm, 100);
    assert(!vision_alarm_observe(&alarm, 200, 99, VISION_ALARM_FIRE, VISION_ALARM_FIRE));
    assert(!vision_alarm_observe(&alarm, 1000, 150, VISION_ALARM_FIRE, VISION_ALARM_FIRE));
    assert(!sample(&alarm, 1100, VISION_ALARM_FIRE | VISION_ALARM_FALL, 0));
    uint64_t fire = sample(&alarm, 1200, VISION_ALARM_FIRE, VISION_ALARM_FIRE);
    assert(fire && alarm.kind == VISION_ALARM_FIRE);
    assert(vision_alarm_can_dispatch(&alarm, fire, 1300, 1200, VISION_ALARM_FIRE, 0));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1951, 1200, VISION_ALARM_FIRE, 0));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1300, 0, 0, 0));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1300, 1250, VISION_ALARM_FALL, 0));
    /* A quiet next sample may still belong to the just-confirmed fire. */
    assert(vision_alarm_can_dispatch(&alarm, fire, 1460, 1450, 0, 1200));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1460, 1450, 0, 0));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1460, 1450, 0, 1199));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1460, 1450, 0, 1451));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1960, 1950, 0, 1200));
    assert(!vision_alarm_can_continue(&alarm, fire, 1300));
    alarm.claimed = 1;
    assert(vision_alarm_can_continue(&alarm, fire, 2000));
    assert(!vision_alarm_can_continue(&alarm, fire, 6201));
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1300, 1250, VISION_ALARM_FIRE, 0));
    vision_alarm_finish(&alarm, fire, VISION_ALARM_REQUESTED);
    assert(alarm.status == VISION_ALARM_REQUESTED);
    assert(!vision_alarm_can_dispatch(&alarm, fire, 1300, 1250, VISION_ALARM_FIRE, 0));
    assert(!sample(&alarm, 1400, VISION_ALARM_FIRE, VISION_ALARM_FIRE));
    assert(!sample(&alarm, 1500, 0, 0));
    assert(!vision_alarm_observe(&alarm, 35000, 0, 0, 0));
    assert(!sample(&alarm, 35200, VISION_ALARM_FIRE, VISION_ALARM_FIRE));
    assert(!sample(&alarm, 35500, 0, 0));
    assert(!sample(&alarm, 52500, VISION_ALARM_FIRE, VISION_ALARM_FIRE));
    for (uint64_t now = 53000; now <= 68000; now += 250)
        assert(!sample(&alarm, now, 0, 0));
    uint64_t fall = sample(&alarm, 68250, VISION_ALARM_FALL, VISION_ALARM_FALL);
    assert(fall && fall != fire && alarm.kind == VISION_ALARM_FALL);
    assert(!vision_alarm_can_dispatch(&alarm, fire, 68300, 68250, VISION_ALARM_FALL, 0));
    assert(vision_alarm_can_dispatch(&alarm, fall, 68300, 68250, VISION_ALARM_FALL, 0));
    vision_alarm_finish(&alarm, fall, VISION_ALARM_BUSY);
    assert(alarm.status == VISION_ALARM_BUSY);
    assert(!sample(&alarm, 68500, VISION_ALARM_FALL, VISION_ALARM_FALL));
    vision_alarm_disarm(&alarm);
    assert(!sample(&alarm, 68750, VISION_ALARM_FALL, VISION_ALARM_FALL));
    vision_alarm_arm(&alarm, 68800);
    assert(!vision_alarm_can_dispatch(&alarm, fall, 68900, 68850, VISION_ALARM_FALL, 0));
    uint64_t second_fall = sample(&alarm, 68950, VISION_ALARM_FALL, VISION_ALARM_FALL);
    assert(second_fall > fall);
    assert(!sample(&alarm, 69000, VISION_ALARM_FIRE | VISION_ALARM_FALL,
                   VISION_ALARM_FIRE | VISION_ALARM_FALL));
    vision_alarm_finish(&alarm, second_fall, VISION_ALARM_REQUESTED);
    uint64_t second_fire = sample(&alarm, 69250, VISION_ALARM_FIRE | VISION_ALARM_FALL,
                                  VISION_ALARM_FIRE | VISION_ALARM_FALL);
    assert(second_fire > second_fall && alarm.kind == VISION_ALARM_FIRE);
    vision_alarm_finish(&alarm, second_fire, VISION_ALARM_REQUESTED);
    assert(!sample(&alarm, 69500, VISION_ALARM_FIRE | VISION_ALARM_FALL,
                   VISION_ALARM_FIRE | VISION_ALARM_FALL));
    return 0;
}
''', include_dirs=[PROJECT / "include"], sources=[PROJECT / "src/services/vision_alarm.c"])

    def test_ringback_rechecks_the_product_ticket_after_dispatch(self):
        model = (PROJECT / "src/services/app_model.c").read_text(encoding="utf-8")
        predicates = ("vision_ticket_matches_locked", "vision_contact_allowed_locked",
                      "device_product_vision_alarm_ring_allowed")
        run_c(r"""
#include "vision_alarm.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static struct {
    pthread_mutex_t lock;
    VisionAlarm vision_alarm;
    atomic_int binding_invalid,stop;
    int contacts_blocked;
    uint64_t vision_owner_epoch;
    struct { int online,bound; uint64_t contact_owner_epoch; } state;
    char vision_contact_id[64];
} model = {.lock=PTHREAD_MUTEX_INITIALIZER, .state={1,1,4},
           .vision_owner_epoch=4,.vision_contact_id="chosen"};
static int vision_contact_locked(const char *id) { return !strcmp(id, "chosen"); }
""" + "\n".join(function(model, name) for name in predicates) + r"""
int main(void) {
    VisionAlarm *alarm = &model.vision_alarm;
    vision_alarm_arm(alarm, 100);
    assert(vision_alarm_observe(alarm, 200, 200, VISION_ALARM_FIRE, VISION_ALARM_FIRE) == 1);
    assert(!device_product_vision_alarm_ring_allowed("chosen","1"));
    alarm->claimed = 1;
    assert(device_product_vision_alarm_ring_allowed("chosen","1"));
    vision_alarm_finish(alarm, 1, VISION_ALARM_REQUESTED);
    assert(device_product_vision_alarm_ring_allowed("chosen","1"));
    ++model.state.contact_owner_epoch;
    assert(!device_product_vision_alarm_ring_allowed("chosen","1"));
    --model.state.contact_owner_epoch;
    vision_alarm_disarm(alarm);
    assert(!device_product_vision_alarm_ring_allowed("chosen","1"));
    vision_alarm_arm(alarm, 300);
    assert(!device_product_vision_alarm_ring_allowed("chosen","1"));
    assert(vision_alarm_observe(alarm, 400, 400, VISION_ALARM_FIRE, VISION_ALARM_FIRE) == 2);
    alarm->claimed = 1;
    assert(!device_product_vision_alarm_ring_allowed("chosen","1"));
    assert(!device_product_vision_alarm_ring_allowed("other","2"));
    assert(device_product_vision_alarm_ring_allowed("chosen","2"));
    return 0;
}
""", include_dirs=[PROJECT / "include"], sources=[PROJECT / "src/services/vision_alarm.c"],
              libraries=["pthread"])

    def test_dispatch_checks_before_outbound_request(self):
        core = PROJECT / "vendor/device-core/src"
        source = (core / "main.c").read_text(encoding="utf-8")
        start = source.index("    int result, reserved;")
        admission = source[source.rfind("typedef struct {", 0, start):
                           source.index("static int _claim_vision_alarm", start)]
        run_c(r'''
#include "device_vision_alarm_action.h"
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

#ifndef ESTALE
#define ESTALE 116
#endif

typedef int cJSON;
typedef int SessionArbiter;
typedef struct { int kind; uint64_t generation; char id[16]; } SessionLease;
typedef struct { SessionArbiter arbiter; void *voip; } DeviceRuntime;
static int g_stop, busy, window_lost, viewer, revoked, expired, failed;
static unsigned lookups, requests, ended, reserves, releases, continued;
static int outcome;

static void _publish_lease(void *unused, const SessionLease *lease)
{
    (void)unused;
    (void)lease;
}

static int check(const DeviceProductAction *action, int phase)
{
    assert(action->type == DEVICE_ACTION_VISION_ALARM);
    if (phase == DEVICE_VISION_ALARM_CLAIM) return !expired;
    ++continued;
    return !window_lost;
}

static void report(const DeviceProductAction *action, int result)
{
    assert(action->type == DEVICE_ACTION_VISION_ALARM);
    outcome = result;
}

static int (*check_hook)(const DeviceProductAction *, int) = check;
static void (*result_hook)(const DeviceProductAction *, int) = report;
#define device_product_vision_alarm_check check_hook
#define device_product_vision_alarm_result result_hook

static cJSON *voip_find_authorized(void *unused, const char *target)
{
    (void)unused;
    static cJSON matching_contact;
    assert(!strcmp(target, "selected"));
    ++lookups;
    return revoked == (int)lookups ? NULL : &matching_contact;
}

static void cJSON_Delete(cJSON *contact) { (void)contact; }

static int stream_service_reserve_idle(void)
{
    ++reserves;
    return !viewer;
}

static void stream_service_release_idle(void) { ++releases; }

static int session_arbiter_begin_idle_voip(SessionArbiter *arbiter, SessionLease *lease,
    void (*ready)(void *, const SessionLease *), void *user, int (*claim)(void *), void *data)
{
    (void)arbiter;
    if (busy || !claim(data)) return -1;
    lease->generation = 3;
    ready(user, lease);
    return 0;
}

static void session_arbiter_finish_lease(SessionArbiter *arbiter, const SessionLease *lease)
{
    (void)arbiter;
    assert(lease->generation == 3);
    ++ended;
}

static int voip_do_outgoing_alarm_call(void *unused, const cJSON *contact, const char *ticket)
{
    assert(!strcmp(ticket, "7"));
    (void)unused;
    assert(contact);
    ++requests;
    return failed ? -EIO : 0;
}

''' + admission + function(source, "_claim_vision_alarm") +
              function(source, "_handle_vision_alarm") + r'''
int main(void)
{
    DeviceRuntime runtime = {0};
    const DeviceProductAction action = {.type = DEVICE_ACTION_VISION_ALARM, .target = "selected", .reason="7"};
    busy = 1;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == -EBUSY && !reserves && !requests);
    busy = 0;
    expired = 1;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == -ESTALE && !reserves && !requests);
    expired = 0;
    viewer = 1;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == -EBUSY && reserves == 1 && !releases && !requests);
    viewer = 0;
    revoked = (int)lookups + 2;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == -EACCES && ended == 1 && releases == 1 && !requests);
    window_lost = 1;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == -ESTALE && ended == 2 && continued == 1 && !requests);
    window_lost = 0;
    failed = 1;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == -EIO && ended == 3 && requests == 1);
    failed = 0;
    _handle_vision_alarm(&runtime, &action);
    assert(outcome == 0 && ended == 3 && requests == 2 && continued == 3 && releases == 4);
    return 0;
}
''', include_dirs=[core])


if __name__ == "__main__":
    unittest.main()
