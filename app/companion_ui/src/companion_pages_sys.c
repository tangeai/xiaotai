// SPDX-License-Identifier: MIT
/* Page groups 6 (Settings with both Reprovision & Factory Reset) and
 * 7 (Network & Diagnostics on-demand revision-gated subviews) plus confirmation
 * overlays for Layer-1 stateless app/companion_ui. Pure C11, zero raw heap. */
#include "companion_ui_internal.h"
#include "companion_faces.h"

#include <stdio.h>
#include <string.h>

#if XIAOTAI_FEATURE_WECHAT
/* mono128 has no QR encoder. Sample product/assets/qr/wx_xiaotai.png
 * at module centres, with four white modules on each side. Set bits
 * light up the monochrome display. */
static const uint8_t wechat_mono_pixels[] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,  0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,  0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,
    0xf0, 0x10, 0xaa, 0x4e, 0x40, 0x78,  0xf7, 0xd7, 0x0c, 0x81, 0x5f, 0x78,
    0xf4, 0x54, 0x04, 0xa8, 0x51, 0x78,  0xf4, 0x58, 0x03, 0xa3, 0x51, 0x78,
    0xf4, 0x53, 0x56, 0xb1, 0x51, 0x78,  0xf7, 0xdc, 0x6f, 0xc9, 0x5f, 0x78,
    0xf0, 0x15, 0x55, 0x55, 0x40, 0x78,  0xff, 0xfe, 0x30, 0x5d, 0xff, 0xf8,
    0xf6, 0x03, 0x2e, 0x89, 0x34, 0x78,  0xfd, 0x71, 0x15, 0xf1, 0xa0, 0xf8,
    0xf8, 0x52, 0x86, 0x2b, 0xff, 0x78,  0xf5, 0x75, 0xf2, 0x66, 0xc0, 0x78,
    0xfe, 0xc8, 0xe5, 0xc5, 0xcf, 0x78,  0xfc, 0x6e, 0x46, 0xa8, 0x33, 0x78,
    0xfa, 0x98, 0xe4, 0x7a, 0xb0, 0x78,  0xf1, 0x26, 0x9e, 0x8f, 0x69, 0x78,
    0xf8, 0xca, 0xe9, 0x95, 0x0c, 0xf8,  0xf4, 0xbf, 0x5b, 0x89, 0x0d, 0xf8,
    0xf3, 0xdf, 0xd0, 0xf6, 0x9b, 0x78,  0xf6, 0xf2, 0x84, 0x49, 0xd3, 0x78,
    0xfe, 0x5a, 0x7e, 0x64, 0x41, 0xf8,  0xfa, 0x7d, 0x9b, 0xea, 0xf5, 0x78,
    0xf0, 0x09, 0xcf, 0xaa, 0x6b, 0x78,  0xfd, 0xac, 0xf5, 0x73, 0xa1, 0x78,
    0xfc, 0x00, 0x9a, 0x0a, 0x7e, 0xf8,  0xf1, 0xee, 0x38, 0x91, 0x53, 0xf8,
    0xf2, 0xdb, 0x0d, 0xfb, 0x2e, 0x78,  0xf6, 0xb5, 0xb4, 0xd6, 0xe1, 0x78,
    0xf5, 0x49, 0x8e, 0xc3, 0x07, 0x78,  0xff, 0xf2, 0xd8, 0xbd, 0x75, 0x78,
    0xf0, 0x13, 0x28, 0xe1, 0x57, 0x78,  0xf7, 0xd1, 0xce, 0xaa, 0x76, 0xf8,
    0xf4, 0x52, 0xd4, 0x22, 0x06, 0x78,  0xf4, 0x50, 0xbf, 0x5e, 0x9c, 0xf8,
    0xf4, 0x5c, 0xfb, 0xb5, 0xf6, 0x78,  0xf7, 0xdf, 0x4b, 0xfc, 0x10, 0x78,
    0xf0, 0x11, 0x12, 0x74, 0x4f, 0x78,  0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,  0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,
};
static const xiaotai_ui_image_t wechat_mono = {
    .name = "companion.wechat", .width = 45, .height = 45, .format = XIAOTAI_IMAGE_MONO1,
    .data = wechat_mono_pixels, .size = sizeof wechat_mono_pixels,
};

