// SPDX-License-Identifier: MIT
/* Link-time replacement for the cloud control surface. The test supplies
 * READY and CONNECTED independently, including duplicates and stale events. */
#include "cloud_stub.h"
#include "xiaotai/port/os.h"
#include <assert.h>

atomic_uint starts, connects, drains, joins, leaves, mics;
/* Sole worker publishes this value with ++starts. The replay reads it
 * after wait_count and before submitting the next start. */
uint64_t generation;
atomic_bool reject_connect, released;
atomic_int expected_mode = XIAOTAI_CLOUD_SERVICE_RTC_DIAL;
static bool connected, joined, speaking;
static xiaotai_task_t worker;
static unsigned char identity;
xiaotai_cloud_service_session *const fixture_session = (void *)&identity;

static void check_worker(xiaotai_cloud_service_session *s, uint64_t gen)
{
    assert(!released && s == fixture_session && generation == gen && xiaotai_task_is_current(&worker));
}

xiaotai_err_t xiaotai_cloud_service_rtc_start(xiaotai_cloud_service_session *s,
                                              xiaotai_cloud_service_rtc_mode mode, uint64_t gen)
{
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE) {
        check_worker(s, gen);
        assert(!joined);
        return ++drains % 3 ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
    }
    assert(!released && (int)mode == expected_mode);
    connected = joined = speaking = false;
    assert(s == fixture_session && gen > generation && drains == 3 * starts);
    assert(!xiaotai_task_borrow_current(&worker));
    generation = gen;
    ++starts;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_rtc_connect(xiaotai_cloud_service_session *s, uint64_t gen,
                                                xiaotai_cloud_service_access_ref ref)
{
    check_worker(s, gen);
    assert(ref.opaque[0] == 42 && ref.opaque[1] == 17);
    assert(expected_mode == XIAOTAI_CLOUD_SERVICE_RTC_DIAL && !connected);
    connected = !reject_connect;
    ++connects;
    return reject_connect ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_room_rtc_join(xiaotai_cloud_service_session *s, uint64_t gen)
{
    check_worker(s, gen);
    assert(connected && !joined);
    joined = true;
    ++joins;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_room_rtc_mic(xiaotai_cloud_service_session *s, uint64_t gen, bool on)
{
    check_worker(s, gen);
    assert(joined && speaking != on);
    speaking = on;
    ++mics;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_room_rtc_leave(xiaotai_cloud_service_session *s, uint64_t gen)
{
    check_worker(s, gen);
    assert(joined);
    joined = false;
    ++leaves;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_rtc_request_key(xiaotai_cloud_service_session *s, uint64_t gen, uint8_t stream)
{
    check_worker(s, gen);
    assert(stream == 1);
    return XIAOTAI_OK;
}
