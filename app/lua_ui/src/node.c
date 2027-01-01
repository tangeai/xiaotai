// SPDX-License-Identifier: MIT
/* Declarative nodes on LVGL. A node userdata is first a description and,
 * once mounted, the handle of one LVGL object. LVGL owns the object, the
 * registry keeps the userdata alive as long as the object lives. */
#include <stdio.h>
#include "node_internal.h"
#include "src/misc/lv_area_private.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/draw/lv_draw_private.h"

lu_node_t *lu_node_check(lua_State *L, int i) { return luaL_checkudata(L, i, LU_NODE_MT); }
lu_node_t *lu_node_live(lua_State *L, int i)
{
    lu_node_t *n = lu_node_check(L, i);
    if (!n->obj) luaL_error(L, n->built ? "这个节点已经删掉了" : "这个节点还没放到页面上");
    return n;
}
/* Who owns what a callback starts. The page may be deleted while the callback
 * runs. The one to go back to stays in memory until then, and if it is gone by
 * that time, what follows belongs to nobody. */
static void drop(lu_node_t *n);
lu_node_t *lu_owner(lua_ui_t *ui, lu_node_t *now) { lu_node_t *was = ui->owner; if (was) ++was->waits; ui->owner = now; return was; }
void lu_owner_back(lua_ui_t *ui, lu_node_t *was) { ui->owner = was && was->obj ? was : NULL; if (was) { --was->waits; drop(was); } }
static void push_node(lua_State *L, lu_node_t *n) { lua_rawgeti(L, LUA_REGISTRYINDEX, n->ui->nodes_ref); lua_rawgetp(L, -1, n); lua_remove(L, -2); }
bool lu_node_done_now(lu_node_t *n, int ref)
{
    lua_ui_t *ui = n->ui; if (!lua_checkstack(ui->L, 8)) return true;
    lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ref); lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ui->ui_ref); push_node(ui->L, n);
    lu_node_t *owner = lu_owner(ui, n->page); const bool over = lu_run(ui, 2, false); lu_owner_back(ui, owner); return over;
}
bool lu_node_left(const lu_node_t *n) { return !n->obj || (n->page && (n->page->leaving || n->page->going)); } /* its page is on the way out: nothing of its own happens any more */
/* ---- resources with an owner: timers, watches, bindings, timelines ---- */
lu_res_t *lu_node_res_new(lua_State *L, uint8_t type, lu_node_t *owner)
{
    lua_ui_t *ui = lu_get(L); lu_res_t *r = lu_alloc(L, sizeof *r); if (owner && owner->kind == LU_KIND_PAGES) owner = owner->current; /* from key(): the page of this moment */
    *r = (lu_res_t){.ui = ui, .type = type, .owner = owner, .id = ++ui->next_id, .ref = LUA_NOREF, .last_ref = LUA_NOREF};
    lu_res_t **p = &ui->res; while (*p) p = &(*p)->next;
    *p = r; if (type == RES_TIMER) ++ui->timers; else if (type != RES_TIMELINE) ++ui->binds;
    return r;
}
static void res_kill(lu_res_t *r)
{
    if (r->dead) return;
    r->dead = true; if (r->timer) lv_timer_delete(r->timer); if (r->timeline) lv_anim_timeline_delete(r->timeline);
    r->timer = NULL; r->timeline = NULL;
    if (r->type == RES_TIMER) --r->ui->timers; else if (r->type != RES_TIMELINE) --r->ui->binds;
}
void lu_sweep(lua_ui_t *ui)
{
    if (ui->walking) return;
    for (lu_res_t **p = &ui->res; *p;) {
        lu_res_t *r = *p; if (!r->dead) { p = &r->next; continue; }
        *p = r->next; if (!ui->closing) { luaL_unref(ui->L, LUA_REGISTRYINDEX, r->ref); luaL_unref(ui->L, LUA_REGISTRYINDEX, r->last_ref); }
        lu_free(ui, r);
    }
}
void lu_drop_all(lua_ui_t *ui) { for (lu_res_t *r = ui->res; r; r = r->next) res_kill(r); lu_sweep(ui); }
void lu_drop_owned(lua_ui_t *ui, const lu_node_t *o) { for (lu_res_t *r = ui->res; r; r = r->next) if (r->owner == o) res_kill(r); lu_sweep(ui); }
void lu_drop_node(lua_ui_t *ui, const lu_node_t *n) { for (lu_res_t *r = ui->res; r; r = r->next) if (r->type == RES_BIND && r->node == n) res_kill(r); lu_sweep(ui); }

int lu_node_push_ticket(lua_State *L, uint32_t id) { uint32_t *t = lua_newuserdatauv(L, sizeof *t, 0); *t = id; luaL_setmetatable(L, LU_TICKET_MT); return 1; }
static lu_res_t *ticket(lua_State *L) { const uint32_t id = *(uint32_t *)luaL_checkudata(L, 1, LU_TICKET_MT); for (lu_res_t *r = lu_get(L)->res; r; r = r->next) if (r->id == id && !r->dead) return r; return NULL; }
static int l_stop(lua_State *L) { lu_res_t *r = ticket(L); if (r) { res_kill(r); lu_sweep(lu_get(L)); } return 0; }
static int l_play(lua_State *L)
{
    lu_res_t *r = ticket(L); if (!r || !r->timeline) return luaL_error(L, "时间线已经停掉了");
    lv_anim_timeline_pause(r->timeline); lv_anim_timeline_set_progress(r->timeline, 0); lv_anim_timeline_start(r->timeline); return 0;
}
/* From now on: a full period first, then beat by beat. */
static void tempo(lu_res_t *r) { r->due = lv_tick_get() + r->period; lv_timer_set_period(r->timer, r->period); lv_timer_reset(r->timer); }
static void on_timer(lv_timer_t *t)
{
    lu_res_t *r = lv_timer_get_user_data(t); lua_ui_t *ui = r->ui;
    if (!ui->holder || ui->fault || ui->closing || !lua_checkstack(ui->L, 6)) return;
    if (lu_later(ui)) { lv_timer_ready(t); return; } /* due as soon as the script is free */
    if (!r->once) { /* the next beat counts from when this one was due, not from when it came: lateness does not add up, missed beats are gone */
        const uint32_t now = lv_tick_get(); const int32_t late = (int32_t)(now - r->due); r->due += ((late > 0 ? (uint32_t)late : 0) / r->period + 1) * r->period;
        lv_timer_set_period(t, r->due - now); lv_timer_reset(t);
    }
    lua_rawgeti(ui->L, LUA_REGISTRYINDEX, r->ref); lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ui->ui_ref);
    lu_node_t *owner = lu_owner(ui, r->owner); if (r->once) res_kill(r);
    lu_run(ui, 1, false); lu_owner_back(ui, owner); lu_sweep(ui);
}
static int add_timer(lua_State *L, bool once)
{
    lua_ui_t *ui = lu_get(L); const double ms = lu_node_num(L, 1, "毫秒"); luaL_checktype(L, 2, LUA_TFUNCTION);
    if (ui->timers >= 16) return luaL_error(L, "定时器最多 16 个");
    lu_res_t *r = lu_node_res_new(L, RES_TIMER, ui->owner); r->once = once; lua_pushvalue(L, 2); r->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    r->period = (uint32_t)(ms < 50 ? 50 : ms); r->timer = lv_timer_create(on_timer, r->period, r); if (!r->timer) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够"); tempo(r); return lu_node_push_ticket(L, r->id);
}
/* The end of a method that may have taken long: if the turn is over, the script
 * goes on after it in the next one. Half of its changes are made, so the screen
 * keeps the last picture until it is through. */
static int rested(lua_State *L, int status, lua_KContext results) { (void)L; (void)status; return (int)results; }
int lu_node_rest(lua_State *L, int results)
{
    lua_ui_t *ui = lu_get(L); if (!lua_isyieldable(L) || !lu_turn_over(ui)) return results;
    ui->torn = true; return lua_yieldk(L, 0, results, rested);
}
/* The same after describing a node. A long page is many descriptions in a row
 * before the first object is made. Nothing on the screen has changed by it. */
