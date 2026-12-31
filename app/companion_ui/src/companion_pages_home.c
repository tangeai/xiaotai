// SPDX-License-Identifier: MIT
/* Page groups 1 (Startup / Idle / Provisioning / Binding & QR) and 2 (AI Chat)
 * for Layer-1 stateless app/companion_ui. Pure C11, zero raw heap, owner-only. */
#include "companion_ui_internal.h"
#include "xiaotai/product_policy.h"
#if defined(XIAOTAI_BRANDING_POLICY_HEADER) && defined(__has_include)
#if !__has_include(XIAOTAI_BRANDING_POLICY_HEADER)
#undef XIAOTAI_BRANDING_POLICY_HEADER
#endif
#endif
#ifdef XIAOTAI_BRANDING_POLICY_HEADER
#include XIAOTAI_BRANDING_POLICY_HEADER
#else
/* Standalone builds without a generated manifest use the zero policy. */
static const xiaotai_product_policy_t g_xiaotai_product_policy = {0};
#endif

#include <stdio.h>
#include <string.h>

void companion_apply_clock_policy(void)
{
    const xiaotai_network_defaults_t *net = &g_xiaotai_product_policy.branding.network_defaults;
    if (net->has_timezone_offset) xiaotai_ui_set_tz_offset_min(net->timezone_offset_min);
}

#if XIAOTAI_FEATURE_AI_TALK
static uint8_t map_talk_phase(uint8_t p)
{
    switch (p) {
    case XIAOTAI_UI_AI_LISTENING: return (uint8_t)XIAOTAI_TALK_LISTENING;
    case XIAOTAI_UI_AI_THINKING:  return (uint8_t)XIAOTAI_TALK_THINKING;
    case XIAOTAI_UI_AI_SPEAKING:  return (uint8_t)XIAOTAI_TALK_SPEAKING;
    default:                      return (uint8_t)XIAOTAI_TALK_IDLE;
    }
}

static uint8_t map_speaker(uint8_t s)
{
    switch (s) {
    case XIAOTAI_UI_SPEAKER_ASSISTANT: return (uint8_t)XIAOTAI_SPEAKER_ASSISTANT;
    case XIAOTAI_UI_SPEAKER_USER:      return (uint8_t)XIAOTAI_SPEAKER_USER;
    default:                           return (uint8_t)XIAOTAI_SPEAKER_NONE;
    }
}
#endif

static const char *bind_reason_text(uint8_t reason)
{
    switch (reason) {
    case XIAOTAI_UI_BIND_REASON_IDENTITY_MISMATCH:
        return "设备身份校验不一致，请重试";
    case XIAOTAI_UI_BIND_REASON_MALFORMED_GRANT:
        return "授权数据异常，请重新绑定";
    case XIAOTAI_UI_BIND_REASON_SUBSCRIPTION_REJECTED:
        return "云端绑定通道被拒绝，请重试";
    case XIAOTAI_UI_BIND_REASON_EXPIRED:
        return "验证码已过期，请刷新重试";
    case XIAOTAI_UI_BIND_REASON_NETWORK:
        return "网络连接异常，请检查网络后重试";
    default:
        return "设备绑定未完成，请点击重试";
    }
}

