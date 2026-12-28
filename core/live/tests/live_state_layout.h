// SPDX-License-Identifier: MIT
#pragma once
#include "live_session_internal.h"

#define OFFSET(field) offsetof(live_state_t, field)
static const size_t layout[] = {
    sizeof(live_state_t), _Alignof(live_state_t), OFFSET(bind_hooks), OFFSET(next_gen),
    OFFSET(devices), OFFSET(call), OFFSET(call_room), OFFSET(view), OFFSET(ai),
    OFFSET(room), OFFSET(queue), OFFSET(q_count),
};
#undef OFFSET

const size_t *local_layout(void);
size_t local_variant_size(void);
bool local_waiting_matches(void);
