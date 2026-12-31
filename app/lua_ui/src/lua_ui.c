// SPDX-License-Identifier: MIT
/* Lifecycle, sandbox and budgets of one script. Every entry from LVGL goes
 * through lu_run() or lu_protect(): one protected call, one instruction budget,
 * one sticky fault. A script has no protected call of its own, so the first
 * failure always reaches this file.
 *
 * A callback runs on the coroutine co. When it builds a lot, a C function of
 * node.c yields and the LVGL task draws and reads the finger before the next
 * turn; the script never knows. Until the callback is over nothing else of the
 * script runs: what happens meanwhile waits in order and none of it is lost. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include "internal.h"
#include "xiaotai/port/mem.h"

enum { HOOK_STEPS = 250, SAVE_MS = 3000, CLOCK_MS = 1000, CHIME_SPAN_MS = 10000 };
int lu_random(lua_State *L); int lu_mix(lua_State *L); int lu_after(lua_State *L); int lu_every(lua_State *L); int lu_timeline(lua_State *L);
int lu_bind(lua_State *L); int lu_watch(lua_State *L);

/* ---- memory: VM heap and graphics share one ceiling ---- */
static void *raw(lua_ui_t *ui, void *p, size_t old, size_t size) /* on failure p stays valid, as with realloc */
{
    if (ui->host.alloc) return ui->host.alloc(ui->host.ctx, p, size);
    void *q = size ? xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size) : NULL;
    if (size && !q) return NULL;
    if (p && q) memcpy(q, p, old < size ? old : size);
    xiaotai_mem_free(p); return q;
}
static bool room(lua_ui_t *ui, size_t more)
{
    const size_t used = ui->heap + ui->graphics;
    if (more > ui->host.memory_max || used > ui->host.memory_max - more) return false;
    if (used + more > ui->peak) ui->peak = used + more;
    return true;
}
static void *vm_alloc(void *ctx, void *p, size_t old, size_t size)
{
    lua_ui_t *ui = ctx;
    if (!p) old = 0;
    if (!size) { raw(ui, p, old, 0); ui->heap -= old; return NULL; }
    if (size > old && !room(ui, size - old)) return NULL;
    void *q = raw(ui, p, old, size);
    if (!q) return size <= old ? p : NULL; /* Lua requires shrinking to succeed */
    ++ui->stats.allocs; ui->heap = ui->heap - old + size;
    return q;
}
typedef struct { size_t size; max_align_t align; } block_t;
void *lu_try_alloc(lua_ui_t *ui, size_t size)
{
    size += sizeof(block_t); block_t *b = room(ui, size) ? raw(ui, NULL, 0, size) : NULL; if (!b) return NULL;
    memset(b, 0, size); b->size = size; ui->graphics += size; return b + 1;
}
void *lu_alloc(lua_State *L, size_t size)
{
    lua_ui_t *ui = lu_get(L); size += sizeof(block_t);
    if (!room(ui, size)) lua_gc(L, LUA_GCCOLLECT);
    void *p = lu_try_alloc(ui, size - sizeof(block_t));
    if (!p) lu_fail(L, LUA_UI_MEMORY, "内存超过 %d KB", (int)(ui->host.memory_max / 1024));
    return p;
}
void *lu_scratch(lua_State *L) { lua_ui_t *ui = lu_get(L); if (!ui->scratch) ui->scratch = lu_alloc(L, LU_SCRATCH); return ui->scratch; }
void lu_free(lua_ui_t *ui, void *p) { if (!p) return; block_t *b = (block_t *)p - 1; ui->graphics -= b->size; raw(ui, b, b->size, 0); }

/* ---- prompt tones ---- */
static void chime_stop(lua_ui_t *ui) { if (ui->chiming && ui->host.chime_stop) ui->host.chime_stop(ui->host.ctx); ui->chiming = false; }
/* Why the speaker has to stay silent. A snapshot that cannot be read counts as
 * a call in progress. */
static lua_ui_chime_result_t hush(const lua_ui_t *ui, const xiaotai_ui_snapshot_t *s)
{
    if (!ui->has_now) return LUA_UI_CHIME_BUSY;
    if (s->muted || !s->volume_percent) return LUA_UI_CHIME_MUTED;
    if (s->call.state != XIAOTAI_UI_CALL_IDLE || s->ai.state != XIAOTAI_UI_SESSION_IDLE || s->room.state != XIAOTAI_UI_SESSION_IDLE ||
        s->view.state != XIAOTAI_UI_SESSION_IDLE || s->ptt) return LUA_UI_CHIME_BUSY;
    return LUA_UI_CHIME_OK;
}
/* One tone must be over before the next begins, and ten in ten seconds is plenty. */
static bool too_often(const lua_ui_t *ui)
{
    static const uint16_t gap[] = {150, 800, 1500}; enum { N = sizeof ui->chime_at / sizeof *ui->chime_at };
    if (ui->chime_n && lv_tick_elaps(ui->chime_at[(ui->chime_n - 1) % N]) < gap[ui->chime_kind]) return true;
    return ui->chime_n >= N && lv_tick_elaps(ui->chime_at[ui->chime_n % N]) < CHIME_SPAN_MS;
}
static int l_chime(lua_State *L)
{
    static const char *const kinds[] = {"tap", "done", "alert", NULL}, *const why[] = {"", "muted", "busy", "not_supported", "too_often"};
    lua_ui_t *ui = lu_get(L); const int k = luaL_checkoption(L, 1, NULL, kinds); lu_charge(L, 50);
    if (!ui->mounted) return luaL_error(L, "ui.chime 不能在 mount 里调，这时页面还没出来");
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s}; /* a call may have come in since the last update */
    lua_ui_chime_result_t r = !ui->host.chime || !ui->host.chime_stop ? LUA_UI_CHIME_NOT_SUPPORTED : hush(ui, xiaotai_ui_snapshot(&s) == XIAOTAI_OK ? &s : &ui->now);
    if (!r && ui->paused) r = LUA_UI_CHIME_BUSY;
    if (!r && too_often(ui)) r = LUA_UI_CHIME_TOO_OFTEN;
    if (!r) { r = ui->host.chime(ui->host.ctx, (lua_ui_chime_t)k); if ((unsigned)r >= LUA_UI_CHIME_RESULTS) r = LUA_UI_CHIME_NOT_SUPPORTED; }
    ++ui->stats.chimes[r]; lua_pushboolean(L, !r); if (r) { lua_pushstring(L, why[r]); return 2; }
    ui->chime_at[ui->chime_n++ % (sizeof ui->chime_at / sizeof *ui->chime_at)] = lv_tick_get(); ui->chime_kind = (uint8_t)k; ui->chiming = true; return 1;
}

