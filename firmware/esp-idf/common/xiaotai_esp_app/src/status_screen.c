// SPDX-License-Identifier: MIT
#include "status_screen.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "xiaotai/desk_status.h"
#include "xiaotai/hal.h"
#include "xiaotai/net.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/status_panel.h"
#include "xiaotai/touch_ui.h"
#include "live_ai.h"
#include "live_check.h"
#include "xiaotai_product_config.h"

#define TOUCH_EVERY 3U /* polls: the touch is read every 30 ms */

static struct {
    const xiaotai_display_t *display;
    const xiaotai_input_t *key;
    xiaotai_status_panel_t panel;
    xiaotai_signal_t changed;
    xiaotai_mutex_t lock; /* guards stats */
    status_screen_stats_t stats;
    xiaotai_task_t task;
    bool touched;
    /* The touch UI of a resident device, once the checks are done. */
    xiaotai_ui_t ui;
    volatile bool ui_mode;
    volatile uint8_t page, contacts_from;
    volatile bool ui_dirty;
    uint32_t ui_draws, ui_max_ms, ui_actions, ui_misses;
    status_setup_t setup; /* guarded by lock */
    int64_t setup_since_us;
} s;

static void watcher(const xiaotai_desk_status_t *status, void *ctx)
{
    (void)status;
    (void)ctx;
    xiaotai_signal_give(&s.changed);
}

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    const xiaotai_rect_t rect = {area->x, area->y, area->width, area->height};
    return s.display->present(s.display->self, &rect, pixels);
}

static void count(uint32_t *field, uint32_t add)
{
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    *field += add;
    xiaotai_mutex_unlock(&s.lock);
}

xiaotai_err_t status_screen_key(void)
{
    /* On a resident device the main key starts or ends the AI conversation. */
    if (!live_resident()) return XIAOTAI_ERR_NOT_SUPPORTED;
    live_call_status_t call;
    live_call_status(&call);
    if (call.ringing) return live_call_request(LIVE_CALL_ANSWER, NULL);
    /* In an AI conversation the key says "done": the agent answers now. */
    if (live_ai_state(NULL, NULL) == LIVE_AI_TALKING && live_session_kind() == LIVE_KIND_AI)
        return live_ai_request(LIVE_AI_SUBMIT);
    return live_ai_request(LIVE_AI_TOGGLE);
}

static xiaotai_err_t act(uint16_t action);