xiaotai_err_t companion_register_wechat_code(const companion_ui_state_t *st)
{
    xiaotai_ui_info_t display;
    if (strcmp(st->wechat_qr, COMPANION_WECHAT_QR_DEFAULT) ||
        xiaotai_ui_inspect(st->cfg.display, &display) != XIAOTAI_OK ||
        (display.pixel != XIAOTAI_UI_SURFACE_PIXEL_MONO1 && display.pixel != XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB))
        return XIAOTAI_OK;
    return xiaotai_ui_image_register(&wechat_mono);
}
#endif

static int32_t auto_sleep_to_choice(uint16_t s)
{
    if (s == 0U) return 0;
    if (s <= 60U) return 1;
    if (s <= 300U) return 2;
    if (s <= 600U) return 3;
    return 4;
}

void companion_project_settings(companion_ui_state_t *st)
{
    companion_ensure_settings_cache(st);
    const xiaotai_ui_settings_view_t *sv = &st->settings_cache;

    static const char *const k_sleep_opts[] = {"常亮", "1分钟", "5分钟", "10分钟", "30分钟"};
    static const char *const k_tone_opts[] = {"关闭", "女声", "男声"};
    static xiaotai_view_field_t fields[XIAOTAI_VIEW_FIELDS_MAX];
    static xiaotai_view_action_t actions[4];
    memset(fields, 0, sizeof fields);
    memset(actions, 0, sizeof actions);

    size_t nf = 0U;
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_VOLUME)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_STEPPER,
            .label = "音量",
            .intent = COMP_INTENT_SETTING_VOLUME,
            .value = (int32_t)sv->volume_percent,
            .min = 0, .max = 100, .step = 10,
            .text = "%",
        };
    }
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_SPEAKER_ENABLED)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_SWITCH,
            .label = "扬声器",
            .intent = COMP_INTENT_SETTING_SPEAKER,
            .value = sv->speaker_enabled ? 1 : 0,
        };
    }
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_MIC_ENABLED)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_SWITCH,
            .label = "麦克风",
            .intent = COMP_INTENT_SETTING_MIC,
            .value = sv->mic_enabled ? 1 : 0,
        };
    }
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_MIC_SENSITIVITY)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_STEPPER,
            .label = "麦克风灵敏度",
            .intent = COMP_INTENT_SETTING_MIC_SENS,
            .value = (int32_t)(sv->mic_sensitivity ? sv->mic_sensitivity : 3U),
            .min = 1, .max = 5, .step = 1,
        };
    }
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_VOICE_GUIDE)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_SWITCH,
            .label = "语音引导",
            .intent = COMP_INTENT_SETTING_VOICE_GUIDE,
            .value = sv->voice_guide ? 1 : 0,
        };
    }
#if XIAOTAI_FEATURE_AI_TALK
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_VOICE_WAKE)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_SWITCH,
            .label = "语音唤醒",
            .intent = COMP_INTENT_SETTING_VOICE_WAKE,
            .value = sv->voice_wake ? 1 : 0,
        };
    }