/* ---- faults and budgets ---- */
static void picture(lua_ui_t *ui, bool hold);
static void fault(lua_ui_t *ui, lua_ui_err_t e, const char *text) { if (ui->fault) return; ui->fault = e; lu_fit(ui->message, text ? text : lua_ui_err_name(e), sizeof ui->message); lu_mic_off(ui); chime_stop(ui); if (ui->deferred) picture(ui, false); }
static int32_t line_now(lua_State *L) /* 0: no script function is running */
{
    lua_Debug d; for (int i = 0; i < 6 && lua_getstack(L, i, &d); ++i) if (lua_getinfo(L, "l", &d) && d.currentline > 0) return d.currentline;
    return 0;
}
int lu_fail(lua_State *L, lua_ui_err_t e, const char *fmt, ...)
{
    char text[sizeof((lua_ui_t *)0)->message + 4]; va_list a; va_start(a, fmt); vsnprintf(text, sizeof text, fmt, a); va_end(a);
    lua_ui_t *ui = lu_get(L); char where[sizeof ui->file + 16] = ""; const int32_t line = ui->line ? ui->line : line_now(L); if (line) snprintf(where, sizeof where, "%s:%d: ", ui->file, (int)line);
    char full[sizeof where + sizeof text]; snprintf(full, sizeof full, "%s%s", where, text); fault(ui, e, full);
    lua_pushnil(L); return lua_error(L); /* no allocation: the fault already holds the text */
}
void lu_nest(lua_State *L) { lua_ui_t *ui = lu_get(L); if (ui->nest >= LU_NEST) luaL_error(L, LU_TOO_DEEP, (int)LU_NEST); ++ui->nest; }
static bool stopped(const lua_ui_t *ui) { return atomic_load_explicit(&ui->abort, memory_order_relaxed) || (ui->host.stop && __atomic_load_n(ui->host.stop, __ATOMIC_RELAXED)); }
static uint64_t clock_us(const lua_ui_t *ui) { return ui->host.now_us ? ui->host.now_us(ui->host.ctx) : 0; }
bool lu_turn_over(const lua_ui_t *ui)
{
    if (!ui->split) return false;
    return ui->host.now_us ? clock_us(ui) - ui->started >= LUA_UI_TURN_US : ui->turn_nodes >= LUA_UI_TURN_NODES;
}
/* The 20 ms are for script code. What the runtime does for it ends by itself and
 * may give way right after, so it is left out, unless there is no way to. */
void lu_native(lua_State *L, bool on)
{
    lua_ui_t *ui = lu_get(L); if (!ui->host.now_us || !lua_isyieldable(L)) return;
    const uint64_t t = clock_us(ui); if (on) ui->native = t ? t : 1; else if (ui->native) { ui->since += t - ui->native; ui->native = 0; }
}
static void check(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    if (stopped(ui)) lu_fail(L, LUA_UI_ABORTED, "已被长按主键或切换打断");
    if (ui->fault) { lua_pushnil(L); lua_error(L); }
    if (ui->steps > ui->limit) lu_fail(L, LUA_UI_STEPS, "一次回调超过 %u 条指令", (unsigned)ui->limit);
    if (!ui->host.now_us) return;
    const uint64_t t = clock_us(ui);
    if (!ui->native && t - ui->since > ui->budget_us) lu_fail(L, LUA_UI_TIME, "%s超过 %u 毫秒", ui->budget_us == LUA_UI_LOAD_US ? "加载或搭首页" : "一次回调", (unsigned)(ui->budget_us / 1000));
    if (ui->split && ui->spent + (t - ui->started) > LUA_UI_SPREAD_US) lu_fail(L, LUA_UI_TIME, "一次回调分几拍做，一共超过 %u 毫秒", (unsigned)(LUA_UI_SPREAD_US / 1000));
}
static void hook(lua_State *L, lua_Debug *d) { (void)d; lu_get(L)->steps += HOOK_STEPS; check(L); }
void lu_charge(lua_State *L, uint32_t steps) { lu_get(L)->steps += steps; check(L); }

static void about(const lu_miss_t *m, char *out, size_t size)
{
    static const char *const later[] = {"w", "h", "font_px", "large", "touch", "keys", "full", "state"}; bool wait = false; for (unsigned i = 0; i < sizeof later / sizeof *later; ++i) wait |= !strcmp(m->base, "ui") && !strcmp(m->name, later[i]);
    snprintf(out, size, "%s%s.%s %s", wait ? "" : "没有 ", m->base, m->name, wait ? "要到 mount 里才有" : "这个名字");
}
void lu_missing(lua_State *L, const char *base)
{
    lua_ui_t *ui = lu_get(L); if (ui->fault || lua_type(L, 2) != LUA_TSTRING) return;
    lu_miss_t *m = &ui->miss, now = {.base = base, .line = line_now(L), .told = m->told}; lu_fit(now.name, lua_tostring(L, 2), sizeof now.name);
    if (m->base == base && m->line == now.line && !strcmp(m->name, now.name)) return;
    *m = now; if (m->told >= 8 || !ui->host.log) return; /* reading nil is allowed: a word in the log, not every time */
    char what[80], line[160]; ++m->told; about(m, what, sizeof what); snprintf(line, sizeof line, "%s:%d: %s，读到的是 nil", ui->file, (int)m->line, what); ui->host.log(ui->host.ctx, line);
}
static int message(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); if (ui->fault) return 1;
    const char *s = lua_type(L, 1) == LUA_TSTRING ? lua_tostring(L, 1) : NULL;
    if (s && ui->app_ref == LUA_NOREF && !line_now(L) && strstr(s, "C stack overflow")) { fault(ui, LUA_UI_BAD_SOURCE, "源码里括号、表或函数套得太深"); return 1; } /* the parser; its other errors do not come here */
    char text[256]; const size_t n = strlen(ui->file); /* raised while a node was being built: say which one */
    if (s && ui->line && !(n && !strncmp(s, ui->file, n) && s[n] == ':')) { snprintf(text, sizeof text, "%s:%d: %.200s", ui->file, (int)ui->line, s); s = text; }
    const lu_miss_t *m = &ui->miss; char named[256], what[80], field[40];
    if (s && m->base && m->line == line_now(L)) { /* the nil it stumbled over, or another one on the same line */
        about(m, what, sizeof what); snprintf(field, sizeof field, " '%s')", m->name);
        if (strstr(s, "a nil value (") && strstr(s, field)) snprintf(named, sizeof named, "%s:%d: %s：可能拼错了，有哪些看 API.md", ui->file, (int)m->line, what);
        else { char start[110]; lu_fit(start, s, sizeof start); snprintf(named, sizeof named, "%s（%s）", start, what); }
        s = named;
    }
    fault(ui, LUA_UI_SCRIPT, s ? s : "脚本抛出了错误"); return 1;
}
static void out_of_memory(lua_ui_t *ui) { char t[64]; snprintf(t, sizeof t, "内存超过 %u KB", (unsigned)(ui->host.memory_max / 1024)); fault(ui, LUA_UI_MEMORY, t); }
static void counted(lua_ui_t *ui, uint32_t turns)
{
    ++ui->stats.callbacks; ui->stats.steps_last = ui->steps; if (ui->steps > ui->stats.steps_peak && ui->mounted) ui->stats.steps_peak = ui->steps;
    if (turns > ui->stats.turns_peak) ui->stats.turns_peak = turns;
}
static void turn_ends(lua_ui_t *ui)
{
    ui->native = 0; ui->line = 0; if (ui->quiet) { ui->quiet = false; lv_obj_enable_style_refresh(true); } /* an error left it off */
    if (ui->scratch) { lu_free(ui, ui->scratch); ui->scratch = NULL; }
}
/* In one go: load, first page, an action name, and callbacks inside a callback.
 * Those sit on the C stack of the one around them and count like lu_nest(). The
 * outermost starts at 0: a callback that gave way half done is not below it. */