static int breathe(lua_State *L, int results) { return lua_isyieldable(L) && lu_turn_over(lu_get(L)) ? lua_yieldk(L, 0, results, rested) : results; }
static void hold_anim(void *var, bool paused) { lv_anim_t *a = lv_anim_get(var, NULL); if (a) { if (paused) lv_anim_pause(a); else lv_anim_resume(a); } }
void lu_pause(lua_ui_t *ui, bool paused)
{
    for (lu_res_t *r = ui->res; r; r = r->next) {
        if (r->dead) continue;
        if (r->timer) { if (paused) lv_timer_pause(r->timer); else { tempo(r); lv_timer_resume(r->timer); } } /* a full period again, no burst */
        if (r->timeline) hold_anim(r->timeline, paused); /* its own pause would make a loop restart from here */
    }
    lua_State *L = ui->L; if (!lua_checkstack(L, 4)) return;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->nodes_ref); const int t = lua_gettop(L);
    for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
        lu_node_t *n = lua_touserdata(L, -1); for (int p = 0; p < AP_N; ++p) hold_anim(&n->anim_key[p], paused);
        if (n->player && n->obj && !n->halted) ui->host.clips->pause(n->player, paused);
        if (n->pager) { if (paused) lv_timer_pause(n->pager); else lv_timer_resume(n->pager); }
    }
    lua_settop(L, t - 1); if (!paused && ui->busy) lu_hold_new(ui, true); /* these wait for something else */
}
/* Whatever a callback starts, starts when it is over: things meant to move
 * together do, and nobody misses the beginning. */
void lu_hold_new(lua_ui_t *ui, bool hold)
{
    const bool spread = hold || ui->turns; /* else nothing was held */
    for (lu_node_t *n = ui->fresh, *next; n; n = next) {
        next = n->fresh_next; for (int p = 0; spread && p < AP_N; ++p) if (n->fresh >> p & 1) hold_anim(&n->anim_key[p], hold);
        if (spread && n->fresh >> AP_N & 1 && n->obj && !n->halted) ui->host.clips->pause(n->player, hold);
        if (!hold) { n->fresh = 0; n->fresh_next = NULL; }
    }
    if (!hold) ui->fresh = NULL;
    for (lu_res_t *r = ui->res; spread && r; r = r->next) {
        if (r->dead || r->id <= ui->first_id) continue;
        if (r->timeline) hold_anim(r->timeline, hold);
        if (r->timer && !hold) tempo(r);
    }
}
static void fresh_forget(lu_node_t *n)
{
    if (!n->fresh) return;
    for (lu_node_t **p = &n->ui->fresh; *p; p = &(*p)->fresh_next) if (*p == n) { *p = n->fresh_next; break; }
    n->fresh = 0; n->fresh_next = NULL;
}
int lu_after(lua_State *L) { return add_timer(L, true); }
int lu_every(lua_State *L) { return add_timer(L, false); }
/* ---- bindings ---- */
int lu_bind(lua_State *L)
{
    lua_settop(L, 2); lu_bind_t *b = lua_newuserdatauv(L, sizeof *b, 1); *b = (lu_bind_t){0}; luaL_setmetatable(L, LU_BIND_MT);
    const bool many = lua_type(L, 1) == LUA_TTABLE; const int n = many ? (int)lua_rawlen(L, 1) : 1;
    luaL_argcheck(L, n >= 1 && n <= LU_BIND_PATHS, 1, "一次绑定 1 到 4 个状态");
    for (int i = 0; i < n; ++i) {
        if (many) lua_rawgeti(L, 1, i + 1); else lua_pushvalue(L, 1);
        const char *s = luaL_checkstring(L, -1); const int k = lu_state_find(s); lu_state_check(L, k, s); b->path[b->n++] = (uint8_t)k; lua_pop(L, 1);
    }
    if (!lua_isnoneornil(L, 2)) {
        b->mode = lua_type(L, 2) == LUA_TTABLE ? 1 : 2; if (b->mode == 2) luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2); lua_setiuservalue(L, -2, 1);
    } else if (n > 1) return luaL_error(L, "绑定多个状态时要给一个函数");
    return 1;
}
static bool bind_changed(const lua_ui_t *ui, const lu_bind_t *b) { for (int i = 0; i < b->n; ++i) if (lu_state_changed(ui, b->path[i])) return true; return false; }
/* A new node gets 5 to 30 styles in a row: LVGL refreshes it once at the end. */
static void quiet(lua_ui_t *ui, bool on) { ui->quiet = on; lv_obj_enable_style_refresh(!on); }
/* Push the bound value; bind userdata at index i (absolute). */
static void bind_eval(lua_State *L, int i)
{
    lua_ui_t *ui = lu_get(L); const lu_bind_t *b = lua_touserdata(L, i); lu_charge(L, 20);
    if (!b->mode) { lu_state_push(L, &ui->now, b->path[0]); return; }
    lua_getiuservalue(L, i, 1);
    if (b->mode == 1) {
        lu_state_push(L, &ui->now, b->path[0]);
        if (lua_rawget(L, -2) == LUA_TNIL) { lua_pop(L, 1); lua_pushliteral(L, "_"); lua_rawget(L, -2); }
        lua_remove(L, -2); return;
    }
    for (int k = 0; k < b->n; ++k) lu_state_push(L, &ui->now, b->path[k]);
    /* The script's own code again: its time counts, and what it sets elsewhere must show. */
    const int32_t line = ui->line; const bool native = ui->native, still = ui->quiet; ui->line = 0; if (native) lu_native(L, false); if (still) quiet(ui, false);
    lu_nest(L); lua_call(L, b->n, 1); --ui->nest; ui->line = line; if (native) lu_native(L, true); if (still) quiet(ui, true);
}
int lu_watch(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); const char *s = luaL_checkstring(L, 1); const int k = lu_state_find(s); lu_state_check(L, k, s); luaL_checktype(L, 2, LUA_TFUNCTION);
    lu_res_t *r = lu_node_res_new(L, RES_WATCH, ui->owner); r->prop = (uint8_t)k; lua_pushvalue(L, 2); r->ref = luaL_ref(L, LUA_REGISTRYINDEX); return lu_node_push_ticket(L, r->id);
}
/* Runs as the body of co. Every callback in it may take several turns, so this
 * goes on from resource at (its result is not needed); walking keeps the list. */
