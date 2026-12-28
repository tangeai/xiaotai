// SPDX-License-Identifier: MIT
/* Contacts, recent calls and active calls. */
#include "companion_ui_internal.h"

#include <stdio.h>
#include <string.h>

void companion_project_detail(companion_ui_state_t *st)
{
    const bool wechat = st->detail_wechat;
    const uint16_t i = st->detail_index;
    const char *name = wechat ? st->wechat_cache[i].name : st->device_cache[i].name;
    const companion_presence_t presence = wechat ? COMP_PRESENCE_UNKNOWN : companion_device_presence(&st->device_cache[i]);
    const int32_t ticket = companion_dial_value(st->dial_serial, i);
    static xiaotai_view_item_t items[2];
    static const xiaotai_view_action_t back = {
        .label = "返回", .icon = XIAOTAI_ICON_BACK, .intent = COMP_INTENT_OVERLAY_DISMISS, .role = XIAOTAI_ROLE_BACK,
    };
    size_t count = 0;
    if (companion_dial_action(st->snap.actions, wechat, presence, false, 0))
        items[count++] = (xiaotai_view_item_t){
            .label = "语音通话", .intent = COMP_INTENT_DETAIL_AUDIO, .value = ticket,
        };
    if (companion_dial_action(st->snap.actions, wechat, presence, true, st->detail_dir))
        items[count++] = (xiaotai_view_item_t){
            .label = companion_mode_label(st->detail_dir, true), .intent = COMP_INTENT_DETAIL_VIDEO, .value = ticket,
        };
    if (!count)
        items[count++] = (xiaotai_view_item_t){.label = "暂不可呼叫", .state = XIAOTAI_STATE_DISABLED};
    const xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST, .layer = XIAOTAI_LAYER_OVERLAY, .display = st->cfg.display,
        .id = "contact.detail", .title = name[0] ? name : "联系人", .status = presence == COMP_PRESENCE_OFFLINE ? "离线" : NULL,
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
    if (COMP_HAS_WECHAT && st->wechat_cache_count == 0U && snap->wechat_count == 0U) {
        items[count++] = (xiaotai_view_item_t){
            .label = "微信联系人(未授权)",
            .detail = "点击查看绑定引导",
            .intent = COMP_INTENT_CALL_WECHAT_GUIDE,
            .icon = XIAOTAI_ICON_PHONE,
        };
    } else if (COMP_HAS_WECHAT) {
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
        const companion_presence_t presence = companion_device_presence(dc);
        const char *st_text = presence == COMP_PRESENCE_UNKNOWN ? "设备" :
                              presence == COMP_PRESENCE_ONLINE ? "设备在线" : "设备离线";
        companion_copy(device_details[i], sizeof device_details[i], st_text);
        items[count++] = (xiaotai_view_item_t){
            .label = dc->name[0] ? dc->name : "设备联系人",
            .detail = device_details[i],
            .intent = COMP_INTENT_CALL_DEVICE,
            .value = companion_dial_value(st->dial_serial, i),
            .icon = XIAOTAI_ICON_CONTACTS,
            .state = presence == COMP_PRESENCE_OFFLINE ? (uint8_t)XIAOTAI_STATE_DISABLED : 0U,
        };
    }

    if (count == 0U) {
        items[count++] = (xiaotai_view_item_t){.label = "暂无联系人"};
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
    for (uint16_t i = 0U; i < st->recent_cache_count && count < COMPANION_MAX_RECENT; ++i) {
        const xiaotai_ui_recent_call_t *rc = &st->recent_cache[i];
        if (!COMP_HAS_WECHAT && rc->is_wechat) continue;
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
    if (count == 0U) {
        items[count++] = (xiaotai_view_item_t){
            .label = "暂无通话记录",
            .detail = "通话结束后将显示在此处",
        };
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
            /* Touch backdrops invoke BACK. Key-only displays need BACK to reject. */
            .role = (as_overlay && st->cfg.has_touch) ? XIAOTAI_ROLE_NONE : XIAOTAI_ROLE_BACK,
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
