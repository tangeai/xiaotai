// SPDX-License-Identifier: MIT
/* Contacts, recent calls and active calls. */
#include "companion_ui_internal.h"

#include <stdio.h>
#include <string.h>

#if COMPANION_PHONE
void companion_clear_detail(companion_ui_state_t *st)
{
    companion_wipe(&st->detail_id, sizeof st->detail_id);
    st->detail_id_valid = st->detail_pending = false;
    st->detail_row = st->detail_channel = 0;
}

static void capture_detail_id(companion_ui_state_t *st)
{
    const uint16_t index = st->contacts.rows[st->detail_row].index;
    xiaotai_ui_contact_id_t id = {0};
    const xiaotai_ui_contact_id_t empty = {0};
    if (xiaotai_ui_contact_id(st->contacts.generation, st->detail_channel, index, &id) == XIAOTAI_OK &&
        memcmp(id.opaque, empty.opaque, sizeof id.opaque)) {
        st->detail_id = id;
        st->detail_id_valid = true;
    }
}

bool companion_detail_retryable(const companion_ui_state_t *st)
{
    if (st->detail_pending) return st->detail_id_valid && st->snap.contacts_generation;
    return !st->detail_id_valid && companion_current_contacts(st);
}

/* While the detail is open it owns the page cache. Publish the new row
 * and its entire page together, or retry against the next snapshot. */
xiaotai_err_t companion_refresh_detail(companion_ui_state_t *st)
{
    if (companion_current_contacts(st)) {
        st->detail_pending = false;
        if (!st->detail_id_valid) capture_detail_id(st);
        return XIAOTAI_OK;
    }
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    st->detail_pending = true;
    /* Once the original snapshot is gone, never take an ID from its old slot. */
    if (!st->detail_id_valid || !snap->contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
    uint16_t index;
    const xiaotai_err_t err = xiaotai_ui_find_contact(snap->contacts_generation, st->detail_channel,
                                                      &st->detail_id, &index);
    if (err != XIAOTAI_OK) return err;
    const bool wechat = st->detail_channel == XIAOTAI_UI_CONTACT_WECHAT;
    if (index >= (wechat ? snap->wechat_count : snap->device_count)) return XIAOTAI_ERR_INVALID_STATE;
    const uint32_t pos = (uint32_t)index + (!wechat ? snap->wechat_count : 0U);
    if (!companion_ensure_contacts_cache(st, pos)) return XIAOTAI_ERR_INVALID_STATE;
    st->detail_row = (uint16_t)(pos - st->contacts.offset);
    st->detail_pending = false;
    return XIAOTAI_OK;
}

void companion_project_detail(companion_ui_state_t *st)
{
    const companion_contacts_t *page = &st->contacts;
    if (st->detail_row >= page->count) {
        st->overlay = COMP_OVERLAY_NONE;
        companion_dismiss_overlay(st);
        return;
    }
    const companion_contact_t *row = &page->rows[st->detail_row];
    const bool wechat = XIAOTAI_FEATURE_WECHAT && row->wechat;
    const companion_presence_t presence = row->presence;
    const int32_t ticket = companion_dial_value(st->dial_serial, st->detail_row);
    static xiaotai_view_item_t items[2];
    static const xiaotai_view_action_t back = {
        .label = "返回", .icon = XIAOTAI_ICON_BACK, .intent = COMP_INTENT_OVERLAY_DISMISS, .role = XIAOTAI_ROLE_BACK,
    };
    size_t count = 0;
    if (st->detail_pending)
        items[count++] = (xiaotai_view_item_t){
            .label = st->detail_id_valid ? "联系人更新中…" : "联系人已更新，请重新选择",
            .state = XIAOTAI_STATE_DISABLED,
        };
#if XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_WECHAT
    if (!st->detail_pending && companion_dial_action(st->snap.actions, wechat, presence, false, 0))
        items[count++] = (xiaotai_view_item_t){
            .label = "语音通话", .intent = COMP_INTENT_DETAIL_AUDIO, .value = ticket,
        };
#endif
#if XIAOTAI_FEATURE_VIDEO_CALL
    if (!st->detail_pending && companion_dial_action(st->snap.actions, wechat, presence, true, row->dir))
        items[count++] = (xiaotai_view_item_t){
            .label = companion_mode_label(row->dir, true), .intent = COMP_INTENT_DETAIL_VIDEO, .value = ticket,
        };
#endif
    if (!count)
        items[count++] = (xiaotai_view_item_t){.label = "暂不可呼叫", .state = XIAOTAI_STATE_DISABLED};
    const xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST, .layer = XIAOTAI_LAYER_OVERLAY, .display = st->cfg.display,
        .id = "contact.detail", .title = row->name[0] ? row->name : "联系人",
        .status = presence == COMP_PRESENCE_OFFLINE ? "离线" : NULL,
        .items = items, .item_count = count, .actions = &back, .action_count = 1U,
    };
    companion_show_overlay(st, &view);
}

