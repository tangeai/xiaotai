// SPDX-License-Identifier: MIT
#include "xiaotai/ui_switch.h"
#include <string.h>
#include "xiaotai/port/mem.h"

struct ui_switch {
    lv_obj_t *root, *page; /* page: container of the face in front */
    int w, h;
    const ui_face_t *fallback, *face; /* face: NULL while a script is in front, and while there is no memory for a page */
    lua_ui_t *lua, *dead;             /* dead: asked to leave from inside its own callback */
    lv_obj_t *dead_page;
    const ui_face_t *want;            /* could not leave yet: the page to show as soon as the callback is over */
    lv_obj_t *cover;                  /* fallback in front of the paused script */
    uint32_t over_at; bool over;      /* the call has ended, leave the reason on screen for a moment */
    uint32_t rescue;                  /* atomic, also the running script's stop flag */
    bool has;
    xiaotai_ui_snapshot_t now;
    ui_switch_report_t report;
};

static lv_obj_t *container(ui_switch_t *s)
{
    lv_obj_t *o = lv_obj_create(s->root); if (!o) return NULL;
    lv_obj_remove_style_all(o); lv_obj_set_size(o, s->w, s->h); lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); return o;
}
static bool read_now(ui_switch_t *s, xiaotai_ui_snapshot_t *out)
{
    (void)s; *out = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof *out}; return xiaotai_ui_snapshot(out) == XIAOTAI_OK;
}
static bool usable(const ui_face_t *f) { return f && f->mount && f->update && f->unmount; }
/* Take the front page set down. A script that is half way through a callback is
 * told to stop and goes with a later tick. There is room for one of those: the
 * second, running inside a callback of the first, has to stay in front, false. */
static bool take_down(ui_switch_t *s, lv_obj_t *page, const ui_face_t *face, lua_ui_t *lua)
{
    if (lua && !lua_ui_close(lua)) {
        if (s->dead) return false;
        s->dead = lua; s->dead_page = page; if (page) lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
        return true;
    }
    if (!lua && face) face->unmount();
    if (page) lv_obj_delete(page);
    return true;
}
/* The page under the finger is about to change. Nothing reacts until the finger
 * is lifted. Without a finger there is nothing to wait for: a host that reads
 * the panel only while it is touched would lose the whole next touch. */