int lu_refresh(lua_State *L, int status, lua_KContext at)
{
    enum { UPDATE = RES_BIND + 1 }; (void)status; lua_ui_t *ui = lu_get(L); lu_res_t *r = (lu_res_t *)at; lua_settop(L, 0);
    if (r && ui->pass == UPDATE) return 0;
    if (r) r = r->next; else { luaL_checkstack(L, 10, NULL); ui->last_id = ui->next_id; ui->pass = RES_WATCH; r = ui->res; }
    for (;; r = ui->res) {
        for (; r; r = r->next) {
            if (r->dead || r->type != ui->pass || r->id > ui->last_id) continue;
            if (ui->pass == RES_WATCH) {
                if (!lu_state_changed(ui, r->prop)) continue;
                ui->owner = r->owner; lua_rawgeti(L, LUA_REGISTRYINDEX, r->ref); lu_state_push(L, &ui->now, r->prop);
                if (ui->has_old) lu_state_push(L, &ui->old, r->prop); else lua_pushnil(L);
                lua_callk(L, 2, 0, (lua_KContext)r, lu_refresh); continue;
            }
            lua_rawgeti(L, LUA_REGISTRYINDEX, r->ref); if (!bind_changed(ui, lua_touserdata(L, -1))) { lua_settop(L, 0); continue; }
            ui->owner = r->owner; bind_eval(L, 1);
            if (!r->dead && r->node->obj) {
                const bool is_nil = lua_isnil(L, 2);
                if (is_nil) lua_pushlightuserdata(L, r); else lua_pushvalue(L, 2);
                lua_rawgeti(L, LUA_REGISTRYINDEX, r->last_ref);
                if (!lua_rawequal(L, -1, -2)) {
                    lua_pop(L, 1);
                    lua_rawseti(L, LUA_REGISTRYINDEX, r->last_ref);
                    if (!is_nil) lu_node_apply(L, r->node, r->prop, 2, r->selector);
                }
            }
            lua_settop(L, 0); if (lua_isyieldable(L) && lu_turn_over(ui)) { ui->torn = true; return lua_yieldk(L, 0, (lua_KContext)r, lu_refresh); }
        }
        if (ui->pass++ == RES_BIND) break;
    }
    ui->owner = NULL; lua_rawgeti(L, LUA_REGISTRYINDEX, ui->app_ref); if (lua_getfield(L, -1, "update") == LUA_TNIL) return 0;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_rawgeti(L, LUA_REGISTRYINDEX, ui->now_ref); if (ui->has_old) lua_rawgeti(L, LUA_REGISTRYINDEX, ui->old_ref); else lua_pushnil(L);
    lua_callk(L, 3, 0, (lua_KContext)ui, lu_refresh); return 0;
}
void lu_node_add_binding(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s)
{
    if (p == P_ANIM || p == P_PRESSED || (p >= P_ON_LONG && p <= P_ON_TAP) || p == P_START) luaL_error(L, "%s 不能绑定状态", lu_node_prop_names[p]);
    for (lu_res_t *o = n->ui->res; o; o = o->next) if (!o->dead && o->type == RES_BIND && o->node == n && o->prop == p && o->selector == s) res_kill(o);
    lu_res_t *r = lu_node_res_new(L, RES_BIND, n->page); r->node = n; r->prop = (uint8_t)p; r->selector = s; lua_pushvalue(L, v); r->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lu_node_t *owner = lu_owner(n->ui, n->page); bind_eval(L, v); lu_owner_back(n->ui, owner); if (!n->obj) luaL_error(L, "绑定的函数把自己这个节点删掉了");
    lua_pushvalue(L, -1); if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushlightuserdata(L, r); } /* luaL_ref(nil) has no slot */
    r->last_ref = luaL_ref(L, LUA_REGISTRYINDEX); if (!lua_isnil(L, -1)) lu_node_apply(L, n, p, lua_gettop(L), s); lua_pop(L, 1);
}
/* ---- events ---- */
static void drop(lu_node_t *n);
static void on_delete(lu_node_t *n)
{
    lua_ui_t *ui = n->ui; lu_node_stop_anims(n); if (n->pager) lv_timer_delete(n->pager);
    n->pager = NULL; n->obj = n->label = NULL; n->current = NULL; lu_drop_node(ui, n); if (n->is_page) lu_drop_owned(ui, n);
    if (n->kind != LU_KIND_LINE && n->kind != LU_KIND_SPRITE) for (int i = 0; n->data && i < n->image_count; ++i) lv_image_cache_drop(&n->images[i]);
    if (n->tile) lv_image_cache_drop(n->tile);
    if (n->unwrapped && ui->unwrapped) --ui->unwrapped;
    lu_free(ui, n->tile); lu_free(ui, n->raw); n->tile = NULL; n->raw = NULL;
    lu_free(ui, n->data); lu_free(ui, n->grad[0]); lu_free(ui, n->grad[1]); n->data = NULL; n->grad[0] = n->grad[1] = NULL; n->images = NULL; n->image_count = 0; ui->graphics -= n->charge; n->charge = 0; --ui->nodes;
    if (ui->touch == n) ui->touch = NULL;
    if (ui->held == n) { ui->held = NULL; ui->late = n; }
    lu_focus_on_delete(ui, n);
    fresh_forget(n); if (ui->owner == n) ui->owner = NULL; if (ui->job.owner == n) ui->job.owner = NULL;
    drop(n);
}
static void forget(lu_node_t *n)
{
    lua_ui_t *ui = n->ui;
    for (int i = 0; i < LU_EV_N; ++i) { luaL_unref(ui->L, LUA_REGISTRYINDEX, n->cb[i]); n->cb[i] = LUA_NOREF; }
    luaL_unref(ui->L, LUA_REGISTRYINDEX, n->page_ref); n->page_ref = LUA_NOREF;
    if (lua_checkstack(ui->L, 3)) { lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ui->nodes_ref); lua_pushnil(ui->L); lua_rawsetp(ui->L, -2, n); lua_pop(ui->L, 1); }
}
/* A removed node goes when nobody has to tell the script about it any more. */
static void drop(lu_node_t *n) { if (!n->obj && !n->waits && n->ui->late != n && !n->ui->closing) forget(n); }
static int post_name(lua_State *L) { return lu_post(L, 1); }
static bool fire(lu_node_t *n, int e)
{
    lua_ui_t *ui = n->ui; lua_State *L = ui->L; if (n->cb[e] == LUA_NOREF || !lua_checkstack(L, 8)) return true;
    const int top = lua_gettop(L); push_node(L, n); /* keeps n alive if the callback removes it */
    lua_rawgeti(L, LUA_REGISTRYINDEX, n->cb[e]); lu_node_t *owner = lu_owner(ui, n->obj ? n->page : NULL); ui->pressed = true; bool over; /* a removed node: that page may be gone too */
    if (lua_type(L, -1) == LUA_TSTRING) { lua_pushcfunction(L, post_name); lua_insert(L, -2); over = lu_run(ui, 1, true); }
    else { lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_pushvalue(L, top + 1); over = lu_run(ui, 2, true); }
    ui->pressed = false; lu_owner_back(ui, owner); lua_settop(L, top); return over;
}
void lu_heard(lua_ui_t *ui) { if (!ui->held && !ui->job.heard && (!ui->keys || ui->mic_focus)) { ui->mic = 0; ui->mic_focus = false; } } /* its choice stands; another release may still be half told */
void lu_late(lua_ui_t *ui)
{
    lu_node_t *n = ui->late; if (!n) return;
    ui->late = NULL; const bool heard = !ui->fault && n->cb[LU_EV_RELEASE] != LUA_NOREF;
    if (heard && !fire(n, LU_EV_RELEASE)) ui->job.heard = true;
    else if (heard) { if (!ui->keys || ui->mic_focus) { ui->mic = 0; ui->mic_focus = false; } }
    else if (!ui->keys || ui->mic_focus) lu_mic_off(ui); /* nobody wrote what a release means: close it */
    drop(n);
}
/* Press, long and release come as a set: who did not hear the first does not hear the others. */
static bool in_set(const lu_node_t *n) { return n->cb[LU_EV_PRESS] != LUA_NOREF || n->cb[LU_EV_RELEASE] != LUA_NOREF; }
static void node_now(lu_node_t *n, int e)
{
    lua_ui_t *ui = n->ui; if (ui->held != n && (e == LU_EV_RELEASE || (e == LU_EV_LONG && in_set(n)))) return;
    if (e == LU_EV_PRESS) { ui->press = lu_gens(&ui->now); ui->held = n; } else if (e == LU_EV_RELEASE) ui->held = NULL;
    const bool heard = n->cb[LU_EV_RELEASE] != LUA_NOREF, over = fire(n, e); if (e != LU_EV_RELEASE) return;
    if (!over) ui->job.heard = true; else if (heard) lu_heard(ui); else if (!ui->held && (!ui->keys || ui->mic_focus)) lu_mic_off(ui); /* nobody wrote what a release means: close it */
}
void lu_node_key_event(lu_node_t *n, int e) { node_now(n, e); }

/* ---- while a callback is half done ---- */
/* Hanging up or letting go of the talk button need not wait when no script code
 * is involved and nothing before it could still post an action. */