static bool invoke(lua_ui_t *ui, int args, bool gesture, uint32_t limit, uint32_t us)
{
    lua_State *L = ui->L; const int base = lua_gettop(L) - args; /* the function */
    if (ui->fault) { lua_settop(L, base - 1); return false; }
    if (stopped(ui)) { fault(ui, LUA_UI_ABORTED, NULL); lua_settop(L, base - 1); return false; }
    const bool outer = !ui->depth, old_gesture = ui->gesture; const uint8_t nest = ui->nest;
    if (!outer && nest >= LU_NEST) { /* not inside lua_pcall(): nothing may be raised here. The script around it stops at its next check */
        const int32_t line = line_now(L); char t[sizeof ui->file + 64]; if (line) snprintf(t, sizeof t, "%s:%d: " LU_TOO_DEEP, ui->file, (int)line, (int)LU_NEST); else snprintf(t, sizeof t, LU_TOO_DEEP, (int)LU_NEST);
        fault(ui, LUA_UI_SCRIPT, t); lua_settop(L, base - 1); return false;
    }
    if (outer) { ui->steps = 0; ui->limit = limit; ui->budget_us = us; ui->started = ui->since = clock_us(ui); lua_sethook(L, hook, LUA_MASKCOUNT, HOOK_STEPS); }
    ui->gesture = gesture; ++ui->depth; ui->nest = outer ? 0 : (uint8_t)(nest + 1); lua_pushcfunction(L, message); lua_insert(L, base);
    const int s = lua_pcall(L, args, 0, base); --ui->depth; ui->nest = nest; ui->gesture = old_gesture; /* nest: also what an error left counted */
    if (s == LUA_ERRMEM) out_of_memory(ui); else if (s) fault(ui, LUA_UI_SCRIPT, "脚本出错");
    lua_settop(L, base - 1); if (!outer) return !ui->fault;
    turn_ends(ui); if (ui->unwrapped && !ui->fault && !ui->busy) lu_settle(ui, true);
    counted(ui, 1); if (!ui->busy) { lu_late(ui); if (ui->mounted) lu_focus_sync(ui); }
    return !ui->fault;
}

/* ---- a callback in turns ---- */
/* LVGL draws from its own timer. hold: not before another full period. */
static void picture(lua_ui_t *ui, bool hold)
{
    if (!ui->holder) { ui->deferred = false; return; }
    if (ui->host.defer_refresh) {
        if (hold) {
            ui->host.defer_refresh(ui->host.ctx, ui->holder, true);
            ui->deferred = true;
        } else if (ui->deferred) {
            ui->deferred = false;
            ui->host.defer_refresh(ui->host.ctx, ui->holder, false);
        }
        return;
    }
    lv_display_t *d = lv_obj_get_display(ui->holder); lv_timer_t *t = d ? lv_display_get_refr_timer(d) : NULL; if (!t) return;
    if (hold) lv_timer_reset(t); else lv_timer_ready(t);
}
/* The callback is through, or it failed. */
static void over(lua_ui_t *ui)
{
    const bool pending = ui->job.focus_pending;
    const uint8_t fk = ui->job.focus_key, fe = ui->job.focus_event;
    ui->job.focus_pending = false;
    ui->busy = false;
    if (!ui->fault) { lu_hold_new(ui, false); if (ui->unwrapped) lu_settle(ui, true); if (ui->turns && (ui->torn || !ui->has_old)) picture(ui, false); }
    if (ui->deferred) picture(ui, false);
    counted(ui, ui->turns + 1);
    if (ui->job.refresh) { ui->job.refresh = false; --ui->walking; ui->has_old = true; }
    lu_sweep(ui); if (ui->job.heard) { ui->job.heard = false; lu_heard(ui); }
    lu_late(ui);
    lu_focus_sync(ui);
    if (pending && !ui->fault && !ui->closing && !ui->parting) {
        if (ui->busy) {
            ui->job.focus_pending = true;
            ui->job.focus_key = fk;
            ui->job.focus_event = fe;
        } else {
            lu_focus_key(ui, fk, fe);
        }
    }
    if (!ui->busy && !ui->keys && !ui->held && !ui->late && !ui->job.heard && ui->mic_focus) lu_mic_off(ui);
}
static bool rest_of_it(lua_ui_t *ui) /* give the LVGL task back, go on in its next loop */
{
    ui->job.owner = ui->owner; ui->job.steps = ui->steps; ui->job.gesture = ui->gesture; ui->job.pressed = ui->pressed; ui->spent += clock_us(ui) - ui->started;
    ++ui->turns; ui->busy = true; turn_ends(ui); lu_hold_new(ui, true); lv_timer_reset(ui->worker); lv_timer_resume(ui->worker); if (ui->torn || !ui->has_old) picture(ui, true);
    return false;
}
/* One turn of co, or of the layout after it. False when it is not over yet. */
static bool turn(lua_ui_t *ui, int args)
{
    ui->turn_nodes = 0; ui->started = ui->since = clock_us(ui); ui->busy = false; ui->split = true;
    if (!ui->job.settle) {
        lua_State *co = ui->co; int n = 0; ui->L = co; ++ui->depth; const int s = lua_resume(co, ui->main, args, &n); --ui->depth; ui->L = ui->main;
        if (s == LUA_YIELD && !ui->fault) { ui->split = false; return rest_of_it(ui); }
        ui->nest = 0; /* through, or an error left some counted */
        if (s == LUA_ERRMEM) out_of_memory(ui);
        else if (s > LUA_YIELD) { if (ui->fault || !lua_checkstack(co, 4)) fault(ui, LUA_UI_SCRIPT, "脚本出错"); else { lua_replace(co, 1); lua_settop(co, 1); message(co); } }
        else if (s == LUA_OK) lua_settop(co, 0);
        if (ui->turns || lu_turn_over(ui)) { ui->job.settle = true; ui->torn = true; }
    }
    const bool more = ui->job.settle && !ui->fault && (lu_turn_over(ui) || !lu_settle(ui, false)); ui->split = false;
    if (more) return rest_of_it(ui);
    turn_ends(ui); over(ui); return true;
}
/* Function and args are on the stack of main. refresh: walking was raised for it. */
static bool split(lua_ui_t *ui, int args, bool gesture, bool refresh)
{
    if (!ui->fault && stopped(ui)) fault(ui, LUA_UI_ABORTED, NULL);
    if (!ui->fault && !lua_checkstack(ui->co, args + 2)) out_of_memory(ui);
    if (ui->fault) { lua_pop(ui->main, args + 1); if (refresh) --ui->walking; return true; }
    lua_xmove(ui->main, ui->co, args + 1); lua_sethook(ui->co, hook, LUA_MASKCOUNT, HOOK_STEPS);
    ui->steps = 0; ui->limit = ui->host.steps_max; ui->budget_us = LUA_UI_CALLBACK_US; ui->spent = 0; ui->turns = 0; ui->torn = false; ui->first_id = ui->next_id;
    ui->job.refresh = refresh; ui->job.heard = ui->job.settle = ui->job.focus_pending = false; const bool old = ui->gesture; ui->gesture = gesture; const bool done = turn(ui, args); ui->gesture = old; return done;
}
static void go_on(lua_ui_t *ui)
{
    lu_node_t *owner = lu_owner(ui, ui->job.owner); const bool gesture = ui->gesture, pressed = ui->pressed;
    ui->gesture = ui->job.gesture; ui->pressed = ui->job.pressed; ui->steps = ui->job.steps; ui->limit = ui->host.steps_max; ui->budget_us = LUA_UI_CALLBACK_US;
    turn(ui, 0); lu_owner_back(ui, owner); ui->gesture = gesture; ui->pressed = pressed;
}
bool lu_run(lua_ui_t *ui, int args, bool gesture)
{
    if (ui->depth || ui->busy || ui->parting || lua_iscfunction(ui->L, -args - 1)) { invoke(ui, args, gesture, ui->host.steps_max, LUA_UI_CALLBACK_US); return true; }
    return split(ui, args, gesture, false);
}
bool lu_later(const lua_ui_t *ui) { return !ui->depth && !ui->parting && (ui->busy || ui->wait_n); }
void lu_step(lua_ui_t *ui)
{
    if (!ui->holder || ui->fault) return;
    if (ui->busy) go_on(ui); else if (ui->wait_n) lu_next(ui); else if (ui->due) { ui->due = false; lua_ui_update(ui, &ui->next); } /* hands first: their page is the one still on the screen */
}
static void on_worker(lv_timer_t *t)
{
    lua_ui_t *ui = lv_timer_get_user_data(t); const uint64_t from = clock_us(ui); bool more = !ui->paused && !ui->depth;
    while (more) { lu_step(ui); more = !ui->fault && ui->holder && !ui->busy && (ui->wait_n || ui->due) && clock_us(ui) - from < LUA_UI_TURN_US; } /* small ones one after the other */
    if (ui->paused || ui->fault || !ui->holder || !(ui->busy || ui->wait_n || ui->due)) lv_timer_pause(t); else lv_timer_reset(t); /* from now: once per loop, not twice when LVGL starts its list again */
}
bool lu_protect(lua_ui_t *ui, lua_CFunction fn, void *arg, bool gesture, uint32_t limit, uint32_t us)
{
    if (!lua_checkstack(ui->L, 8)) return false;
    lua_pushcfunction(ui->L, fn); lua_pushlightuserdata(ui->L, arg); return invoke(ui, 1, gesture, limit, us);
}

