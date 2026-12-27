// SPDX-License-Identifier: MIT
/* Page groups 3 (WeChat & Device 1:1 Calls / Contacts / Recent Calls),
 * 4 (Group Intercom Room), and 5 (H5 Live View & Talkback) for Layer-1
 * stateless app/companion_ui. Pure C11, zero raw heap, zero wx_* credentials. */
#include "companion_ui_internal.h"

#include <stdio.h>
#include <string.h>

static const char *room_error_text(uint8_t err)
{
    switch (err) {
    case XIAOTAI_UI_ROOM_ERR_NOT_FOUND:      return "房间不存在";
    case XIAOTAI_UI_ROOM_ERR_WRONG_PASSWORD: return "房间密码错误";
    case XIAOTAI_UI_ROOM_ERR_LOCKED:         return "房间已锁定";
    case XIAOTAI_UI_ROOM_ERR_FULL:           return "房间人数已满";
    case XIAOTAI_UI_ROOM_ERR_CLOSED:         return "房间已解散";
    case XIAOTAI_UI_ROOM_ERR_NETWORK:        return "房间连接失败";
    default:                                 return NULL;
    }
}

void companion_project_detail(companion_ui_state_t *st)
{
    const bool wechat = st->detail_wechat;
    const uint16_t i = st->detail_index;
    const char *name = wechat ? st->wechat_cache[i].name : st->device_cache[i].name;
    const bool offline = !wechat && st->device_cache[i].online_known && !st->device_cache[i].online;
    const uint64_t mask = offline ? 0 : st->snap.actions;
    const int32_t ticket = companion_dial_value(st->dial_serial, i);
    static xiaotai_view_item_t items[2];
    static const xiaotai_view_action_t back = {
        .label = "返回", .icon = XIAOTAI_ICON_BACK, .intent = COMP_INTENT_OVERLAY_DISMISS, .role = XIAOTAI_ROLE_BACK,
    };
    size_t count = 0;
    if (companion_dial_action(mask, wechat, false, 0))
        items[count++] = (xiaotai_view_item_t){
            .label = "语音通话", .intent = COMP_INTENT_DETAIL_AUDIO, .value = ticket,
        };
    if (companion_dial_action(mask, wechat, true, st->detail_dir))
        items[count++] = (xiaotai_view_item_t){
            .label = companion_mode_label(st->detail_dir, true), .intent = COMP_INTENT_DETAIL_VIDEO, .value = ticket,
        };
    if (!count)
        items[count++] = (xiaotai_view_item_t){.label = "暂不可呼叫", .state = XIAOTAI_STATE_DISABLED};
    const xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST, .layer = XIAOTAI_LAYER_OVERLAY, .display = st->cfg.display,
        .id = "contact.detail", .title = name[0] ? name : "联系人", .status = offline ? "离线" : NULL,
        .items = items, .item_count = count, .actions = &back, .action_count = 1U,
    };
    companion_show_overlay(st, &view);
}

void companion_project_contacts(companion_ui_state_t *st)
{
    companion_ensure_contacts_cache(st);
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[XIAOTAI_VIEW_ITEMS_MAX];
    static xiaotai_view_action_t actions[4];
    static char device_details[COMPANION_MAX_CONTACTS][24];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t count = 0U;
    if (st->wechat_cache_count == 0U && snap->wechat_count == 0U) {
        items[count++] = (xiaotai_view_item_t){
            .label = "微信联系人(未授权)",
            .detail = "点击查看绑定引导",
            .intent = COMP_INTENT_CALL_WECHAT_GUIDE,
            .icon = XIAOTAI_ICON_PHONE,
        };
    } else {
        for (uint16_t i = 0U; i < st->wechat_cache_count && count < XIAOTAI_VIEW_ITEMS_MAX; ++i) {
            const xiaotai_ui_wechat_contact_t *wc = &st->wechat_cache[i];
            items[count++] = (xiaotai_view_item_t){
                .label = wc->name[0] ? wc->name : "微信联系人",
                .detail = "微信",
                .intent = COMP_INTENT_CALL_WECHAT,
                .value = companion_dial_value(st->dial_serial, i),
                .icon = XIAOTAI_ICON_PHONE,
            };
        }
    }

    for (uint16_t i = 0U; i < st->device_cache_count && count < XIAOTAI_VIEW_ITEMS_MAX; ++i) {
        const xiaotai_ui_contact_t *dc = &st->device_cache[i];
        const char *st_text = !dc->online_known ? "设备" : (dc->online ? "设备在线" : "设备离线");
        companion_copy(device_details[i], sizeof device_details[i], st_text);
        items[count++] = (xiaotai_view_item_t){
            .label = dc->name[0] ? dc->name : "设备联系人",
            .detail = device_details[i],
            .intent = COMP_INTENT_CALL_DEVICE,
            .value = companion_dial_value(st->dial_serial, i),
            .icon = XIAOTAI_ICON_CONTACTS,
            .state = (dc->online_known && !dc->online) ? (uint8_t)XIAOTAI_STATE_DISABLED : 0U,
        };
    }

    size_t n_act = 0U;
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "最近通话",
        .icon = XIAOTAI_ICON_CLOCK,
        .intent = COMP_INTENT_NAV_RECENT,
    };
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "刷新",
        .icon = XIAOTAI_ICON_REFRESH,
        .intent = COMP_INTENT_CONTACTS_REFRESH,
    };
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST,
        .id = "contacts",
        .title = "联系人通话",
        .items = items,
        .item_count = count,
        .actions = actions,
        .action_count = n_act,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_CALL);
}