void companion_project_provisioning(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[3];
    static xiaotai_view_action_t actions[2];
    static char ap_detail[64];
    static char addr_detail[80];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    xiaotai_view_t view = {0};
    view.display = st->cfg.display;
    view.layer = (uint8_t)XIAOTAI_LAYER_PAGE;

    if (snap->provisioning == XIAOTAI_UI_SETUP_WAITING && snap->setup_address[0]) {
        companion_copy(ap_detail, sizeof ap_detail,
                       snap->setup_name[0] ? snap->setup_name : "Xiaotai-Setup");
        companion_copy(addr_detail, sizeof addr_detail, snap->setup_address);
        items[0] = (xiaotai_view_item_t){.label = "配网热点", .detail = ap_detail};
        items[1] = (xiaotai_view_item_t){.label = "访问地址", .detail = addr_detail};
        view.kind = XIAOTAI_VIEW_CODE;
        view.id = "setup.ap";
        view.title = "设备配网";
        view.subtitle = "手机连接热点或扫码配网";
        view.text = addr_detail;
        view.flags = XIAOTAI_VIEW_QR;
        view.items = items;
        view.item_count = 2U;
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
        return;
    }

    if (snap->provisioning == XIAOTAI_UI_SETUP_WAITING ||
        snap->provisioning == XIAOTAI_UI_SETUP_CONNECTING ||
        snap->provisioning == XIAOTAI_UI_SETUP_SAVING) {
        view.kind = XIAOTAI_VIEW_PROGRESS;
        view.id = "setup.progress";
        view.title = "设备配网";
        if (snap->provisioning == XIAOTAI_UI_SETUP_WAITING) {
            view.text = "正在等待热点就绪…";
        } else if (snap->provisioning == XIAOTAI_UI_SETUP_SAVING) {
            view.text = "正在保存网络配置…";
        } else {
            view.text = "正在连接无线网络…";
        }
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
        return;
    }

    view.kind = XIAOTAI_VIEW_NOTICE;
    view.id = "setup.notice";
    view.title = "设备配网";
    if (snap->provisioning == XIAOTAI_UI_SETUP_DONE) {
        view.text = "网络配置已保存，设备即将重启。";
    } else if (snap->provisioning == XIAOTAI_UI_SETUP_SAVE_FAILED) {
        view.text = "网络配置保存失败，正在等待重试。";
    } else {
        view.text = "无线网络连接被拒绝，请重新配网。";
    }
    actions[0] = (xiaotai_view_action_t){
        .label = "重新配网",
        .intent = COMP_INTENT_SYS_REPROVISION_GO,
        .value = companion_ticket_value(st->system_ticket),
        .icon = XIAOTAI_ICON_REFRESH,
        .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
    };
    view.actions = actions;
    view.action_count = 1U;
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
}

static const char *display_name(void)
{
    const char *name = g_xiaotai_product_policy.branding.display_name;
    return name && *name && strlen(name) <= 32U ? name : "小钛";
}

/* A malformed explicit base must never redirect a code to the default site. */
static bool binding_base(const companion_ui_state_t *st, char *dst, size_t capacity)
{
    const char *url = st->bind_url[0] ? st->bind_url : g_xiaotai_product_policy.branding.bind_base_url;
    if (!url || !*url) return false;
    if (strncmp(url, "https://", 8) || !url[8] || url[8] == '/' || url[8] == ':') return false;
    size_t n = strlen(url);
    while (n && url[n - 1] == '/') --n;
    if (n >= capacity) return false;
    for (size_t i = 8; i < n; ++i)
        if ((url[i] == '/' && url[i - 1] == '/') ||
            (unsigned char)url[i] <= ' ' || url[i] == 127 || strchr("@?#\\", url[i])) return false;
    memcpy(dst, url, n);
    dst[n] = '\0';
    return true;
}

/* Keep any deployment prefix and replace only a complete endpoint suffix. */
static size_t binding_root_length(const char *base, size_t n)
{
    /* On the single-label host "bind", /qr and /qr/open are short forms.
     * Match the entire trimmed address so other deployment paths survive. */
    if ((n == sizeof "https://bind/qr" - 1U && !memcmp(base, "https://bind/qr", n)) ||
        (n == sizeof "https://bind/qr/open" - 1U && !memcmp(base, "https://bind/qr/open", n)))
        return sizeof "https://bind" - 1U;

    static const char *const paths[] = {"/bind", "/bind/qr", "/bind/qr/open"};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; ++i) {
        const size_t len = strlen(paths[i]);
        if (n > 8U + len && !memcmp(base + n - len, paths[i], len)) return n - len;
    }
    return n;
}

