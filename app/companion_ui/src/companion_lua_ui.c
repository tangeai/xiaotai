// SPDX-License-Identifier: MIT
/* [ui]-task Lua UI callbacks, C fallback face, and LVGL custom template.
 *
 * Compiled and linked ONLY when XIAOTAI_ENABLE_LUA_UI is enabled.
 * Strictly Layer-1; zero Flash/NVS access on the [ui] PSRAM stack. */
#include "companion_lua_internal.h"
#include "companion_ui_internal.h"

#include <limits.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_switch.h"
#include "xiaotai/ui_theme.h"

#define LUA_HOST_TEMPLATE_NAME "companion.lua"
#define LUA_TICK_MS 20U

#if !defined(XIAOTAI_UI_THEME_LCD320) || XIAOTAI_UI_THEME_LCD320 || \
    !defined(XIAOTAI_UI_THEME_LCD480) || XIAOTAI_UI_THEME_LCD480 || \
    !defined(XIAOTAI_UI_THEME_COMPACT) || XIAOTAI_UI_THEME_COMPACT
#define COMPANION_LUA_HAS_LCD_FONTS 1
LV_FONT_DECLARE(ui_font_cn_18);
LV_FONT_DECLARE(lcd_font_cn_26);
LV_FONT_DECLARE(lcd_font_num_48);
#else
#define COMPANION_LUA_HAS_LCD_FONTS 0
#endif

/* Fallback LVGL face labels ([ui]-only). */
static lv_obj_t *s_fb_title;
static lv_obj_t *s_fb_detail;

void companion_lua_ui_reset_labels(void)
{
    s_fb_title = NULL;
    s_fb_detail = NULL;
}

/* ------------------------------------------- lua_ui_host_t callbacks [ui] */

static const lv_font_t *lua_host_font(void *ctx, lua_ui_font_t kind, int px)
{
    (void)ctx;
    const bool numeric = (kind == LUA_UI_FONT_NUM || kind == LUA_UI_FONT_NUM_BOLD);
    if (numeric) {
        if (px >= 40) {
#if defined(LV_FONT_MONTSERRAT_48) && LV_FONT_MONTSERRAT_48
            return &lv_font_montserrat_48;
#elif COMPANION_LUA_HAS_LCD_FONTS
            return &lcd_font_num_48;
#endif
        }
        if (px >= 24) {
#if defined(LV_FONT_MONTSERRAT_28) && LV_FONT_MONTSERRAT_28
            return &lv_font_montserrat_28;
#elif COMPANION_LUA_HAS_LCD_FONTS
            return &lcd_font_cn_26;
#endif
        }
#if defined(LV_FONT_MONTSERRAT_20) && LV_FONT_MONTSERRAT_20
        return &lv_font_montserrat_20;
#elif COMPANION_LUA_HAS_LCD_FONTS
        return &ui_font_cn_18;
#else
        return LV_FONT_DEFAULT;
#endif
    }
#if COMPANION_LUA_HAS_LCD_FONTS
    if (px >= 24) return &lcd_font_cn_26;
    return &ui_font_cn_18;
#else
    if (px >= 40) {
#if defined(LV_FONT_MONTSERRAT_48) && LV_FONT_MONTSERRAT_48
        return &lv_font_montserrat_48;
#endif
    }
    if (px >= 24) {
#if defined(LV_FONT_MONTSERRAT_28) && LV_FONT_MONTSERRAT_28
        return &lv_font_montserrat_28;
#endif
    }
#if defined(LV_FONT_MONTSERRAT_20) && LV_FONT_MONTSERRAT_20
    return &lv_font_montserrat_20;
#else
    return LV_FONT_DEFAULT;
#endif
#endif
}