void companion_project_recent_calls(companion_ui_state_t *st)
{
    companion_ensure_recent_cache(st);
    static xiaotai_view_item_t items[COMPANION_MAX_RECENT];
    static xiaotai_view_action_t actions[1];
    static char details[COMPANION_MAX_RECENT][40];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t count = 0U;
    if (st->recent_cache_count == 0U) {
        items[count++] = (xiaotai_view_item_t){
            .label = "暂无通话记录",
            .detail = "通话结束后将显示在此处",
        };
    } else {
        for (uint16_t i = 0U; i < st->recent_cache_count && count < COMPANION_MAX_RECENT; ++i) {
            const xiaotai_ui_recent_call_t *rc = &st->recent_cache[i];
            const char *icon = XIAOTAI_ICON_CALL_OUT;
            const char *dir = "去电";
            if (rc->direction == XIAOTAI_UI_CALL_DIR_INCOMING) {
                icon = XIAOTAI_ICON_CALL_IN;
                dir = "来电";
            } else if (rc->direction == XIAOTAI_UI_CALL_DIR_MISSED) {
                icon = XIAOTAI_ICON_CALL_MISSED;
                dir = "未接";
            }
            if (rc->duration_s > 0U) {
                snprintf(details[i], sizeof details[i], "%s %s %lu秒",
                         rc->is_wechat ? "微信" : "设备", dir, (unsigned long)rc->duration_s);
            } else {
                snprintf(details[i], sizeof details[i], "%s %s",
                         rc->is_wechat ? "微信" : "设备", dir);
            }
            items[count++] = (xiaotai_view_item_t){
                .label = rc->peer[0] ? rc->peer : "未知联系人",
                .detail = details[i],
                .intent = rc->contact_index_valid ? COMP_INTENT_CALL_REDIAL : NULL,
                .value = companion_dial_value(st->dial_serial, i),
                .icon = icon,
            };
        }
    }

    actions[0] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST,
        .id = "recent_calls",
        .title = "最近通话",
        .items = items,
        .item_count = count,
        .actions = actions,
        .action_count = 1U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_CALL);
}