static void project_binding_code(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[2];
    static xiaotai_view_action_t actions[3];
    static char subtitle[96];
    static char open_line[128];
    static const char suffix[] = "/bind/qr/open?code=";
    static char qr_payload[106U + 1U]; /* QR v5-L byte capacity plus NUL */
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    xiaotai_view_t view = {0};
    view.display = st->cfg.display;
    view.layer = (uint8_t)XIAOTAI_LAYER_PAGE;

    char base_url[sizeof st->bind_url];
    const bool valid = binding_base(st, base_url, sizeof base_url);
    if (valid) snprintf(open_line, sizeof open_line, "打开 %s", base_url);
    else companion_copy(open_line, sizeof open_line, "请使用设备验证码绑定");
    const char *code = snap->binding.code;
    if (!memchr(code, '\0', sizeof snap->binding.code)) code = "";
    const size_t root = valid ? binding_root_length(base_url, strlen(base_url)) : 0U;
    const bool can_show = root > 8U && root + sizeof suffix + 6U <= sizeof qr_payload &&
                          strlen(code) == 6U && strspn(code, "0123456789") == 6U;
    const bool show = st->bind_show_qr && can_show;
    if (show) {
        memcpy(qr_payload, base_url, root);
        memcpy(qr_payload + root, suffix, sizeof suffix - 1U);
        memcpy(qr_payload + root + sizeof suffix - 1U, code, 7U);
    }
    items[0] = (xiaotai_view_item_t){.label = open_line};
    items[1] = (xiaotai_view_item_t){.label = "登录后选「添加设备」输入验证码"};

    if (snap->bind_expiry_known) {
        if (snap->bind_remaining_s > 0U) {
            snprintf(subtitle, sizeof subtitle, "有效期剩余 %lu 秒",
                     (unsigned long)snap->bind_remaining_s);
        } else {
            companion_copy(subtitle, sizeof subtitle, "正在刷新验证码…");
        }
    } else {
        companion_copy(subtitle, sizeof subtitle, "请在页面输入验证码");
    }

    view.kind = XIAOTAI_VIEW_CODE;
    view.id = "bind.code";
    view.title = "设备绑定";
    view.subtitle = show && !snap->bind_expiry_known ? "扫码绑定设备" : subtitle;
    if (show) {
        view.text = qr_payload;
        view.flags = XIAOTAI_VIEW_QR;
    } else {
        view.text = *code ? code : "------";
        view.items = items;
        view.item_count = 2U;
    }

    /* A code alone enables REPLAY_CODE even without a speech provider. */
    size_t n_act = 0U;
    if (can_show) actions[n_act++] = (xiaotai_view_action_t){
        .label = show ? "查看验证码" : "显示二维码",
        .intent = COMP_INTENT_BIND_QR_TOGGLE,
        .value = companion_ticket_value(st->bind_ticket),
        .role = (uint8_t)XIAOTAI_ROLE_AUX,
    };
    if ((snap->actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U) {
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "重新配网",
            .intent = COMP_INTENT_SYS_REPROVISION_ASK,
            .icon = XIAOTAI_ICON_WIFI,
            .style = (uint8_t)XIAOTAI_STYLE_QUIET,
        };
    }
    if ((snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_CANCEL)) != 0U) {
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "取消",
            .intent = COMP_INTENT_BIND_CANCEL,
            .value = companion_ticket_value(st->bind_ticket),
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
            .style = (uint8_t)XIAOTAI_STYLE_QUIET,
        };
    }
    view.actions = actions;
    view.action_count = n_act;
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
    companion_wipe(qr_payload, sizeof qr_payload);
}

