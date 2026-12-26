// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/call_state.h"

static xt_call_action_t until(uint32_t elapsed, uint32_t limit)
{
    return elapsed >= limit ? XT_EXPIRE : XT_WAIT;
}

/* The two signaling profiles use different confirmation messages. A
 * device caller in either profile requires the answer on its own handle.
 * For voice calls a WeChat answer must also refer to the live peer. */
static xt_call_action_t confirm(const xt_call_setup_t *c, uint32_t elapsed)
{
    bool confirmed = c->same_peer;
    uint32_t timeout = 30000u;
    if (c->incoming || c->wechat) {
        if (XIAOTAI_ENABLE_VIDEO_CALL || !c->wechat) confirmed = c->answered;
        if (!XIAOTAI_ENABLE_VIDEO_CALL && c->wechat && c->incoming) timeout = 15000u;
    } else if (!XIAOTAI_ENABLE_VIDEO_CALL && c->have_peer) {
        /* Allow a full room confirmation window after the later of the
         * reverse connection and receipt of the room information. */
        uint32_t peer_elapsed = c->now - c->peer_since;
        if (peer_elapsed < elapsed) elapsed = peer_elapsed;
        timeout = 10000u;
    }
    if (c->have_peer && confirmed) return XT_ACTIVATE;
    return until(elapsed, timeout);
}

xt_call_action_t xt_call_next(const xt_call_setup_t *c)
{
    /* The owner drains a stop request before performing another effect. */
    if (!c || c->stopping) return XT_WAIT;
    const uint32_t elapsed = c->now - c->since;
    switch (c->stage) {
    case XT_RING:
        if (c->accept) return c->wechat ? XT_JOIN : XT_QUERY_ACCESS;
        return until(elapsed, XT_RING_MS);
    case XT_WAIT_ACCESS:
        return c->have_access ? XT_JOIN : until(elapsed, 30000u);
    case XT_CONNECT:
        if (c->connect_done) return c->error ? XT_FAIL : XT_CONFIRM_PEER;
        return until(elapsed, c->wechat && !XIAOTAI_ENABLE_VIDEO_CALL ? 10000u : 15000u);
    case XT_WAIT_CONFIRM:
        return confirm(c, elapsed);
    default:
        return XT_FAIL;
    }
}
