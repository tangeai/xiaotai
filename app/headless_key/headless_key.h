// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/key_gesture.h"
#include "xiaotai/product_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    xiaotai_key_slot_t main;
    uint64_t ai_generation, call_generation;
    xiaotai_key_ctx_t context;
    bool ready;
    uint8_t binding_state;
    /* Pin only the gesture's authorization, never a contact or a route. */
    uint64_t dial_book, binding_generation;
} headless_key_t;

/* Zero initialize once at boot. Call on serialized UI ticks with the
 * borrowed, nonblocking input table. Suppress input and wake for the first
 * 3000 ms. Poll even on idle ticks so a pending single click can expire.
 * If held at the first valid sample, the input source must
 * arm on release without a click. Wake denotes an already confirmed
 * voice event. No input pointers are retained. */
xiaotai_err_t headless_key_poll(headless_key_t *key, const xiaotai_interaction_policy_t *policy,
                                const xiaotai_live_display_t *input, uint32_t uptime_ms, bool wake);

#ifdef __cplusplus
}
#endif