#endif
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_BRIGHTNESS)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_STEPPER,
            .label = "屏幕亮度",
            .intent = COMP_INTENT_SETTING_BRIGHTNESS,
            .value = (int32_t)(sv->brightness_percent ? sv->brightness_percent : 80U),
            .min = 10, .max = 100, .step = 10,
            .text = "%",
        };
    }
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_AUTO_SLEEP_S)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_CHOICE,
            .label = "自动息屏",
            .intent = COMP_INTENT_SETTING_AUTO_SLEEP,
            .value = auto_sleep_to_choice(sv->auto_sleep_s),
            .options = k_sleep_opts,
            .option_count = sizeof(k_sleep_opts) / sizeof(k_sleep_opts[0]),
        };
    }
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_ACK_TONE)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_CHOICE,
            .label = "提示音",
            .intent = COMP_INTENT_SETTING_ACK_TONE,
            .value = (sv->ack_tone <= XIAOTAI_UI_ACK_TONE_MALE) ? (int32_t)sv->ack_tone : 0,
            .options = k_tone_opts,
            .option_count = sizeof(k_tone_opts) / sizeof(k_tone_opts[0]),
        };
    }
#if XIAOTAI_FEATURE_AI_TALK
    if (sv->supported_mask & (1U << XIAOTAI_UI_SETTING_AI_VISION)) {
        fields[nf++] = (xiaotai_view_field_t){
            .kind = (uint8_t)XIAOTAI_FIELD_SWITCH,
            .label = "AI视觉",
            .intent = COMP_INTENT_SETTING_AI_VISION,
            .value = sv->ai_vision ? 1 : 0,
        };
    }
#endif

    /* Product rule: BOTH "重新配网" (REPROVISION) and "重置设备" (FACTORY_RESET)
     * MUST coexist on Settings page at the same time. */
    actions[0] = (xiaotai_view_action_t){
        .label = "重新配网",
        .icon = XIAOTAI_ICON_WIFI,
        .intent = COMP_INTENT_SYS_REPROVISION_ASK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };
    actions[1] = (xiaotai_view_action_t){
        .label = "重置设备",
        .icon = XIAOTAI_ICON_REFRESH,
        .intent = COMP_INTENT_SYS_RESET_ASK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };
    actions[2] = (xiaotai_view_action_t){
        .label = "网络信息", .icon = XIAOTAI_ICON_WIFI, .intent = COMP_INTENT_NAV_NETWORK,
    };
    actions[3] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_FORM,
        .id = "settings",
        .title = "系统设置",
        .status = !st->settings_rev || st->settings_rev != st->snap.settings_revision ? "待同步" :
                  sv->saving_pending ? "保存中" : "",
        .fields = fields,
        .field_count = nf,
        .actions = actions,
        .action_count = 4U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_SETTINGS);
}

void companion_project_network(companion_ui_state_t *st)
{
    companion_ensure_network_cache(st);
    const xiaotai_ui_network_view_t *nv = &st->network_cache;

    static xiaotai_view_item_t items[7];
    static xiaotai_view_action_t actions[2];
    static char sig_buf[48];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    const bool available = st->network_rev && st->network_rev == st->snap.network_revision &&
                           (nv->connected || nv->ssid[0] || nv->mac[0] || nv->service_host[0]);
    if (nv->connected) {
        if (nv->rssi_dbm != 0) {
            snprintf(sig_buf, sizeof sig_buf, "%d dBm (信道 %u)", (int)nv->rssi_dbm, (unsigned)nv->channel);
        } else {
            snprintf(sig_buf, sizeof sig_buf, "%u 格",
                     (unsigned)(nv->signal_bars <= 3U ? nv->signal_bars : 0U));
        }
    } else {
        companion_copy(sig_buf, sizeof sig_buf, "未连接");
    }

    items[0] = (xiaotai_view_item_t){
        .label = "Wi-Fi名称",
        .detail = nv->ssid[0] ? nv->ssid : "暂无",
        .icon = XIAOTAI_ICON_WIFI,
    };
    items[1] = (xiaotai_view_item_t){
        .label = "信号强度",
        .detail = sig_buf,
    };
    items[2] = (xiaotai_view_item_t){
        .label = "IP地址",
        .detail = (nv->has_ipv4 && nv->ipv4[0]) ? nv->ipv4 : "无",
    };
    items[3] = (xiaotai_view_item_t){
        .label = "MAC地址",
        .detail = nv->mac[0] ? nv->mac : "-",
    };
    items[4] = (xiaotai_view_item_t){
        .label = "云端连接",
        .detail = nv->cloud_connected ? "已在线" : "离线",
    };
    items[5] = (xiaotai_view_item_t){
        .label = "服务地址",
        .detail = nv->service_host[0] ? nv->service_host : "-",
    };
    items[6] = (xiaotai_view_item_t){
        .label = "时间同步",
        .detail = nv->time_synced ? "已同步" : "未同步",
    };

    actions[0] = (xiaotai_view_action_t){
        .label = "重新配网",
        .icon = XIAOTAI_ICON_WIFI,
        .intent = COMP_INTENT_SYS_REPROVISION_ASK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };
    actions[1] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_NOTICE,
        .id = "network",
        .title = "网络信息",
        .status = !available ? "待同步" : nv->connected ? "已连接" : "未连接",
        .text = !available ? "暂无网络信息" : nv->cloud_connected ? "设备网络与云端通信正常。" : "当前未连接到云端服务。",
        .items = items,
        .item_count = available ? 7U : 0U,
        .actions = actions,
        .action_count = 2U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_NET_DIAG);
}

