// SPDX-License-Identifier: MIT
#include "lua_hw_control.h"
#include <string.h>

/* Each slot transfers ownership in one direction. The owner never waits for
 * Lua or the sender. Claiming a request reserves space for its reply too. */
enum { FREE, QUEUED, READY };

void lua_hw_control_bind(lua_hw_control_t *b, lua_hw_dispatch_fn dispatch, void *ctx)
{
    if (!b) return;
    b->dispatch = dispatch;
    b->ctx = ctx;
    /* Even epochs disable admission. A later script never inherits queued input. */
    unsigned epoch = (atomic_load(&b->binding) | 1U) + 1U;
    atomic_store(&b->binding, epoch | (unsigned)(dispatch != NULL));
}

bool lua_hw_control_offer(void *ctx, const xiaotai_hw_ctrl_cmd_t *cmd)
{
    lua_hw_control_t *b = ctx;
    if (!b || !cmd || !cmd->generation) return false;
    unsigned binding = atomic_load(&b->binding);
    lua_hw_item_t *item = &b->items[b->write];
    if (!(binding & 1U) || atomic_load(&item->state) != FREE) return false;
    item->cmd = *cmd;
    item->binding = binding;
    atomic_store(&item->state, QUEUED);
    b->write = (b->write + 1U) % LUA_HW_DEPTH;
    return true;
}

bool lua_hw_control_tick(lua_hw_control_t *b, uint64_t generation)
{
    if (!b) return false;
    lua_hw_item_t *item = &b->items[b->read];
    if (atomic_load(&item->state) != QUEUED) return false;
    const xiaotai_hw_ctrl_cmd_t *c = &item->cmd;
    xiaotai_hw_ctrl_ack_t *reply = &item->reply;
    if (generation != c->generation) {
        reply->generation = 0; /* stale, retire in FIFO order without sending */
    } else if (item->binding != atomic_load(&b->binding) || !b->dispatch(b->ctx, c, reply)) {
        /* Match the cloud default when Lua declines after admission. */
        *reply = (xiaotai_hw_ctrl_ack_t){
            .generation = generation, .ok = true,
            .active = c->action == XIAOTAI_HW_CTRL_ACTION_HOLD_START || c->action == XIAOTAI_HW_CTRL_ACTION_HOLD_PING
        };
        memcpy(reply->control, c->control, sizeof reply->control);
        memcpy(reply->req_id, c->req_id, sizeof reply->req_id);
    }
    atomic_store(&item->state, READY);
    b->read = (b->read + 1U) % LUA_HW_DEPTH;
    return true;
}

xiaotai_err_t lua_hw_control_take(lua_hw_control_t *b, xiaotai_hw_ctrl_ack_t *out)
{
    if (!b || !out) return XIAOTAI_ERR_INVALID_ARG;
    lua_hw_item_t *item = &b->items[b->send];
    if (atomic_load(&item->state) != READY) return XIAOTAI_ERR_NOT_FOUND;
    const bool current = item->reply.generation != 0;
    if (current) *out = item->reply;
    atomic_store(&item->state, FREE);
    b->send = (b->send + 1U) % LUA_HW_DEPTH;
    return current ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}