static bool at_once(const lu_node_t *n, int e)
{
    lua_ui_t *ui = n->ui; if (ui->late || (ui->busy && ui->job.gesture)) return false;
    for (int i = 0; i < ui->wait_n; ++i) if (ui->waits[(ui->wait_at + i) % LU_WAITS].what != LU_WAIT_DONE) return false;
    if (n->cb[e] == LUA_NOREF) return true;
    if (!lua_checkstack(ui->L, 2)) return false;
    const bool plain = lua_rawgeti(ui->L, LUA_REGISTRYINDEX, n->cb[e]) == LUA_TSTRING; lua_pop(ui->L, 1); return plain;
}
bool lu_wait(lua_ui_t *ui, int what, int a, int b, lu_node_t *n)
{
    const int room = what == LU_WAIT_DONE ? LU_WAITS - LU_WAITS_HANDS : LU_WAITS; if (n) ++n->waits;
    while (ui->wait_n >= room && !ui->fault) lu_step(ui); /* full: catch up here and now rather than lose one */
    if (ui->fault) { if (n) { --n->waits; drop(n); } return false; }
    lu_wait_t *w = &ui->waits[(ui->wait_at + ui->wait_n++) % LU_WAITS]; *w = (lu_wait_t){.what = (uint8_t)what, .n = n};
    if (what == LU_WAIT_DONE) w->fn = a; else { w->key = (uint8_t)a; w->event = (uint8_t)b; }
    lv_timer_resume(ui->worker); return true;
}
void lu_next(lua_ui_t *ui)
{
    const lu_wait_t w = ui->waits[ui->wait_at]; ui->wait_at = (uint8_t)((ui->wait_at + 1) % LU_WAITS); --ui->wait_n;
    if (w.what == LU_WAIT_KEY) { lu_key(ui, w.key, w.event); return; }
    lu_node_t *n = w.n;
    if (w.what == LU_WAIT_DONE) { if (!lu_node_left(n)) lu_node_done_now(n, w.fn); luaL_unref(ui->L, LUA_REGISTRYINDEX, w.fn); }
    else if (lu_node_left(n) && w.what == LU_EV_PRESS) ui->press = lu_gens(&ui->now); /* the page went before the script heard of the press: no press, no release */
    else node_now(n, w.what); /* a tap counts, the button was there when the finger met it */
    --n->waits; drop(n);
}
void lu_cut(lua_ui_t *ui)
{
    lu_wait_t keep[LU_WAITS]; int k = 0;
    for (int i = 0; i < ui->wait_n; ++i) {
        const lu_wait_t w = ui->waits[(ui->wait_at + i) % LU_WAITS]; if (w.what == LU_WAIT_DONE) { keep[k++] = w; continue; }
        if (!w.n) continue;
        if (w.n->obj) lv_obj_remove_state(w.n->obj, LV_STATE_PRESSED);
        --w.n->waits; drop(w.n);
    }
    memcpy(ui->waits, keep, sizeof keep[0] * (size_t)k); ui->wait_at = 0; ui->wait_n = (uint8_t)k; ui->touch = NULL; lu_focus_release_held(ui);
    if (ui->held) { if (at_once(ui->held, LU_EV_RELEASE)) node_now(ui->held, LU_EV_RELEASE); else lu_wait(ui, LU_EV_RELEASE, 0, 0, ui->held); }
    for (int i = 0; i < LUA_UI_KEYS; ++i) if (ui->keys >> i & 1) lu_wait(ui, LU_WAIT_KEY, i, LUA_UI_KEY_RELEASE, NULL);
}
/* A blurred corner takes (blur + radius)^2 * 2 bytes from LVGL's heap for each
 * draw. LVGL halts when that fails, so a big round thing gets a thinner blur
 * and a huge one gets no shadow. The radius here depends on the final size. */
static void on_draw(lv_event_t *ev)
{
    lv_draw_task_t *t = lv_event_get_draw_task(ev); if (!t) return;
    lu_node_t *n = lv_event_get_user_data(ev); if (n->kind == LU_KIND_SPRITE && n->data && lv_draw_task_get_type(t) == LV_DRAW_TASK_TYPE_IMAGE) lu_node_cells_turn(n, t);
    if (lv_draw_task_get_type(t) != LV_DRAW_TASK_TYPE_BOX_SHADOW) return;
    lv_draw_box_shadow_dsc_t *d = lv_draw_task_get_draw_dsc(t); lv_area_t a; lv_obj_get_coords(lv_event_get_target_obj(ev), &a);
    const int32_t w = lv_area_get_width(&a), h = lv_area_get_height(&a), side = LV_MAX(0, LV_MIN(w, h) + 2 * d->spread), r = LV_MIN(d->radius, side / 2);
    if (r + d->width <= CORNER) return;
    if (r > CORNER - 8) d->ofs_x = 1 << 24; /* off the clip area: LVGL returns before it allocates */ else d->width = CORNER - r;
}
/* A turned, resized or corner-clipped node is drawn on a buffer of its own that
 * covers the node before the transform: a tall page shown small takes megabytes.
 * LVGL waits for that memory in an endless loop. So ask first, for all buffers
 * this one is nested in as well, and leave the node out when there is none. */
