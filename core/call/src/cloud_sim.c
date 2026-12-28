// SPDX-License-Identifier: MIT
#include "../../internal/cloud_sim.h"

static void deliver(cloud_sim *sim, const char *name, const void *data, size_t size)
{
    const xiaotai_event_t event = {.name = name, .data = data, .size = size};
    sim->receive(&event, NULL);
}

bool sim_end(cloud_sim *sim, uint64_t gen, xiaotai_cloud_service_rtc_end_reason reason)
{
    if (!gen) return false;
    const xiaotai_cloud_service_rtc_ended_event detail = {
        .event = {.generation = gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED,
                  .result = reason == XIAOTAI_CLOUD_SERVICE_RTC_END_REFUSED ? XIAOTAI_FAIL : XIAOTAI_OK},
        .reason = reason};
    deliver(sim, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, &detail, sizeof detail);
    deliver(sim, XIAOTAI_EVENT_CLOUD_SERVICE_RTC, &detail.event, sizeof detail.event);
    return true;
}

void sim_start(cloud_sim *sim, uint64_t gen, xiaotai_event_fn_t receive)
{
    sim->receive = receive;
    sim->live = gen;
    ++sim->connects;
    xiaotai_cloud_service_rtc_event state = {.generation = gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
    deliver(sim, XIAOTAI_EVENT_CLOUD_SERVICE_RTC, &state, sizeof state);
    if (sim->refuse) {
        sim_end(sim, gen, sim->refuse);
        return;
    }
    state.state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
    deliver(sim, XIAOTAI_EVENT_CLOUD_SERVICE_RTC, &state, sizeof state);
}

bool sim_key(cloud_sim *sim)
{
    if (!sim->live) return false;
    const xiaotai_cloud_service_rtc_key_event key = {sim->live, 1};
    deliver(sim, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, &key, sizeof key);
    return true;
}
