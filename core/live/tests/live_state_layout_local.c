// SPDX-License-Identifier: MIT
#include "live_state_layout.h"

const size_t *local_layout(void) { return layout; }
size_t local_variant_size(void) { return sizeof(live_variant_t); }

static live_sess_rt_t session;
live_sess_rt_t *live_sess_rt(void) { return &session; }

bool local_waiting_matches(void)
{
    session.waiting_count = 2;
    session.waiting[0].call.generation = 7;
    session.waiting[1].call.generation = 9;
    return LIVE_CALL_NOTICE_CAP == 7U && live_has_waiting_call_locked(9) &&
           !live_has_waiting_call_locked(8);
}