static bool layer_fits(const lv_layer_t *layer, uint64_t bytes)
{
    for (const lv_layer_t *l = layer; l && !l->draw_buf; l = l->parent) bytes += (uint64_t)lv_area_get_height(&l->buf_area) * lv_draw_buf_width_to_stride(lv_area_get_width(&l->buf_area), l->color_format);
    if (!bytes) return true;
    enum { WIDTH = 1024, SPARE = 4 }; /* rows; LVGL also needs a little for the drawing itself */
    const uint64_t rows = bytes / (WIDTH * 4) + SPARE; if (rows > UINT16_MAX) return false;
    lv_draw_buf_t *b = lv_draw_buf_create(WIDTH, (uint32_t)rows, LV_COLOR_FORMAT_ARGB8888, 0); if (!b) return false;
    lv_draw_buf_destroy(b); return true;
}
void lu_node_on_main(lv_event_t *ev)
{
    lu_node_t *n = lv_event_get_user_data(ev); lv_obj_t *o = n->obj; lv_layer_t *layer = lv_event_get_layer(ev); if (lv_event_get_target(ev) != o || !layer) return;
    const bool flat = lv_obj_get_style_transform_scale_x(o, 0) <= 1 || lv_obj_get_style_transform_scale_y(o, 0) <= 1; /* 1/256 stands for 0: nothing to see */
    uint64_t corners = 0; lv_area_t a; lv_obj_get_coords(o, &a);
    if (lv_obj_get_style_clip_corner(o, 0)) { const int32_t r = LV_MIN(lv_obj_get_style_radius(o, 0), LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a)) / 2); if (r > 0 && lv_area_intersect(&a, &a, &layer->_clip_area)) corners = (uint64_t)lv_area_get_width(&a) * (uint32_t)LV_MIN(r, lv_area_get_height(&a)) * 4; }
    if (!flat && layer_fits(layer, corners)) return;
    layer->_clip_area = (lv_area_t){0, 0, -1, -1}; lv_event_stop_processing(ev); /* no background, no children: LVGL takes no buffer for a layer nothing was drawn on */
    if (flat || n->told || !n->ui->host.log) return;
    char line[200]; n->told = true; snprintf(line, sizeof line, "%s:%d: 转动、缩放或圆角裁剪要的画面内存放不下，这个节点先不画", n->ui->file, (int)n->line); n->ui->host.log(n->ui->host.ctx, line);
}
static void on_event(lv_event_t *ev)
{
    lu_node_t *n = lv_event_get_user_data(ev); const lv_event_code_t c = lv_event_get_code(ev);
    if (lv_event_get_target(ev) != n->obj) return;
    if (c == LV_EVENT_DELETE) { on_delete(n); return; }
    if (c == LV_EVENT_DRAW_TASK_ADDED) { on_draw(ev); return; }
    if (c == LV_EVENT_REFR_EXT_DRAW_SIZE) { if (n->kind == LU_KIND_SPRITE) lv_event_set_ext_draw_size(ev, *(int32_t *)lv_event_get_param(ev) + 1); /* LVGL rounds the corners of a turned image */ if (n->spill > 0) lv_event_set_ext_draw_size(ev, n->spill); return; }
    lua_ui_t *ui = n->ui; if (ui->fault || ui->closing || (n->page && n->page->leaving)) return;
    if (!ui->host.touch) return;
    /* LVGL also counts a long press for, and releases, whatever the finger slid onto or what came to light under it. Nobody pressed that. */
    const bool ends = c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST;
    if (c == LV_EVENT_PRESSED) ui->touch = n; else if ((ends || c == LV_EVENT_LONG_PRESSED) && ui->touch != n) return;
    if (ends) ui->touch = NULL;
    if (n->slides && !n->taps && (c == LV_EVENT_CLICKED || c == LV_EVENT_SHORT_CLICKED || c == LV_EVENT_LONG_PRESSED)) { /* not a scroll after all: the tap is for what the box lies in, never for what lies behind it */
        lv_obj_t *o = n->obj; while (n && !n->taps) { o = lv_obj_get_parent(o); n = o && o != ui->holder ? lv_obj_get_user_data(o) : NULL; }
        if (!n) return;
    }
    int e;
    switch (c) {
    case LV_EVENT_SIZE_CHANGED:
        if (n->label && n->label != n->obj && !n->unwrapped) { const int32_t w = lv_obj_get_width(n->obj); if (w != n->view_w) { n->view_w = (int16_t)w; lu_node_wrap_later(n); } lu_node_page_fit(n); }
        if (n->grad[0]) lu_node_dither(n);
        if (n->taps) { const int32_t need = ui->h >= 400 ? 64 : 44, w = lv_obj_get_width(n->obj), h = lv_obj_get_height(n->obj), low = w < h ? w : h; lv_obj_set_ext_click_area(n->obj, low < need ? (need - low + 1) / 2 : 0); }
        return;
    case LV_EVENT_PRESSED: e = LU_EV_PRESS; break;
    case LV_EVENT_CLICKED: if (n->cb[LU_EV_LONG] != LUA_NOREF) return; e = LU_EV_TAP; break;
    case LV_EVENT_SHORT_CLICKED: if (n->cb[LU_EV_LONG] == LUA_NOREF) return; e = LU_EV_TAP; break;
    case LV_EVENT_LONG_PRESSED: e = LU_EV_LONG; break;
    case LV_EVENT_RELEASED: case LV_EVENT_PRESS_LOST: e = LU_EV_RELEASE; break;
    default: return;
    }
    if ((e == LU_EV_TAP || e == LU_EV_LONG) && n->cb[e] == LUA_NOREF) return;
    if (lu_later(ui) && !at_once(n, e)) lu_wait(ui, e, 0, 0, n); else node_now(n, e);
}

/* ---- build ---- */
static lu_node_t *new_node(lua_State *L, uint8_t kind)
{
    lu_node_t *n = lua_newuserdatauv(L, sizeof *n, 1); memset(n, 0, sizeof *n); n->ui = lu_get(L); n->kind = kind; n->scale_x = n->scale_y = 256; n->arc_to = 3600; n->pivot_x = n->pivot_y = 50; n->page_ref = LUA_NOREF;
    for (int i = 0; i < AP_N; ++i) n->anim_key[i] = (uint8_t)i;
    for (int i = 0; i < LU_EV_N; ++i) n->cb[i] = LUA_NOREF;
    luaL_setmetatable(L, LU_NODE_MT); return n;
}
static int l_make(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); lua_settop(L, 1); lu_charge(L, 10); lua_Debug d; const bool at = lua_getstack(L, 1, &d) && lua_getinfo(L, "l", &d);
    lu_node_t *n = new_node(L, (uint8_t)lua_tointeger(L, lua_upvalueindex(1))); n->line = at && d.currentline > 0 ? d.currentline : 0;
    lua_pushvalue(L, 1); lua_setiuservalue(L, -2, 1); return breathe(L, 1);
}
/* Clip finished or was replaced. The callback is kept in the node's own table by clip name. */
static void clip_done(void *user, const char *clip, bool completed)
{
    lu_node_t *n = user; lua_ui_t *ui = n->ui; if (ui->fault || ui->closing || lu_node_left(n)) return;
    char name[32]; if (lu_later(ui)) { lv_strlcpy(name, clip, sizeof name); clip = name; while (lu_later(ui) && !ui->fault) lu_step(ui); if (ui->fault || lu_node_left(n)) return; } /* rare, and the function is found by name: catch up first */
    lua_State *L = ui->L; if (!lua_checkstack(L, 10)) return;
    const int top = lua_gettop(L); push_node(L, n); if (lua_getiuservalue(L, -1, 1) != LUA_TTABLE) { lua_settop(L, top); return; }
    for (lua_pushnil(L); lua_next(L, top + 2); lua_pop(L, 1)) if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TFUNCTION && !strcmp(lua_tostring(L, -2), clip)) break;
    if (lua_gettop(L) < top + 4) { lua_settop(L, top); return; }
    lua_pushvalue(L, -2); lua_pushnil(L); lua_rawset(L, top + 2); /* once; clears an existing key, no allocation */
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_pushvalue(L, top + 1); lua_pushboolean(L, completed);
    lu_node_t *owner = lu_owner(ui, n->page); lu_run(ui, 3, false); lu_owner_back(ui, owner); lua_settop(L, top);
}
static int clip_play(lua_State *L, bool queue)
{
    lu_node_t *n = lu_node_check(L, 1); if (n->kind != LU_KIND_CLIP) return luaL_error(L, "只有 ui.clip 能播片段"); const char *clip = luaL_checkstring(L, 2); bool loop = false, now = false; lua_settop(L, 3);
    if (!n->built) return luaL_error(L, "这个节点还没放到页面上");
    if (!n->obj) return 0;
    if (!lua_isnil(L, 3)) { luaL_checktype(L, 3, LUA_TTABLE); if (lu_node_field(L, 3, "loop")) { loop = lua_toboolean(L, -1); lua_pop(L, 1); } if (lu_node_field(L, 3, "now")) { now = lua_toboolean(L, -1); lua_pop(L, 1); } }
    lu_charge(L, 100); if (!n->ui->host.clips->play(n->player, clip, loop, now, queue)) return luaL_error(L, "片段 \"%s\" 播不了：没有这个片段，或者排队超过 4 个", clip);
    if (!n->obj) return 0; /* the old clip's callback removed this node */
    lu_node_fresh(n, AP_N);
    lua_getiuservalue(L, 1, 1); lua_pushvalue(L, 2); if (lua_isnil(L, 3) || !lu_node_field(L, 3, "done")) lua_pushnil(L); else luaL_checktype(L, -1, LUA_TFUNCTION);
    lua_rawset(L, -3); lua_settop(L, 1); return 1;
}
static int n_play(lua_State *L) { return clip_play(L, false); }
static int n_queue(lua_State *L) { return clip_play(L, true); }
static int n_pause(lua_State *L) { lu_node_t *n = lu_node_check(L, 1); if (n->kind != LU_KIND_CLIP) return luaL_error(L, "只有 ui.clip 能暂停"); n->halted = lua_gettop(L) < 2 || lua_toboolean(L, 2); if (n->obj) n->ui->host.clips->pause(n->player, n->halted); lua_settop(L, 1); return 1; }
/* Building is a loop over open frames on the Lua stack, not a recursion, so it
 * can stop after any node and go on in a later turn. A frame has three slots:
 * the node, or false for a list made by a loop; its table; the next index. */