xiaotai_err_t status_screen_touch(uint16_t x, uint16_t y, bool *hit)
{
    if (s.ui_mode) {
        const uint16_t action = xiaotai_ui_hit(&s.ui, x, y);
        *hit = action != XIAOTAI_UI_NONE;
        const xiaotai_err_t err = *hit ? act(action) : XIAOTAI_OK;
        (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
        if (*hit) ++s.ui_actions;
        else ++s.ui_misses;
        xiaotai_mutex_unlock(&s.lock);
        printf("touch ui: touch %u,%u -> action %u (0x%x)\n", (unsigned)x, (unsigned)y, (unsigned)action,
               (unsigned)err);
        xiaotai_signal_give(&s.changed);
        return err;
    }
    *hit = s.display && xiaotai_status_panel_button_hit(&s.panel, x, y);
    if (!*hit) return XIAOTAI_OK;
    live_call_status_t call;
    live_call_status(&call);
    /* The button answers a ring, otherwise starts or ends the session. */
    return call.ringing ? live_call_request(LIVE_CALL_ANSWER, NULL) : live_ai_request(LIVE_AI_TOGGLE);
}

static void poll_inputs(unsigned tick)
{
    if (s.key) {
        const uint32_t events = s.key->poll(s.key->self);
        count(&s.stats.key_polls, 1);
        if (events & XIAOTAI_INPUT_PRESSED) {
            count(&s.stats.key_presses, 1);
            if (xiaotai_desk_report_key(s.key->desc.role) != XIAOTAI_OK) count(&s.stats.report_errors, 1);
            const xiaotai_err_t err = status_screen_key();
            if (err != XIAOTAI_ERR_NOT_SUPPORTED) printf("status screen: key -> AI 0x%x\n", (unsigned)err);
        }
    }
    if (!s.display->read_touch || tick % TOUCH_EVERY) return;
    xiaotai_touch_point_t point = {0};
    size_t points = 0;
    const xiaotai_err_t err = s.display->read_touch(s.display->self, &point, 1, &points);
    count(&s.stats.touch_polls, 1);
    if (err != XIAOTAI_OK) {
        count(&s.stats.touch_errors, 1);
        return;
    }
    /* A touch is the moment a finger lands. */
    if (points && !s.touched) {
        count(&s.stats.touches, 1);
        if (xiaotai_desk_report_touch(point.x, point.y) != XIAOTAI_OK) count(&s.stats.report_errors, 1);
        bool hit = false;
        const xiaotai_err_t err = status_screen_touch(point.x, point.y, &hit);
        if (hit) printf("status screen: button -> AI 0x%x\n", (unsigned)err);
    }
    s.touched = points != 0;
}

static void redraw(void)
{
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    if (s.panel.drawn && status.revision == s.stats.drawn_revision && !strcmp(s.panel.button, s.panel.shown_button))
        return;
    /* A Wi-Fi redraw is one that changed what the screen already showed. */
    const bool was_drawn = s.panel.drawn;
    char wifi_before[XIAOTAI_DESK_STATUS_LINE_MAX];
    snprintf(wifi_before, sizeof wifi_before, "%s", s.panel.shown[1].text);
    const int64_t began = xiaotai_time_us();
    unsigned painted = 0;
    const xiaotai_err_t err = xiaotai_status_panel_draw(&s.panel, &status, &painted);
    const uint32_t ms = (uint32_t)((xiaotai_time_us() - began) / 1000);
    const bool network = err == XIAOTAI_OK && was_drawn && strcmp(wifi_before, s.panel.shown[1].text) != 0;
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    if (err == XIAOTAI_OK) {
        s.stats.drawn_revision = status.revision;
        ++s.stats.draws;
        s.stats.bands += painted;
        if (network) ++s.stats.network_redraws;
        if (ms > s.stats.max_draw_ms) s.stats.max_draw_ms = ms;
        if (ms > STATUS_SCREEN_SLOW_MS) ++s.stats.slow_draws;
    } else {
        ++s.stats.draw_errors;
    }
    xiaotai_mutex_unlock(&s.lock);
    if (err != XIAOTAI_OK) {
        printf("status screen: draw 0x%x\n", (unsigned)err);
    } else {
        /* The Wi-Fi line carries the address generation only, never an address. */
        printf("status screen: update %" PRIu32 ", %u band(s) in %" PRIu32 " ms; %s\n", status.revision, painted, ms,
               s.panel.shown[1].text);
    }
}

/* ---- the touch UI (xiaotai/touch_ui.h) of a resident device ---- */

enum { ACT_START = XIAOTAI_UI_USER, ACT_DONE, ACT_STOP, ACT_CALL0, ACT_CALL1, ACT_CALL2, ACT_MORE, ACT_VIDEO,
       ACT_HANGUP, ACT_ROOM, ACT_TALK, ACT_LEAVE, ACT_SETUP_END, ACT_VOL_DOWN, ACT_VOL_UP, ACT_MUTE, ACT_VIEW };
#define VOLUME_STEP 10U
#define CONTACTS_SHOWN 3U

static bool video_mode;

/* A contact's name as it is (UTF-8, cut at a whole character), "设备 n" when
 * it has none. */
static void label_of(const char *name, unsigned n, char *out, size_t size)
{
    if (!name[0]) {
        snprintf(out, size, "设备 %u", n + 1U);
        return;
    }
    size_t kept = 0;
    while (name[kept]) {
        const unsigned char c = (unsigned char)name[kept];
        const size_t step = c < 0x80u ? 1U : (c & 0xe0u) == 0xc0u ? 2U : (c & 0xf0u) == 0xe0u ? 3U : 4U;
        if (kept + step > size - 1U) break;
        kept += step;
    }
    memcpy(out, name, kept);
    out[kept] = 0;
}

/* The AI's emotion word in Chinese; an unknown one as it came. */
static const char *emotion_word(const char *emotion)
{
    static const char *const words[][2] = {
        {"happy", "开心"}, {"gentle", "温和"}, {"sad", "难过"},     {"angry", "生气"},  {"surprised", "惊讶"},
        {"calm", "平静"},  {"neutral", "平静"}, {"thinking", "思考"}, {"shy", "害羞"},   {"excited", "兴奋"},
        {"worried", "担心"}, {"sleepy", "困了"}, {"cool", "酷"},      {"loving", "喜爱"}, {"confused", "疑惑"},
    };
    for (size_t i = 0; i < sizeof words / sizeof words[0]; ++i)
        if (!strcmp(emotion, words[i][0])) return words[i][1];
    return emotion;
}

/* Text broken over lines first .. first + count - 1, whole characters. */
static void wrap(xiaotai_ui_view_t *v, unsigned first, unsigned count, uint8_t ink, const char *text)
{
    const unsigned width = s.ui.config.width - 8U * s.ui.scale;
    for (unsigned i = 0; i < count && first + i < XIAOTAI_UI_LINES && *text; ++i) {
        size_t n = xiaotai_ui_text_fit(&s.ui, text, width);
        if (!n) break;
        if (n > sizeof v->lines[0].text - 1U) n = sizeof v->lines[0].text - 1U;
        memcpy(v->lines[first + i].text, text, n);
        v->lines[first + i].text[n] = 0;
        v->lines[first + i].ink = ink;
        text += n;
    }
}

static void button(xiaotai_ui_view_t *v, unsigned i, const char *label, uint16_t action, bool primary, bool disabled)
{
    snprintf(v->buttons[i].label, sizeof v->buttons[i].label, "%s", label);
    v->buttons[i].action = action;
    v->buttons[i].primary = primary;
    v->buttons[i].disabled = disabled;
}

static void line(xiaotai_ui_view_t *v, unsigned i, uint8_t ink, const char *text)
{
    snprintf(v->lines[i].text, sizeof v->lines[i].text, "%s", text);
    v->lines[i].ink = ink;
}

xiaotai_err_t status_screen_setup(const status_setup_t *setup)
{
    if (!s.ui_mode) return XIAOTAI_ERR_INVALID_STATE;
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    if (setup->page != s.setup.page || setup->bind != s.setup.bind) s.setup_since_us = xiaotai_time_us();
    s.setup = *setup;
    xiaotai_mutex_unlock(&s.lock);
    xiaotai_signal_give(&s.changed);
    return XIAOTAI_OK;
}

status_setup_page_t status_screen_setup_page(void)
{
    if (!s.ui_mode) return STATUS_SETUP_OFF;
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    const status_setup_page_t page = (status_setup_page_t)s.setup.page;
    xiaotai_mutex_unlock(&s.lock);
    return page;
}

/* The page of setup to show: the one set, else Wi-Fi while the portal is open. */
static bool setup_now(status_setup_t *setup, xiaotai_net_provision_status_t *portal, uint32_t *waited_s)
{
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    *setup = s.setup;
    *waited_s = (uint32_t)((xiaotai_time_us() - s.setup_since_us) / 1000000);
    xiaotai_mutex_unlock(&s.lock);
    xiaotai_net_provision_status(portal);
    if (setup->page == STATUS_SETUP_OFF && portal->ap_ssid[0] && portal->state != XIAOTAI_NET_PROVISION_CLOSED &&
        portal->state != XIAOTAI_NET_PROVISION_CLOSING) {
        setup->page = STATUS_SETUP_WIFI;
        snprintf(setup->ap_ssid, sizeof setup->ap_ssid, "%s", portal->ap_ssid);
        snprintf(setup->url, sizeof setup->url, "%s", portal->url);
    }
    return setup->page != STATUS_SETUP_OFF;
}

static void setup_view(xiaotai_ui_view_t *v, const status_setup_t *setup,
                       const xiaotai_net_provision_status_t *portal, uint32_t waited_s)
{
    char text[XIAOTAI_UI_TEXT_MAX];
    snprintf(v->title, sizeof v->title, "小钛 3.0  初次设置");
    snprintf(v->tabs[0], sizeof v->tabs[0], "1 连网");
    snprintf(v->tabs[1], sizeof v->tabs[1], "2 绑定");
    snprintf(v->tabs[2], sizeof v->tabs[2], "3 完成");
    if (setup->page == STATUS_SETUP_WIFI) {
        v->tab = 0;
        line(v, 0, XIAOTAI_UI_INK_GOOD, "第 1 步：连接 Wi-Fi");
        line(v, 1, XIAOTAI_UI_INK_PLAIN, "用手机连接这个热点：");
        line(v, 2, XIAOTAI_UI_INK_PLAIN, setup->ap_ssid);
        v->lines[2].big = true;
        const char *host = strstr(setup->url, "://");
        snprintf(text, sizeof text, "再用浏览器打开 %s", host ? host + 3 : setup->url);
        line(v, 4, XIAOTAI_UI_INK_PLAIN, text);
        const char *hint = setup->drill ? "演练画面：热点未开，设置不变"
                           : portal->state == XIAOTAI_NET_PROVISION_VERIFYING ? "正在验证 Wi-Fi，请稍候"
                           : portal->state == XIAOTAI_NET_PROVISION_REJECTED  ? "连不上：请核对名称和密码再提交"
                           : portal->state == XIAOTAI_NET_PROVISION_STORING   ? "正在保存 Wi-Fi"
                           : portal->state == XIAOTAI_NET_PROVISION_STORE_FAILED ? "保存失败，正在重试"
                           : portal->state == XIAOTAI_NET_PROVISION_DONE         ? "已保存，马上重启连网"
                                                                                 : "填好 Wi-Fi 名称和密码后提交";
        line(v, 5, portal->state == XIAOTAI_NET_PROVISION_REJECTED ? XIAOTAI_UI_INK_BAD : XIAOTAI_UI_INK_QUIET, hint);
    } else {
        v->tab = setup->bind == STATUS_BIND_DONE ? 2U : 1U;
        line(v, 0, XIAOTAI_UI_INK_GOOD, "第 2 步：绑定到你的账号");
        line(v, 1, XIAOTAI_UI_INK_PLAIN, "在小钛小程序里输入绑定码：");
        line(v, 2, XIAOTAI_UI_INK_PLAIN, setup->code[0] ? setup->code : "------");
        v->lines[2].big = true;
        if (setup->bind == STATUS_BIND_DONE) line(v, 4, XIAOTAI_UI_INK_GOOD, "绑定成功，正在上线");
        else if (setup->bind == STATUS_BIND_FAILED) line(v, 4, XIAOTAI_UI_INK_BAD, "没拿到绑定码，稍后自动重试");
        else {
            snprintf(text, sizeof text, "等待在手机上确认… 已等 %" PRIu32 " 秒", waited_s);
            line(v, 4, XIAOTAI_UI_INK_PLAIN, text);
        }
        line(v, 5, XIAOTAI_UI_INK_QUIET, setup->drill ? "演练画面：未连服务，不保存" : "请保持设备通电和联网");
    }
    if (setup->drill) button(v, 0, "结束演练", ACT_SETUP_END, false, false);
}

static void build_view(xiaotai_ui_view_t *v)
{
    memset(v, 0, sizeof *v);
    {
        status_setup_t setup;
        xiaotai_net_provision_status_t portal;
        uint32_t waited_s = 0;
        if (setup_now(&setup, &portal, &waited_s)) {
            setup_view(v, &setup, &portal, waited_s);
            return;
        }
    }
    live_status_t live;
    live_status(&live);
    live_session_info_t now;
    live_session_info(&now);
    live_call_status_t call;
    live_call_status(&call);
    const bool busy = now.state != LIVE_AI_IDLE && now.state != LIVE_AI_OFF;
    snprintf(v->title, sizeof v->title, "小钛 3.0  %s", now.no_memory ? "内存不足" : live.online ? "在线" : "离线");
    snprintf(v->tabs[0], sizeof v->tabs[0], "AI 对话");
    snprintf(v->tabs[1], sizeof v->tabs[1], "联系人");
    snprintf(v->tabs[2], sizeof v->tabs[2], "对讲");
    snprintf(v->tabs[3], sizeof v->tabs[3], "设置");
    v->tab = s.page;
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    char text[XIAOTAI_UI_TEXT_MAX];
    if (s.page == 0) {
        const bool ai = busy && now.kind == LIVE_KIND_AI;
        const char *state = ai ? (now.state == LIVE_AI_TALKING ? "对话中" : "连接中") : "待命";
        if (status.ai_emotion[0] && ai)
            snprintf(text, sizeof text, "AI：%s  情绪：%s", state, emotion_word(status.ai_emotion));
        else snprintf(text, sizeof text, "AI：%s", state);
        line(v, 0, ai ? XIAOTAI_UI_INK_GOOD : XIAOTAI_UI_INK_QUIET, text);
        /* The last sentence, over three lines. */
        if (status.ai_text[0]) wrap(v, 1, 3, XIAOTAI_UI_INK_PLAIN, status.ai_text);
        else line(v, 1, XIAOTAI_UI_INK_QUIET, "AI 的回答显示在这里");
        if (ai && now.state == LIVE_AI_TALKING) {
            snprintf(text, sizeof text, "已对话 %u:%02u", (unsigned)(now.talking_s / 60U), (unsigned)(now.talking_s % 60U));
            line(v, 4, XIAOTAI_UI_INK_QUIET, text);
            line(v, 5, XIAOTAI_UI_INK_QUIET, "说完后点「说完」，AI 马上回答");
        }
        if (!busy) button(v, 0, "开始对话", ACT_START, true, false);
        else if (ai) {
            button(v, 0, "说完", ACT_DONE, true, now.state != LIVE_AI_TALKING);
            button(v, 1, "结束", ACT_STOP, false, false);
        } else button(v, 0, "忙", ACT_START, false, true);
    } else if (s.page == 1) {
        const bool in_call = busy && (now.kind == LIVE_KIND_CALL_IN || now.kind == LIVE_KIND_CALL_OUT);
        if (in_call) {
            char name[64] = "", who[64];
            (void)live_contact_name(now.peer, name, sizeof name);
            label_of(name, 0, who, sizeof who);
            snprintf(text, sizeof text, "%s：%s", now.kind == LIVE_KIND_CALL_IN ? "来电" : "去电", who);
            line(v, 0, XIAOTAI_UI_INK_GOOD, text);
            snprintf(text, sizeof text, "%s  %u:%02u", now.state == LIVE_AI_TALKING ? "通话中" : "呼叫中",
                     (unsigned)(now.talking_s / 60U), (unsigned)(now.talking_s % 60U));
            line(v, 1, XIAOTAI_UI_INK_PLAIN, text);
            line(v, 2, XIAOTAI_UI_INK_QUIET, now.video ? "视频通话：摄像头 H.264 上行" : "语音通话");
            button(v, 0, "挂断", ACT_HANGUP, true, false);
            button(v, 1, now.video ? "视频开" : "视频关", ACT_VIDEO, false, true);
        } else {
            snprintf(text, sizeof text, "设备联系人（%s）", video_mode ? "视频呼叫" : "语音呼叫");
            line(v, 0, XIAOTAI_UI_INK_QUIET, text);
            unsigned shown = 0;
            for (unsigned k = 0; k < CONTACTS_SHOWN; ++k) {
                char name[64], id[2], who[64];
                bool online = false;
                if (!live_device_contact(s.contacts_from + k, name, sizeof name, id, sizeof id, &online)) break;
                label_of(name, s.contacts_from + k, who, sizeof who);
                snprintf(text, sizeof text, "%u  %s  %s", k + 1U, who, online ? "在线" : "");
                line(v, 1U + k, online ? XIAOTAI_UI_INK_GOOD : XIAOTAI_UI_INK_PLAIN, text);
                char label[XIAOTAI_UI_LABEL_MAX];
                snprintf(label, sizeof label, "呼叫 %u", k + 1U);
                button(v, k, label, (uint16_t)(ACT_CALL0 + k), false, busy);
                ++shown;
            }
            if (!shown) line(v, 1, XIAOTAI_UI_INK_QUIET, "没有设备联系人");
            line(v, 5, XIAOTAI_UI_INK_QUIET, "这里只列设备，不列微信联系人");
            button(v, 3, "更多/模式", ACT_MORE, false, false);
        }
    } else if (s.page == 3) {
        /* Settings: the speaker, the live view, what the device is. */
        unsigned volume = 0;
        bool muted = false;
        live_volume_get(&volume, &muted);
        snprintf(text, sizeof text, "音量 %u%%%s", volume, muted ? "（已静音）" : "");
        line(v, 0, muted ? XIAOTAI_UI_INK_QUIET : XIAOTAI_UI_INK_PLAIN, text);
        const bool viewing = busy && now.kind == LIVE_KIND_VIEW;
        if (!viewing) snprintf(text, sizeof text, "实时查看：未开放");
        else if (now.state == LIVE_AI_TALKING)
            snprintf(text, sizeof text, "实时查看：正在被查看 %u:%02u", (unsigned)(now.talking_s / 60U),
                     (unsigned)(now.talking_s % 60U));
        else snprintf(text, sizeof text, "实时查看：已开放，等待查看");
        line(v, 1, viewing ? XIAOTAI_UI_INK_GOOD : XIAOTAI_UI_INK_QUIET, text);
        snprintf(text, sizeof text, "版本 %s", XIAOTAI_FIRMWARE_VERSION);
        line(v, 2, XIAOTAI_UI_INK_PLAIN, text);
        snprintf(text, sizeof text, "内存 内部 %u KB  外部 %u MB",
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024U),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / (1024U * 1024U)));
        line(v, 3, XIAOTAI_UI_INK_PLAIN, text);
        line(v, 4, live.online ? XIAOTAI_UI_INK_GOOD : XIAOTAI_UI_INK_BAD, live.online ? "网络 在线" : "网络 离线");
        button(v, 0, "音量-", ACT_VOL_DOWN, false, muted || volume == 0U);
        button(v, 1, "音量+", ACT_VOL_UP, false, muted || volume >= 100U);
        button(v, 2, muted ? "取消静音" : "静音", ACT_MUTE, muted, false);
        button(v, 3, viewing ? "关闭查看" : "开放查看", ACT_VIEW, viewing, busy && !viewing);
    } else {
        const bool in_room = busy && now.kind == LIVE_KIND_ROOM;
        if (in_room) {
            snprintf(text, sizeof text, "对讲房间 %s", call.room_code[0] ? call.room_code : "");
            line(v, 0, XIAOTAI_UI_INK_GOOD, text);
            line(v, 1, now.ptt ? XIAOTAI_UI_INK_GOOD : XIAOTAI_UI_INK_PLAIN, now.ptt ? "正在说话" : "收听中");
            if (call.room_password[0]) {
                snprintf(text, sizeof text, "房间口令 %s", call.room_password);
                line(v, 2, XIAOTAI_UI_INK_QUIET, text);
            }
            button(v, 0, now.ptt ? "停止说话" : "说话", ACT_TALK, true, now.state != LIVE_AI_TALKING);
            button(v, 1, "离开", ACT_LEAVE, false, false);
        } else {
            line(v, 0, XIAOTAI_UI_INK_QUIET, "未在对讲房间");
            button(v, 0, "加入房间", ACT_ROOM, true, busy);
        }
    }
    if (call.ringing) {
        v->overlay = true;
        snprintf(v->overlay_text, sizeof v->overlay_text, "设备来电");
        snprintf(v->overlay_yes, sizeof v->overlay_yes, "接听");
        snprintf(v->overlay_no, sizeof v->overlay_no, "拒接");
    }
}

