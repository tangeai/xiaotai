// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
#include "companion_room.h"

#include <stdio.h>
#include <string.h>

#if XIAOTAI_FEATURE_ROOM

void companion_project_room_menu(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const companion_room_view_t room = companion_room_view(snap);
    static xiaotai_view_item_t items[3];
    static xiaotai_view_action_t actions[2];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t count = 0U;
    items[count++] = (xiaotai_view_item_t){.label = "无密码创建", .intent = COMP_INTENT_ROOM_CREATE_OPEN};
    items[count++] = (xiaotai_view_item_t){.label = "有密码创建", .intent = COMP_INTENT_ROOM_CREATE_PROT};
    actions[1] = (xiaotai_view_action_t){.label = "加入房间", .intent = COMP_INTENT_NAV_ROOM_INVITE,
                                         .role = XIAOTAI_ROLE_PRIMARY};
    if (room.assigned) {
        items[count++] = (xiaotai_view_item_t){
            .label = "连接房间",
            .detail = "已分配对讲房",
            .intent = COMP_INTENT_ROOM_JOIN_ASSIGNED,
            .value = companion_ticket_value(st->room_ticket),
            .state = companion_room_can_connect(snap) ? 0 : XIAOTAI_STATE_DISABLED,
            .icon = XIAOTAI_ICON_GROUP,
        };
    }
    actions[0] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    const char *err_txt = companion_room_error(snap->room_error, false);
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST,
        .id = "room.menu",
        .title = "多人对讲",
        .status = err_txt ? err_txt : (room.assigned ? snap->room_code : "未加入"),
        .items = items,
        .item_count = count,
        .actions = actions,
        .action_count = 2U,
        .flags = XIAOTAI_VIEW_GRID,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
}

void companion_project_room_invite(companion_ui_state_t *st)
{
    const bool number = st->room_input == ROOM_NUMBER;
    const bool create = st->room_input == ROOM_NEW_SECRET;
    const char *error = companion_room_error(st->snap.room_error, false);
    const char *title = number ? "输入6位房间号" : create ? "设置4位密码" : "输入4位密码";
    static const xiaotai_view_action_t actions[] = {
        {.label = "返回", .intent = COMP_INTENT_NAV_BACK, .role = XIAOTAI_ROLE_BACK},
        {.label = "确定", .intent = COMP_INTENT_ROOM_INVITE_SUBMIT, .role = XIAOTAI_ROLE_PRIMARY},
    };
    static xiaotai_view_field_t field;
    field = (xiaotai_view_field_t){
        .kind = XIAOTAI_FIELD_DIGITS, .label = number ? "房间号" : "密码",
        .intent = number ? COMP_INTENT_ROOM_INVITE_CODE : COMP_INTENT_ROOM_INVITE_PASS,
        .flags = number ? 0 : XIAOTAI_FIELD_MASKED | (create ? 0 : XIAOTAI_FIELD_ALLOW_EMPTY),
        .max = number ? XIAOTAI_UI_ROOM_CODE_DIGITS : XIAOTAI_UI_ROOM_PASSWORD_DIGITS,
        .text = number ? st->invite_code : st->invite_password,
    };
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_FORM, .id = number ? "room.code" : create ? "room.create" : "room.password",
        .title = title, .status = error ? error : st->room_input == ROOM_SECRET ? "无密码直接点击确定" : NULL,
        .fields = &field, .field_count = 1, .actions = actions, .action_count = 2,
        .layer = XIAOTAI_LAYER_PAGE, .display = st->cfg.display,
    };
    /* The wide renderer's form is four columns even on a square. Its
     * list grid gives the same 3 x 4 keypad as a compact form. */
    xiaotai_ui_info_t info;
    if (!xiaotai_ui_inspect(st->cfg.display, &info) && companion_wide_layout(&info)) {
        static xiaotai_view_item_t pad[ROOM_KEY_COUNT];
        static char heading[64];
        const size_t n = strlen(field.text);
        snprintf(heading, sizeof heading, "%s %.*s", number ? "房号" : create ? "设置4位密码" : "密码",
                 (int)n, number ? field.text : "****");
        view.title = heading;
        view.kind = XIAOTAI_VIEW_LIST;
        view.flags = XIAOTAI_VIEW_GRID;
        view.fields = NULL;
        view.field_count = 0;
        view.action_count = 1;
        view.items = pad;
        view.item_count = ROOM_KEY_COUNT;
        for (int i = 0; i < ROOM_KEY_COUNT; ++i)
            pad[i] = (xiaotai_view_item_t){.label = companion_room_keys[i], .intent = COMP_INTENT_ROOM_KEY,
                .value = 16 * st->room_input + i + 1};
        if (!companion_room_length_ok(st->room_input, n))
            pad[ROOM_KEY_SUBMIT - 1].state = XIAOTAI_STATE_DISABLED;
    }
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
}

