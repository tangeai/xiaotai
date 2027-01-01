// SPDX-License-Identifier: MIT
/* LVGL animations, timelines and page transitions. */
#include <math.h>
#include "node_internal.h"

/* ---- animations: one LVGL animation per property ---- */
void lu_node_fresh(lu_node_t *n, int bit) /* AP_N stands for the clip */
{
    lua_ui_t *ui = n->ui; if (!ui->split) return;
    if (!n->fresh) { n->fresh_next = ui->fresh; ui->fresh = n; }
    n->fresh |= UINT32_C(1) << bit;
}
static lu_node_t *anim_node(const void *var, int *p)
{
    *p = *(const uint8_t *)var;
    return (lu_node_t *)((uintptr_t)var - (uintptr_t)*p - offsetof(lu_node_t, anim_key));
}
void lu_node_anim_exec(void *var, int32_t v) { int p; lu_node_t *n = anim_node(var, &p); if (n->obj) lu_node_anim_put(n, p, v); }
static void anim_from_here(lv_anim_t *a) { int p; lu_node_t *n = anim_node(a->var, &p); if (n->obj) a->start_value = lu_node_anim_read(n, p); }
/* The path of LVGL multiplies in 32 bits, a hundred turns with an overshoot do
 * not fit. Same values: ask it for the step alone and multiply here. */