static uint64_t lua_host_now_us(void *ctx)
{
    (void)ctx;
    const int64_t t = xiaotai_time_us();
    return t > 0 ? (uint64_t)t : 0U;
}

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= (m <= 2U);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153U * (m + (m > 2U ? (unsigned)-3 : 9U)) + 2U) / 5U + d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static bool lua_host_clock(void *ctx, int64_t *local_s)
{
    (void)ctx;
    if (!local_s) return false;
    const time_t now = time(NULL);
    if (now < (time_t)INT64_C(1704067200)) return false;
    struct tm lt;
    memset(&lt, 0, sizeof lt);
#if defined(_WIN32)
    if (localtime_s(&lt, &now) != 0) return false;
#else
    if (!localtime_r(&now, &lt)) return false;
#endif
    const int64_t days = days_from_civil((int64_t)lt.tm_year + 1900,
                                         (unsigned)(lt.tm_mon + 1),
                                         (unsigned)lt.tm_mday);
    const int64_t sec = (int64_t)lt.tm_hour * 3600 + (int64_t)lt.tm_min * 60 + (int64_t)lt.tm_sec;
    *local_s = days * 86400 + sec;
    return true;
}

static bool lua_host_load(void *ctx, const char *key, int32_t *value)
{
    (void)ctx;
    return companion_lua_saves_load(key, value);
}

static void lua_host_save(void *ctx, const char *key, int32_t value)
{
    (void)ctx;
    (void)companion_lua_saves_put(key, value);
}

static void lua_host_log(void *ctx, const char *text)
{
    companion_lua_host_t *h = ctx;
    if (!text) return;
    XIAOTAI_LOGI("lua_ui", "%s", text);
    if (h && companion_lua_host_lock()) {
        companion_copy(h->last_log, sizeof h->last_log, text);
        companion_lua_host_unlock();
    }
}

static void lua_host_defer_refresh(void *ctx, lv_obj_t *holder, bool defer)
{
    companion_lua_host_t *h = ctx;
    if (h && h->ui_host && holder) {
        (void)xiaotai_ui_host_defer_refresh(h->ui_host, holder, defer);
    }
}

static lua_ui_host_t build_lua_host(companion_lua_host_t *h)
{
    const xiaotai_ui_surface_t *surf = h->ui_host ? xiaotai_ui_host_display(h->ui_host) : NULL;
    const bool touch = surf && ((surf->flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) != 0U);
    const companion_ui_state_t *st = companion_ui_state();
    uint32_t keys = st ? st->cfg.declared_keys : 0U;
    if (!keys) keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN);
    const lua_ui_full_t full = (st && !st->cfg.full_ui_capable) ? LUA_UI_FULL_NO : LUA_UI_FULL_YES;
    return (lua_ui_host_t){
        .ctx = h,
        .font = lua_host_font,
        .load = lua_host_load,
        .save = lua_host_save,
        .log = lua_host_log,
        .alloc = NULL, /* defaults to xiaotai_mem_alloc(XIAOTAI_MEM_BULK) */
        .now_us = lua_host_now_us,
        .clock = lua_host_clock,
        .chime = NULL,
        .chime_stop = NULL,
        .seed = companion_lua_host_next_seed(),
        .touch = touch,
        .keys = keys,
        .full = full,
        .defer_refresh = lua_host_defer_refresh,
    };
}

/* ------------------------------------------- Built-in C fallback face [ui] */

static const lv_font_t *fallback_font(void)
{
#if COMPANION_LUA_HAS_LCD_FONTS
    return &ui_font_cn_18;
#else
    return LV_FONT_DEFAULT;
#endif
}

static bool fallback_mount(lv_obj_t *root, int w, int h)
{
    if (!root) return false;
    lv_obj_t *panel = lv_obj_create(root);
    if (!panel) return false;
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x0f172a), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(panel, 10, 0);

    s_fb_title = lv_label_create(panel);
    s_fb_detail = lv_label_create(panel);
    if (!s_fb_title || !s_fb_detail) {
        s_fb_title = NULL;
        s_fb_detail = NULL;
        return false;
    }
    const lv_font_t *font = fallback_font();
    lv_obj_set_style_text_font(s_fb_title, font, 0);
    lv_obj_set_style_text_color(s_fb_title, lv_color_white(), 0);
    lv_label_set_text(s_fb_title, "内置界面");
    lv_obj_set_style_text_font(s_fb_detail, font, 0);
    lv_obj_set_style_text_color(s_fb_detail, lv_color_hex(0xcbd5e1), 0);
    lv_label_set_text(s_fb_detail, "");
    return true;
}