/* Answers the ringing call: a session that runs (the AI, a room) ends first. */
static xiaotai_err_t answer(void)
{
    if (live_ai_state(NULL, NULL) != LIVE_AI_IDLE) {
        (void)live_ai_request(LIVE_AI_STOP);
        for (unsigned i = 0; i < 400U && live_ai_state(NULL, NULL) != LIVE_AI_IDLE; ++i) xiaotai_delay_ms(20);
    }
    s.page = 1;
    return live_call_request(LIVE_CALL_ANSWER, NULL);
}

static xiaotai_err_t act(uint16_t action)
{
    if (action == ACT_SETUP_END) {
        const status_setup_t off = {.page = STATUS_SETUP_OFF};
        return status_screen_setup(&off);
    }
    /* The setup pages' tabs only show the steps. */
    if (status_screen_setup_page() != STATUS_SETUP_OFF) return XIAOTAI_OK;
    if (action >= XIAOTAI_UI_TAB0 && action < XIAOTAI_UI_TAB0 + XIAOTAI_UI_TABS) {
        s.page = (uint8_t)(action - XIAOTAI_UI_TAB0);
        return XIAOTAI_OK;
    }
    switch (action) {
    case XIAOTAI_UI_OVERLAY_YES: return answer();
    case XIAOTAI_UI_OVERLAY_NO:
        /* Declined: the page stays as it was. */
        return live_ai_state(NULL, NULL) == LIVE_AI_IDLE ? live_call_request(LIVE_CALL_REJECT, NULL)
                                                         : live_call_reject_now();
    case ACT_START: return live_ai_request(LIVE_AI_START);
    case ACT_DONE: return live_ai_request(LIVE_AI_SUBMIT);
    case ACT_STOP:
    case ACT_HANGUP:
    case ACT_LEAVE: return live_ai_request(LIVE_AI_STOP);
    case ACT_ROOM: return live_room_request(LIVE_ROOM_START);
    case ACT_VOL_DOWN:
    case ACT_VOL_UP:
    case ACT_MUTE: {
        unsigned volume = 0;
        bool muted = false;
        live_volume_get(&volume, &muted);
        if (action == ACT_MUTE) muted = !muted;
        else if (action == ACT_VOL_UP) volume = volume + VOLUME_STEP > 100U ? 100U : volume + VOLUME_STEP;
        else volume = volume > VOLUME_STEP ? volume - VOLUME_STEP : 0U;
        live_volume_set(volume, muted);
        return XIAOTAI_OK;
    }
    case ACT_VIEW: {
        live_session_info_t now;
        live_session_info(&now);
        const bool viewing = now.state != LIVE_AI_IDLE && now.state != LIVE_AI_OFF && now.kind == LIVE_KIND_VIEW;
        return live_view_request(!viewing);
    }
    case ACT_TALK: {
        live_session_info_t now;
        live_session_info(&now);
        return live_room_request(now.ptt ? LIVE_ROOM_LISTEN : LIVE_ROOM_TALK);
    }
    case ACT_MORE: {
        /* Next contacts; past the end, back to the first and the other mode. */
        char id[2];
        const unsigned next = s.contacts_from + CONTACTS_SHOWN;
        if (live_device_contact(next, NULL, 0, id, sizeof id, NULL)) s.contacts_from = (uint8_t)next;
        else {
            s.contacts_from = 0;
            video_mode = !video_mode;
        }
        return XIAOTAI_OK;
    }
    default:
        if (action >= ACT_CALL0 && action <= ACT_CALL2) {
            char name[64], id[65];
            if (!live_device_contact(s.contacts_from + (unsigned)(action - ACT_CALL0), name, sizeof name, id,
                                     sizeof id, NULL) ||
                !live_contact_is_device(id))
                return XIAOTAI_ERR_NOT_FOUND;
            return live_call_request(video_mode ? LIVE_CALL_VIDEO : LIVE_CALL_DIAL, id);
        }
        return XIAOTAI_ERR_NOT_FOUND;
    }
}

