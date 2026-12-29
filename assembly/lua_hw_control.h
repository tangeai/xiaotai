// SPDX-License-Identifier: MIT
#pragma once
/* Optional composition glue. One zero-initialized bridge per session. Each
 * stage has one caller. Unregister on the owner, drain and stop both pumps
 * before destroying the session or reclaiming the bridge. */
#include <stdatomic.h>
#include "xiaotai/hw_ctrl_types.h"
#include "xiaotai/port/err.h"

typedef bool (*lua_hw_dispatch_fn)(void *, const xiaotai_hw_ctrl_cmd_t *, xiaotai_hw_ctrl_ack_t *);

typedef struct {
    atomic_uint state;
    unsigned binding;
    xiaotai_hw_ctrl_cmd_t cmd;
    xiaotai_hw_ctrl_ack_t reply;
} lua_hw_item_t;

enum { LUA_HW_DEPTH = 4 };
typedef struct {
    lua_hw_item_t items[LUA_HW_DEPTH];
    unsigned write, read, send;
    atomic_uint binding;
    lua_hw_dispatch_fn dispatch;
    void *ctx; /* borrowed on LVGL only */
} lua_hw_control_t;

/* [owner] Install as the session's hw_ctrl handler with the bridge as ctx.
 * False leaves the normal acknowledgement with the cloud service. */
bool lua_hw_control_offer(void *ctx, const xiaotai_hw_ctrl_cmd_t *cmd);
/* [LVGL] Bind after mount, even when covered. Unbind with NULL before
 * explicit replacement or destruction. After ui_switch_tick(sw) and before
 * lua_hw_control_tick(), check ui_switch_lua(sw) for a change. A fault or
 * rescue may have freed the old context. Unbind immediately on change,
 * then bind only the current subscriber. Never dereference the old ctx. */
void lua_hw_control_bind(lua_hw_control_t *bridge, lua_hw_dispatch_fn dispatch, void *ctx);
/* [LVGL] One command per call, including while unbound. Pass the current
 * connected generation or zero when disconnected. False means no work. */
bool lua_hw_control_tick(lua_hw_control_t *bridge, uint64_t generation);
/* [worker] Take a reply for one send. NOT_FOUND if none, INVALID_STATE for
 * a retired connection. The session must recheck generation before sending. */
xiaotai_err_t lua_hw_control_take(lua_hw_control_t *bridge, xiaotai_hw_ctrl_ack_t *out);