static void fallback_update(const xiaotai_ui_snapshot_t *now, const xiaotai_ui_snapshot_t *prev)
{
    (void)prev;
    if (!now || !s_fb_title || !s_fb_detail) return;
    if (now->call.state != XIAOTAI_UI_CALL_IDLE) {
        lv_label_set_text(s_fb_title,
                          now->call.state == XIAOTAI_UI_CALL_RINGING ? "来电提醒" : "通话中");
        lv_label_set_text(s_fb_detail, now->call.peer[0] ? now->call.peer : "内置通话接管");
    } else if (now->provisioning != XIAOTAI_UI_SETUP_OFF) {
        lv_label_set_text(s_fb_title, "设备配网");
        lv_label_set_text(s_fb_detail, now->setup_name[0] ? now->setup_name : "配网进行中");
    } else if (now->binding.state != XIAOTAI_UI_BOUND && now->binding.state != XIAOTAI_UI_UNBOUND) {
        lv_label_set_text(s_fb_title, "设备绑定");
        lv_label_set_text(s_fb_detail, now->binding.code[0] ? now->binding.code : "绑定处理中");
    } else {
        lv_label_set_text(s_fb_title, "正在返回内置界面");
        lv_label_set_text(s_fb_detail, "");
    }
}

static void fallback_unmount(void)
{
    s_fb_title = NULL;
    s_fb_detail = NULL;
}

static const ui_face_t k_fallback_face = {
    .id = "companion.fallback",
    .mount = fallback_mount,
    .update = fallback_update,
    .unmount = fallback_unmount,
};

/* ------------------------------------------- [ui] telemetry & commands */

static void sync_telemetry_ui(companion_lua_host_t *h)
{
    ui_switch_report_t rep = {0};
    lua_ui_stats_t stats = {0};
    bool active = false;
    bool handles_ring = false;
    bool handles_call = false;
    const char *id = NULL;
    if (h->sw) {
        rep = ui_switch_report(h->sw);
        active = ui_switch_lua_active(h->sw);
        lua_ui_t *lua = ui_switch_lua(h->sw);
        if (lua) {
            stats = lua_ui_stats(lua);
            id = lua_ui_id(lua);
            if (active) {
                const bool has_hangup = lua_ui_uses(lua, "hangup");
                handles_call = has_hangup;
                handles_ring = lua_ui_uses(lua, "answer") && (has_hangup || lua_ui_uses(lua, "reject"));
            }
        }
    }
    const bool manual = h->manual_cover_obj != NULL;
    const bool now_covered = (rep.cover != UI_COVER_NONE) || manual;
    const uint32_t stack_free = xiaotai_task_current_stack_free();

    if (companion_lua_host_lock()) {
        h->mounted = (h->sw != NULL);
        h->lua_active = active;
        h->manual_covered = manual;
        h->switch_cover = rep.cover;
        h->switches = h->base_switches + rep.switches;
        h->fallbacks = h->base_fallbacks + rep.fallbacks;
        h->switch_covers = h->base_switch_covers + rep.covers;
        if (rep.reason != LUA_UI_OK || active) h->fault = rep.reason;
        if (rep.last_fallback_ms) h->last_fallback_ms = rep.last_fallback_ms;
        if (stack_free) h->ui_stack_free = stack_free;
        if (rep.message[0]) companion_copy(h->last_msg, sizeof h->last_msg, rep.message);
        h->stats = stats;
        if (active && id && id[0]) companion_copy(h->script_name, sizeof h->script_name, id);
        else if (!active) h->script_name[0] = '\0';
        companion_lua_host_unlock();
    }
    companion_lua_host_update_cover_flags(now_covered, handles_ring, handles_call);
}