enum { FRAME = 3, LISTS = 8 };
static void open_page(lua_State *L, int pages, int name, lua_KFunction then, lua_KContext line);
/* Make the object of the node at ni and leave its description on the stack. */
static void begin(lua_State *L, int ni, lu_node_t *page, lv_obj_t *parent)
{
    luaL_checkstack(L, 14, "嵌套太深"); lu_node_t *n = lu_node_check(L, ni); lua_ui_t *ui = n->ui; ui->line = n->line;
    if (n->built) luaL_error(L, "同一个节点只能放一次");
    lu_node_t *up = lv_obj_get_user_data(parent); n->deep = (uint8_t)(up ? up->deep + 1 : 1); if (n->deep > DEEP) luaL_error(L, "节点套节点最多 %d 层", (int)DEEP);
    n->rig = up && up->kind == LU_KIND_RIG ? up : NULL;
    if (ui->nodes >= LUA_UI_NODES_MAX) lu_fail(L, LUA_UI_NODES, "节点超过 %d 个", (int)LUA_UI_NODES_MAX);
    lua_getiuservalue(L, ni, 1); const int t = lua_gettop(L); lu_charge(L, 80); lu_native(L, true); ++ui->turn_nodes;
    static const uint16_t cost[] = {350, 420, 350, 350, 350, 350, 350, 440, 350, 350, 350}; /* LVGL heap per object, see tests */
    void *probe = lu_alloc(L, cost[n->kind]); lu_free(ui, probe); n->charge = cost[n->kind]; ui->graphics += n->charge; ++ui->nodes; if (ui->nodes > ui->stats.nodes_peak) ui->stats.nodes_peak = ui->nodes;
    bool paging = false; if (n->kind == LU_KIND_TEXT) { paging = lu_node_field(L, t, "page_ms"); if (paging) lua_pop(L, 1); }
    if (n->rig && !lu_node_is_image(n) && n->kind != LU_KIND_RIG) luaL_error(L, "ui.rig 里只能放图片、图标、像素画、矢量图、片段和 ui.rig");
    uint32_t bytes = 0;
    if (n->kind == LU_KIND_CLIP) {
        if (!ui->host.clips) luaL_error(L, "这块固件没有片段播放器");
        lua_rawgeti(L, t, 1); const char *name = luaL_checkstring(L, -1); n->obj = ui->host.clips->create(ui->host.ctx, parent, name, clip_done, n, &n->player, &bytes);
        if (!n->obj) luaL_error(L, "打不开片段包 \"%s\"", name);
        lua_pop(L, 1);
    }
    lv_obj_t *o = n->obj ? n->obj : n->kind == LU_KIND_TEXT && !paging ? lv_label_create(parent) : lu_node_is_image(n) ? lv_image_create(parent) : n->kind == LU_KIND_ARC ? lv_arc_create(parent) : n->kind == LU_KIND_LINE ? lv_line_create(parent) : lv_obj_create(parent);
    if (!o) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够");
    lv_obj_remove_style_all(o); quiet(ui, true); lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_GESTURE_BUBBLE); lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    n->obj = o; n->built = true; n->page = page; lv_obj_add_event_cb(o, on_event, LV_EVENT_ALL, n); lv_obj_set_user_data(o, n);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->nodes_ref); lua_pushvalue(L, ni); lua_rawsetp(L, -2, n); lua_pop(L, 1);
    if (bytes) { n->charge += bytes; ui->graphics += bytes; probe = lu_alloc(L, 1); lu_free(ui, probe); } /* raises when the player broke the ceiling */
    switch (n->kind) {
    case LU_KIND_RIG: lv_obj_add_flag(o, LV_OBJ_FLAG_OVERFLOW_VISIBLE); if (!ui->poser) { ui->poser = lv_timer_create(lu_node_on_pose, 1, ui); } if (n->rig) lv_obj_set_flag(o, LV_OBJ_FLAG_IGNORE_LAYOUT, true); break;
    case LU_KIND_TEXT:
        n->label = paging ? lv_label_create(o) : o; if (!n->label) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够"); lv_label_set_text(n->label, "");
        if (paging) { lv_obj_remove_style_all(n->label); lv_obj_set_width(n->label, LV_PCT(100)); lu_node_set_style(n, LV_STYLE_WIDTH, LV_PCT(100), 0); if (!n->lines) n->lines = 3; }
        else if (lv_obj_get_style_width(parent, 0) != LV_SIZE_CONTENT) lu_node_set_style(n, LV_STYLE_MAX_WIDTH, LV_PCT(100), 0);
        lu_node_put_style(n, LV_STYLE_TEXT_FONT, (lv_style_value_t){.ptr = ui->host.font(ui->host.ctx, LUA_UI_FONT_BODY, ui->px)}, 0, false); break;
    case LU_KIND_ARC: lu_node_set_style(n, LV_STYLE_MAX_WIDTH, ROUND * 2, 0); lu_node_set_style(n, LV_STYLE_MAX_HEIGHT, ROUND * 2, 0); /* its rings are circles as large as the node */ lv_obj_set_size(o, 100, 100); lv_arc_set_rotation(o, 270); lu_node_set_style(n, LV_STYLE_ARC_WIDTH, 8, 0); lu_node_set_style(n, LV_STYLE_ARC_WIDTH, 8, LV_PART_INDICATOR); lu_node_set_style(n, LV_STYLE_ARC_OPA, 0, 0); lu_node_arc_refresh(n); break;
    case LU_KIND_LINE: lu_node_set_style(n, LV_STYLE_LINE_WIDTH, 2, 0); lu_node_set_style(n, LV_STYLE_LINE_ROUNDED, 1, 0); break;
    case LU_KIND_BOX: lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT); lu_node_set_style(n, LV_STYLE_TRANSFORM_PIVOT_X, LV_PCT(50), 0); lu_node_set_style(n, LV_STYLE_TRANSFORM_PIVOT_Y, LV_PCT(50), 0); break;
    case LU_KIND_PAGES: lv_obj_set_size(o, LV_PCT(100), LV_PCT(100)); break;
    default: lv_image_set_pivot(o, LV_PCT(50), LV_PCT(50)); break;
    }
    lu_node_apply_table(L, n, t); quiet(ui, false); lv_obj_refresh_style(o, LV_PART_ANY, LV_STYLE_PROP_ANY);
    if (n->kind == LU_KIND_RIG) {
        const int32_t w = lv_obj_get_style_width(o, 0), h = lv_obj_get_style_height(o, 0); if (LV_COORD_IS_SPEC(w) || LV_COORD_IS_SPEC(h) || w <= 0 || h <= 0) luaL_error(L, "ui.rig 的 w 和 h 要写像素");
        n->view_w = (int16_t)w; n->view_h = (int16_t)h; /* a nested bone only groups: it covers the outer rig and draws nothing */
        if (n->rig) { n->spill = n->rig->spill; lu_node_set_style(n, LV_STYLE_WIDTH, LV_PCT(100), 0); lu_node_set_style(n, LV_STYLE_HEIGHT, LV_PCT(100), 0); } else n->spill = (int16_t)(LV_MAX(w, h) * 2 / 5);
        lv_obj_refresh_ext_draw_size(o);
    }
    lu_native(L, false); lua_settop(L, t);
}
/* Its children are in place. The description is at ni + 1. */
static void finish(lua_State *L, int ni)
{
    lu_node_t *n = lua_touserdata(L, ni); const int t = ni + 1; lu_native(L, true);
    if (n->kind == LU_KIND_RIG && !n->rig) lu_node_pose_rig(n);
    if (n->kind == LU_KIND_CLIP) { lua_pushcfunction(L, n_play); lua_pushvalue(L, ni); if (lu_node_field(L, t, "play")) { lua_newtable(L); lua_pushvalue(L, -1); lua_setiuservalue(L, ni, 1); if (lu_node_field(L, t, "loop")) lua_setfield(L, -2, "loop"); lua_call(L, 3, 0); } else { lua_pop(L, 2); lua_newtable(L); lua_setiuservalue(L, ni, 1); } }
    if (lu_node_field(L, t, "anim")) { lu_node_apply(L, n, P_ANIM, lua_gettop(L), 0); lua_pop(L, 1); }
    if (n->kind != LU_KIND_PAGES && n->kind != LU_KIND_CLIP) { lua_pushnil(L); lua_setiuservalue(L, ni, 1); } /* the description is garbage now */
    if (n->is_page) { lu_node_t *pages = lv_obj_get_user_data(lv_obj_get_parent(n->obj)); pages->leaving = false; }
    lu_native(L, false);
}
/* The node on top of the stack becomes the last child of parent. One that can
 * have children stays open as a frame. */