void companion_project_binding(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_action_t actions[2];
    xiaotai_view_t view = {.display = st->cfg.display, .layer = XIAOTAI_LAYER_PAGE};
    const bool remote = snap->bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND;
    switch (snap->binding.state) {
    case XIAOTAI_UI_BIND_WAITING:
        if (remote && !snap->binding.code[0]) break;
        project_binding_code(st);
        return;

    case XIAOTAI_UI_BIND_PENDING_CONFIRM:
        /* Only reached when product explicitly opted into device-side bind confirm. */
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.id = "bind.confirm";
        view.title = "确认绑定";
        view.text = "收到账号绑定请求，请按确认键完成绑定。";
        actions[0] = (xiaotai_view_action_t){
            .label = "确认绑定",
            .intent = COMP_INTENT_BIND_CONFIRM,
            .value = companion_ticket_value(st->bind_ticket),
            .icon = XIAOTAI_ICON_ACCEPT,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_POSITIVE,
        };
        actions[1] = (xiaotai_view_action_t){
            .label = "取消",
            .intent = COMP_INTENT_BIND_CANCEL,
            .value = companion_ticket_value(st->bind_ticket),
            .icon = XIAOTAI_ICON_BACK,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
        view.actions = actions;
        view.action_count = 2U;
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
        return;

    case XIAOTAI_UI_BIND_SAVING:
        view.kind = XIAOTAI_VIEW_PROGRESS;
        view.id = "bind.saving";
        view.title = "设备绑定";
        view.text = "正在保存设备身份…";
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
        return;

    case XIAOTAI_UI_BIND_FAILED:
    case XIAOTAI_UI_BIND_SAVE_FAILED:
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.id = "bind.failed";
        view.title = (snap->binding.state == XIAOTAI_UI_BIND_SAVE_FAILED) ? "保存失败" : "绑定失败";
        view.text = (snap->binding.state == XIAOTAI_UI_BIND_SAVE_FAILED)
                        ? "设备身份保存失败，请点击重试。"
                        : bind_reason_text(snap->bind_reason);
        actions[0] = (xiaotai_view_action_t){
            .label = "重试绑定",
            .intent = COMP_INTENT_BIND_RETRY,
            .value = companion_ticket_value(st->bind_ticket),
            .icon = XIAOTAI_ICON_REFRESH,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_POSITIVE,
        };
        actions[1] = (xiaotai_view_action_t){
            .label = "重新配网",
            .intent = COMP_INTENT_SYS_REPROVISION_ASK,
            .icon = XIAOTAI_ICON_WIFI,
            .role = (uint8_t)XIAOTAI_ROLE_BACK,
        };
        view.actions = actions;
        view.action_count = 2U;
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
        return;

    case XIAOTAI_UI_UNBOUND:
        if (remote) break;
        if (snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)) {
            view.kind = XIAOTAI_VIEW_NOTICE;
            view.id = "bind.cancelled";
            view.title = "设备绑定";
            view.text = "已取消绑定，可重新获取验证码。";
            actions[0] = (xiaotai_view_action_t){
                .label = "重试绑定", .intent = COMP_INTENT_BIND_RETRY,
                .value = companion_ticket_value(st->bind_ticket),
                .role = XIAOTAI_ROLE_PRIMARY, .style = XIAOTAI_STYLE_POSITIVE,
            };
            view.actions = actions;
            view.action_count = 1U;
            if (snap->actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) {
                actions[1] = (xiaotai_view_action_t){
                    .label = "重新配网", .intent = COMP_INTENT_SYS_REPROVISION_ASK,
                    .icon = XIAOTAI_ICON_WIFI, .role = XIAOTAI_ROLE_BACK,
                };
                view.action_count = 2U;
            }
            companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
            return;
        }
        break;
    default:
        break;
    }
    if (!remote && snap->net_fault != XIAOTAI_LIVE_NET_FAULT_NONE) {
        const bool unsupported = snap->net_fault == XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED;
        view.kind = XIAOTAI_VIEW_NOTICE;
        view.id = "net.fault";
        view.title = unsupported ? "网络模块启动失败" : "网络模块未就绪";
        view.text = unsupported ? "请检查联网固件" : "请检查网络模块";
        companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
        return;
    }
    view.kind = remote ? XIAOTAI_VIEW_NOTICE : XIAOTAI_VIEW_PROGRESS;
    view.id = "startup";
    view.title = remote ? "设备绑定" : display_name();
    view.text = remote ? "设备已解绑，正在获取绑定码" :
                snap->online ? "正在获取绑定码…" : "正在启动并连接网络…";
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
}