void companion_project_contacts(companion_ui_state_t *st)
{
    const companion_contacts_t *page = &st->contacts;
    const bool ready = st->overlay == COMP_OVERLAY_CONTACT || companion_ensure_contacts_cache(st, page->offset);
    static xiaotai_view_item_t items[COMPANION_CONTACT_PAGE_SIZE + 3U];
    _Static_assert(sizeof items / sizeof items[0] <= XIAOTAI_VIEW_ITEMS_MAX, "contact rows and navigation");
    static const xiaotai_view_action_t actions[] = {
        {.label = "最近通话", .icon = XIAOTAI_ICON_CLOCK, .intent = COMP_INTENT_NAV_RECENT},
        {.label = "刷新", .icon = XIAOTAI_ICON_REFRESH, .intent = COMP_INTENT_CONTACTS_REFRESH},
        {.label = "返回", .icon = XIAOTAI_ICON_BACK, .intent = COMP_INTENT_NAV_BACK, .role = XIAOTAI_ROLE_BACK},
    };
    size_t count = 0;
#if XIAOTAI_FEATURE_WECHAT
    if (!st->snap.wechat_count && !page->offset) {
        items[count++] = (xiaotai_view_item_t){
            .label = "微信联系人(未授权)", .detail = "点击查看绑定引导",
            .intent = COMP_INTENT_CALL_WECHAT_GUIDE, .icon = XIAOTAI_ICON_PHONE,
        };
    }
#endif
    for (uint16_t i = 0; ready && i < page->count; ++i) {
        const companion_contact_t *row = &page->rows[i];
        const bool wechat = XIAOTAI_FEATURE_WECHAT && row->wechat;
        const bool offline = row->presence == COMP_PRESENCE_OFFLINE;
        items[count++] = (xiaotai_view_item_t){
            .label = row->name[0] ? row->name : wechat ? "微信联系人" : "设备联系人",
            .detail = wechat ? "微信" : offline ? "设备离线" :
                      row->presence == COMP_PRESENCE_ONLINE ? "设备在线" : "设备",
            .intent = wechat ? COMP_INTENT_CALL_WECHAT : COMP_INTENT_CALL_DEVICE,
            .value = companion_dial_value(st->dial_serial, i),
            .icon = wechat ? XIAOTAI_ICON_PHONE : XIAOTAI_ICON_CONTACTS,
            .state = offline ? XIAOTAI_STATE_DISABLED : 0U,
        };
    }
    if (!ready || !count)
        items[count++] = (xiaotai_view_item_t){.label = ready ? "暂无联系人" : "联系人加载中…"};

    /* A new page identity resets the theme scroller as well as keyboard focus. */
    char id[24];
    if (page->offset) snprintf(id, sizeof id, "contacts.%lu", (unsigned long)page->offset);
    char status[24] = {0};
    if (ready && page->total > COMPANION_CONTACT_PAGE_SIZE) {
        snprintf(status, sizeof status, "%lu/%lu", (unsigned long)(page->offset / COMPANION_CONTACT_PAGE_SIZE + 1U),
                 (unsigned long)((page->total - 1U) / COMPANION_CONTACT_PAGE_SIZE + 1U));
        /* Focusable rows work with both pointer input and NEXT / CONFIRM. */
        const int32_t ticket = companion_dial_value(st->dial_serial, 0);
        if (page->offset)
            items[count++] = (xiaotai_view_item_t){.label = "上一页", .intent = COMP_INTENT_CONTACTS_PREV,
                                                   .icon = XIAOTAI_ICON_PREVIOUS, .value = ticket};
        if (page->offset + page->count < page->total)
            items[count++] = (xiaotai_view_item_t){.label = "下一页", .intent = COMP_INTENT_CONTACTS_NEXT,
                                                   .icon = XIAOTAI_ICON_NEXT, .value = ticket};
    }
    const xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST, .id = page->offset ? id : "contacts", .title = "联系人通话",
        .status = status[0] ? status : NULL,
        .items = items, .item_count = count, .actions = actions, .action_count = sizeof actions / sizeof actions[0],
        .layer = XIAOTAI_LAYER_PAGE, .display = st->cfg.display,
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
        if (!companion_call_enabled(rc->is_wechat, rc->video)) continue;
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

#if XIAOTAI_FEATURE_VIDEO_CALL
    const uint8_t dir = snap->call.video_dir;
    const bool video = snap->call.video || dir || snap->call_video_dir;
    const bool downlink = companion_downlink(snap) && companion_video_available();
    const char *title = companion_call_label(snap);
    const char *direction = title;
    if (snap->call.state == XIAOTAI_UI_CALL_RINGING && companion_sends(dir))
        direction = "接听后对方可见画面";
#else
    const bool video = false, downlink = false;
    const char *title = "语音通话";
    const char *direction = title;
#endif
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
#if XIAOTAI_FEATURE_VIDEO_CALL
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
#endif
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
#endif