/* ---- the ui table ---- */
static int l_now(lua_State *L) { lua_pushinteger(L, lv_tick_elaps(lu_get(L)->mount_tick)); return 1; }
/* Seconds since boot. Survives switching away and back. */
static int l_uptime(lua_State *L)
{
    static uint32_t last, wraps; const uint32_t t = lv_tick_get(); if (t < last) ++wraps;
    last = t; lua_pushinteger(L, (lua_Integer)(((uint64_t)wraps << 32 | t) / 1000)); return 1;
}
static int l_mmss(lua_State *L) { const lua_Integer s = luaL_checkinteger(L, 1); char b[32]; snprintf(b, sizeof b, "%02d:%02d", (int)(s / 60 % 1000), (int)(s % 60)); lua_pushstring(L, b); return 1; }
static int l_dp(lua_State *L)
{
    const lua_Number v = luaL_checknumber(L, 1); if (!(v >= -1000000 && v <= 1000000)) return luaL_error(L, "ui.dp 的数太大，或者不是一个数"); /* also inf and nan */
    lua_pushinteger(L, (lua_Integer)floor(v * (lu_get(L)->px == 24 ? 2 : 1) + 0.5)); return 1;
}
static int l_post(lua_State *L) { return lu_post(L, 1); }
static void on_save(lv_timer_t *t)
{
    lua_ui_t *ui = lv_timer_get_user_data(t); ui->saver = NULL; lv_timer_delete(t);
    for (int i = 0; i < LU_SAVES; ++i) if (ui->saves[i].dirty) { ui->saves[i].dirty = false; if (ui->host.save) ui->host.save(ui->host.ctx, ui->saves[i].key, ui->saves[i].value); }
}
static lu_save_t *slot(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); size_t n; const char *k = luaL_checklstring(L, 1, &n); luaL_argcheck(L, n >= 1 && n <= 15, 1, "名字要 1 到 15 个字母");
    for (size_t i = 0; i < n; ++i) luaL_argcheck(L, (k[i] >= 'a' && k[i] <= 'z') || (k[i] >= '0' && k[i] <= '9') || k[i] == '_', 1, "名字只用小写字母、数字和下划线");
    lu_save_t *s = NULL;
    for (int i = 0; i < LU_SAVES; ++i) { if (!strcmp(ui->saves[i].key, k)) return &ui->saves[i]; if (!s && !ui->saves[i].key[0]) s = &ui->saves[i]; }
    if (!s) luaL_error(L, "最多存 %d 个数", LU_SAVES);
    return s;
}
static int l_load(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); lu_save_t *s = slot(L);
    if (!s->key[0]) {
        int32_t v; if (!ui->host.load || !ui->host.load(ui->host.ctx, lua_tostring(L, 1), &v)) { lua_pushinteger(L, luaL_optinteger(L, 2, 0)); return 1; }
        snprintf(s->key, sizeof s->key, "%s", lua_tostring(L, 1)); s->value = v;
    }
    lua_pushinteger(L, s->value); return 1;
}
static int l_save(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); lu_save_t *s = slot(L); const lua_Integer v = luaL_checkinteger(L, 2); luaL_argcheck(L, v >= INT32_MIN && v <= INT32_MAX, 2, "要 32 位整数");
    if (s->key[0] && s->value == (int32_t)v) return 0;
    snprintf(s->key, sizeof s->key, "%s", lua_tostring(L, 1)); s->value = (int32_t)v; s->dirty = true;
    if (!ui->saver) ui->saver = lv_timer_create(on_save, SAVE_MS, ui);
    return 0;
}