static void ui_redraw(void)
{
    xiaotai_ui_view_t view;
    build_view(&view);
    const int64_t began = xiaotai_time_us();
    bool painted = false;
    const xiaotai_err_t err = xiaotai_ui_draw(&s.ui, &view, &painted);
    if (!painted && err == XIAOTAI_OK) return;
    const uint32_t ms = (uint32_t)((xiaotai_time_us() - began) / 1000);
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    if (err == XIAOTAI_OK) {
        ++s.ui_draws;
        if (ms > s.ui_max_ms) s.ui_max_ms = ms;
    } else {
        ++s.stats.draw_errors;
    }
    xiaotai_mutex_unlock(&s.lock);
    printf("touch ui: page %u%s drawn in %" PRIu32 " ms (0x%x)\n", (unsigned)view.tab, view.overlay ? " + call" : "",
           ms, (unsigned)err);
}

xiaotai_err_t status_screen_ui_start(void)
{
    if (!s.display || s.ui_mode) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = xiaotai_ui_init(&s.ui, &s.panel.config);
    if (err == XIAOTAI_OK) {
        s.ui_mode = true;
        xiaotai_signal_give(&s.changed);
    }
    printf("touch ui: start 0x%x (%ux%u)\n", (unsigned)err, (unsigned)s.panel.config.width,
           (unsigned)s.panel.config.height);
    return err;
}