void companion_project_diag(companion_ui_state_t *st)
{
    companion_ensure_diag_cache(st);
    const xiaotai_ui_diag_view_t *dv = &st->diag_cache;

    static xiaotai_view_item_t items[8];
    static xiaotai_view_action_t actions[1];
    static char uptime_buf[32];
    static char int_mem_buf[64];
    static char ext_mem_buf[32];
    static char net_cnt_buf[64];
    static char hw_buf[64];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    const bool available = st->diag_rev && st->diag_rev == st->snap.diag_revision &&
                           (dv->uptime_s || dv->internal_free_bytes || dv->heartbeat_count || dv->online_count);
    snprintf(uptime_buf, sizeof uptime_buf, "%lu 秒", (unsigned long)dv->uptime_s);
    snprintf(int_mem_buf, sizeof int_mem_buf, "%lu KB (最低 %lu KB)",
             (unsigned long)(dv->internal_free_bytes / 1024U),
             (unsigned long)(dv->internal_min_free_bytes / 1024U));
    if (dv->has_external_mem) {
        snprintf(ext_mem_buf, sizeof ext_mem_buf, "%lu KB",
                 (unsigned long)(dv->bulk_free_bytes / 1024U));
    } else {
        companion_copy(ext_mem_buf, sizeof ext_mem_buf, "无外部扩展内存");
    }
    snprintf(net_cnt_buf, sizeof net_cnt_buf, "在线%lu/离线%lu/心跳%lu",
             (unsigned long)dv->online_count,
             (unsigned long)dv->offline_count,
             (unsigned long)dv->heartbeat_count);
    snprintf(hw_buf, sizeof hw_buf, "绑定:%s 音频:%s 镜头:%s",
             dv->bound ? "是" : "否",
             dv->audio_ready ? "就绪" : "无",
             dv->camera_ready ? "就绪" : "无");

    items[0] = (xiaotai_view_item_t){
        .label = "固件版本",
        .detail = dv->firmware_version[0] ? dv->firmware_version : "暂无",
        .icon = XIAOTAI_ICON_INFO,
    };
    items[1] = (xiaotai_view_item_t){
        .label = "设备编号",
        .detail = dv->device_id[0] ? dv->device_id : "-",
    };
    items[2] = (xiaotai_view_item_t){
        .label = "运行时长",
        .detail = uptime_buf,
    };
    items[3] = (xiaotai_view_item_t){
        .label = "内部空闲",
        .detail = int_mem_buf,
    };
    items[4] = (xiaotai_view_item_t){
        .label = "扩展内存",
        .detail = ext_mem_buf,
    };
    items[5] = (xiaotai_view_item_t){
        .label = "连接统计",
        .detail = net_cnt_buf,
    };
    items[6] = (xiaotai_view_item_t){
        .label = "硬件状态",
        .detail = hw_buf,
    };
#if XIAOTAI_FEATURE_AI_TALK
    items[7] = (xiaotai_view_item_t){
        .label = "AI角色",
        .detail = dv->ai_role[0] ? dv->ai_role : "暂无",
    };
#endif

    actions[0] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_BACK,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_NOTICE,
        .id = "diag",
        .title = "运行状态",
        .status = !available ? "待同步" : dv->bound ? "已绑定" : "未绑定",
        .text = available ? NULL : "暂无运行数据",
        .items = items,
        .item_count = available ? 7U + XIAOTAI_FEATURE_AI_TALK : 0U,
        .actions = actions,
        .action_count = 1U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_NET_DIAG);
}