void companion_project_call(companion_ui_state_t *st, bool as_overlay)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_action_t actions[4];
    memset(actions, 0, sizeof actions);

    const uint8_t dir = snap->call.video_dir;
    const bool video = snap->call.video || dir || snap->call_video_dir;
    const bool downlink = companion_downlink(snap) && companion_video_available();
    const char *title = companion_call_label(snap);
    const char *direction = title;
    if (snap->call.state == XIAOTAI_UI_CALL_RINGING && companion_sends(dir))
        direction = "接听后对方可见画面";
    const char *peer = snap->call.peer[0] ? snap->call.peer : "对方";
    const char *state_text = "通话中";
    const char *emotion = XIAOTAI_EMOTION_NEUTRAL;

    switch (snap->call.state) {
    case XIAOTAI_UI_CALL_RINGING:
        state_text = video ? "视频来电" : "语音来电";
        emotion = XIAOTAI_EMOTION_RINGING;
        break;
    case XIAOTAI_UI_CALL_DIALING:
        state_text = "正在呼叫…";
        emotion = XIAOTAI_EMOTION_DIALING;
        break;
    case XIAOTAI_UI_CALL_ANSWERING:
    case XIAOTAI_UI_CALL_CONNECTING:
        state_text = "正在连接…";
        emotion = XIAOTAI_EMOTION_DIALING;
        break;
    default:
        state_text = "通话中";
        break;
    }

    size_t n_act = 0U;
    if (snap->call.state == XIAOTAI_UI_CALL_RINGING) {
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "接听",
            .icon = XIAOTAI_ICON_ACCEPT,
            .intent = COMP_INTENT_CALL_ANSWER,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_POSITIVE,
        };
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "拒接",
            .icon = XIAOTAI_ICON_HANGUP,
            .intent = COMP_INTENT_CALL_REJECT,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
    } else {
        if (snap->call.state == XIAOTAI_UI_CALL_TALKING) {
            /* Product spec: mic toggle button must reflect current state ("麦克风已开"/"麦克风已关"). */
            actions[n_act++] = (xiaotai_view_action_t){
                .label = snap->call_mic_muted ? "麦克风已关" : "麦克风已开",
                .icon = snap->call_mic_muted ? XIAOTAI_ICON_MIC_OFF : XIAOTAI_ICON_MIC,
                .intent = COMP_INTENT_CALL_MIC_TOGGLE,
                .role = (uint8_t)XIAOTAI_ROLE_AUX,
                .state = snap->call_mic_muted ? (uint8_t)XIAOTAI_STATE_CHECKED : 0U,
            };
            if (companion_camera_control(snap)) {
                actions[n_act++] = (xiaotai_view_action_t){
                    .label = snap->call_camera_off ? "摄像头已关" : "摄像头已开",
                    .icon = snap->call_camera_off ? XIAOTAI_ICON_CAMERA_OFF : XIAOTAI_ICON_CAMERA,
                    .intent = COMP_INTENT_CALL_CAM_TOGGLE,
                    .state = snap->call_camera_off ? (uint8_t)XIAOTAI_STATE_CHECKED : 0U,
                };
            }
            if (!snap->call_is_wechat && downlink &&
                (snap->actions & (UINT64_C(1) << XIAOTAI_UI_CALL_VIDEO_ROTATE)) != 0U) {
                actions[n_act++] = (xiaotai_view_action_t){
                    .label = "旋转画面",
                    .icon = XIAOTAI_ICON_REFRESH,
                    .intent = COMP_INTENT_CALL_ROTATE,
                };
            }
        }
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "挂断",
            .icon = XIAOTAI_ICON_HANGUP,
            .intent = COMP_INTENT_CALL_HANGUP,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
    }

    for (size_t i = 0; i < n_act; ++i) actions[i].value = companion_ticket_value(st->call_ticket);
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_CALL,
        .id = as_overlay ? "call.incoming" : "call.active",
        .title = title,
        .subtitle = peer,
        .text = snap->call.state == XIAOTAI_UI_CALL_TALKING || snap->call.state == XIAOTAI_UI_CALL_RINGING
                    ? direction : state_text,
        .status = state_text,
        .emotion = emotion,
        .actions = actions,
        .action_count = n_act,
        .timer_mode = (snap->call.state == XIAOTAI_UI_CALL_TALKING)
                          ? (uint8_t)XIAOTAI_TIMER_ELAPSED
                          : (uint8_t)XIAOTAI_TIMER_NONE,
        .timer_s = (int32_t)snap->call.talking_s,
        .flags = (downlink && snap->call.state == XIAOTAI_UI_CALL_TALKING && !as_overlay)
                     ? XIAOTAI_VIEW_VIDEO
                     : 0U,
        .layer = (uint8_t)(as_overlay ? XIAOTAI_LAYER_OVERLAY : XIAOTAI_LAYER_PAGE),
        .display = st->cfg.display,
    };
    if (as_overlay) {
        companion_show_overlay(st, &view);
    } else {
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_CALL);
    }
}

void companion_project_room_menu(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[3];
    static xiaotai_view_action_t actions[2];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t count = 0U;
    items[count++] = (xiaotai_view_item_t){.label = "无密码创建", .intent = COMP_INTENT_ROOM_CREATE_OPEN};
    items[count++] = (xiaotai_view_item_t){.label = "有密码创建", .intent = COMP_INTENT_ROOM_CREATE_PROT};
    actions[1] = (xiaotai_view_action_t){.label = "加入房间", .intent = COMP_INTENT_NAV_ROOM_INVITE,
                                         .role = XIAOTAI_ROLE_PRIMARY};
    if (snap->room_code[0] != '\0') {
        items[count++] = (xiaotai_view_item_t){
            .label = "连接房间",
            .detail = "已分配对讲房",
            .intent = COMP_INTENT_ROOM_JOIN_ASSIGNED,
            .icon = XIAOTAI_ICON_GROUP,
        };
    }
    actions[0] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    const char *err_txt = room_error_text(snap->room_error);
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST,
        .id = "room.menu",
        .title = "多人对讲",
        .status = err_txt ? err_txt : (snap->room_code[0] ? snap->room_code : "未加入"),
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
    const char *error = room_error_text(st->snap.room_error);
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
        .max = number ? 6 : 4, .text = number ? st->invite_code : st->invite_password,
    };
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_FORM, .id = number ? "room.code" : create ? "room.create" : "room.password",
        .title = title, .status = error ? error : st->room_input == ROOM_SECRET ? "无密码直接点击确定" : NULL,
        .fields = &field, .field_count = 1, .actions = actions, .action_count = 2,
        .layer = XIAOTAI_LAYER_PAGE, .display = st->cfg.display,
    };
    /* Landscape forms use a four-column keyboard. Their list grid gives
     * three equal columns, while portrait forms already use a 3 x 4 pad. */
    xiaotai_ui_info_t info;
    if (!xiaotai_ui_inspect(st->cfg.display, &info) && info.width > info.height) {
        static const char *const keys[] = {"1","2","3","4","5","6","7","8","9","删除","0","确定"};
        static xiaotai_view_item_t pad[12];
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
        view.item_count = 12;
        for (int i = 0; i < 12; ++i)
            pad[i] = (xiaotai_view_item_t){.label = keys[i], .intent = COMP_INTENT_ROOM_KEY,
                .value = 16 * st->room_input + i + 1};
        if (n != (size_t)field.max && !(st->room_input == ROOM_SECRET && !n))
            pad[11].state = XIAOTAI_STATE_DISABLED;
    }
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
}

