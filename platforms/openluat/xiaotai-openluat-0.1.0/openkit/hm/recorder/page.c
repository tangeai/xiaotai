/* SPDX-License-Identifier: MIT */
#include "recorder.h"
#include "ui_internal.h"
#include "font/tirtc_font_digits_48.h"
#include <stdio.h>
#include <string.h>

/* All objects and the draw snapshot belong exclusively to the LVGL task. */
static lv_obj_t *dot, *state_text, *timer, *graph, *caption, *hint, *back;
static lv_obj_t *send, *discard, *yes, *no, *time_label;
static lv_obj_t *pause_button, *resume_button, *upload_button;
#define BAR_PITCH 6U
#define WAVE_INTERVAL_MS 240U
#define WAVE_MARK_SPACING 8U
#define BAR_X(i) (16 + (int)(i) * (int)BAR_PITCH)
#define BAR_Y 29
static uint8_t height[REC_VISIBLE_BARS];
static unsigned wave_phase;
static bool wave_started;
static uint32_t wave_seen, wave_at, wave_next;
static rec_view_t drawn;
static uint32_t last_tick;

static void visible(lv_obj_t *obj, bool on)
{
    if (on) lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static void label(lv_obj_t *obj, const char *text)
{
    if (strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}

static lv_obj_t *centered(int y, uint32_t color)
{
    lv_obj_t *obj = ui_label(ui_screen, "", 8, y, 304, color);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    return obj;
}

static bool uploading(rec_state_t s)
{
    return s == REC_CONNECT || s == REC_SENDING || s == REC_ACCEPTED;
}

/* A brighter dot moves with the time axis even on a silent input.
 * It changes colour only, never the measured amplitude. */
static bool wave_mark(unsigned column, unsigned phase)
{
    return (column + phase) % WAVE_MARK_SPACING == 0U;
}

static void draw(lv_event_t *event)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_area_t a;
    lv_obj_get_coords(graph, &a);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_COVER;
    if (uploading(drawn.state) || drawn.state == REC_SAVING) {
        d.radius = 3;
        lv_area_t track = {a.x1+16, a.y1+25, a.x1+271, a.y1+32};
        d.bg_color = lv_color_hex(0x405051);
        lv_draw_rect(ctx, &d, &track);
        if (drawn.percent) {
            d.bg_color = lv_color_hex(UI_ACCENT);
            track.x2 = track.x1 + 256U*drawn.percent/100U - 1U;
            lv_draw_rect(ctx, &d, &track);
        }
    } else {
        d.radius = 2;
        for (unsigned i=0; i<REC_VISIBLE_BARS; ++i) {
            int h = 1 + height[i];
            int x = a.x1 + BAR_X(i);
            lv_area_t bar = {x, a.y1+BAR_Y-h, x+3, a.y1+BAR_Y+h};
            if (height[i])
                d.bg_color = lv_color_hex(i+1U == REC_VISIBLE_BARS ? 0xDBFFF8 : UI_ACCENT);
            else
                d.bg_color = lv_color_hex(wave_mark(i, wave_phase) ? 0x87B6AF : 0x486565);
            lv_draw_rect(ctx, &d, &bar);
        }
    }
}

static void choose(lv_event_t *event)
{
    rec_choose((rec_action_t)(uintptr_t)lv_event_get_user_data(event));
}

static void duration(char *out, size_t size, unsigned seconds)
{
    if (seconds >= 3600U)
        snprintf(out, size, "%02u:%02u:%02u", seconds/3600U, seconds/60U%60U, seconds%60U);
    else snprintf(out, size, "%02u:%02u", seconds/60U, seconds%60U);
}

/* Newest sound stays at the right. Shift the history by exactly one
 * column per display tick, even after a slow Flash transaction. */
static void shift_wave(unsigned peak)
{
    unsigned first = REC_VISIBLE_BARS, last = 0, extent = 0;
    unsigned tail = (peak*24U+50U)/100U;
    unsigned before_phase = wave_phase;
    wave_phase = (wave_phase+1U) % WAVE_MARK_SPACING;
    for (unsigned i=0; i<REC_VISIBLE_BARS; ++i) {
        unsigned before = height[i];
        unsigned after = i+1U < REC_VISIBLE_BARS ? height[i+1U] : tail;
        if (after == before &&
            (after || wave_mark(i, before_phase) == wave_mark(i, wave_phase))) continue;
        height[i] = (uint8_t)after;
        if (first > i) first = i;
        last = i;
        if (extent < before) extent = before;
        if (extent < after) extent = after;
    }
    if (first == REC_VISIBLE_BARS) return;
    /* Cover both the old and new tips without redrawing the timer or keys. */
    lv_area_t a;
    lv_obj_get_coords(graph, &a);
    int y = a.y1 + BAR_Y, h = 1 + (int)extent;
    lv_area_t area = {a.x1+BAR_X(first), y-h, a.x1+BAR_X(last)+3, y+h};
    lv_obj_invalidate_area(graph, &area);
}

static void update_wave(const rec_view_t *v)
{
    uint32_t fresh = v->wave_tick - wave_seen;
    if (!fresh) return;
    /* Follow the capture clock. Skip missed ticks after a slow erase
     * instead of redrawing rapidly or delaying each subsequent bar. */
    if (wave_started &&
        ((int32_t)(v->elapsed_ms - wave_next) < 0 ||
         v->elapsed_ms - wave_at < WAVE_INTERVAL_MS * 2U / 3U)) return;

    if (fresh > REC_BARS) fresh = REC_BARS;
    unsigned peak = 0;
    for (unsigned i=REC_BARS-fresh; i<REC_BARS; ++i)
        if (v->wave[i] > peak) peak = v->wave[i];
    wave_seen = v->wave_tick;
    wave_at = v->elapsed_ms;
    if (!wave_started || wave_at - wave_next >= WAVE_INTERVAL_MS)
        wave_next = wave_at;
    wave_next += WAVE_INTERVAL_MS;

    /* Append silence at the baseline. Retire old peaks at the left edge. */
    shift_wave(peak);
    wave_started = true;
}

void rec_ui_update(uint32_t now)
{
    rec_view_t v;
    rec_view(&v);
    if (v.state == REC_IDLE) return;
    if (v.state == drawn.state) {
        if (v.state == REC_CAPTURING) {
            update_wave(&v);
            if (v.seconds == drawn.seconds && v.kept_seconds == drawn.kept_seconds &&
                v.elapsed_ms/1000U == drawn.elapsed_ms/1000U &&
                v.rolled == drawn.rolled && v.lagging == drawn.lagging) return;
        } else if (now-last_tick < 32U) return;
    }
    last_tick = now;
    char text[64], time[20];
    const char *state = "准备中", *note = "正在准备麦克风", *info = "";
    bool unsaved = v.state == REC_SAVE_FAILED;
    bool damaged = v.state == REC_DAMAGED;
    bool waiting = v.state == REC_PENDING || v.state == REC_FAILED || unsaved || damaged;
    bool recording = v.state == REC_CAPTURING;
    bool active = recording || v.state == REC_PAUSED;
    unsigned audio = v.rolled ? v.kept_seconds : v.seconds;
    /* Use the same playable duration on capture, save and upload. */
    duration(time, sizeof(time), audio);
    if (active) {
        state = recording ? "录音中" : "已暂停";
        char elapsed[20];
        duration(elapsed, sizeof(elapsed), v.elapsed_ms / 1000U);
        snprintf(text, sizeof(text), "用时 %s  ·  长按功能键结束并上传", elapsed);
        note = v.lagging && recording ? "写入较慢  ·  长按功能键结束并上传" : text;
    } else if (v.state == REC_SAVING) {
        state = "保存中";
        note = "正在保存本地录音";
        snprintf(text, sizeof(text), "%u%%", (unsigned)v.percent);
        info = text;
    } else if (v.state == REC_REMOVING) {
        state = "清理中";
        note = "正在丢弃本地录音";
    } else if (uploading(v.state)) {
        state = v.state == REC_ACCEPTED ? "已上传" :
                v.state == REC_CONNECT ? "连接中" : "上传中";
        snprintf(text, sizeof(text), "%u%%", (unsigned)v.percent);
        info = text;
        note = v.state == REC_ACCEPTED ? "服务器已接收，正在返回" :
               v.percent == 99U ? "等待服务器确认" : "请保持网络连接";
    } else if (waiting) {
        state = v.state == REC_PENDING ? "待上传" : "已停止";
        info = v.detail ? v.detail : "";
        note = unsaved ? "返回会丢失未保存的部分" : damaged ? "返回保留，丢弃后可重录" :
               v.retry ? "上传至当前账号，返回保留" : "";
        if (v.confirm) {
            state = "确认";
            info = "要丢弃这段录音吗？";
            note = "删除后无法恢复";
        }
    }
    if (drawn.state != v.state || v.confirm != drawn.confirm || v.retry != drawn.retry) {
        bool choices = waiting && v.retry && !v.confirm;
        visible(graph, !waiting);
        visible(pause_button, active);
        visible(resume_button, active);
        visible(upload_button, active);
        if (active) {
            ui_enabled(pause_button, recording);
            ui_enabled(resume_button, !recording);
        }
        lv_obj_set_y(timer, active ? 37 : 43);
        lv_obj_set_y(graph, active ? 91 : 106);
        visible(caption, !active);
        visible(time_label, active);
        visible(back, waiting && !v.confirm);
        visible(send, choices);
        label(lv_obj_get_child(send, 0), unsaved ? "重试保存" : "上传");
        visible(discard, choices || (damaged && !v.confirm));
        lv_obj_set_x(discard, damaged ? 52 : 108);
        visible(yes, waiting && v.confirm);
        visible(no, waiting && v.confirm);
        lv_obj_set_x(back, choices ? 200 : damaged ? 150 : 76);
        lv_obj_set_width(back, (choices || damaged) ? 110 : 168);
        lv_obj_set_width(lv_obj_get_child(back, 0), (choices || damaged) ? 106 : 164);
        lv_obj_set_y(caption, waiting ? 110 : 175);
        lv_obj_set_y(hint, waiting ? 141 : 206);
        lv_obj_set_style_bg_color(dot, lv_color_hex(recording ? 0xFF706C : UI_ACCENT), 0);
        lv_obj_set_style_text_color(state_text,
            lv_color_hex(recording ? 0xFF928D : UI_ACCENT), 0);
    }
    if (active) label(time_label, !recording && v.detail ? v.detail :
                                  v.rolled ? "保留" : "音频");
    label(timer, time);
    label(state_text, state);
    label(caption, info);
    label(hint, note);
    if (recording && drawn.state != v.state) update_wave(&v);
    if (!waiting && (drawn.state != v.state || drawn.percent != v.percent))
        lv_obj_invalidate(graph);
    drawn = v;
}

void rec_ui_render(void)
{
    memset(&drawn, 0, sizeof(drawn));
    memset(height, 0, sizeof(height));
    wave_seen = wave_at = wave_next = 0;
    wave_phase = 0;
    wave_started = false;
    (void)ui_label(ui_screen, "AI录音笔", 18, 14, 140, UI_TEXT);
    dot = ui_panel(ui_screen, 239, 18, 9, 9, false);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    state_text = ui_label(ui_screen, "", 257, 14, 60, UI_ACCENT);
    time_label = ui_label(ui_screen, "音频", 18, 53, 72, UI_MUTED);
    timer = centered(43, UI_TEXT);
    lv_obj_set_style_text_font(timer, &tirtc_font_digits_48, 0);
    graph = ui_panel(ui_screen, 16, 106, 288, 58, false);
    lv_obj_set_style_radius(graph, 12, 0);
    lv_obj_set_style_bg_color(graph, lv_color_hex(0x1C2B2C), 0);
    lv_obj_set_style_bg_opa(graph, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(graph, draw, LV_EVENT_DRAW_MAIN, NULL);
    caption = centered(175, UI_ACCENT);
    hint = centered(206, UI_MUTED);
    pause_button = ui_button(ui_screen, "暂停", 12, 156, 92, 42, choose, REC_PAUSE);
    resume_button = ui_button(ui_screen, "继续", 114, 156, 92, 42, choose, REC_RESUME);
    upload_button = ui_button(ui_screen, "上传", 216, 156, 92, 42, choose, REC_FINISH);
    lv_obj_set_style_bg_color(upload_button, lv_color_hex(0x21665D), 0);
    send = ui_button(ui_screen, "上传", 10, 180, 90, 46, choose, REC_SEND);
    lv_obj_set_style_bg_color(send, lv_color_hex(0x21665D), 0);
    discard = ui_button(ui_screen, "丢弃", 108, 180, 84, 46, choose, REC_DISCARD);
    lv_obj_set_style_text_color(lv_obj_get_child(discard, 0), lv_color_hex(0xFF928D), 0);
    back = ui_button(ui_screen, "返回首页", 200, 180, 110, 46, choose, REC_BACK);
    no = ui_button(ui_screen, "取消", 10, 180, 182, 46, choose, REC_DISCARD_NO);
    yes = ui_button(ui_screen, "确认丢弃", 200, 180, 110, 46, choose, REC_DISCARD_YES);
    lv_obj_set_style_bg_color(yes, lv_color_hex(UI_DANGER), 0);
    visible(pause_button, false);
    visible(resume_button, false);
    visible(upload_button, false);
    visible(back, false);
    visible(send, false);
    visible(discard, false);
    visible(yes, false);
    visible(no, false);
    rec_ui_update(lv_tick_get());
}
