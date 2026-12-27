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

/* The contract offers one outgoing video choice for a WeChat peer.
 * Only advertise duplex when a concurrent local pair exists. */
static bool has_duplex(const xiaotai_ui_video_view_t *caps)
{
    for (unsigned up = 0; up < 2; ++up)
        for (unsigned down = 0; down < 2; ++down)
            if ((caps->up_mask & (2U << up)) && (caps->down_mask & (2U << down)) &&
                (caps->duplex_mask & (1U << (2U * up + down)))) return true;
    return false;
}

void companion_project_detail(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    const bool wechat = snap->wechat_count != 0;
    const char *name = wechat ? st->wechat_cache[0].name : st->device_cache[0].name;
    const bool offline = !wechat && st->device_cache[0].online_known && !st->device_cache[0].online;
    const int32_t ticket = companion_dial_value(st->dial_serial, 0U);
    const uint8_t audio = wechat ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL;
    static xiaotai_view_item_t items[2];
    static const xiaotai_view_action_t back = {
        .label = "返回", .icon = XIAOTAI_ICON_BACK, .intent = COMP_INTENT_OVERLAY_DISMISS, .role = XIAOTAI_ROLE_BACK,
    };
    items[0] = (xiaotai_view_item_t){
        .label = "语音呼叫", .intent = COMP_INTENT_DETAIL_AUDIO, .value = ticket,
        .state = offline || !(snap->actions & (UINT64_C(1) << audio)) ? XIAOTAI_STATE_DISABLED : 0,
    };
    st->detail_video = 0;
    size_t count = 1U;
    xiaotai_ui_video_view_t caps = {0};
    if (!offline && (!wechat || st->wechat_cache[0].video_capable) &&
        xiaotai_ui_video_view(snap->revision, &caps) == XIAOTAI_OK && (caps.up_mask || caps.down_mask)) {
        const bool duplex = has_duplex(&caps);
        const uint8_t video = wechat ? XIAOTAI_UI_WECHAT_VIDEO_DIAL :
            (duplex ? XIAOTAI_UI_DEVICE_VIDEO_SENDRECV : XIAOTAI_UI_DEVICE_VIDEO_SENDONLY);
        if (!caps.up_mask) {
            /* No receive-only dial action exists. Describe incoming video without a dial target. */
            items[count++] = (xiaotai_view_item_t){
                .label = "单向视频（仅看对方画面）", .detail = "仅限来电",
            };
        } else if (snap->actions & (UINT64_C(1) << video)) {
            st->detail_video = video;
            items[count++] = (xiaotai_view_item_t){
                .label = duplex ? "双向视频呼叫" : "单向视频（对方可见画面）",
                .intent = COMP_INTENT_DETAIL_VIDEO, .value = ticket,
            };
        }
    }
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
    static char wechat_details[COMPANION_MAX_CONTACTS][24];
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
            const bool want_video = st->dial_video_mode && wc->video_capable != 0U;
            companion_copy(wechat_details[i], sizeof wechat_details[i],
                           want_video ? "微信视频" : "微信语音");
            items[count++] = (xiaotai_view_item_t){
                .label = wc->name[0] ? wc->name : "微信联系人",
                .detail = wechat_details[i],
                .intent = COMP_INTENT_CALL_WECHAT,
                .value = companion_dial_value(st->dial_serial, i),
                .icon = want_video ? XIAOTAI_ICON_VIDEO : XIAOTAI_ICON_PHONE,
            };
        }
    }

    for (uint16_t i = 0U; i < st->device_cache_count && count < XIAOTAI_VIEW_ITEMS_MAX; ++i) {
        const xiaotai_ui_contact_t *dc = &st->device_cache[i];
        const char *st_text = !dc->online_known ? "设备" : (dc->online ? "在线" : "离线");
        companion_copy(device_details[i], sizeof device_details[i], st_text);
        items[count++] = (xiaotai_view_item_t){
            .label = dc->name[0] ? dc->name : "设备联系人",
            .detail = device_details[i],
            .intent = COMP_INTENT_CALL_DEVICE,
            .value = companion_dial_value(st->dial_serial, i),
            .icon = st->dial_video_mode ? XIAOTAI_ICON_VIDEO : XIAOTAI_ICON_CONTACTS,
            .state = (dc->online_known && !dc->online) ? (uint8_t)XIAOTAI_STATE_DISABLED : 0U,
        };
    }

    size_t n_act = 0U;
    actions[n_act++] = (xiaotai_view_action_t){
        .label = st->dial_video_mode ? "视频呼叫" : "语音呼叫",
        .icon = st->dial_video_mode ? XIAOTAI_ICON_VIDEO : XIAOTAI_ICON_PHONE,
        .intent = COMP_INTENT_CALL_MODE_TOGGLE,
    };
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
        .status = st->dial_video_mode ? "视频" : "语音",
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

    const bool recv = snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    /* Muting the only video stream leaves no active direction. */
    const bool send = snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY ||
                      (snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_NONE && snap->call_camera_off);
    const bool duplex = snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV ||
                        (snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_NONE && snap->call.video && !snap->call_camera_off);
    const bool video = recv || send || duplex;
    const bool downlink = (recv || duplex) && companion_video_available();
    const bool paused = send && snap->call_camera_off;
    const char *direction = recv ? "单向视频（仅看对方画面）" :
                            send ? "单向视频（对方可见画面）" : NULL;
    const char *title = snap->call_is_wechat
                            ? (video ? "微信视频通话" : "微信语音通话")
                            : (video ? "设备视频通话" : "设备语音通话");
    if (paused) {
        title = "单向视频（摄像头已关）";
        direction = NULL;
    }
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
            if ((send || duplex || snap->call_camera_off) &&
                (snap->actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)) != 0U) {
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
        .title = direction && snap->call.state != XIAOTAI_UI_CALL_TALKING ? direction : title,
        .subtitle = peer,
        .text = direction && snap->call.state == XIAOTAI_UI_CALL_TALKING ? direction : state_text,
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
    static xiaotai_view_item_t items[4];
    static xiaotai_view_action_t actions[1];
    static char assigned_label[48];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t count = 0U;
    if (snap->room_code[0] != '\0') {
        snprintf(assigned_label, sizeof assigned_label, "加入上次房间 (%s)", snap->room_code);
        items[count++] = (xiaotai_view_item_t){
            .label = assigned_label,
            .detail = "已分配对讲房",
            .intent = COMP_INTENT_ROOM_JOIN_ASSIGNED,
            .icon = XIAOTAI_ICON_GROUP,
        };
    }
    items[count++] = (xiaotai_view_item_t){
        .label = "创建公开房",
        .detail = "无密码直接加入",
        .intent = COMP_INTENT_ROOM_CREATE_OPEN,
        .icon = XIAOTAI_ICON_GROUP,
    };
    items[count++] = (xiaotai_view_item_t){
        .label = "创建密码房",
        .detail = "自动生成4位密码",
        .intent = COMP_INTENT_ROOM_CREATE_PROT,
        .icon = XIAOTAI_ICON_LOCK,
    };
    items[count++] = (xiaotai_view_item_t){
        .label = "邀请码加入",
        .detail = "输入6位房号(密码可空)",
        .intent = COMP_INTENT_NAV_ROOM_INVITE,
        .icon = XIAOTAI_ICON_KEY,
    };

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
        .title = "群组对讲",
        .status = err_txt ? err_txt : (snap->room_code[0] ? snap->room_code : "未加入"),
        .items = items,
        .item_count = count,
        .actions = actions,
        .action_count = 1U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
}