void companion_project_room_active(companion_ui_state_t *st)
{
    companion_ensure_members_cache(st);
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[COMPANION_ROOM_PAGE_SIZE + 1U];
    static xiaotai_view_action_t actions[5];
    static char title[40];
    static char subtitle[96];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    if (st->room_page_gen != snap->room.generation) {
        st->room_page_gen = snap->room.generation;
        st->room_page_offset = 0U;
    }

    snprintf(title, sizeof title, "对讲房 %s", snap->room_code[0] ? snap->room_code : "------");

    /* Display local password ONLY for locally-created protected rooms, wiping
     * both temporary password and subtitle buffers immediately after show(). */
    bool has_local_pw = false;
    xiaotai_ui_room_password_t local_pw = {0};
    if (snap->room_created_locally && snap->room_has_password &&
        xiaotai_ui_room_password_local(snap->room.generation, &local_pw) == XIAOTAI_OK &&
        local_pw.digits[0] != '\0') {
        has_local_pw = true;
    }

    if (snap->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        companion_copy(subtitle, sizeof subtitle, "正在连接对讲房…");
    } else if (has_local_pw) {
        snprintf(subtitle, sizeof subtitle, "密码:%s  %s",
                 local_pw.digits, snap->talker[0] ? snap->talker : "等待发言");
    } else if (snap->talker[0]) {
        snprintf(subtitle, sizeof subtitle, "发言中: %s", snap->talker);
    } else {
        snprintf(subtitle, sizeof subtitle, "成员 %u 人 · %s",
                 (unsigned)snap->room_members, snap->room_has_password ? "密码房" : "公开房");
    }
    companion_wipe(&local_pw, sizeof local_pw);

    size_t item_count = 0U;
    if (st->member_cache_count == 0U) {
        items[item_count++] = (xiaotai_view_item_t){
            .label = snap->room.state == XIAOTAI_UI_SESSION_ACTIVE ? "房间已连接" : "正在加入房间",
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
    if (snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) {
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
        .timer_mode = (snap->room.state == XIAOTAI_UI_SESSION_ACTIVE)
                          ? (uint8_t)XIAOTAI_TIMER_ELAPSED
                          : (uint8_t)XIAOTAI_TIMER_NONE,
        .timer_s = (int32_t)snap->room.elapsed_s,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
    if (has_local_pw) {
        companion_wipe(subtitle, sizeof subtitle);
    }
}

void companion_project_live_view(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_action_t actions[2];
    memset(actions, 0, sizeof actions);

    size_t n_act = 0U;
    if (snap->view_talkback != 0U) {
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "结束对讲",
            .icon = XIAOTAI_ICON_STOP,
            .intent = COMP_INTENT_VIEW_TB_STOP,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
    }
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "关闭查看",
        .icon = XIAOTAI_ICON_HANGUP,
        .intent = COMP_INTENT_VIEW_CLOSE,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };

    const char *sub = (snap->view.state == XIAOTAI_UI_SESSION_CONNECTING)
                          ? "正在建立实时画面…"
                          : (snap->view_talkback ? "远端双向对讲中" : "远端正在查看实时画面");

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_CALL,
        .id = "live.view",
        .title = "实时查看",
        .subtitle = sub,
        .text = snap->view_talkback ? "点击可主动结束对讲" : "实时监控中",
        .status = snap->view_talkback ? "对讲中" : "查看中",
        .actions = actions,
        .action_count = n_act,
        .timer_mode = (snap->view.state == XIAOTAI_UI_SESSION_ACTIVE)
                          ? (uint8_t)XIAOTAI_TIMER_ELAPSED
                          : (uint8_t)XIAOTAI_TIMER_NONE,
        .timer_s = (int32_t)snap->view.elapsed_s,
        .flags = snap->view_video && companion_video_available() ? XIAOTAI_VIEW_VIDEO : 0U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_LIVE_VIEW);
}