void status_screen_ui_text(uint32_t *cjk, uint32_t *missing, uint32_t *cjk_shown, uint32_t *missing_shown,
                           bool *glyphs)
{
    *cjk = s.ui.cjk_drawn;
    *missing = s.ui.missing_drawn;
    *cjk_shown = s.ui.cjk_shown;
    *missing_shown = s.ui.missing_shown;
    *glyphs = xiaotai_ui_has_cjk();
}

bool status_screen_ui_shot_row(uint16_t y, char *out, size_t size)
{
    static xiaotai_ui_t copy;
    static uint16_t row[1024];
    if (!s.ui_mode || !s.ui.drawn || s.ui.config.width > sizeof row / sizeof row[0] || size <= s.ui.config.width)
        return false;
    copy = s.ui; /* what the screen shows, read on the console's task */
    if (!xiaotai_ui_frame_row(&copy, y, row)) return false;
    for (uint16_t x = 0; x < copy.config.width; ++x) {
        const unsigned r = (row[x] >> 11) * 255U / 31U, g = ((row[x] >> 5) & 63U) * 255U / 63U,
                       b = (row[x] & 31U) * 255U / 31U;
        out[x] = (299U * r + 587U * g + 114U * b) / 1000U > 120U ? '#' : '.';
    }
    out[copy.config.width] = 0;
    return true;
}