static void apply_manual_cover_ui(companion_lua_host_t *h, bool enable)
{
    if (!h->sw || !h->canvas_root || !h->sw_root) return;
    const ui_switch_report_t rep = ui_switch_report(h->sw);
    if (enable) {
        if (rep.cover != UI_COVER_NONE || h->manual_cover_obj) return;
        lua_ui_t *lua = ui_switch_lua(h->sw);
        if (lua) lua_ui_pause(lua, true);
        lv_obj_add_flag(h->sw_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *cover = lv_obj_create(h->canvas_root);
        if (cover) {
            lv_obj_remove_style_all(cover);
            lv_obj_set_size(cover, lv_obj_get_width(h->canvas_root), lv_obj_get_height(h->canvas_root));
            lv_obj_set_style_bg_color(cover, lv_color_hex(0x1e293b), 0);
            lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
            lv_obj_t *lbl = lv_label_create(cover);
            if (lbl) {
                lv_obj_set_style_text_font(lbl, fallback_font(), 0);
                lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
                lv_label_set_text(lbl, "模拟来电覆盖中");
                lv_obj_center(lbl);
            }
            h->manual_cover_obj = cover;
            if (companion_lua_host_lock()) {
                ++h->manual_covers;
                companion_lua_host_unlock();
            }
        } else {
            lv_obj_remove_flag(h->sw_root, LV_OBJ_FLAG_HIDDEN);
            if (lua) lua_ui_pause(lua, false);
        }
    } else {
        if (!h->manual_cover_obj) return;
        lv_obj_delete(h->manual_cover_obj);
        h->manual_cover_obj = NULL;
        lv_obj_remove_flag(h->sw_root, LV_OBJ_FLAG_HIDDEN);
        if (rep.cover == UI_COVER_NONE) {
            lua_ui_t *lua = ui_switch_lua(h->sw);
            if (lua) {
                lua_ui_pause(lua, false);
                xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
                if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK) lua_ui_update(lua, &snap);
            }
        }
    }
}

static lua_ui_err_t load_builtin_ui(companion_lua_host_t *h, int idx, uint32_t *out_ms)
{
    const companion_lua_sample_t *sc = companion_lua_sample_at(idx);
    if (!sc) return LUA_UI_BAD_SOURCE;
    const lua_ui_host_t host = build_lua_host(h);
    const int64_t t0 = xiaotai_time_us();
    lua_ui_err_t err = LUA_UI_BAD_SOURCE;
    if (sc->part2) {
        const size_t n1 = strlen(sc->part1);
        const size_t n2 = strlen(sc->part2);
        char *buf = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, n1 + n2 + 1U);
        if (!buf) {
            err = LUA_UI_MEMORY;
        } else {
            memcpy(buf, sc->part1, n1);
            memcpy(buf + n1, sc->part2, n2 + 1U);
            err = ui_switch_to_lua(h->sw, &host, buf, n1 + n2, sc->file);
            xiaotai_mem_free(buf);
        }
    } else {
        err = ui_switch_to_lua(h->sw, &host, sc->part1, strlen(sc->part1), sc->file);
    }
    const int64_t dt = xiaotai_time_us() - t0;
    if (out_ms) *out_ms = dt > 0 ? (uint32_t)(dt / 1000) : 0U;
    return err;
}

static void post_lua_exited(companion_lua_host_t *h)
{
    if (!h || !h->ui_host) return;
    const int32_t gen = (h->active_load_gen <= (uint32_t)INT32_MAX) ? (int32_t)h->active_load_gen : 0;
    (void)xiaotai_ui_host_post(h->ui_host, COMPANION_LUA_INTENT_EXITED, gen, NULL);
}