/* ---- open ---- */
static size_t text_ends(const char *s, size_t n) /* n, or where it stops being UTF-8 */
{
    for (size_t i = 0; i < n;) {
        const unsigned char c = (unsigned char)s[i], d = i + 1 < n ? (unsigned char)s[i + 1] : 0; const size_t k = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
        if (!k || i + k > n || (c == 0xe0 && d < 0xa0) || (c == 0xed && d >= 0xa0) || (c == 0xf0 && d < 0x90) || (c == 0xf4 && d >= 0x90)) return i; /* too long, surrogates, past U+10FFFF */
        for (size_t j = 1; j < k; ++j) if (((unsigned char)s[i + j] & 0xc0) != 0x80) return i;
        i += k;
    }
    return n;
}
static void names(lua_State *L, int uses, const char *key, int (*find)(const char *), uint64_t *set, const char *what)
{
    if (lua_getfield(L, uses, key) == LUA_TNIL) { lua_pop(L, 1); return; }
    if (!lua_istable(L, -1)) lu_fail(L, LUA_UI_BAD_MANIFEST, "uses.%s 要是一个列表", key);
    for (int i = 1, n = (int)lua_rawlen(L, -1); i <= n; ++i) {
        lua_rawgeti(L, -1, i); const char *s = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "?"; const int k = find(s);
        if (k < 0) lu_fail(L, LUA_UI_BAD_MANIFEST, "uses.%s 里的 \"%s\" 不是契约里的%s", key, s, what);
        *set |= UINT64_C(1) << k; lua_pop(L, 1);
    }
    lua_pop(L, 1);
}
static void copy_id(lua_State *L, const char *key, char *out, size_t size, bool strict)
{
    size_t n; const char *s = lua_getfield(L, -1, key) == LUA_TSTRING ? lua_tolstring(L, -1, &n) : NULL;
    if (!s || !n || n >= size) lu_fail(L, LUA_UI_BAD_MANIFEST, "%s 要写 1 到 %d 个字节的文字", key, (int)size - 1);
    for (size_t i = 0; strict && i < n; ++i) if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) lu_fail(L, LUA_UI_BAD_MANIFEST, "id 只用小写字母、数字和下划线");
    memcpy(out, s, n + 1); lua_pop(L, 1);
}
typedef struct { const char *source, *file; size_t length, all; } source_t;
static const char *read_source(lua_State *L, void *ctx, size_t *n) { (void)L; source_t *s = ctx; *n = s->length; s->length = 0; return *n ? s->source : NULL; }
static int start(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); source_t *src = lua_touserdata(L, 1);
    static const luaL_Reg fns[] = {{"bind", lu_bind}, {"watch", lu_watch}, {"post", l_post}, {"can", lu_can}, {"contacts", lu_contacts}, {"members", lu_members}, {"after", lu_after}, {"every", lu_every},
        {"timeline", lu_timeline}, {"load", l_load}, {"save", l_save}, {"now", l_now}, {"uptime", l_uptime}, {"chime", l_chime}, {"random", lu_random}, {"mmss", l_mmss}, {"mix", lu_mix}, {"dp", l_dp}, {NULL, NULL}};
    lu_open_libs(L); lua_createtable(L, 0, 36); luaL_setfuncs(L, fns, 0); lu_open_nodes(L, lua_gettop(L));
    lua_pushvalue(L, -1); lua_setglobal(L, "ui"); ui->ui_ref = luaL_ref(L, LUA_REGISTRYINDEX); lua_newtable(L); ui->nodes_ref = luaL_ref(L, LUA_REGISTRYINDEX); lu_views(L);
    char chunk[64]; snprintf(chunk, sizeof chunk, "@%s", ui->file);
    lu_strict(L);
    if (lua_load(L, read_source, src, chunk, "t") != LUA_OK) { const char *m = lua_tostring(L, -1); fault(ui, LUA_UI_BAD_SOURCE, m ? m : "语法错误"); return lua_error(L); }
    lua_call(L, 0, 1);
    if (!lua_istable(L, -1)) lu_fail(L, LUA_UI_BAD_MANIFEST, "脚本最后要 return { ... }");
    static const char *const known[] = {"api", "id", "name", "uses", "mount", "update", "key", "hw_control"};
    for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?"; bool ok = false;
        for (unsigned i = 0; i < sizeof known / sizeof *known; ++i) ok |= !strcmp(k, known[i]);
        if (!ok) lu_fail(L, LUA_UI_BAD_MANIFEST, "不认识的字段 \"%s\"", k);
    }
    if (lua_getfield(L, -1, "api") != LUA_TNUMBER || lua_tointeger(L, -1) != LUA_UI_API) lu_fail(L, LUA_UI_BAD_MANIFEST, "api 要写 %d", LUA_UI_API);
    lua_pop(L, 1); copy_id(L, "id", ui->id, sizeof ui->id, true); copy_id(L, "name", ui->name, sizeof ui->name, false);
    if (lua_getfield(L, -1, "uses") == LUA_TTABLE) { names(L, lua_gettop(L), "states", lu_state_find, &ui->use_states, "状态"); names(L, lua_gettop(L), "actions", lu_action_find, &ui->use_actions, "动作"); }
    else if (!lua_isnil(L, -1)) lu_fail(L, LUA_UI_BAD_MANIFEST, "uses 要写成 { states={...}, actions={...} }");
    lua_pop(L, 1);
    static const char *const fn[] = {"mount", "update", "key", "hw_control"};
    for (size_t i = 0; i < sizeof fn / sizeof *fn; ++i) {
        const int t = lua_getfield(L, -1, fn[i]);
        if (t != LUA_TFUNCTION && (i == 0 || t != LUA_TNIL)) lu_fail(L, LUA_UI_BAD_MANIFEST, "%s 要是一个函数", fn[i]);
        lua_pop(L, 1);
    }
    lua_getfield(L, -1, "hw_control");
    ui->hw_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (lua_getfield(L, -1, "key") == LUA_TFUNCTION) {
        int line; const char *now, *was = lu_old_key(src->source, src->all, &line, &now);
        if (was) lu_fail(L, LUA_UI_BAD_MANIFEST, "%s:%d: 按键名 \"%s\" 已经改成 \"%s\"，旧名收不到按键；这里不是按键名的话，换个别的词", ui->file, line, was, now);
    }
    ui->key_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    ui->app_ref = luaL_ref(L, LUA_REGISTRYINDEX); ui->co = lua_newthread(L); luaL_ref(L, LUA_REGISTRYINDEX); return 0; /* the thread stays as long as the VM */
}
static void quit(lua_ui_t *ui)
{
    ui->closing = true; ui->walking = 0;
    if (ui->deferred) picture(ui, false);
    if (ui->holder) lv_obj_delete(ui->holder);
    lu_focus_close(ui);
    lu_drop_all(ui);
    if (ui->poser) { lv_timer_delete(ui->poser); ui->poser = NULL; }
    if (ui->worker) { lv_timer_delete(ui->worker); ui->worker = NULL; }
    if (ui->cells) { lu_cells_use(false); ui->cells = false; }
    if (ui->ticker) { lv_timer_delete(ui->ticker); ui->ticker = NULL; }
    if (ui->saver) { lv_timer_delete(ui->saver); ui->saver = NULL; }
    if (ui->scratch) { lu_free(ui, ui->scratch); ui->scratch = NULL; }
    if (ui->main) lua_close(ui->main);
    void *(*a)(void *, void *, size_t) = ui->host.alloc; void *ctx = ui->host.ctx;
    if (a) a(ctx, ui, 0); else xiaotai_mem_free(ui);
}
static int panic(lua_State *L) { fault(lu_get(L), LUA_UI_MEMORY, "虚拟机内部错误"); return 0; }

