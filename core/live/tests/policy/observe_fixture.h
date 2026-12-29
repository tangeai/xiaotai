// SPDX-License-Identifier: MIT
#pragma once
/* Use a real framework lease. Only the sensor worker is replaced: it
 * acknowledges a return request on the owner, never before admission. */
static xiaotai_lease_key_t observe_key;
static atomic_bool observe_returned;

static void observe_start(void *ctx)
{
    const xiaotai_lease_request_t req = {
        .name = "observe", .generation = 7, .resources = XIAOTAI_RESOURCE_AUDIO_IN,
        .deadline_us = xiaotai_time_us() + 1000000,
    };
    observe_returned = false;
    assert(!xiaotai_lease_request(&req, &observe_key));
    xiaotai_signal_give(ctx);
}

uint32_t __wrap_live_watch_passive_mask_owner(void)
{
    xiaotai_lease_snapshot_t s;
    if (!observe_key.id || xiaotai_lease_snapshot(observe_key, &s) ||
        s.returning || s.recovering || s.pending) return 0;
    return s.held;
}

static void observe_return(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    const xiaotai_lease_event_t *lease = event->data;
    if (lease->change != XIAOTAI_LEASE_RETURN_REQUESTED || lease->key.id != observe_key.id ||
        lease->key.generation != observe_key.generation) return;
    assert(!xiaotai_lease_confirm_return(observe_key, XIAOTAI_RESOURCE_AUDIO_IN));
    observe_key = (xiaotai_lease_key_t){0};
    observe_returned = true;
}