void companion_project_home(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_indicator_t inds[3];
    static xiaotai_view_item_t items[5];
    static xiaotai_view_action_t actions[4];
    memset(inds, 0, sizeof inds);
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t n_ind = 0U;
    inds[n_ind++] = (xiaotai_view_indicator_t){
        .icon = XIAOTAI_ICON_WIFI,
        .level = (snap->wifi_signal_bars == XIAOTAI_UI_SIGNAL_DISCONNECTED)
                     ? -1
                     : (int32_t)snap->wifi_signal_bars,
    };
    inds[n_ind++] = (xiaotai_view_indicator_t){
        .icon = snap->muted ? XIAOTAI_ICON_SPEAKER_OFF : XIAOTAI_ICON_VOLUME,
        .level = snap->muted ? 0 : (int32_t)snap->volume_percent,
    };
    if (snap->mic_muted) {
        inds[n_ind++] = (xiaotai_view_indicator_t){.icon = XIAOTAI_ICON_MIC_OFF, .level = 0};
    }

    size_t count = 0;
#if XIAOTAI_FEATURE_AI_TALK
    items[count++] = (xiaotai_view_item_t){
        .label = "AI对话", .detail = snap->mic_muted ? "麦已关" : "语音助手",
        .intent = COMP_INTENT_AI_START, .icon = XIAOTAI_ICON_FACE,
    };
#endif
#if COMPANION_PHONE
    items[count++] = (xiaotai_view_item_t){
        .label = "联系人通话", .detail = !COMPANION_DEVICE_CALL ? "微信" : XIAOTAI_FEATURE_WECHAT ? "微信/设备" : "设备",
        .intent = COMP_INTENT_NAV_CONTACTS, .icon = XIAOTAI_ICON_CONTACTS,
    };
#endif
#if XIAOTAI_FEATURE_ROOM
    items[count++] = (xiaotai_view_item_t){
        .label = "群组对讲", .detail = snap->room_code[0] ? snap->room_code : "对讲房",
        .intent = COMP_INTENT_NAV_ROOM_MENU, .icon = XIAOTAI_ICON_GROUP,
    };
#endif
    items[count++] = (xiaotai_view_item_t){
        .label = "系统设置", .detail = "音量/配网/重置",
        .intent = COMP_INTENT_NAV_SETTINGS, .icon = XIAOTAI_ICON_SETTINGS,
    };
    items[count++] = (xiaotai_view_item_t){
        .label = "运行状态", .detail = "设备状态",
        .intent = COMP_INTENT_NAV_DIAG, .icon = XIAOTAI_ICON_PULSE,
    };

    size_t n_actions = 0;
#if XIAOTAI_FEATURE_AI_TALK
    actions[n_actions++] = (xiaotai_view_action_t){
        .intent = COMP_INTENT_AI_START,
        .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
    };
#endif
#if COMPANION_PHONE
    actions[n_actions++] = (xiaotai_view_action_t){
        .icon = XIAOTAI_ICON_PHONE,
        .intent = COMP_INTENT_CALL_QUICK,
        .value = companion_ticket_value(st->quick_ticket),
        .style = XIAOTAI_STYLE_POSITIVE,
        .role = (uint8_t)XIAOTAI_ROLE_AUX,
    };
#endif
    actions[n_actions++] = (xiaotai_view_action_t){
        .label = "菜单",
        .icon = XIAOTAI_ICON_MENU,
        .intent = COMP_INTENT_NAV_MENU,
    };

    xiaotai_ui_info_t display;
    const bool pager = st->cfg.has_touch && !xiaotai_ui_inspect(st->cfg.display, &display) &&
                       ((display.width >= 480 && display.height >= 320 && companion_wide_layout(&display)) ||
                        (display.width == display.height && !strcmp(display.theme, "lcd480")) ||
                        companion_portrait_home(display.width, display.height));
    const bool clock = pager && st->home == HOME_CLOCK;
    const size_t skip = clock && XIAOTAI_FEATURE_AI_TALK ? 1U : 0U;
    if (pager) actions[n_actions++] = (xiaotai_view_action_t){
        .trigger = clock ? XIAOTAI_TRIGGER_SWIPE_RIGHT : XIAOTAI_TRIGGER_SWIPE_LEFT,
        .intent = clock ? COMP_INTENT_NAV_HOME : COMP_INTENT_CLOCK,
    };

    const char *emotion = snap->online ? companion_emotion_name(snap->home_emotion_index)
                                       : XIAOTAI_EMOTION_OFFLINE;
    const char *hint = snap->mic_muted ? "麦克风已关闭，请在设置中开启"
                                       : (snap->online ? (XIAOTAI_FEATURE_AI_TALK ? "点击开始对话" : NULL) : "网络离线");

    xiaotai_view_t view = {
        .kind = clock ? XIAOTAI_VIEW_CLOCK : XIAOTAI_VIEW_HOME,
        .id = clock ? "clock" : "home",
        .title = display_name(),
        .status = snap->online ? "已在线" : "离线",
        .text = clock && snap->online ? NULL : hint,
        .emotion = clock ? NULL : emotion,
        .items = clock ? NULL : items,
        .item_count = clock ? 0 : count,
        .actions = actions + skip,
        .action_count = n_actions - skip,
        .indicators = inds,
        .indicator_count = n_ind,
        .flags = XIAOTAI_VIEW_MAY_SLEEP | XIAOTAI_VIEW_TIME,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
}

void companion_project_menu(companion_ui_state_t *st)
{
    companion_ensure_settings_cache(st);
    if (st->menu != MENU_ROOT) {
        companion_project_extra(st);
        return;
    }
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_item_t items[7];
    static xiaotai_view_action_t actions[1];
    memset(items, 0, sizeof items);
    memset(actions, 0, sizeof actions);

    size_t count = 0;
#if COMPANION_PHONE
    items[count++] = (xiaotai_view_item_t){
        .label = "联系人通话", .detail = !COMPANION_DEVICE_CALL ? "微信" : XIAOTAI_FEATURE_WECHAT ? "微信与设备" : "设备",
        .intent = COMP_INTENT_NAV_CONTACTS, .icon = XIAOTAI_ICON_CONTACTS,
    };
    items[count++] = (xiaotai_view_item_t){
        .label = "最近通话", .detail = "通话记录",
        .intent = COMP_INTENT_NAV_RECENT, .icon = XIAOTAI_ICON_PHONE,
    };
#endif
#if XIAOTAI_FEATURE_ROOM
    items[count++] = (xiaotai_view_item_t){
        .label = "群组对讲", .detail = snap->room_code[0] ? snap->room_code : "创建或加入",
        .intent = COMP_INTENT_NAV_ROOM_MENU, .icon = XIAOTAI_ICON_GROUP,
    };
#endif
    items[count++] = (xiaotai_view_item_t){
        .label = "系统设置", .detail = "音视频/配网/重置",
        .intent = COMP_INTENT_NAV_SETTINGS, .icon = XIAOTAI_ICON_SETTINGS,
    };
    items[count++] = (xiaotai_view_item_t){
        .label = "运行状态", .detail = "状态与内存",
        .intent = COMP_INTENT_NAV_DIAG, .icon = XIAOTAI_ICON_PULSE,
    };

    if (st->settings_rev && st->settings_rev == snap->settings_revision &&
        (st->settings_cache.supported_mask & (1U << XIAOTAI_UI_SETTING_HOME_EMOTION)))
        items[count++] = (xiaotai_view_item_t){.label = "表情包", .intent = COMP_INTENT_FACES};
    xiaotai_ui_ota_snapshot_t ota;
    if (companion_ota_read(&ota))
        items[count++] = (xiaotai_view_item_t){.label = "关于与固件升级", .intent = COMP_INTENT_ABOUT};
    actions[0] = (xiaotai_view_action_t){
        .label = "返回",
        .icon = XIAOTAI_ICON_BACK,
        .intent = COMP_INTENT_NAV_HOME,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
    };

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_LIST,
        .id = "menu",
        .title = "功能菜单",
        .status = snap->online ? "已在线" : "离线",
        .items = items,
        .item_count = count,
        .actions = actions,
        .action_count = 1U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
}

#if XIAOTAI_FEATURE_AI_TALK
void companion_project_ai_talk(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_action_t actions[2];
    memset(actions, 0, sizeof actions);

    const char *status = "对话中";
    if (snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
        status = "连接中…";
    } else if (snap->ai.state == XIAOTAI_UI_SESSION_ENDING) {
        status = "正在切换…";
    } else if (snap->ai_phase == XIAOTAI_UI_AI_LISTENING) {
        status = "正在聆听";
    } else if (snap->ai_phase == XIAOTAI_UI_AI_THINKING) {
        status = "思考中…";
    } else if (snap->ai_phase == XIAOTAI_UI_AI_SPEAKING) {
        status = "正在回答";
    }

    const char *caption = snap->ai_text;
    if (snap->mic_muted) {
        caption = "麦克风已关闭，请在设置中开启";
    } else if (!caption[0]) {
        caption = (snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING)
                      ? "正在连接语音助手…"
                      : (snap->actions & (UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT))
                            ? "请说话，轻触可打断" : "请说话";
    }

    const char *emotion = snap->ai_emotion[0]
                              ? snap->ai_emotion
                              : ((snap->ai_phase == XIAOTAI_UI_AI_THINKING)
                                     ? XIAOTAI_EMOTION_THINKING
                                     : XIAOTAI_EMOTION_LISTENING);

    /* Manual local actions only; voice hangup and voice leave_room are forbidden. */
    size_t n_act = 0U;
    /* Keep the stop binding stable while interrupt availability changes mid-press. */
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "结束对话",
        .icon = XIAOTAI_ICON_STOP,
        .intent = COMP_INTENT_AI_STOP,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };
    if ((snap->actions & (UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT)) != 0U) {
        actions[n_act++] = (xiaotai_view_action_t){
            .intent = COMP_INTENT_AI_INTERRUPT,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
        };
    }

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_TALK,
        .id = "ai.talk",
        .title = "AI对话",
        .status = status,
        .text = caption,
        .emotion = emotion,
        .phase = map_talk_phase(snap->ai_phase),
        .speaker = map_speaker(snap->ai_speaker),
        .level = snap->ai_level > 3U ? 3U : snap->ai_level,
        .duration_ms = snap->ai_caption_duration_ms,
        .timer_mode = (snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE)
                          ? (uint8_t)XIAOTAI_TIMER_ELAPSED
                          : (uint8_t)XIAOTAI_TIMER_NONE,
        .timer_s = (int32_t)snap->ai.elapsed_s,
        .actions = actions,
        .action_count = n_act,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_AI_CHAT);
}
#endif
