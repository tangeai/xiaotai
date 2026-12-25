// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/ui_contract.h"

/* Read the generation from what was shown. A late touch must not change
 * the currently active call, binding or address book by accident. */
static inline xiaotai_err_t live_post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted)
{
    const xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = (uint8_t)action,
        .muted = muted,
        .value = value,
        .generation = generation,
    };
    return xiaotai_ui_post(&req);
}
