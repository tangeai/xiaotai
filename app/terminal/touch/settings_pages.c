// SPDX-License-Identifier: MIT
/* Settings, cellular status and diagnostics use the same UI snapshots.
 * The selected diagnostics tab survives screen destruction. */
#include "ui_internal.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static struct {
    lv_obj_t *volume, *down, *up, *speaker, *microphone, *mic_gain, *sleep, *ack;
    lv_obj_t *network, *refresh, *reconnect;
    lv_obj_t *diagnostics, *diagnostic_panel, *tabs[3];
} view;
static struct {
    uint8_t diagnostic_tab, styled_diagnostic_tab;
    bool diagnostics_ticked;
    uint32_t diagnostics_refreshed_at;
} local;

static void settings_refresh(void);
static void network_refresh(void);
static void diagnostics_refresh(void);

static void append_text(char *text, size_t capacity, const char *format, ...)
{
    size_t used = strlen(text);
    if (used + 1 >= capacity) return;
    va_list args;
    va_start(args, format);
    vsnprintf(text + used, capacity - used, format, args);
    va_end(args);
}

static lv_obj_t *scroller(int y, int height)
{
    lv_obj_t *panel = ui_panel(ui_screen, 8, y, 304, height, true);
    lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_style_radius(panel, 0, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(panel, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(panel, lv_color_hex(UI_MUTED), LV_PART_SCROLLBAR);
    return panel;
}

static void settings_event(lv_event_t *event)
{
    tirtc_ui_action_type_t type = (tirtc_ui_action_type_t)(uintptr_t)lv_event_get_user_data(event);
    lv_obj_t *target = lv_event_get_target(event);
    int32_t value;
    static const uint16_t minutes[] = {1, 5, 10, 30, 0};
    ui_note_interaction();
    if (type == TIRTC_ACTION_SET_SPEAKER_VOLUME) {
        value = (int32_t)ui_state.volume + (target == view.up ? 1 : -1);
        if (value < 0 || value > 10) return;
    } else if (type == TIRTC_ACTION_SET_MIC_GAIN) {
        uint16_t selected = lv_dropdown_get_selected(target);
        if (selected > 10) return;
        value = selected;
    } else if (type == TIRTC_ACTION_SET_SLEEP_MINUTES) {
        uint16_t selected = lv_dropdown_get_selected(target);
        if (selected >= sizeof(minutes) / sizeof(minutes[0])) return;
        value = minutes[selected];
    } else if (type == TIRTC_ACTION_SET_ACK_VOICE) {
        uint16_t selected = lv_dropdown_get_selected(target);
        if (selected > 1) return;
        value = selected;
    } else value = lv_obj_has_state(target, LV_STATE_CHECKED) ? 1 : 0;
    if (ui_action(type, 0, value, NULL, NULL) == 0) {
        switch (type) {
        case TIRTC_ACTION_SET_SPEAKER_VOLUME: ui_state.volume = (uint8_t)value; break;
        case TIRTC_ACTION_SET_SPEAKER_ENABLED: ui_state.speaker_enabled = value != 0; break;
        case TIRTC_ACTION_SET_MIC_ENABLED: ui_state.mic_enabled = value != 0; break;
        case TIRTC_ACTION_SET_MIC_GAIN: ui_state.mic_gain = (uint8_t)value; break;
        case TIRTC_ACTION_SET_SLEEP_MINUTES: ui_state.sleep_minutes = (uint16_t)value; break;
        case TIRTC_ACTION_SET_ACK_VOICE: ui_state.acknowledgement_male = value != 0; break;
        default: break;
        }
    } else ui_notice("设置未受理，请重试");
    /* Programmatic state changes do not emit LV_EVENT_VALUE_CHANGED. */
    settings_refresh();
}

static lv_obj_t *settings_row(lv_obj_t *parent, const char *title, int y)
{
    lv_obj_t *row = ui_panel(parent, 0, y, 296, 48, false);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(0x343A3F), 0);
    ui_label(row, title, 4, 14, 140, UI_TEXT);
    return row;
}

static lv_obj_t *settings_switch(lv_obj_t *row, tirtc_ui_action_type_t type)
{
    lv_obj_t *control = lv_switch_create(row);
    lv_obj_set_pos(control, 234, 10);
    lv_obj_set_size(control, 56, 28);
    lv_obj_set_ext_click_area(control, 8);
    lv_obj_set_style_bg_color(control, lv_color_hex(UI_ACCEPT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(control, settings_event, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)type);
    return control;
}

static lv_obj_t *settings_choice(lv_obj_t *row, const char *options, tirtc_ui_action_type_t type)
{
    lv_obj_t *choice = lv_dropdown_create(row);
    lv_obj_set_pos(choice, 156, 2);
    lv_obj_set_size(choice, 138, 44);
    lv_dropdown_set_options(choice, options);
    lv_dropdown_set_symbol(choice, NULL);
    lv_obj_set_style_text_font(choice, &tirtc_font_14, 0);
    lv_obj_set_style_text_color(choice, lv_color_hex(UI_TEXT), 0);
    lv_obj_set_style_bg_color(choice, lv_color_hex(UI_SURFACE), 0);
    lv_obj_set_style_bg_opa(choice, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(choice, 6, 0);
    lv_obj_t *list = lv_dropdown_get_list(choice);
    lv_obj_set_style_text_font(list, &tirtc_font_14, 0);
    lv_obj_set_style_text_color(list, lv_color_hex(UI_TEXT), 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(UI_SURFACE), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_ver(list, 10, LV_PART_SELECTED);
    lv_obj_set_style_bg_color(list, lv_color_hex(UI_ACCEPT), LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_t *arrow = ui_label(choice, LV_SYMBOL_DOWN, 108, 0, 16, UI_MUTED);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_14, 0);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_clear_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(choice, settings_event, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)type);
    return choice;
}

static void settings_refresh(void)
{
    if (!view.volume) return;
    char text[40];
    snprintf(text, sizeof(text), ui_state.volume ? "音量  %u / 10" : "音量  %u / 10  静音", (unsigned)ui_state.volume);
    ui_page_text(view.volume, text);
    ui_enabled(view.down, ui_state.volume > 0);
    ui_enabled(view.up, ui_state.volume < 10);
    if (ui_state.speaker_enabled) lv_obj_add_state(view.speaker, LV_STATE_CHECKED);
    else lv_obj_clear_state(view.speaker, LV_STATE_CHECKED);
    if (ui_state.mic_enabled) lv_obj_add_state(view.microphone, LV_STATE_CHECKED);
    else lv_obj_clear_state(view.microphone, LV_STATE_CHECKED);
    uint16_t selection = 4;
    switch (ui_state.sleep_minutes) {
    case 1: selection = 0; break;
    case 5: selection = 1; break;
    case 10: selection = 2; break;
    case 30: selection = 3; break;
    default: break;
    }
    /* A background network snapshot must not move the open dropdown's cursor. */
    if (!lv_dropdown_is_open(view.mic_gain)) lv_dropdown_set_selected(view.mic_gain, ui_state.mic_gain);
    if (!lv_dropdown_is_open(view.sleep)) lv_dropdown_set_selected(view.sleep, selection);
#if !XIAOTAI_ENABLE_LIVE_VIEW || TIRTC_LOCAL_ACK_ENABLE
    if (!lv_dropdown_is_open(view.ack)) lv_dropdown_set_selected(view.ack, ui_state.acknowledgement_male ? 1 : 0);
#endif
}

static void settings_render(void)
{
    ui_header("设置", TIRTC_PAGE_MENU);
    lv_obj_t *panel = scroller(46, 190);
    view.down = ui_page_icon(panel, LV_SYMBOL_MINUS, 0, 0, 48, settings_event, TIRTC_ACTION_SET_SPEAKER_VOLUME);
    view.up = ui_page_icon(panel, LV_SYMBOL_PLUS, 248, 0, 48, settings_event, TIRTC_ACTION_SET_SPEAKER_VOLUME);
    view.volume = ui_label(panel, "", 56, 13, 184, UI_TEXT);
    lv_obj_set_style_text_align(view.volume, LV_TEXT_ALIGN_CENTER, 0);
    view.speaker = settings_switch(settings_row(panel, "扬声器", 52), TIRTC_ACTION_SET_SPEAKER_ENABLED);
    view.microphone = settings_switch(settings_row(panel, "麦克风", 104), TIRTC_ACTION_SET_MIC_ENABLED);
    view.mic_gain = settings_choice(settings_row(panel, "麦克风音量", 156), "L0 静音\nL1\nL2\nL3\nL4\nL5\nL6\nL7\nL8\nL9\nL10", TIRTC_ACTION_SET_MIC_GAIN);
    view.sleep = settings_choice(settings_row(panel, "自动息屏", 208), "1 分钟\n5 分钟\n10 分钟\n30 分钟\n永不", TIRTC_ACTION_SET_SLEEP_MINUTES);
#if !XIAOTAI_ENABLE_LIVE_VIEW || TIRTC_LOCAL_ACK_ENABLE
    view.ack = settings_choice(settings_row(panel, "回应声", 260), "女声\n男声", TIRTC_ACTION_SET_ACK_VOICE);
#endif
    settings_refresh();
}

static const char *sim_text(tirtc_ui_sim_state_t state)
{
    switch (state) {
    case TIRTC_SIM_READY: return "就绪";
    case TIRTC_SIM_ABSENT: return "未插入";
    case TIRTC_SIM_PIN_REQUIRED: return "需要 PIN";
    case TIRTC_SIM_PUK_REQUIRED: return "需要 PUK";
    case TIRTC_SIM_ERROR: return "异常";
    default: return "未知";
    }
}

static const char *registration_text(tirtc_ui_registration_t state)
{
    switch (state) {
    case TIRTC_REG_NOT_REGISTERED: return "未注册";
    case TIRTC_REG_SEARCHING: return "搜索中";
    case TIRTC_REG_HOME: return "已注册";
    case TIRTC_REG_ROAMING: return "漫游";
    case TIRTC_REG_DENIED: return "注册被拒绝";
    default: return "未知";
    }
}

static void network_event(lv_event_t *event)
{
    tirtc_ui_action_type_t type = (tirtc_ui_action_type_t)(uintptr_t)lv_event_get_user_data(event);
    ui_note_interaction();
    if (ui_action(type, 0, 0, NULL, NULL) < 0) ui_notice("网络请求未受理，请重试");
    /* The worker's next real snapshot owns all connection state. */
}

/* LTE metrics retain their source and units. RSRQ is stored in half dB;
 * boundary indices describe an open-ended range, not an exact measurement. */
static void radio_text(char *text, size_t capacity)
{
    if (!ui_state.network_status_valid) { ui_copy(text, capacity, "未知"); return; }
    if (!ui_state.signal_valid) ui_copy(text, capacity, "RSRP 未知");
    else if (ui_state.signal_dbm == -141) ui_copy(text, capacity, "RSRP < -140 dBm");
    else if (ui_state.signal_dbm == -44) ui_copy(text, capacity, "RSRP >= -44 dBm");
    else snprintf(text, capacity, "RSRP 约 %d dBm", (int)ui_state.signal_dbm);
    if (ui_state.signal_rsrq_valid) {
        int value = (int)ui_state.signal_rsrq_x2;
        if (value == -40) append_text(text, capacity, "  RSRQ < -19.5 dB");
        else if (value == -6) append_text(text, capacity, "  RSRQ >= -3 dB");
        else {
            unsigned magnitude = value < 0 ? (unsigned)-value : (unsigned)value;
            append_text(text, capacity, "  RSRQ %s%u.%u dB", value < 0 ? "-" : "",
                        magnitude / 2U, (magnitude % 2U) * 5U);
        }
    }
    if (ui_state.signal_snr_valid) append_text(text, capacity, "  SNR %d dB", (int)ui_state.signal_snr_db);
    if (ui_state.signal_rssi_valid) append_text(text, capacity, "  RSSI %d dBm", (int)ui_state.signal_rssi_dbm);
}

static void network_refresh(void)
{
    if (!view.network) return;
    char signal[160], text[1152];
    bool known = ui_state.network_status_valid;
    radio_text(signal, sizeof(signal));
    const char *data = !known ? "未获取" : ui_state.network_connected ? "已连接" :
                       ui_state.network_connecting ? "连接中" : "未连接";
    snprintf(text, sizeof(text),
        "移动网络  %s\nSIM 卡  %s\n网络注册  %s%s\n运营商  %s\n网络制式  %s\n信号强度  %s\nIP  %s\nAPN  %s",
        data, known ? sim_text(ui_state.sim_state) : "未知",
        known ? registration_text(ui_state.registration) : "未知",
        known && ui_state.network_roaming && ui_state.registration != TIRTC_REG_ROAMING ? "（漫游）" : "",
        known && ui_state.operator_name[0] ? ui_state.operator_name : "未知",
        known && ui_state.network_type[0] ? ui_state.network_type : "未知", signal,
        known && ui_state.network_connected && ui_state.ip_address[0] ? ui_state.ip_address : "未获取",
        known && ui_state.apn[0] ? ui_state.apn : "未获取");
    if (ui_system.modem_imei_valid && ui_system.modem_imei[0])
        append_text(text, sizeof(text), "\n模组 IMEI  %s", ui_system.modem_imei);
    if (ui_system.modem_version_valid && ui_system.modem_version[0])
        append_text(text, sizeof(text), "\n模组版本  %s", ui_system.modem_version);
    if (ui_state.device_id[0]) append_text(text, sizeof(text), "\n云设备 ID  %s", ui_state.device_id);
    if (ui_platform_live && ui_platform.known) {
        if (!ui_platform.enabled) append_text(text, sizeof(text), "\n平台服务  暂未启用");
        else {
            append_text(text, sizeof(text), "\n平台 API  %s\n消息服务  %s\nTiRTC  %s",
                ui_platform.api_ready ? "已连接" : "未连接",
                ui_platform.mqtt_connected ? "已连接" : "未连接",
                !ui_platform.rtc_enabled ? "暂未接入" : ui_platform.rtc_ready ? "已连接" : "未连接");
            if (ui_platform.message[0]) append_text(text, sizeof(text), "\n%s", ui_platform.message);
            if (ui_platform.error) append_text(text, sizeof(text), "\n平台错误  %ld", (long)ui_platform.error);
        }
    } else if (!ui_platform_live) {
        if (ui_state.rtc_connected) append_text(text, sizeof(text), "\nTiRTC  已连接");
        if (ui_state.mqtt_connected) append_text(text, sizeof(text), "\n消息服务  已连接");
    }
    if (ui_state.network_message[0]) append_text(text, sizeof(text), "\n%s", ui_state.network_message);
    ui_page_text(view.network, text);
    ui_enabled(view.reconnect, !ui_state.network_connecting);
    ui_page_button_text(view.reconnect, ui_state.network_connecting ? "正在恢复" : "恢复连接");
}

static void network_render(void)
{
    if (ui_platform_setup_active()) (void)ui_label(ui_screen, "4G 联网", 16, 12, 288, UI_TEXT);
    else ui_header("网络信息", TIRTC_PAGE_MENU);
    view.network = ui_label(scroller(48, 132), "", 8, 0, 284, UI_TEXT);
    lv_obj_set_style_text_line_space(view.network, 5, 0);
    view.refresh = ui_button(ui_screen, "刷新", 8, 188, 146, 48, network_event, TIRTC_ACTION_NETWORK_REFRESH);
    view.reconnect = ui_button(ui_screen, "恢复连接", 162, 188, 150, 48, network_event, TIRTC_ACTION_NETWORK_RECONNECT);
    network_refresh();
}

static void diagnostic_event(lv_event_t *event)
{
    unsigned tab = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (tab > 2) return;
    ui_note_interaction();
    if (local.diagnostic_tab == tab) return;
    local.diagnostic_tab = (uint8_t)tab;
    diagnostics_refresh();
    lv_obj_scroll_to_y(view.diagnostic_panel, 0, LV_ANIM_OFF);
}

/* KiB always means 1024 bytes. Integer rounding avoids printf floating-point
 * support and remains safe for the entire uint32_t byte range. */
static void kib_text(char *text, size_t size, uint32_t bytes)
{
    uint32_t tenths = (bytes / 1024U) * 10U + ((bytes % 1024U) * 10U + 512U) / 1024U;
    snprintf(text, size, "%lu.%lu", (unsigned long)(tenths / 10U), (unsigned long)(tenths % 10U));
}

#if !XIAOTAI_ENABLE_LIVE_VIEW || !defined(TIRTC_EMBEDDED_UI_ASSETS)
static const char *storage_state_text(tirtc_ui_storage_state_t state)
{
    switch (state) {
    case TIRTC_STORAGE_INITIALIZING: return "正在初始化";
    case TIRTC_STORAGE_READY: return "已就绪";
    case TIRTC_STORAGE_UNRECOGNIZED: return "未识别，保留原数据";
    case TIRTC_STORAGE_UNSUPPORTED: return "芯片不支持";
    case TIRTC_STORAGE_ERROR: return "读取失败";
    case TIRTC_STORAGE_READ_ONLY: return "已挂载（只读）";
    default: return "未获取";
    }
}
#endif

/* Match the active starter_product diagnostics: one quiet scrolling label.
 * Only board-backed values and concise state/error lines are presented. */
static void resource_text(char *text, size_t capacity)
{
    const tirtc_ui_resources_t *r = &ui_resources;
    char first[24], second[24];
    text[0] = 0;
    append_text(text, capacity, "版本 %s", ui_state.version[0] ? ui_state.version : "UI 09 / Starter");
    if (r->uptime_valid) append_text(text, capacity, "\n运行 %lu s", (unsigned long)r->uptime_seconds);
    if (r->heap_valid) {
        kib_text(first, sizeof(first), r->heap_free_bytes);
        kib_text(second, sizeof(second), r->heap_total_bytes);
        append_text(text, capacity, "\nRAM 可用 %s / %s KiB", first, second);
        if (r->heap_min_valid) {
            kib_text(first, sizeof(first), r->heap_min_free_bytes);
            append_text(text, capacity, "\n最低 %s KiB", first);
        }
        if (r->heap_max_valid) {
            kib_text(first, sizeof(first), r->heap_max_free_block_bytes);
            append_text(text, capacity, "%s最大块 %s KiB", r->heap_min_valid ? "  " : "\n", first);
        }
    } else append_text(text, capacity, "\nRAM 等待采样");
#if !XIAOTAI_ENABLE_LIVE_VIEW || !defined(TIRTC_EMBEDDED_UI_ASSETS)
    if (r->external_filesystem_valid) {
        kib_text(first, sizeof(first), r->external_filesystem_free_bytes);
        kib_text(second, sizeof(second), r->external_filesystem_total_bytes);
        append_text(text, capacity, "\n%s %s / %s KiB",
            r->external_state == TIRTC_STORAGE_READ_ONLY ? "外置只读 剩余" : "外置存储 剩余", first, second);
    } else {
        const char *status = storage_state_text(r->external_state);
        if (r->external_state == TIRTC_STORAGE_UNKNOWN) status = "等待检测";
        if (r->external_state == TIRTC_STORAGE_READY || r->external_state == TIRTC_STORAGE_READ_ONLY)
            status = r->external_error ? "读取失败" : "等待采样";
        append_text(text, capacity, "\n外置存储 %s", status);
        if (r->external_error) append_text(text, capacity, " (%ld)", (long)r->external_error);
    }
#endif
    if (r->flash_valid) {
        kib_text(first, sizeof(first), r->flash_total_bytes - r->flash_used_bytes);
        append_text(text, capacity, "\nAPP 程序区 剩余 %s KiB", first);
    }
    if (r->filesystem_valid) {
        kib_text(first, sizeof(first), r->filesystem_free_bytes);
        append_text(text, capacity, "\n内部文件 剩余 %s KiB", first);
    } else if (r->filesystem_error) append_text(text, capacity, "\n内部文件 读取失败 (%ld)", (long)r->filesystem_error);
    else if (r->filesystem_pending) append_text(text, capacity, "\n内部文件 正在读取");
    if (ui_state.network_status_valid) {
        append_text(text, capacity, "\n4G %s", ui_state.network_connected ? "在线" :
            ui_state.network_connecting ? "连接中" : "离线");
        char signal[160];
        radio_text(signal, sizeof(signal));
        append_text(text, capacity, "  %s", signal);
    } else append_text(text, capacity, "\n4G 检测中");
    if (ui_state.diagnostic_system[0]) append_text(text, capacity, "\n%s", ui_state.diagnostic_system);
}

static void diagnostics_refresh(void)
{
    if (!view.diagnostics) return;
    local.diagnostics_ticked = true;
    local.diagnostics_refreshed_at = lv_tick_get();
    const char *text;
    char generated[2048];
    if (local.diagnostic_tab == 0) {
        resource_text(generated, sizeof(generated));
        text = generated;
    } else if (local.diagnostic_tab == 1) {
        text = ui_state.diagnostic_audio[0] ? ui_state.diagnostic_audio :
            ui_system_live ? ui_system.diagnostic_audio : "";
#if XIAOTAI_ENABLE_LIVE_VIEW
        if (!text[0]) text = "等待音频状态";
#else
        if (!text[0]) text = "音频业务尚未接入";
#endif
    } else {
        if (ui_state.diagnostic_events[0] && ui_system_live && ui_system.diagnostic_events[0]) {
            snprintf(generated, sizeof(generated), "系统事件\n%s\n\n业务事件\n%s",
                ui_system.diagnostic_events, ui_state.diagnostic_events);
            text = generated;
        } else text = ui_state.diagnostic_events[0] ? ui_state.diagnostic_events :
            ui_system_live ? ui_system.diagnostic_events : "";
        if (!text[0]) text = "最近事件（最多 8 条）\n暂无事件";
    }
    ui_page_text(view.diagnostics, text);
    if (local.styled_diagnostic_tab != local.diagnostic_tab) {
        for (unsigned i = 0; i < 3; ++i)
            lv_obj_set_style_bg_color(view.tabs[i], lv_color_hex(i == local.diagnostic_tab ? UI_ACCEPT : UI_BUTTON), 0);
        local.styled_diagnostic_tab = local.diagnostic_tab;
    }
}

static void diagnostics_render(void)
{
    ui_header("运行状态", TIRTC_PAGE_MENU);
    static const char *titles[] = {"资源", "音频", "事件"};
    for (unsigned i = 0; i < 3; ++i) view.tabs[i] = ui_button(ui_screen, titles[i], 8 + i * 104, 48, 96, 44, diagnostic_event, i);
    view.diagnostic_panel = scroller(100, 136);
    view.diagnostics = ui_label(view.diagnostic_panel, "", 4, 0, 284, UI_TEXT);
    lv_obj_set_style_text_line_space(view.diagnostics, 4, 0);
    local.styled_diagnostic_tab = 255;
    diagnostics_refresh();
}

bool ui_settings_render(tirtc_ui_page_t page)
{
    switch (page) {
    case TIRTC_PAGE_SETTINGS: settings_render(); return true;
    case TIRTC_PAGE_NETWORK: network_render(); return true;
    case TIRTC_PAGE_DIAGNOSTICS: diagnostics_render(); return true;
    default: return false;
    }
}

void ui_settings_reset(void)
{
    memset(&view, 0, sizeof(view));
    local.diagnostics_ticked = false;
}

void ui_settings_process(bool changed, uint32_t now)
{
    if (changed && ui_page == TIRTC_PAGE_SETTINGS) settings_refresh();
    else if (changed && ui_page == TIRTC_PAGE_NETWORK) network_refresh();
    else if (ui_page == TIRTC_PAGE_DIAGNOSTICS && !ui_pointer_busy()) {
        if (!local.diagnostics_ticked || (uint32_t)(now - local.diagnostics_refreshed_at) >= 5000U) diagnostics_refresh();
    }
}