static void process_pending_cmd_ui(companion_lua_host_t *h)
{
    companion_lua_cmd_kind_t cmd = COMPANION_LUA_CMD_NONE;
    int arg = 0;
    uint32_t seq = 0U;
    uint32_t gen = 0U;
    if (!companion_lua_host_lock()) return;
    if (h->req_pending) {
        cmd = h->req_cmd;
        arg = h->req_arg;
        seq = h->req_seq;
        gen = h->req_gen;
        h->req_pending = false;
    }
    companion_lua_host_unlock();
    if (cmd == COMPANION_LUA_CMD_NONE || !h->sw) return;

    if (cmd == COMPANION_LUA_CMD_LOAD) {
        apply_manual_cover_ui(h, false);
        companion_lua_host_clear_rescue_pending();
        h->active_load_gen = gen;
        h->awaiting_fault_seq = 0U;
        h->awaiting_rescue_seq = 0U;
        uint32_t ms = 0U;
        const lua_ui_err_t err = load_builtin_ui(h, arg, &ms);
        h->was_lua_active = ui_switch_lua_active(h->sw);
        sync_telemetry_ui(h);
        if (companion_lua_host_lock()) {
            h->last_ok = (err == LUA_UI_OK);
            h->fault = err;
            h->last_load_ms = ms;
            h->key_head = 0U;
            h->key_tail = 0U;
            h->done_seq = seq;
            companion_lua_host_unlock();
        }
        companion_lua_host_notify_done();
        if (err != LUA_UI_OK && !h->was_lua_active) post_lua_exited(h);
    } else if (cmd == COMPANION_LUA_CMD_FAULT) {
        apply_manual_cover_ui(h, false);
        companion_lua_host_clear_rescue_pending();
        h->active_load_gen = gen;
        h->awaiting_rescue_seq = 0U;
        const lua_ui_host_t host = build_lua_host(h);
        const char *src = companion_lua_fault_source(arg);
        const size_t len = (arg == COMPANION_LUA_FAULT_SIZE) ? (LUA_UI_SOURCE_MAX + 1U)
                                                             : (src ? strlen(src) : 0U);
        const lua_ui_err_t err = ui_switch_to_lua(h->sw, &host, src ? src : "", len, "fault_probe.lua");
        h->was_lua_active = ui_switch_lua_active(h->sw);
        sync_telemetry_ui(h);
        if (companion_lua_host_lock()) {
            h->key_head = 0U;
            h->key_tail = 0U;
            if (err != LUA_UI_OK) {
                h->last_ok = false;
                h->fault = err;
                h->done_seq = seq;
            }
            companion_lua_host_unlock();
        }
        if (err != LUA_UI_OK) {
            companion_lua_host_notify_done();
            if (!h->was_lua_active) post_lua_exited(h);
        } else {
            h->awaiting_fault_seq = seq;
        }
    } else if (cmd == COMPANION_LUA_CMD_STOP) {
        apply_manual_cover_ui(h, false);
        companion_lua_host_clear_rescue_pending();
        h->awaiting_fault_seq = 0U;
        h->awaiting_rescue_seq = 0U;
        ui_switch_to_c(h->sw, NULL);
        h->was_lua_active = false;
        sync_telemetry_ui(h);
        if (companion_lua_host_lock()) {
            h->last_ok = true;
            h->key_head = 0U;
            h->key_tail = 0U;
            h->done_seq = seq;
            companion_lua_host_unlock();
        }
        companion_lua_host_notify_done();
    } else if (cmd == COMPANION_LUA_CMD_COVER) {
        apply_manual_cover_ui(h, arg != 0);
        sync_telemetry_ui(h);
        if (companion_lua_host_lock()) {
            h->last_ok = true;
            h->done_seq = seq;
            companion_lua_host_unlock();
        }
        companion_lua_host_notify_done();
    }
}

static void drain_keys_ui(companion_lua_host_t *h)
{
    if (!h->sw) return;
    for (;;) {
        companion_lua_key_item_t item = {0};
        bool has = false;
        if (!companion_lua_host_lock()) break;
        if (h->key_tail != h->key_head) {
            item = h->key_q[h->key_tail % COMPANION_LUA_KEY_QUEUE_CAP];
            h->key_tail = (uint8_t)(h->key_tail + 1U);
            has = true;
        }
        companion_lua_host_unlock();
        if (!has) break;
        if (!h->manual_cover_obj) ui_switch_key(h->sw, item.key, item.ev);
    }
}