void companion_project_room_active(companion_ui_state_t *st)
{
    companion_ensure_members_cache(st);
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const companion_room_view_t room = companion_room_view(snap);
    static xiaotai_view_item_t items[COMPANION_ROOM_PAGE_SIZE + 1U];
    static xiaotai_view_action_t actions[5];
    static char title[40];
    static char subtitle[96];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    snprintf(title, sizeof title, "对讲房 %s", room.assigned ? snap->room_code : "------");

    /* Display local password ONLY for locally-created protected rooms, wiping
     * both temporary password and subtitle buffers immediately after show(). */
    bool has_local_pw = false;
    xiaotai_ui_room_password_t local_pw = {0};
    if (snap->room_created_locally && snap->room_has_password &&
        xiaotai_ui_room_password_local(snap->room.generation, &local_pw) == XIAOTAI_OK &&
        local_pw.digits[0] != '\0') {
        has_local_pw = true;
    }

    const bool local_only = room.connected && !snap->room_members;
    if (room.connecting) {
        companion_copy(subtitle, sizeof subtitle, "正在连接对讲房…");
    } else if (has_local_pw) {
        snprintf(subtitle, sizeof subtitle, "密码:%s  %s",
                 local_pw.digits, snap->talker[0] ? snap->talker : "等待发言");
    } else if (snap->talker[0]) {
        snprintf(subtitle, sizeof subtitle, "发言中: %s", snap->talker);
    } else {
        snprintf(subtitle, sizeof subtitle, "成员 %u 人 · %s",
                 local_only ? 1U : (unsigned)snap->room_members, snap->room_has_password ? "密码房" : "公开房");
    }
    companion_wipe(&local_pw, sizeof local_pw);

    size_t item_count = 0U;
    if (st->member_cache_count == 0U) {
        items[item_count++] = (xiaotai_view_item_t){
            .label = local_only ? "本机" : room.connected ? "房间已连接" : "正在加入房间",
            .detail = snap->ptt ? "本机发言中" : "按住对讲键说话",
            .icon = XIAOTAI_ICON_GROUP,
        };
    } else {
        if (st->room_page_offset >= st->member_cache_count) {
            st->room_page_offset = 0U;
        }
        for (uint16_t k = 0U;
             k < COMPANION_ROOM_PAGE_SIZE && (uint16_t)(st->room_page_offset + k) < st->member_cache_count;
             ++k) {
            const xiaotai_ui_room_member_t *m = &st->member_cache[st->room_page_offset + k];
            items[item_count++] = (xiaotai_view_item_t){
                .label = m->name[0] ? m->name : "成员",
                .detail = m->speaking ? "发言中" : "在线",
                .icon = m->speaking ? XIAOTAI_ICON_MIC : XIAOTAI_ICON_CONTACTS,
                .state = m->speaking ? (uint8_t)XIAOTAI_STATE_CHECKED : 0U,
            };
        }
    }

    size_t n_act = 0U;
    if (room.connected) {
        actions[n_act++] = (xiaotai_view_action_t){
            .label = snap->ptt ? "松开结束" : "按住说话",
            .icon = snap->ptt ? XIAOTAI_ICON_MIC : XIAOTAI_ICON_SOUND,
            .intent = COMP_INTENT_ROOM_PTT,
            .trigger = (uint8_t)XIAOTAI_TRIGGER_HOLD,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_POSITIVE,
            .state = snap->ptt ? (uint8_t)XIAOTAI_STATE_CHECKED : 0U,
        };
        if (st->member_cache_count > COMPANION_ROOM_PAGE_SIZE) {
            snprintf(title, sizeof title, "%s  %u/%u页  %u/%u人", snap->room_code,
                     st->room_page_offset / COMPANION_ROOM_PAGE_SIZE + 1,
                     (st->member_cache_count + COMPANION_ROOM_PAGE_SIZE - 1) / COMPANION_ROOM_PAGE_SIZE,
                     (unsigned)st->member_cache_count, (unsigned)snap->room_members);
            actions[n_act++] = (xiaotai_view_action_t){.label = "上一页", .intent = COMP_INTENT_ROOM_PREV,
                .state = st->room_page_offset ? 0 : XIAOTAI_STATE_DISABLED};
            actions[n_act++] = (xiaotai_view_action_t){
                .label = "下一页",
                .state = st->room_page_offset + COMPANION_ROOM_PAGE_SIZE >= st->member_cache_count ?
                         XIAOTAI_STATE_DISABLED : 0,
                .icon = XIAOTAI_ICON_NEXT,
                .intent = COMP_INTENT_ROOM_PAGE_NEXT,
                .role = (uint8_t)XIAOTAI_ROLE_AUX,
            };
        }
    }
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "断开返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_ROOM_DISCONNECT,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "退出房间",
        .icon = XIAOTAI_ICON_HANGUP,
        .intent = COMP_INTENT_ROOM_LEAVE_ASK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };

    for (size_t i = 0; i < n_act; ++i) actions[i].value = companion_ticket_value(st->room_ticket);
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST,
        .id = "room.active",
        .title = title,
        .subtitle = subtitle,
        .status = snap->ptt ? "发言中" : "监听中",
        .items = items,
        .item_count = item_count,
        .actions = actions,
        .action_count = n_act,
        .timer_mode = room.connected ? (uint8_t)XIAOTAI_TIMER_ELAPSED : (uint8_t)XIAOTAI_TIMER_NONE,
        .timer_s = (int32_t)snap->room.elapsed_s,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
    if (has_local_pw) {
        companion_wipe(subtitle, sizeof subtitle);
    }
}
#endif
