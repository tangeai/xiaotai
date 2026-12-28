// SPDX-License-Identifier: MIT
#pragma once

#include "companion_actions.h"

/* Assignment survives disconnect. An error can coexist with an assignment
 * or a live session, so it must not hide the explicit reconnect affordance. */
typedef struct {
    bool assigned;
    bool connected;
    bool connecting;
    bool pending;
} companion_room_view_t;

static inline companion_room_view_t companion_room_view(const xiaotai_ui_snapshot_t *s)
{
    const bool connecting = s->room.state == XIAOTAI_UI_SESSION_CONNECTING;
    return (companion_room_view_t){
        .assigned = s->room_code[0] != 0,
        .connected = s->room.state == XIAOTAI_UI_SESSION_ACTIVE,
        .connecting = connecting,
        .pending = connecting || s->room.state == XIAOTAI_UI_SESSION_ENDING,
    };
}

/* Only the press needs both actions. Release must remain possible after
 * preemption, subject to each input adapter's generation check. */
static inline bool companion_room_can_press(const xiaotai_ui_snapshot_t *s)
{
    return s->room.generation && companion_room_view(s).connected && !s->ptt && companion_ptt_allowed(s->actions);
}

/* Keep the wording supported by each layout's font set. */
static inline const char *companion_room_error(uint8_t error, bool large)
{
    switch (error) {
    case XIAOTAI_UI_ROOM_ERR_NONE:           return NULL;
    case XIAOTAI_UI_ROOM_ERR_NOT_FOUND:      return "房间不存在";
    case XIAOTAI_UI_ROOM_ERR_WRONG_PASSWORD: return large ? "房间密码不正确" : "房间密码错误";
    case XIAOTAI_UI_ROOM_ERR_LOCKED:         return "房间已锁定";
    case XIAOTAI_UI_ROOM_ERR_FULL:           return large ? "房间已满" : "房间人数已满";
    case XIAOTAI_UI_ROOM_ERR_CLOSED:         return large ? "房间已关闭" : "房间已解散";
    case XIAOTAI_UI_ROOM_ERR_NETWORK:        return large ? "网络连接失败" : "房间连接失败";
    default:                                 return "房间操作失败";
    }
}
