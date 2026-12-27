// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdbool.h>
#include "xiaotai/ui_contract.h"

/* Both layouts submit the generation shown to the user. The request owns
 * its temporary invite copy only until xiaotai_ui_post returns. */
void companion_wipe(void *ptr, size_t len);
xiaotai_err_t companion_post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted,
                                    const xiaotai_ui_room_invite_t *invite);

static inline bool companion_ptt_allowed(uint64_t actions)
{
    const uint64_t pair = (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN);
    return (actions & pair) == pair;
}

static inline uint8_t companion_ring_action(bool answer)
{
    return answer ? XIAOTAI_UI_ANSWER : XIAOTAI_UI_REJECT;
}