static void hands_off(void) { for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) { lv_indev_reset(i, NULL); if (lv_indev_get_state(i) == LV_INDEV_STATE_PRESSED) lv_indev_wait_release(i); } }
static void uncover(ui_switch_t *s) { if (!s->cover) return; s->fallback->unmount(); lv_obj_delete(s->cover); s->cover = NULL; s->over = false; s->report.cover = UI_COVER_NONE; }
static ui_cover_t missed(const ui_switch_t *s)
{
    const xiaotai_ui_snapshot_t *n = &s->now; const lua_ui_t *u = s->lua; if (!s->has) return UI_COVER_NONE;
    if (n->call.state != XIAOTAI_UI_CALL_IDLE) {
        const bool out = lua_ui_uses(u, "hangup"), ring = n->call.state == XIAOTAI_UI_CALL_RINGING;
        if (s->report.cover == UI_COVER_CALL || (ring ? !lua_ui_uses(u, "answer") || !(out || lua_ui_uses(u, "reject")) : !out)) return UI_COVER_CALL;
    }
    if (n->provisioning != XIAOTAI_UI_SETUP_OFF && !lua_ui_uses(u, "setup_name")) return UI_COVER_SETUP;
    const int b = n->binding.state; if (b != XIAOTAI_UI_UNBOUND && b != XIAOTAI_UI_BOUND && !lua_ui_uses(u, "binding.code")) return UI_COVER_BINDING;
    return UI_COVER_NONE;
}
/* True if the front changed; both sides then already have the snapshot. */
static bool cover(ui_switch_t *s)
{
    if (!s->lua || lua_ui_fault(s->lua, NULL)) return false;
    const ui_cover_t why = missed(s);
    if (why) {
        if (s->cover) { s->over = false; s->report.cover = why; return false; }
        lv_obj_t *o = container(s); if (!o) return false; /* the next tick tries again */
        s->over = false; s->report.cover = why; s->cover = o; lua_ui_pause(s->lua, true); hands_off(); lv_obj_add_flag(s->page, LV_OBJ_FLAG_HIDDEN);
        s->fallback->mount(s->cover, s->w, s->h); s->fallback->update(&s->now, NULL); ++s->report.covers; return true;
    }
    if (!s->cover) return false;
    if (s->report.cover == UI_COVER_CALL && s->now.call.end_reason != XIAOTAI_UI_REASON_NONE) {
        if (!s->over) { s->over = true; s->over_at = lv_tick_get(); }
        if (lv_tick_elaps(s->over_at) < 2000) return false;
    }
    uncover(s); hands_off(); lv_obj_remove_flag(s->page, LV_OBJ_FLAG_HIDDEN); lua_ui_pause(s->lua, false); lua_ui_update(s->lua, &s->now); return true;
}
static void show_c(ui_switch_t *s, const ui_face_t *f)
{
    uncover(s); hands_off();
    lv_obj_t *old = s->page; const ui_face_t *old_face = s->face; lua_ui_t *lua = s->lua;
    s->lua = NULL; s->page = NULL; s->face = NULL; if ((old_face || lua) && !take_down(s, old, old_face, lua)) { s->lua = lua; s->page = old; s->want = f; return; }
    s->want = NULL;
    s->page = container(s); if (!s->page) return; /* no memory for it: the next tick tries again, with the fallback */
    s->face = f;
    if (!f->mount(s->page, s->w, s->h) && f != s->fallback) { lv_obj_delete(s->page); s->face = NULL; s->page = container(s); if (!s->page) return; s->face = s->fallback; s->fallback->mount(s->page, s->w, s->h); }
    s->has = read_now(s, &s->now); if (s->has) s->face->update(&s->now, NULL);
    ++s->report.switches;
}
ui_switch_t *ui_switch_create(lv_obj_t *root, int w, int h, const ui_face_t *fallback)
{
    if (!root || !usable(fallback)) return NULL;
    ui_switch_t *s = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *s); if (!s) return NULL;
    s->root = root; s->w = w; s->h = h; s->fallback = fallback;
    show_c(s, fallback); if (!s->face) { xiaotai_mem_free(s); return NULL; }
    s->report.switches = 0; return s;
}
void ui_switch_destroy(ui_switch_t *s)
{
    if (!s) return;
    if (s->dead) { if (!lua_ui_close(s->dead)) return; lv_obj_delete(s->dead_page); s->dead = NULL; s->dead_page = NULL; } /* from inside a callback: its stop flag is in here, so nothing is freed */
    uncover(s); lua_ui_t *lua = s->lua; s->lua = NULL; take_down(s, s->page, s->face, lua); s->page = NULL; s->face = NULL; if (!s->dead) xiaotai_mem_free(s);
}
lua_ui_err_t ui_switch_to_lua(ui_switch_t *s, const lua_ui_host_t *host, const char *source, size_t length, const char *file)
{
    if (!s) return LUA_UI_BAD_SOURCE;
    if (!s->lua && !s->dead) __atomic_store_n(&s->rescue, 0, __ATOMIC_RELEASE);
    lua_ui_t *ui = NULL; lua_ui_host_t own = host ? *host : (lua_ui_host_t){0}; own.stop = &s->rescue; s->report.message[0] = 0; lua_ui_err_t e = s->dead ? LUA_UI_ABORTED : lua_ui_open(&ui, &own, source, length, file, s->report.message, sizeof s->report.message);
    if (e) { s->report.reason = e; if (!s->report.message[0]) lv_strlcpy(s->report.message, lua_ui_err_name(e), sizeof s->report.message); return e; }
    lv_obj_t *page = container(s); if (!page) { lua_ui_close(ui); lv_strlcpy(s->report.message, "LVGL 内存不够", sizeof s->report.message); return s->report.reason = LUA_UI_MEMORY; }
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    e = lua_ui_mount(ui, page, s->w, s->h);
    if (e) {
        const char *why; lua_ui_fault(ui, &why); lv_strlcpy(s->report.message, why, sizeof s->report.message); s->report.reason = e;
        lua_ui_close(ui); lv_obj_delete(page); return e;
    }
    uncover(s); hands_off(); if ((s->face || s->lua) && !take_down(s, s->page, s->face, s->lua)) { s->want = s->fallback; lua_ui_close(ui); lv_obj_delete(page); return s->report.reason = LUA_UI_ABORTED; }
    s->page = page; s->face = NULL; s->lua = ui; lv_obj_remove_flag(page, LV_OBJ_FLAG_HIDDEN);
    s->has = read_now(s, &s->now); if (s->has) lua_ui_update(ui, &s->now);
    s->report.reason = LUA_UI_OK; ++s->report.switches; cover(s); return LUA_UI_OK;
}
void ui_switch_to_c(ui_switch_t *s, const ui_face_t *f) { if (!s) return; if (!usable(f)) f = s->fallback; if (s->face != f) show_c(s, f); }
void ui_switch_tick(ui_switch_t *s)
{
    if (!s) return;
    if (s->dead && lua_ui_close(s->dead)) { lv_obj_delete(s->dead_page); s->dead = NULL; s->dead_page = NULL; }
    if (s->want || (!s->lua && !s->face)) { show_c(s, s->want ? s->want : s->fallback); if (!s->face) return; }
    const char *why = NULL; lua_ui_err_t e = s->lua ? lua_ui_fault(s->lua, &why) : LUA_UI_OK;
    if (__atomic_exchange_n(&s->rescue, 0, __ATOMIC_ACQ_REL)) { if (s->face == s->fallback) return; if (!e) { e = LUA_UI_ABORTED; why = "长按主键，回到内置界面"; lua_ui_abort(s->lua); } }
    if (e) {
        const uint32_t t = lv_tick_get(); s->report.reason = e; lv_strlcpy(s->report.message, why, sizeof s->report.message); ++s->report.fallbacks;
        show_c(s, s->fallback); s->report.last_fallback_ms = lv_tick_elaps(t); return;
    }
    xiaotai_ui_snapshot_t n; const bool fresh = read_now(s, &n) && (!s->has || lua_ui_is_news(&s->now, &n));
    const xiaotai_ui_snapshot_t old = s->now; const bool had = s->has; if (fresh) { s->now = n; s->has = true; }
    if (cover(s) || !fresh) return;
    if (s->lua && !s->cover) lua_ui_update(s->lua, &s->now); else (s->cover ? s->fallback : s->face)->update(&s->now, had ? &old : NULL);
}
void ui_switch_key(ui_switch_t *s, lua_ui_key_t k, lua_ui_key_event_t e)
{
    if (!s) return;
    if (k == LUA_UI_KEY_MAIN && e == LUA_UI_KEY_LONG) ui_switch_rescue(s); else if (s->lua && !s->cover) lua_ui_key(s->lua, k, e);
}
void ui_switch_rescue(ui_switch_t *s) { if (s) __atomic_store_n(&s->rescue, 1, __ATOMIC_RELEASE); }
bool ui_switch_lua_active(const ui_switch_t *s) { return s && s->lua; }
lua_ui_t *ui_switch_lua(const ui_switch_t *s) { return s ? s->lua : NULL; }
ui_switch_report_t ui_switch_report(const ui_switch_t *s) { return s ? s->report : (ui_switch_report_t){0}; }