void companion_project_room_invite(companion_ui_state_t *st)
{
    static xiaotai_view_field_t fields[2];
    static xiaotai_view_action_t actions[2];
    memset(fields, 0, sizeof fields);
    memset(actions, 0, sizeof actions);

    fields[0] = (xiaotai_view_field_t){
        .kind = (uint8_t)XIAOTAI_FIELD_DIGITS,
        .label = "6位房间号",
        .intent = COMP_INTENT_ROOM_INVITE_CODE,
        .max = (int32_t)XIAOTAI_UI_ROOM_CODE_DIGITS,
        .text = st->invite_code,
    };
    fields[1] = (xiaotai_view_field_t){
        .kind = (uint8_t)XIAOTAI_FIELD_DIGITS,
        .flags = (uint8_t)(XIAOTAI_FIELD_ALLOW_EMPTY | XIAOTAI_FIELD_MASKED),
        .label = "4位密码(公开房留空)",
        .intent = COMP_INTENT_ROOM_INVITE_PASS,
        .max = (int32_t)XIAOTAI_UI_ROOM_PASSWORD_DIGITS,
        .text = st->invite_password,
    };

    actions[0] = (xiaotai_view_action_t){
        .label = "加入房间",
        .icon = XIAOTAI_ICON_ACCEPT,
        .intent = COMP_INTENT_ROOM_INVITE_SUBMIT,
        .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
        .style = (uint8_t)XIAOTAI_STYLE_POSITIVE,
    };
    actions[1] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    const char *err_txt = room_error_text(st->snap.room_error);
    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_FORM,
        .id = "room.invite",
        .title = "邀请码加入",
        .status = err_txt ? err_txt : "输入房号",
        .fields = fields,
        .field_count = 2U,
        .actions = actions,
        .action_count = 2U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_ROOM);
}

void companion_project_room_active(companion_ui_state_t *st)
{
    companion_ensure_members_cache(st);
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[COMPANION_ROOM_PAGE_SIZE + 1U];
    static xiaotai_view_action_t actions[4];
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
            actions[n_act++] = (xiaotai_view_action_t){
                .label = "下一页",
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