void status_screen_ui_stats(uint32_t *draws, uint32_t *max_ms, uint32_t *actions, uint32_t *misses)
{
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    *draws = s.ui_draws;
    *max_ms = s.ui_max_ms;
    *actions = s.ui_actions;
    *misses = s.ui_misses;
    xiaotai_mutex_unlock(&s.lock);
}

static void screen_task(void *arg)
{
    (void)arg;
    for (unsigned tick = 0;; ++tick) {
        /* Wakes early on a change; otherwise once per key poll. */
        (void)xiaotai_signal_take(&s.changed, XIAOTAI_INPUT_POLL_MS);
        poll_inputs(tick);
        if (s.ui_mode) {
            ui_redraw();
            continue;
        }
        /* The title's button follows the AI conversation of a resident device. */
        const live_ai_state_t ai = live_ai_state(NULL, NULL);
        live_call_status_t call;
        live_call_status(&call);
        xiaotai_status_panel_set_button(&s.panel, ai == LIVE_AI_OFF    ? ""
                                                  : call.ringing       ? "ANSWER"
                                                  : ai == LIVE_AI_IDLE ? "AI TALK"
                                                                       : "HANG UP");
        redraw();
    }
}

xiaotai_err_t status_screen_prepare(void)
{
    xiaotai_err_t err = xiaotai_signal_init(&s.changed);
    if (err == XIAOTAI_OK) err = xiaotai_mutex_init(&s.lock);
    if (err == XIAOTAI_OK) xiaotai_desk_status_watch(watcher, NULL);
    return err;
}