lua_ui_err_t lua_ui_open(lua_ui_t **out, const lua_ui_host_t *host, const char *source, size_t length, const char *file, char *text, size_t text_size)
{
    if (out) *out = NULL;
    if (text && text_size) *text = 0;
    if (!out || !host || !host->font || !source) return LUA_UI_BAD_SOURCE;
    if (length >= 3 && !memcmp(source, "\xEF\xBB\xBF", 3)) { source += 3; length -= 3; } /* the mark some editors put in front */
    const size_t end = length && length <= LUA_UI_SOURCE_MAX && source[0] != LUA_SIGNATURE[0] ? text_ends(source, length) : length;
    if (end < length) {
        int line = 1; for (size_t i = 0; i < end; ++i) line += source[i] == '\n';
        char name[sizeof((lua_ui_t *)0)->file], why[160]; lu_fit(name, file ? file : "app.lua", sizeof name); snprintf(why, sizeof why, "%s:%d: 这个文件不是 UTF-8 编码，汉字会丢：请在编辑器里另存为 UTF-8", name, line); if (text && text_size) lu_fit(text, why, text_size);
        return LUA_UI_BAD_SOURCE;
    }
    if (!length || length > LUA_UI_SOURCE_MAX || memchr(source, 0, length) || source[0] == LUA_SIGNATURE[0]) {
        if (text) snprintf(text, text_size, "脚本要是 1 到 %u 字节的文本，不收字节码", (unsigned)LUA_UI_SOURCE_MAX);
        return LUA_UI_BAD_SOURCE;
    }
    lua_ui_t *ui = host->alloc ? host->alloc(host->ctx, NULL, sizeof *ui) : xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *ui); if (!ui) return LUA_UI_MEMORY;
    memset(ui, 0, sizeof *ui); ui->host = *host; lu_fit(ui->file, file ? file : "app.lua", sizeof ui->file); atomic_init(&ui->abort, false); ui->app_ref = LUA_NOREF; ui->key_ref = ui->hw_ref = LUA_REFNIL;
    if (!ui->host.memory_max || ui->host.memory_max > LUA_UI_MEMORY_MAX) ui->host.memory_max = LUA_UI_MEMORY_MAX;
    if (!ui->host.steps_max || ui->host.steps_max > LUA_UI_STEPS_MAX) ui->host.steps_max = LUA_UI_STEPS_MAX;
    ui->graphics = sizeof *ui; ui->L = ui->main = lua_newstate(vm_alloc, ui);
    if (ui->L) {
        *(lua_ui_t **)lua_getextraspace(ui->L) = ui; lua_atpanic(ui->L, panic); lua_gc(ui->L, LUA_GCINC, 130, 200, 10); /* steps of 1 KB instead of 8: the default step goes through the whole heap at once and holds up whoever happens to allocate */
        source_t src = {source, file, length, length}; lu_protect(ui, start, &src, false, LUA_UI_BUILD_STEPS_MAX, LUA_UI_LOAD_US);
    } else fault(ui, LUA_UI_MEMORY, "内存不够");
    if (!ui->fault) { *out = ui; return LUA_UI_OK; }
    const lua_ui_err_t e = ui->fault; if (text && text_size) lu_fit(text, ui->message, text_size);
    ui->closing = true; quit(ui); return e;
}

/* ---- run ---- */
int32_t lu_defined_at(lua_State *L) { lua_Debug d; lua_pushvalue(L, -1); return lua_getinfo(L, ">S", &d) && d.linedefined > 0 ? d.linedefined : 0; }
static int mount(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); const int t = lua_gettop(L);
    lua_pushinteger(L, ui->w); lua_setfield(L, t, "w"); lua_pushinteger(L, ui->h); lua_setfield(L, t, "h"); lua_pushinteger(L, ui->px); lua_setfield(L, t, "font_px");
    lua_pushboolean(L, ui->px == 24); lua_setfield(L, t, "large"); lua_pushboolean(L, ui->host.touch); lua_setfield(L, t, "touch");
    lu_push_keys(L); lua_setfield(L, t, "keys"); lua_pushboolean(L, ui->host.full != LUA_UI_FULL_NO); lua_setfield(L, t, "full");
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->now_ref); lua_setfield(L, t, "state");
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->app_ref); lua_getfield(L, -1, "mount"); const int32_t line = lu_defined_at(L); const int f = lua_gettop(L); lua_pushvalue(L, t); lua_call(L, 1, LUA_MULTRET); ui->line = line; /* the function is gone from the stack; name it by its first line */
    if (lua_gettop(L) < f) luaL_error(L, "mount 没有返回页面：最外层的 ui.box 前面要写 return"); /* not the same as return nil */
    lua_settop(L, f);
    if (!lua_toboolean(L, -1)) lu_fail(L, LUA_UI_SIZE, "这个界面不支持 %dx%d", ui->w, ui->h);
    if (!luaL_testudata(L, -1, LU_NODE_MT)) luaL_error(L, "mount 要返回一个节点，收到 %s", luaL_typename(L, -1));
    ui->line = 0; lu_mount_root(L, lua_gettop(L)); return 0;
}
/* ---- calendar time ---- */
static lu_clock_t read_clock(const lua_ui_t *ui)
{
    enum { DAY = 86400 }; int64_t t;
    /* 2024 to 2099. A clock chip that lost its battery must not look set. */
    if (!ui->host.clock || !ui->host.clock(ui->host.ctx, &t) || t < INT64_C(19723) * DAY || t >= INT64_C(47482) * DAY) return (lu_clock_t){0};
    const uint32_t day = (uint32_t)(t / DAY), s = (uint32_t)(t % DAY);
    return (lu_clock_t){1, (uint8_t)(s / 3600), (uint8_t)(s / 60 % 60), (uint8_t)((day + 3) % 7 + 1), day}; /* 1970-01-01 was a Thursday */
}
static void refresh(lua_ui_t *ui, const xiaotai_ui_snapshot_t *now, lu_clock_t clock);
static void on_tick(lv_timer_t *t)
{
    lua_ui_t *ui = lv_timer_get_user_data(t); if (!ui->holder || ui->fault || ui->depth || ui->paused) return;
    if (lu_later(ui)) { lv_timer_ready(t); return; }
    const lu_clock_t c = read_clock(ui); if (memcmp(&c, &ui->clock_now, sizeof c)) refresh(ui, NULL, c);
}
static void holder_gone(lv_event_t *e) { lua_ui_t *ui = lv_event_get_user_data(e); if (lv_event_get_target(e) == ui->holder) { ui->holder = NULL; ui->deferred = false; } } /* the caller may delete root first */
lua_ui_err_t lua_ui_mount(lua_ui_t *ui, lv_obj_t *root, int w, int h)
{
    if (!ui || !root || ui->holder) return LUA_UI_SCRIPT;
    ui->root = root; ui->w = w; ui->h = h; ui->px = h >= 400 ? 24 : 16; ui->mount_tick = lv_tick_get(); ui->random = ui->host.seed ? ui->host.seed : 0x5eed1234U;
    ui->now = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof ui->now}; ui->has_now = xiaotai_ui_snapshot(&ui->now) == XIAOTAI_OK;
    ui->worker = lv_timer_create(on_worker, 1, ui); if (ui->worker) { lv_timer_pause(ui->worker); ui->cells = lu_cells_use(true); }
    if (lu_uses_clock(ui)) { ui->clock_now = read_clock(ui); ui->ticker = lv_timer_create(on_tick, CLOCK_MS, ui); }
    ui->holder = lv_obj_create(root); if (!ui->holder || !ui->worker || !ui->cells || (lu_uses_clock(ui) && !ui->ticker)) { fault(ui, LUA_UI_MEMORY, "LVGL 内存不够"); return ui->fault; }
    lv_obj_remove_style_all(ui->holder); lv_obj_set_size(ui->holder, w, h); lv_obj_remove_flag(ui->holder, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE); lv_obj_add_event_cb(ui->holder, holder_gone, LV_EVENT_DELETE, ui);
    lu_focus_init(ui);
    lu_protect(ui, mount, NULL, false, LUA_UI_BUILD_STEPS_MAX, LUA_UI_LOAD_US); ui->mounted = true; lu_sweep(ui);
    if (!ui->fault) { lu_focus_reset(ui); lu_focus_sync(ui); }
    return ui->fault;
}
static int key_done(lua_State *L, int status, lua_KContext ctx)
{
    (void)status; (void)ctx;
    lua_ui_t *ui = lu_get(L);
    const bool consumed = lua_toboolean(L, -1);
    const int k = (int)lua_tointeger(L, 1), e = (int)lua_tointeger(L, 2);
    if (!consumed && !ui->fault && !ui->closing && !ui->parting && lu_focus_enabled(ui)) {
        ui->job.focus_pending = true;
        ui->job.focus_key = (uint8_t)k;
        ui->job.focus_event = (uint8_t)e;
    } else if (e == LUA_UI_KEY_RELEASE && ui->focus_held && ui->focus_hold_key == (uint8_t)k) {
        ui->job.focus_pending = true;
        ui->job.focus_key = (uint8_t)k;
        ui->job.focus_event = (uint8_t)e;
    }
    return 0;
}
static int update(lua_State *L) { return lu_refresh(L, LUA_OK, 0); }
static void refresh(lua_ui_t *ui, const xiaotai_ui_snapshot_t *now, lu_clock_t clock)
{
    ui->old = ui->now; ui->clock_old = ui->clock_now; ui->clock_now = clock; if (now) { ui->now = *now; ui->has_now = true; }
    if (hush(ui, &ui->now)) chime_stop(ui); /* a call or a mute ends the tone, it does not wait for the script */
    if (!lua_checkstack(ui->main, 4)) return;
    ++ui->walking; lua_pushcfunction(ui->main, update); split(ui, 0, false, true);
}
void lua_ui_update(lua_ui_t *ui, const xiaotai_ui_snapshot_t *now)
{
    if (!ui || !now || !ui->holder || ui->fault || ui->depth || ui->paused) return;
    if (lu_later(ui)) { ui->next = *now; ui->due = true; if (hush(ui, now)) chime_stop(ui); return; }
    ui->due = false; if (ui->has_now && ui->has_old && ui->now.revision == now->revision && !lu_seconds_changed(ui, now)) return;
    refresh(ui, now, ui->ticker ? read_clock(ui) : ui->clock_now);
}
/* A remote event never grants a local gesture. All VM allocation, the call
 * and the conversion of its result run inside the same protected budget. */