static void on_switch_tick(lv_timer_t *timer)
{
    companion_lua_host_t *h = lv_timer_get_user_data(timer);
    if (!h || !h->sw) return;

    companion_lua_saves_kick_flush();
    process_pending_cmd_ui(h);
    drain_keys_ui(h);

    if (companion_lua_host_take_rescue_pending()) {
        ui_switch_rescue(h->sw);
    }
    const uint32_t rseq = companion_lua_host_take_rescue_seq();
    if (rseq) h->awaiting_rescue_seq = rseq;

    ui_switch_tick(h->sw);

    const bool now_active = ui_switch_lua_active(h->sw);
    const ui_switch_report_t rep = ui_switch_report(h->sw);
    if (rep.cover != UI_COVER_NONE && h->manual_cover_obj) {
        apply_manual_cover_ui(h, false);
    }
    sync_telemetry_ui(h);

    if (h->was_lua_active && !now_active) {
        h->was_lua_active = false;
        apply_manual_cover_ui(h, false);
        const uint32_t fseq = h->awaiting_fault_seq;
        const uint32_t qseq = h->awaiting_rescue_seq;
        h->awaiting_fault_seq = 0U;
        h->awaiting_rescue_seq = 0U;
        if (companion_lua_host_lock()) {
            h->fault = rep.reason;
            h->key_head = 0U;
            h->key_tail = 0U;
            if (fseq > h->done_seq) h->done_seq = fseq;
            if (qseq > h->done_seq) h->done_seq = qseq;
            companion_lua_host_unlock();
        }
        companion_lua_host_notify_done();
        post_lua_exited(h);
    } else if (!now_active && h->awaiting_rescue_seq) {
        const uint32_t qseq = h->awaiting_rescue_seq;
        h->awaiting_rescue_seq = 0U;
        if (companion_lua_host_lock()) {
            if (qseq > h->done_seq) h->done_seq = qseq;
            companion_lua_host_unlock();
        }
        companion_lua_host_notify_done();
        post_lua_exited(h);
    }
}

/* ------------------------------------------- Custom LVGL template [ui] */

static int lua_template_match(const xiaotai_ui_surface_t *display)
{
    if (!display || display->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565) return 0;
    if (display->flags & XIAOTAI_UI_SURFACE_SLOW_REFRESH) return 0;
    if (display->width < 128U || display->height < 128U) return 0;
    return 100;
}