static void put_in(lua_State *L, lu_node_t *page, lv_obj_t *parent)
{
    const int ni = lua_gettop(L); begin(L, ni, page, parent); const lu_node_t *n = lua_touserdata(L, ni);
    if (n->kind == LU_KIND_BOX || n->kind == LU_KIND_RIG || n->kind == LU_KIND_PAGES) lua_pushinteger(L, 1); else { finish(L, ni); lua_settop(L, ni - 1); }
}
/* Go on with the frames above base. False: the turn is over, there is more. */
static bool build_on(lua_State *L, int base)
{
    lua_ui_t *ui = lu_get(L); const int32_t line = ui->line;
    while (lua_gettop(L) > base) {
        if (lua_isyieldable(L) && lu_turn_over(ui)) { ui->line = 0; return false; }
        const int f = lua_gettop(L) - FRAME + 1; int k = f; while (!lua_toboolean(L, k)) k -= FRAME;
        lu_node_t *n = lua_touserdata(L, k); ui->line = n->line; if (!n->obj) luaL_error(L, "这个节点还没放完就被删掉了");
        const int i = (int)lua_tointeger(L, f + 2); lua_pushinteger(L, i + 1); lua_replace(L, f + 2);
        if (n->kind == LU_KIND_PAGES) { if (i == 1) { lua_getfield(L, f + 1, "start"); open_page(L, f, lua_gettop(L), NULL, 0); lua_remove(L, f + FRAME); continue; } }
        else if (i <= (int)lua_rawlen(L, f + 1)) {
            luaL_checkstack(L, 12, "嵌套太深"); const int type = lua_rawgeti(L, f + 1, i);
            if (type == LUA_TTABLE) { if ((f - k) / FRAME >= LISTS) luaL_error(L, "列表套列表最多 %d 层", (int)LISTS); lua_pushboolean(L, 0); lua_insert(L, -2); lua_pushinteger(L, 1); }
            else if (type == LUA_TNIL || type == LUA_TBOOLEAN) lua_pop(L, 1);
            else { if (!luaL_testudata(L, -1, LU_NODE_MT)) luaL_error(L, "第 %d 个子节点是 %s，不是 ui.box、ui.text 这类节点", i, luaL_typename(L, -1)); put_in(L, n->page, n->obj); }
            continue;
        }
        if (f == k) finish(L, f);
        lua_settop(L, f - 1);
    }
    ui->line = line; return true;
}
void lu_mount_root(lua_State *L, int ni) { const int base = lua_gettop(L); lua_pushvalue(L, ni); put_in(L, NULL, lu_get(L)->holder); build_on(L, base); }

/* ---- pages ---- */
enum { T_NONE, T_FADE, T_LEFT, T_RIGHT, T_UP, T_DOWN };
/* Call the function of the page named at index name and leave its root as an
 * open frame. While there is an old page the new one stays hidden, and the old
 * one goes on as if nothing had happened, except that its timers are gone.
 * The function may give way in the middle, then is where the work goes on;
 * without it the function runs in one go. Either way page_made() comes next and
 * takes back what lu_nest() counted. */
static void page_made(lua_State *L) /* fn, page, its table, the owner before, line of the function, name, what it returned */
{
    enum { FN = 6, TABLE = 4, OWNER = 3, LINE = 2, NAME = 1 }; const int r = lua_gettop(L); lua_ui_t *ui = lu_get(L); --ui->nest; ui->line = (int32_t)lua_tointeger(L, r - LINE);
    if (!luaL_testudata(L, r, LU_NODE_MT)) luaL_error(L, "页面 \"%s\" 的函数要返回一个节点", lua_tostring(L, r - NAME));
    lu_owner_back(ui, lua_touserdata(L, r - OWNER)); lua_rawseti(L, r - TABLE, 1); lua_settop(L, r - TABLE); lua_remove(L, r - FN); lua_pushinteger(L, 1);
}
static void open_page(lua_State *L, int pi, int name, lua_KFunction then, lua_KContext line)
{
    lu_node_t *n = lu_node_check(L, pi); lua_ui_t *ui = n->ui; const char *s = luaL_checkstring(L, name); const int fn = lua_gettop(L) + 1, wi = fn + 1; luaL_checkstack(L, 18, "嵌套太深");
    if (n->leaving) luaL_error(L, "搭页面的函数里不能再换页");
    lua_getiuservalue(L, pi, 1); if (lua_getfield(L, -1, s) != LUA_TFUNCTION) luaL_error(L, "没有页面 \"%s\"", s);
    lua_remove(L, fn); lu_node_t *old = n->current;
    if (old) { old->going = true; for (lu_res_t *r = ui->res; r; r = r->next) if (r->owner == old && r->type != RES_TIMELINE) res_kill(r); lu_sweep(ui); }
    n->leaving = true; lu_node_t *w = new_node(L, LU_KIND_BOX); lua_newtable(L); lua_setiuservalue(L, wi, 1);
    begin(L, wi, w, n->obj); w->is_page = true; lu_node_set_style(w, LV_STYLE_WIDTH, LV_PCT(100), 0); lu_node_set_style(w, LV_STYLE_HEIGHT, LV_PCT(100), 0);
    if (old) lv_obj_add_flag(w->obj, LV_OBJ_FLAG_HIDDEN); else ui->torn = true;
    n->current = w; lua_pushvalue(L, name); if (n->page_ref == LUA_NOREF) n->page_ref = luaL_ref(L, LUA_REGISTRYINDEX); else lua_rawseti(L, LUA_REGISTRYINDEX, n->page_ref);
    lua_pushlightuserdata(L, lu_owner(ui, w)); lua_pushvalue(L, fn); const int32_t at = lu_defined_at(L); lua_pop(L, 1); lua_pushinteger(L, at); lua_pushvalue(L, name);
    lu_nest(L); ui->line = 0; lua_pushvalue(L, fn); lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_callk(L, 1, 1, line, then); page_made(L);
}