xiaotai_err_t status_screen_start(void)
{
    s.display = xiaotai_hal_display(0);
    s.key = xiaotai_hal_input(0);
    if (!s.display || !s.display->present) return XIAOTAI_ERR_NOT_FOUND;
    const xiaotai_display_desc_t *desc = &s.display->desc;
    /* One text band (24 rows at this size) per present: a band redraw is one
     * transfer, and the strip costs 24 rows of DMA memory instead of the
     * display's whole transfer size. */
    uint16_t rows = (uint16_t)(desc->transfer_pixels / desc->width);
    if (rows > STATUS_SCREEN_STRIP_ROWS) rows = STATUS_SCREEN_STRIP_ROWS;
    uint16_t *strip = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, desc->buffer_align ? desc->buffer_align : 4,
                                          (size_t)rows * desc->width * sizeof(uint16_t));
    if (!strip) return XIAOTAI_ERR_NO_MEM;
    const xiaotai_status_panel_config_t config = {
        .width = desc->width, .height = desc->height, .strip = strip, .strip_rows = rows,
        .swap_bytes = (desc->flags & XIAOTAI_DISPLAY_SWAP_BYTES) != 0, .present = present};
    xiaotai_err_t err = xiaotai_status_panel_init(&s.panel, &config);
    if (err == XIAOTAI_OK) {
        const xiaotai_task_config_t task = {.name = "status_screen", .entry = screen_task, .stack_bytes = 4096,
                                            .stack = XIAOTAI_MEM_INTERNAL, .priority = 3, .core = XIAOTAI_CORE_ANY};
        err = xiaotai_task_create(&task, &s.task);
    }
    if (err != XIAOTAI_OK) xiaotai_mem_free(strip);
    else xiaotai_signal_give(&s.changed);
    return err;
}

void status_screen_stats(status_screen_stats_t *out)
{
    (void)xiaotai_mutex_lock(&s.lock, XIAOTAI_WAIT_FOREVER);
    *out = s.stats;
    xiaotai_mutex_unlock(&s.lock);
}