void companion_project_confirm_overlay(companion_ui_state_t *st)
{
    static xiaotai_view_action_t actions[2];
    memset(actions, 0, sizeof actions);

    xiaotai_view_t view = {0};
    view.layer = (uint8_t)XIAOTAI_LAYER_OVERLAY;
    view.display = st->cfg.display;

    switch (st->overlay) {
#if XIAOTAI_FEATURE_ROOM
    case COMP_OVERLAY_ROOM_LEAVE:
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.id = "confirm.room_leave";
        view.title = "退出房间";
        view.text = "退出后将解除当前房间分配，确认退出？";
        actions[0] = (xiaotai_view_action_t){
            .label = "确认退出",
            .intent = COMP_INTENT_ROOM_LEAVE_CONFIRM,
            .value = companion_ticket_value(st->room_ticket),
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
        actions[1] = (xiaotai_view_action_t){
            .label = "取消",
            .intent = COMP_INTENT_OVERLAY_DISMISS,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
        };
        view.actions = actions;
        view.action_count = 2U;
        companion_show_overlay(st, &view);
        return;
#endif

    case COMP_OVERLAY_REPROVISION:
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.id = "confirm.reprovision";
        view.title = "重新配网";
        view.text = "将清除当前Wi-Fi并进入配网模式，保留设备绑定。";
        actions[0] = (xiaotai_view_action_t){
            .label = "确认配网",
            .intent = COMP_INTENT_SYS_REPROVISION_GO,
            .value = companion_ticket_value(st->system_ticket),
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
        actions[1] = (xiaotai_view_action_t){
            .label = "取消",
            .intent = COMP_INTENT_OVERLAY_DISMISS,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
        };
        view.actions = actions;
        view.action_count = 2U;
        companion_show_overlay(st, &view);
        return;

    case COMP_OVERLAY_FACTORY_RESET:
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.id = "confirm.factory_reset";
        view.title = "重置设备";
        view.text = "将清除Wi-Fi与设备绑定身份并重启设备，确认继续？";
        actions[0] = (xiaotai_view_action_t){
            .label = "确认重置",
            .intent = COMP_INTENT_SYS_RESET_GO,
            .value = companion_ticket_value(st->system_ticket),
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
        actions[1] = (xiaotai_view_action_t){
            .label = "取消",
            .intent = COMP_INTENT_OVERLAY_DISMISS,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
        };
        view.actions = actions;
        view.action_count = 2U;
        companion_show_overlay(st, &view);
        return;

#if COMPANION_PHONE
    case COMP_OVERLAY_CONTACT:
        companion_project_detail(st);
        return;
#endif

#if XIAOTAI_FEATURE_WECHAT
    case COMP_OVERLAY_WECHAT_OPEN:
    case COMP_OVERLAY_WECHAT_GUIDE:
    case COMP_OVERLAY_WECHAT_WAITING:
        /* Arm only on first display, using the fresh snapshot, not the opening intent. */
        if (st->overlay == COMP_OVERLAY_WECHAT_OPEN)
            st->overlay = st->snap.wechat_count ? COMP_OVERLAY_WECHAT_GUIDE : COMP_OVERLAY_WECHAT_WAITING;
        view.kind = XIAOTAI_VIEW_CODE;
        view.id = "guide.wechat";
        view.title = "微信通话授权";
        view.subtitle = "微信扫码打开小程序授权联系人";
        view.text = st->wechat_qr[0] ? st->wechat_qr : COMPANION_WECHAT_QR_DEFAULT;
        if (xiaotai_ui_image_find(wechat_mono.name) == &wechat_mono) view.image = wechat_mono.name;
        view.flags = XIAOTAI_VIEW_QR;
        actions[0] = (xiaotai_view_action_t){
            .label = "关闭",
            .intent = COMP_INTENT_OVERLAY_DISMISS,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
        };
        view.actions = actions;
        actions[1] = (xiaotai_view_action_t){.label = "通讯录", .intent = COMP_INTENT_NAV_CONTACTS};
        view.action_count = 2U;
        companion_show_overlay(st, &view);
        return;
#endif

    default:
        companion_dismiss_overlay(st);
        return;
    }
}

const char *companion_emotion_name(uint8_t index)
{
    /* The home snapshot also carries two non-selectable runtime states. */
    if (index == 21) return XIAOTAI_EMOTION_LISTENING;
    if (index == 22) return XIAOTAI_EMOTION_AMBIENT;
    const companion_face_t *face = companion_face_at(index);
    return face ? face->key : XIAOTAI_EMOTION_NEUTRAL;
}

void companion_project_extra(companion_ui_state_t *st)
{
    static xiaotai_view_item_t items[COMPANION_FACE_COUNT];
    static xiaotai_view_action_t actions[2];
    static char text[160];
    actions[0] = (xiaotai_view_action_t){.label = "返回", .role = XIAOTAI_ROLE_BACK, .intent = COMP_INTENT_NAV_BACK};
    xiaotai_view_t view = {.display = st->cfg.display, .layer = XIAOTAI_LAYER_PAGE, .actions = actions, .action_count = 1};
    if (st->menu == MENU_ABOUT) {
        xiaotai_ui_ota_snapshot_t ota;
        view.id = "about";
        view.title = "关于与固件升级";
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.text = "升级状态暂不可用";
        if (companion_ota_read(&ota)) {
            companion_ota_text(&ota, text, sizeof text);
            view.text = text;
            st->ota_revision = ota.revision;
            if (st->ota_generation != ota.generation) {
                st->ota_generation = ota.generation;
                if (st->ota_ticket <= INT32_MAX) ++st->ota_ticket;
            }
            st->ota_action = companion_ota_action(&ota);
            if (st->ota_action && st->ota_ticket <= INT32_MAX)
                actions[view.action_count++] = (xiaotai_view_action_t){
                    .label = companion_ota_label(st->ota_action), .intent = COMP_INTENT_UPGRADE,
                    .role = XIAOTAI_ROLE_PRIMARY, .value = (int32_t)st->ota_ticket};
        }
    } else if (st->menu == MENU_FACES) {
        view.id = "faces";
        view.kind = XIAOTAI_VIEW_LIST;
        view.title = "表情包";
        view.flags = XIAOTAI_VIEW_GRID;
        view.items = items;
        view.item_count = COMPANION_FACE_COUNT;
        for (size_t i = 0; i < view.item_count; ++i)
            items[i] = (xiaotai_view_item_t){.label = companion_faces[i].label, .intent = COMP_INTENT_PREVIEW,
                .value = (int32_t)i + 1, .state = i == st->snap.home_emotion_index ? XIAOTAI_STATE_CHECKED : 0};
    } else {
        view.id = "face.preview";
        view.kind = XIAOTAI_VIEW_TALK;
        view.title = companion_faces[st->face].label;
        view.emotion = companion_faces[st->face].key;
        view.flags = XIAOTAI_VIEW_EMOTION_PREVIEW;
        actions[view.action_count++] = (xiaotai_view_action_t){.label = "应用到首页", .intent = COMP_INTENT_APPLY,
            .role = XIAOTAI_ROLE_PRIMARY, .value = st->face + 1};
    }
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
}