/* ---- methods ---- */
static int n_set(lua_State *L)
{
    lu_node_t *n = lu_node_check(L, 1); luaL_checktype(L, 2, LUA_TTABLE); lua_settop(L, 2);
    if (!n->built) return luaL_error(L, "这个节点还没放到页面上");
    if (!n->obj) return 0; /* page already left */
    lu_native(L, true); lu_node_apply_table(L, n, 2); if (n->obj && lu_node_field(L, 2, "anim")) lu_node_apply(L, n, P_ANIM, lua_gettop(L), 0);
    lu_native(L, false); lua_settop(L, 1); return lu_node_rest(L, 1);
}
static int add_on(lua_State *L, int status, lua_KContext again)
{
    (void)status; (void)again; lu_node_t *n = lua_touserdata(L, 1); if (!build_on(L, 2)) return lua_yieldk(L, 0, 0, add_on);
    if (n->kind == LU_KIND_RIG && n->obj) lu_node_move_rig(n);
    lu_focus_dirty(n->ui); return lu_node_rest(L, 1);
}
static int n_add(lua_State *L)
{
    lu_node_t *n = lu_node_live(L, 1); if (n->kind != LU_KIND_BOX && n->kind != LU_KIND_RIG) return luaL_error(L, "只有 ui.box 和 ui.rig 能加子节点");
    lu_node_check(L, 2); lua_settop(L, 2); lua_pushvalue(L, 2); lu_get(L)->torn = true; const int32_t line = n->ui->line; put_in(L, n->page, n->obj); n->ui->line = line; return add_on(L, LUA_OK, 0);
}
static int n_clear(lua_State *L) { lu_node_t *n = lu_node_live(L, 1); if (n->kind != LU_KIND_BOX) return luaL_error(L, "只有 ui.box 能清空"); n->ui->torn = true; lu_native(L, true); lv_obj_clean(n->obj); lu_native(L, false); lu_focus_dirty(n->ui); lua_settop(L, 1); return lu_node_rest(L, 1); }
static int n_remove(lua_State *L) { lu_node_t *n = lu_node_check(L, 1); if (n->obj) { n->ui->torn = true; lu_native(L, true); lv_obj_delete(n->obj); lu_native(L, false); lu_focus_dirty(n->ui); } return lu_node_rest(L, 0); }
static int n_show(lua_State *L) { lu_node_t *n = lu_node_check(L, 1); const bool hide = lua_gettop(L) > 1 && !lua_toboolean(L, 2); if (n->obj && lv_obj_has_flag(n->obj, LV_OBJ_FLAG_HIDDEN) != hide) { n->ui->torn = true; lv_obj_set_flag(n->obj, LV_OBJ_FLAG_HIDDEN, hide); lu_focus_dirty(n->ui); } lua_settop(L, 1); return lu_node_rest(L, 1); }
static int n_size(lua_State *L) { lu_node_t *n = lu_node_live(L, 1); lu_charge(L, 200); lv_obj_update_layout(n->obj); lua_pushinteger(L, lv_obj_get_width(n->obj)); lua_pushinteger(L, lv_obj_get_height(n->obj)); return 2; }
/* The new page is ready: swap. Line breaking waits for the end of the callback,
 * the script may still change the frame around the pages. */
static int go_on(lua_State *L, int status, lua_KContext again)
{
    enum { TRANS = 3, MS, OLD }; (void)status; (void)again; if (!build_on(L, OLD)) return lua_yieldk(L, 0, 0, go_on);
    lu_node_t *n = lua_touserdata(L, 1), *old = lua_touserdata(L, OLD); lua_ui_t *ui = n->ui;
    lu_node_t *w = n->current; if (!n->obj || !w || !old || !old->obj) return lu_node_rest(L, 0);
    lu_native(L, true); ui->torn = true; if (ui->held && ui->held->page == old) { ui->late = ui->held; ui->held = NULL; }
    old->leaving = true; lu_drop_owned(ui, old); lv_obj_remove_flag(w->obj, LV_OBJ_FLAG_HIDDEN); lu_focus_reset(ui);
    const int32_t W = ui->w, H = ui->h; const uint32_t ms = (uint32_t)lua_tointeger(L, MS);
    switch (ms ? (int)lua_tointeger(L, TRANS) : T_NONE) {
    case T_FADE: lu_node_slide(w, AP_OPA, 0, 255, ms, false); lu_node_slide(old, AP_OPA, 255, 0, ms * 3 / 5, true); break;
    case T_LEFT: lu_node_slide(w, AP_DX, W, 0, ms, false); lu_node_slide(old, AP_DX, 0, -W, ms, true); break;
    case T_RIGHT: lu_node_slide(w, AP_DX, -W, 0, ms, false); lu_node_slide(old, AP_DX, 0, W, ms, true); break;
    case T_UP: lu_node_slide(w, AP_DY, H, 0, ms, false); lu_node_slide(old, AP_DY, 0, -H, ms, true); break;
    case T_DOWN: lu_node_slide(w, AP_DY, -H, 0, ms, false); lu_node_slide(old, AP_DY, 0, H, ms, true); break;
    default: lv_obj_delete(old->obj); break;
    }
    lu_native(L, false); return lu_node_rest(L, 0);
}
static int page_opened(lua_State *L, int status, lua_KContext line) { (void)status; page_made(L); lu_get(L)->line = (int32_t)line; return go_on(L, LUA_OK, 0); }
static int n_go(lua_State *L)
{
    static const word_t w[] = {{"none", T_NONE}, {"fade", T_FADE}, {"left", T_LEFT}, {"right", T_RIGHT}, {"up", T_UP}, {"down", T_DOWN}, {NULL, 0}};
    lu_node_t *n = lu_node_check(L, 1); if (n->kind != LU_KIND_PAGES) return luaL_error(L, "只有 ui.pages 能换页"); const char *name = luaL_checkstring(L, 2);
    if (!n->built) return luaL_error(L, "ui.pages 还没放到页面上");
    if (!n->obj) return 0;
    if (n->page_ref != LUA_NOREF) { lua_rawgeti(L, LUA_REGISTRYINDEX, n->page_ref); const bool same = lua_isstring(L, -1) && !strcmp(lua_tostring(L, -1), name); lua_pop(L, 1); if (same) return 0; }
    const int trans = lua_isnoneornil(L, 3) ? T_FADE : lu_node_word(L, 3, "转场", w); const double ms = luaL_optnumber(L, 4, 200); if (ms != ms) return luaL_error(L, "换页的毫秒不是一个数");
    lua_settop(L, 2); lua_pushinteger(L, trans); lua_pushinteger(L, ms < 0 ? 0 : ms > 1000 ? 1000 : (lua_Integer)ms); if (n->current) push_node(L, n->current); else lua_pushnil(L);
    const int32_t line = n->ui->line; open_page(L, 1, 2, page_opened, line); n->ui->line = line; return go_on(L, LUA_OK, 0);
}
static int node_index(lua_State *L)
{
    const lu_node_t *n = lu_node_check(L, 1); const char *k = luaL_checkstring(L, 2);
    if (n->kind == LU_KIND_CLIP && !strcmp(k, "now")) { lua_pushstring(L, n->obj ? n->ui->host.clips->current(n->player) : NULL); return 1; }
    if (n->kind == LU_KIND_PAGES && !strcmp(k, "now")) { if (n->page_ref == LUA_NOREF) lua_pushnil(L); else lua_rawgeti(L, LUA_REGISTRYINDEX, n->page_ref); return 1; }
    lua_pushvalue(L, 2); if (lua_rawget(L, lua_upvalueindex(1)) == LUA_TNIL) return luaL_error(L, "节点没有 \"%s\"，改属性用 :set{}", k);
    return 1;
}
static int node_write(lua_State *L) { return luaL_error(L, "改属性用 :set{ %s=... }", luaL_tolstring(L, 2, NULL)); }
void lu_metatable(lua_State *L, const char *name) { luaL_newmetatable(L, name); lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable"); }
void lu_open_nodes(lua_State *L, int ui_table)
{
    static const luaL_Reg methods[] = {{"set", n_set}, {"add", n_add}, {"clear", n_clear}, {"remove", n_remove}, {"show", n_show}, {"size", n_size}, {"to", lu_node_to}, {"stop", lu_node_stop}, {"go", n_go}, {"at", lu_node_at}, {"play", n_play}, {"queue", n_queue}, {"pause", n_pause}, {NULL, NULL}};
    static const char *const kinds[] = {"box", "text", "icon", "image", "sprite", "shape", "clip", "arc", "line", "pages", "rig"};
    lu_metatable(L, LU_NODE_MT); luaL_newlib(L, methods); lua_pushcclosure(L, node_index, 1); lua_setfield(L, -2, "__index"); lua_pushcfunction(L, node_write); lua_setfield(L, -2, "__newindex"); lua_pop(L, 1);
    lu_metatable(L, LU_BIND_MT); lua_pop(L, 1);
    lu_metatable(L, LU_TICKET_MT); lua_createtable(L, 0, 2); lua_pushcfunction(L, l_stop); lua_setfield(L, -2, "stop"); lua_pushcfunction(L, l_play); lua_setfield(L, -2, "play"); lua_setfield(L, -2, "__index"); lua_pop(L, 1);
    for (int i = 0; i < 11; ++i) { lua_pushinteger(L, i); lua_pushcclosure(L, l_make, 1); lua_setfield(L, ui_table, kinds[i]); }
}
