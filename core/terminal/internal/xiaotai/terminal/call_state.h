// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai_terminal_config.h"

/* Keep signed deadline comparisons within a half-period of the 32-bit clock. */
#if XIAOTAI_PRODUCT_RING_TIMEOUT_S < 1 || XIAOTAI_PRODUCT_RING_TIMEOUT_S > 2147483
#error "Call ring timeout is outside the monotonic clock range"
#endif
#define XT_RING_MS (XIAOTAI_PRODUCT_RING_TIMEOUT_S * 1000u)

typedef enum {
    XT_RING, XT_WAIT_ACCESS, XT_CONNECT, XT_WAIT_CONFIRM,
} xt_call_stage_t;

typedef enum {
    XT_WAIT, XT_EXPIRE, XT_FAIL, XT_QUERY_ACCESS, XT_JOIN, XT_CONFIRM_PEER, XT_ACTIVATE,
} xt_call_action_t;

/* Snapshot in the call owner. Never retain a transport handle here. */
typedef struct {
    xt_call_stage_t stage;
    uint32_t now, since, peer_since;
    int error;
    bool wechat, incoming, accept, stopping;
    bool have_access, connect_done, have_peer, same_peer, answered;
} xt_call_setup_t;

xt_call_action_t xt_call_next(const xt_call_setup_t *call);