static int32_t curve(const lv_anim_t *a)
{
    enum { ONE = 1024 }; lv_anim_t b = *a; b.start_value = 0; b.end_value = ONE; return a->start_value + (int32_t)((int64_t)lv_anim_path_custom_bezier3(&b) * (a->end_value - a->start_value) >> 10);
}
static int32_t color_path(const lv_anim_t *a)
{
    lv_anim_t b = *a; b.start_value = 0; b.end_value = 256; int32_t t = lv_anim_path_custom_bezier3(&b); t = t < 0 ? 0 : t > 256 ? 256 : t; int32_t v = 0;
    for (int s = 16; s >= 0; s -= 8) { const int32_t x = a->start_value >> s & 255, y = a->end_value >> s & 255; v = v << 8 | (x + (y - x) * t / 256); }
    return v;
}
static void anim_done(lv_anim_t *a)
{
    int p; lu_node_t *n = anim_node(a->var, &p); lua_ui_t *ui = n->ui;
    if (ui->fault || ui->closing || lu_node_left(n)) return;
    if (!lu_later(ui)) lu_node_done_now(n, (int)(intptr_t)a->user_data);
    else if (lu_wait(ui, LU_WAIT_DONE, (int)(intptr_t)a->user_data, 0, n)) a->user_data = (void *)(intptr_t)LUA_NOREF; /* the entry owns the function now */
}
static void anim_gone(lv_anim_t *a)
{
    int p; lu_node_t *n = anim_node(a->var, &p);
    if (!n->ui->closing) luaL_unref(n->ui->L, LUA_REGISTRYINDEX, (int)(intptr_t)a->user_data);
}
static void set_ease(lua_State *L, int t, lv_anim_t *a, bool is_color)
{
    static const struct { const char *name; int16_t v[4]; } curves[] = {{"linear", {0, 0, 1024, 1024}}, {"in", {430, 0, 1024, 1024}}, {"out", {0, 0, 594, 1024}},
        {"in_out", {430, 0, 594, 1024}}, {"over", {348, 1597, 655, 1024}}};
    int16_t v[4] = {0, 0, 594, 1024}; bool bounce = false, steps = false, linear = false;
    if (lu_node_field(L, t, "ease")) {
        if (lua_type(L, -1) == LUA_TTABLE) for (int k = 0; k < 4; ++k) { lua_rawgeti(L, -1, k + 1); v[k] = (int16_t)lround(lu_node_within(L, -1, k & 1 ? "ease" : "ease 的 x1、x2", k & 1 ? -4 : 0, k & 1 ? 4 : 1) * 1024); lua_pop(L, 1); }
        else {
            const char *s = luaL_checkstring(L, -1); unsigned i = 0;
            if (!strcmp(s, "bounce")) bounce = true; else if (!strcmp(s, "step")) steps = true;
            else { for (; i < 5 && strcmp(s, curves[i].name); ++i) {} if (i == 5) luaL_error(L, "ease 不认识 \"%s\"", s); memcpy(v, curves[i].v, sizeof v); linear = i == 0; }
        }
        lua_pop(L, 1);
    }
    lv_anim_set_bezier3_param(a, v[0], v[1], v[2], v[3]);
    lv_anim_set_path_cb(a, is_color ? color_path : bounce ? lv_anim_path_bounce : steps ? lv_anim_path_step : linear ? lv_anim_path_linear : curve);
}
static uint32_t millis(lua_State *L, int t, const char *key, uint32_t fallback)
{
    if (!lu_node_field(L, t, key)) return fallback;
    const double v = lu_node_num(L, -1, key); if (v < 0 || v > 600000) luaL_error(L, "%s 要在 0 到 600000 毫秒之间", key);
    lua_pop(L, 1); return (uint32_t)v;
}
static int find_anim(const char *key) { for (int p = 0; p < AP_N; ++p) if (!strcmp(key, lu_node_anim_names[p])) return p; return -1; }
void lu_node_check_anim(lua_State *L, const lu_node_t *n, int p)
{
    if ((p == AP_VALUE || p == AP_ARC_FROM || p == AP_ARC_TO) && n->kind != LU_KIND_ARC) luaL_error(L, "%s 只有 ui.arc 能用", lu_node_anim_names[p]);
    if (p == AP_FRAME && !n->image_count) luaL_error(L, "这个节点没有多帧");
}
/* Fill one animation from table t. Returns false when no start value was given. */
static bool describe(lua_State *L, lu_node_t *n, int t, int p, int value, lv_anim_t *a)
{
    lu_node_check_anim(L, n, p);
    const int32_t to = lu_node_anim_value(L, value, p); int32_t from = 0; bool given = false;
    if (lu_node_field(L, t, "from")) {
        luaL_checktype(L, -1, LUA_TTABLE);
        if (lua_getfield(L, -1, lu_node_anim_names[p]) != LUA_TNIL) { from = lu_node_anim_value(L, lua_gettop(L), p); given = true; }
        lua_pop(L, 2);
    }
    if (!given) from = lu_node_anim_read(n, p);
    lv_anim_init(a); lv_anim_set_var(a, &n->anim_key[p]); lv_anim_set_exec_cb(a, lu_node_anim_exec); lv_anim_set_values(a, from, to);
    const uint32_t ms = millis(L, t, "ms", 250); lv_anim_set_duration(a, ms);
    if (lu_node_field(L, t, "back")) { if (lua_toboolean(L, -1)) lv_anim_set_reverse_duration(a, ms); lua_pop(L, 1); }
    set_ease(L, t, a, p >= AP_COLOR); return given;
}
static bool option(const char *k) { static const char *const o[] = {"ms", "delay", "ease", "loop", "back", "done", "from", "at", "wait"}; for (unsigned i = 0; i < 9; ++i) if (!strcmp(k, o[i])) return true; return false; }
void lu_node_animate(lua_State *L, lu_node_t *n, int t)
{
    luaL_checktype(L, t, LUA_TTABLE); luaL_checkstack(L, 12, NULL);
    const uint32_t delay = millis(L, t, "delay", 0), wait = millis(L, t, "wait", 0); uint32_t repeat = 1; bool first = true;
    if (lu_node_field(L, t, "loop")) { if (lua_isinteger(L, -1)) { const lua_Integer k = lua_tointeger(L, -1); repeat = k < 1 ? 1 : k > 10000 ? 10000 : (uint32_t)k; } else if (lua_toboolean(L, -1)) repeat = LV_ANIM_REPEAT_INFINITE; lua_pop(L, 1); }
    for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
        if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "动画属性要写成 名字=值");
        const char *key = lua_tostring(L, -2); const int p = find_anim(key);
        if (p < 0) { if (option(key)) continue; luaL_error(L, "\"%s\" 不能做动画", key); }
        lu_charge(L, 60); lv_anim_t a; const bool given = describe(L, n, t, p, lua_gettop(L), &a);
        lv_anim_set_repeat_count(&a, repeat); lv_anim_set_repeat_delay(&a, wait); lv_anim_set_delay(&a, delay);
        if (delay) {
            lv_anim_set_early_apply(&a, false);
            if (!given) lv_anim_set_start_cb(&a, anim_from_here);
            else if (!lv_anim_get(&n->anim_key[p], lu_node_anim_exec)) lu_node_anim_put(n, p, a.start_value); /* wait in the start pose */
        }
        if (first && lu_node_field(L, t, "done")) {
            luaL_checktype(L, -1, LUA_TFUNCTION); lv_anim_set_user_data(&a, (void *)(intptr_t)luaL_ref(L, LUA_REGISTRYINDEX));
            lv_anim_set_completed_cb(&a, anim_done); lv_anim_set_deleted_cb(&a, anim_gone);
        }
        first = false; lv_anim_start(&a); lu_node_fresh(n, p);
    }
    if (first) luaL_error(L, "这段动画没有写要变的属性");
}
void lu_node_stop_anims(lu_node_t *n) { for (int p = 0; p < AP_N; ++p) lv_anim_delete(&n->anim_key[p], NULL); }
int lu_timeline(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); luaL_checktype(L, 1, LUA_TTABLE); const int n = (int)lua_rawlen(L, 1); luaL_argcheck(L, n >= 1 && n <= 64, 1, "要 1 到 64 段");
    /* LVGL points into the nodes. The script may empty its table at once, so the timeline keeps them itself, in one no script can reach. */
    lu_res_t *r = lu_node_res_new(L, RES_TIMELINE, ui->owner); lua_settop(L, 1); lua_createtable(L, n, 0); const int keep = lua_gettop(L); lua_pushvalue(L, keep); r->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lv_anim_timeline_t *tl = r->timeline = lv_anim_timeline_create(); if (!tl) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够"); /* r is swept with the rest, it holds no timeline */
    lv_anim_t *seen = lu_scratch(L); int k = 0; _Static_assert(LU_SCRATCH >= sizeof *seen * 96, "a timeline has up to 96 steps");
    for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i); const int t = lua_gettop(L); luaL_checktype(L, t, LUA_TTABLE); lua_rawgeti(L, t, 1); lu_node_t *node = lu_node_live(L, -1); lua_rawseti(L, keep, i); const uint32_t at = millis(L, t, "at", 0);
        for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
            if (lua_type(L, -2) != LUA_TSTRING) continue;
            const char *key = lua_tostring(L, -2); const int p = find_anim(key);
            if (p < 0) { if (option(key)) continue; luaL_error(L, "\"%s\" 不能做动画", key); }
            if (k == 96) luaL_error(L, "时间线太长");
            lu_charge(L, 60); lv_anim_t *a = &seen[k]; const bool given = describe(L, node, t, p, lua_gettop(L), a); bool again = false;
            for (int j = k - 1; j >= 0 && !again; --j) if (seen[j].var == a->var) { again = true; if (!given) a->start_value = seen[j].reverse_duration ? seen[j].start_value : seen[j].end_value; }
            lv_anim_set_early_apply(a, !again); lv_anim_timeline_add(tl, at, a); ++k;
        }
        lua_settop(L, t - 1);
    }
    if (lu_node_field(L, 1, "loop")) { if (lua_toboolean(L, -1)) lv_anim_timeline_set_repeat_count(tl, LV_ANIM_REPEAT_INFINITE); lua_pop(L, 1); }
    lv_anim_timeline_set_repeat_delay(tl, millis(L, 1, "wait", 0)); lv_anim_timeline_set_delay(tl, millis(L, 1, "delay", 0));
    lv_anim_timeline_start(tl); lu_node_push_ticket(L, r->id); return lu_node_rest(L, 1);
}
static void page_gone(lv_anim_t *a)
{
    int p; lu_node_t *n = anim_node(a->var, &p); lua_ui_t *ui = n->ui;
    if (ui->busy && !ui->fault && !ui->closing) { lu_node_slide(n, p, a->end_value, a->end_value, 16, true); return; } /* the half done callback may still use it: a little later */
    if (n->obj) lv_obj_delete(n->obj);
    lu_late(ui);
}
void lu_node_slide(lu_node_t *n, int p, int32_t from, int32_t to, uint32_t ms, bool leave)
{
    lv_anim_t a; lv_anim_init(&a); lv_anim_set_var(&a, &n->anim_key[p]); lv_anim_set_exec_cb(&a, lu_node_anim_exec); lv_anim_set_values(&a, from, to); lv_anim_set_duration(&a, ms);
    lv_anim_set_bezier3_param(&a, 225, 1024, 369, 1024); lv_anim_set_path_cb(&a, p == AP_OPA ? lv_anim_path_linear : curve); if (leave) lv_anim_set_completed_cb(&a, page_gone); lv_anim_start(&a); lu_node_fresh(n, p);
}
int lu_node_to(lua_State *L) { lu_node_t *n = lu_node_check(L, 1); lua_settop(L, 2); if (!n->built) return luaL_error(L, "这个节点还没放到页面上"); if (n->obj) lu_node_animate(L, n, 2); lua_settop(L, 1); return lu_node_rest(L, 1); }
int lu_node_stop(lua_State *L)
{
    lu_node_t *n = lu_node_check(L, 1); if (lua_isnoneornil(L, 2)) lu_node_stop_anims(n);
    else { const char *k = luaL_checkstring(L, 2); const int p = find_anim(k); if (p < 0) return luaL_error(L, "\"%s\" 不能做动画", k); lv_anim_delete(&n->anim_key[p], NULL); }
    lua_settop(L, 1); return 1;
}
int lu_node_at(lua_State *L)
{
    lu_node_t *n = lu_node_live(L, 1); const char *k = luaL_checkstring(L, 2); const int p = find_anim(k); if (p < 0) return luaL_error(L, "\"%s\" 不是能动的属性", k);
    lu_node_check_anim(L, n, p); lu_charge(L, 20); const int32_t v = lu_node_anim_read(n, p);
    switch (p) {
    case AP_OPA: case AP_BG_OPA: lua_pushnumber(L, v / 255.0); break;
    case AP_ROTATE: case AP_ARC_FROM: case AP_ARC_TO: lua_pushnumber(L, v / 10.0); break;
    case AP_SCALE: case AP_SCALE_X: case AP_SCALE_Y: lua_pushnumber(L, v / 256.0); break;
    case AP_VALUE: lua_pushnumber(L, v / 1000.0); break;
    default: lua_pushinteger(L, v); break;
    }
    return 1;
}