typedef struct {
    const xiaotai_hw_ctrl_cmd_t *cmd;
    xiaotai_hw_ctrl_ack_t *reply;
    bool accepted;
} hw_call_t;

static void hw_number(lua_State *L, const char *key, uint64_t value)
{
    if (value <= LUA_MAXINTEGER) lua_pushinteger(L, (lua_Integer)value);
    else {
        char digits[21];
        snprintf(digits, sizeof digits, "%llu", (unsigned long long)value);
        lua_pushstring(L, digits);
    }
    lua_setfield(L, -2, key);
}

static bool hw_reply(lua_State *L, xiaotai_hw_ctrl_ack_t *out)
{
    if (!lua_istable(L, -1)) return false;
    bool has_active = false, has_ok = false;
    for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
        if (lua_type(L, -2) != LUA_TSTRING) return false;
        size_t n;
        const char *key = lua_tolstring(L, -2, &n);
        if (n == 6 && !memcmp(key, "active", 6) && lua_isboolean(L, -1)) {
            out->active = lua_toboolean(L, -1);
            has_active = true;
        } else if (n == 2 && !memcmp(key, "ok", 2) && lua_isboolean(L, -1)) {
            out->ok = lua_toboolean(L, -1);
            has_ok = true;
        } else if (n == 7 && !memcmp(key, "message", 7) && lua_type(L, -1) == LUA_TSTRING) {
            const char *s = lua_tolstring(L, -1, &n);
            if (n >= sizeof out->message || memchr(s, 0, n) || text_ends(s, n) != n) return false;
            unsigned count = 0;
            for (size_t i = 0; i < n; ++i)
                if (((unsigned char)s[i] & 0xc0) != 0x80 && ++count > XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX) return false;
            memcpy(out->message, s, n + 1);
        } else return false;
    }
    return has_active && has_ok;
}

static const char *action_name(xiaotai_hw_ctrl_action_t action)
{
    switch (action) {
    case XIAOTAI_HW_CTRL_ACTION_CLICK: return "click";
    case XIAOTAI_HW_CTRL_ACTION_HOLD_START: return "hold_start";
    case XIAOTAI_HW_CTRL_ACTION_HOLD_PING: return "hold_ping";
    case XIAOTAI_HW_CTRL_ACTION_HOLD_STOP: return "hold_stop";
    default: return NULL;
    }
}

static int hw_control(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    hw_call_t *call = lua_touserdata(L, 1);
    const xiaotai_hw_ctrl_cmd_t *c = call->cmd;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->hw_ref);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref);
    lua_createtable(L, 0, 8);
    lua_pushstring(L, c->control); lua_setfield(L, -2, "control");
    lua_pushstring(L, c->field); lua_setfield(L, -2, "field");
    lua_pushstring(L, action_name(c->action)); lua_setfield(L, -2, "action");
    lua_pushstring(L, c->value); lua_setfield(L, -2, "value");
    lua_pushstring(L, c->req_id); lua_setfield(L, -2, "req_id");
    hw_number(L, "seq", c->seq);
    hw_number(L, "ts", c->ts_ms);
    hw_number(L, "generation", c->generation);
    lua_call(L, 2, 1);
    call->accepted = hw_reply(L, call->reply);
    check(L);
    return 0;
}

bool lua_ui_has_hw_control(const lua_ui_t *ui)
{
    return ui && ui->mounted && ui->holder && !ui->closing && !ui->fault &&
           !stopped(ui) && ui->hw_ref != LUA_REFNIL;
}

bool lua_ui_hw_control(void *ctx, const xiaotai_hw_ctrl_cmd_t *cmd, xiaotai_hw_ctrl_ack_t *reply)
{
    lua_ui_t *ui = ctx;
    if (!reply) return false;
    memset(reply, 0, sizeof *reply);
    if (!lua_ui_has_hw_control(ui) || ui->paused || ui->depth || lu_later(ui) || !cmd || !cmd->generation ||
        !action_name(cmd->action) || !memchr(cmd->control, 0, sizeof cmd->control) ||
        !memchr(cmd->field, 0, sizeof cmd->field) || !memchr(cmd->value, 0, sizeof cmd->value) ||
        !memchr(cmd->req_id, 0, sizeof cmd->req_id)) return false;

    hw_call_t call = {.cmd = cmd, .reply = reply};
    const bool ran = lu_protect(ui, hw_control, &call, false, ui->host.steps_max, LUA_UI_CALLBACK_US);
    lu_sweep(ui);
    if (ran && call.accepted) {
        reply->generation = cmd->generation;
        memcpy(reply->control, cmd->control, sizeof reply->control);
        memcpy(reply->req_id, cmd->req_id, sizeof reply->req_id);
        return true;
    }
    memset(reply, 0, sizeof *reply);
    return false;
}