static xiaotai_err_t lua_template_open(const xiaotai_ui_host_t *host, const xiaotai_ui_canvas_t *canvas,
                                       const xiaotai_ui_layer_t *layer, void **state)
{
    (void)layer;
    if (!host || !canvas || !canvas->root || !state) return XIAOTAI_ERR_INVALID_ARG;
    companion_lua_host_t *h = companion_lua_host_state();

    lv_obj_t *root = (lv_obj_t *)canvas->root;
    lv_obj_t *sw_root = lv_obj_create(root);
    if (!sw_root) return XIAOTAI_ERR_NO_MEM;
    lv_obj_remove_style_all(sw_root);
    lv_obj_set_size(sw_root, canvas->width, canvas->height);
    lv_obj_remove_flag(sw_root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    ui_switch_t *sw = ui_switch_create(sw_root, canvas->width, canvas->height, &k_fallback_face);
    if (!sw) {
        lv_obj_delete(sw_root);
        return XIAOTAI_ERR_NO_MEM;
    }

    lv_timer_t *timer = lv_timer_create(on_switch_tick, LUA_TICK_MS, h);
    if (!timer) {
        ui_switch_destroy(sw);
        lv_obj_delete(sw_root);
        return XIAOTAI_ERR_NO_MEM;
    }

    h->ui_host = host;
    h->canvas_root = root;
    h->sw_root = sw_root;
    h->manual_cover_obj = NULL;
    h->tick_timer = timer;
    h->was_lua_active = false;
    h->active_load_gen = 0U;
    h->awaiting_fault_seq = 0U;
    h->awaiting_rescue_seq = 0U;

    if (companion_lua_host_lock()) {
        h->sw = sw;
        h->base_switches = h->switches;
        h->base_fallbacks = h->fallbacks;
        h->base_switch_covers = h->switch_covers;
        companion_lua_host_unlock();
    }

    process_pending_cmd_ui(h);
    sync_telemetry_ui(h);
    *state = h;
    return XIAOTAI_OK;
}

static void lua_template_update(void *state, const xiaotai_ui_canvas_t *canvas,
                                const xiaotai_ui_layer_t *layer, const xiaotai_ui_scene_t *scene)
{
    (void)canvas;
    (void)layer;
    (void)scene;
    companion_lua_host_t *h = state;
    if (!h || !h->sw) return;
    process_pending_cmd_ui(h);
}

static void lua_template_close(void *state)
{
    companion_lua_host_t *h = state;
    if (!h) return;
    if (h->tick_timer) {
        lv_timer_delete(h->tick_timer);
        h->tick_timer = NULL;
    }
    if (h->manual_cover_obj) {
        lv_obj_delete(h->manual_cover_obj);
        h->manual_cover_obj = NULL;
    }

    ui_switch_t *sw = NULL;
    const uint32_t stack_free = xiaotai_task_current_stack_free();
    if (companion_lua_host_lock()) {
        sw = h->sw;
        if (sw) {
            const ui_switch_report_t rep = ui_switch_report(sw);
            h->switches = h->base_switches + rep.switches;
            h->fallbacks = h->base_fallbacks + rep.fallbacks;
            h->switch_covers = h->base_switch_covers + rep.covers;
            if (rep.reason != LUA_UI_OK) h->fault = rep.reason;
            if (rep.last_fallback_ms) h->last_fallback_ms = rep.last_fallback_ms;
            if (rep.message[0]) companion_copy(h->last_msg, sizeof h->last_msg, rep.message);
        }
        if (stack_free) h->ui_stack_free = stack_free;
        h->sw = NULL;
        h->mounted = false;
        h->lua_active = false;
        h->manual_covered = false;
        h->switch_cover = UI_COVER_NONE;
        h->script_name[0] = '\0';
        h->key_head = 0U;
        h->key_tail = 0U;
        memset(&h->stats, 0, sizeof h->stats);
        /* Settle any STOP / COVER / RESCUE waiting on the console stream before teardown. */
        const uint32_t rseq = companion_lua_host_take_rescue_seq();
        if (rseq > h->done_seq) h->done_seq = rseq;
        if (h->req_pending &&
            (h->req_cmd == COMPANION_LUA_CMD_STOP || h->req_cmd == COMPANION_LUA_CMD_COVER)) {
            h->req_pending = false;
            h->last_ok = (h->req_cmd == COMPANION_LUA_CMD_STOP);
            if (h->req_seq > h->done_seq) h->done_seq = h->req_seq;
        }
        if (h->awaiting_fault_seq > h->done_seq) h->done_seq = h->awaiting_fault_seq;
        if (h->awaiting_rescue_seq > h->done_seq) h->done_seq = h->awaiting_rescue_seq;
        companion_lua_host_unlock();
    }
    companion_lua_host_clear_rescue_pending();
    companion_lua_host_clear_cover_flags();
    companion_lua_host_notify_done();

    if (sw) ui_switch_destroy(sw);
    h->ui_host = NULL;
    h->canvas_root = NULL;
    h->sw_root = NULL;
    h->was_lua_active = false;
    h->active_load_gen = 0U;
    h->awaiting_fault_seq = 0U;
    h->awaiting_rescue_seq = 0U;
}

static const xiaotai_ui_template_t k_lua_template = {
    .name = LUA_HOST_TEMPLATE_NAME,
    .backend = XIAOTAI_UI_BACKEND_LVGL,
    .match = lua_template_match,
    .open = lua_template_open,
    .update = lua_template_update,
    .close = lua_template_close,
};

const xiaotai_ui_template_t *companion_lua_ui_template(void) { return &k_lua_template; }