static int key(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); if (ui->key_ref == LUA_REFNIL) return 0;
    static const char *const e[] = {"tap", "double", "long", "press", "release"};
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->key_ref);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_pushstring(L, lu_key_name((int)lua_tointeger(L, 1))); lua_pushstring(L, e[lua_tointeger(L, 2)]);
    lua_callk(L, 3, 1, 0, key_done);
    return key_done(L, LUA_OK, 0);
}
/* What key() starts goes with the page of that moment, like what a button starts. Pages side by side: no telling which, so nobody's. */
static lu_node_t *top_pages(lv_obj_t *o, lu_node_t *found, int *count)
{
    lu_node_t *n = lv_obj_get_user_data(o); if (n && n->kind == LU_KIND_PAGES) { ++*count; return n; }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); ++i) found = top_pages(lv_obj_get_child(o, (int32_t)i), found, count);
    return found;
}
void lu_key(lua_ui_t *ui, int k, int e)
{
    if (e == LUA_UI_KEY_PRESS) { if (!ui->held && !ui->keys) ui->press = lu_gens(&ui->now); ui->keys |= (uint8_t)(1U << k); } else if (e == LUA_UI_KEY_RELEASE) ui->keys &= (uint8_t)~(1U << k);
    if (ui->key_ref == LUA_REFNIL) {
        if (!ui->parting) lu_focus_key(ui, k, e);
        if (e == LUA_UI_KEY_RELEASE && !ui->keys && !ui->held && !ui->late && !ui->job.heard && !ui->busy && ui->mic_focus) lu_mic_off(ui);
        return;
    }
    lua_State *L = ui->L; if (!lua_checkstack(L, 4)) return;
    lua_pushcfunction(L, key); lua_pushinteger(L, k); lua_pushinteger(L, e); int tops = 0; lu_node_t *top = ui->holder ? top_pages(ui->holder, NULL, &tops) : NULL, *owner = lu_owner(ui, tops == 1 ? top : NULL);
    if (ui->parting) invoke(ui, 2, true, ui->host.steps_max, LUA_UI_CALLBACK_US); else split(ui, 2, true, false);
    lu_owner_back(ui, owner);
    if (e == LUA_UI_KEY_RELEASE && !ui->keys && !ui->held && !ui->late && !ui->job.heard && !ui->busy && ui->mic_focus) lu_mic_off(ui);
}
void lua_ui_key(lua_ui_t *ui, lua_ui_key_t k, lua_ui_key_event_t e)
{
    if (!ui || !ui->holder || ui->fault || ui->depth || ui->paused || (unsigned)k >= LUA_UI_KEYS || (unsigned)e > LUA_UI_KEY_RELEASE || (k == LUA_UI_KEY_MAIN && e == LUA_UI_KEY_LONG) || !lu_has_key(ui, k)) return;
    if (lu_later(ui)) lu_wait(ui, LU_WAIT_KEY, k, e, NULL); else lu_key(ui, k, e);
}
/* The hold ends now, whatever the reason. The script goes first; if it can no
 * longer run, the runtime closes the microphone itself. */
static void let_go(lua_ui_t *ui)
{
    lu_focus_release_held(ui);
    ui->touch = NULL; if (ui->held) { ui->late = ui->held; ui->held = NULL; }
    lu_late(ui);
    for (int k = 0; k < LUA_UI_KEYS; ++k) if (ui->keys >> k & 1) lua_ui_key(ui, (lua_ui_key_t)k, LUA_UI_KEY_RELEASE);
    ui->keys = 0; lu_mic_off(ui);
}
void lua_ui_pause(lua_ui_t *ui, bool paused)
{
    if (!ui || !ui->holder || ui->fault || ui->depth || ui->paused == paused) return;
    if (paused) {
        if (ui->held && ui->held->obj) lv_obj_remove_state(ui->held->obj, LV_STATE_PRESSED);
        if (lu_later(ui)) { lu_cut(ui); lu_mic_off(ui); } else let_go(ui); /* half way: the caller has something urgent to show, the script hears the rest when it is back */
        chime_stop(ui); if (ui->fault) return;
    }
    ui->paused = paused; lu_pause(ui, paused);
    if (paused) { if (ui->deferred) picture(ui, false); return; }
    if (ui->busy && (ui->torn || !ui->has_old)) picture(ui, true);
    if (ui->busy || ui->wait_n || ui->due) lv_timer_resume(ui->worker);
    if (ui->ticker) lv_timer_ready(ui->ticker); /* minutes went by meanwhile */
}
bool lua_ui_uses(const lua_ui_t *ui, const char *name)
{
    if (!ui || !name) return false;
    int i = lu_action_find(name); if (i >= 0) return ui->use_actions >> i & 1;
    i = lu_state_find(name); return i >= 0 && (ui->use_states >> i & 1);
}
lua_ui_err_t lua_ui_fault(const lua_ui_t *ui, const char **text) { if (text) *text = ui && ui->fault ? ui->message : ""; return ui ? ui->fault : LUA_UI_OK; }
void lua_ui_abort(lua_ui_t *ui) { if (ui) atomic_store(&ui->abort, true); }
const char *lua_ui_id(const lua_ui_t *ui) { return ui ? ui->id : ""; }
const char *lua_ui_name(const lua_ui_t *ui) { return ui ? ui->name : ""; }
lua_ui_stats_t lua_ui_stats(const lua_ui_t *ui)
{
    if (!ui) return (lua_ui_stats_t){0};
    lua_ui_stats_t s = ui->stats; s.memory = (uint32_t)(ui->heap + ui->graphics); s.graphics = (uint32_t)ui->graphics; s.memory_peak = (uint32_t)ui->peak; s.nodes = ui->nodes; s.timers = ui->timers; s.binds = ui->binds; return s;
}
bool lua_ui_close(lua_ui_t *ui)
{
    if (!ui) return true;
    if (ui->depth) { lua_ui_abort(ui); return false; }
    ui->parting = true; let_go(ui); chime_stop(ui); ui->closing = true; ui->walking = 0;
    if (ui->deferred) picture(ui, false);
    for (lu_res_t *r = ui->res; r; r = r->next) r->ref = r->last_ref = LUA_NOREF;
    if (ui->holder) lv_obj_delete(ui->holder); /* objects, their animations and page resources */
    lu_focus_close(ui);
    lu_drop_all(ui);
    if (ui->poser) { lv_timer_delete(ui->poser); ui->poser = NULL; }
    if (ui->worker) { lv_timer_delete(ui->worker); ui->worker = NULL; }
    if (ui->cells) { lu_cells_use(false); ui->cells = false; }
    if (ui->ticker) { lv_timer_delete(ui->ticker); ui->ticker = NULL; }
    if (ui->saver) on_save(ui->saver);
    quit(ui); return true;
}
const char *lua_ui_err_name(lua_ui_err_t e)
{
    static const char *const n[] = {"ok", "bad_source", "bad_manifest", "script", "memory", "steps", "time", "nodes", "denied", "size", "aborted"};
    return (unsigned)e < sizeof n / sizeof *n ? n[e] : "unknown";
}
