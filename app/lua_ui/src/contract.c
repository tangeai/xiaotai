// SPDX-License-Identifier: MIT
/* Names of the shared UI contract as seen by scripts. Same spelling as
 * ui_contract.h. This file is meant to be generated from the contract. */
#include <stdio.h>
#include "internal.h"

typedef enum { K_BOOL, K_U8, K_U16, K_U32, K_U64, K_STR, K_ENUM, K_LIST } kind_t;
enum { FROM_CLOCK = 0xff }; /* in count: the offset is into lu_clock_t, not the snapshot */
typedef struct {
    const char *name;
    uint16_t offset;
    uint8_t kind, count;
    const char *const *names;
} state_t;

static const char *const call_state[] = {"idle", "ringing", "dialing", "answering", "connecting", "talking"};
static const char *const reason[] = {"none", "local_reject", "local_hangup", "peer_cancel", "peer_reject", "peer_hangup",
    "ring_timeout", "answer_timeout", "handover_failed", "cloud_failed", "media_failed", "busy_reject"};
static const char *const session[] = {"idle", "connecting", "active", "ending"};
static const char *const bind_state[] = {"unbound", "waiting", "pending_confirm", "saving", "save_failed", "bound", "failed"};
static const char *const delivery[] = {"not_sent", "unknown", "confirmed"};
static const char *const setup[] = {"off", "waiting", "connecting", "rejected", "saving", "save_failed", "done"};

#define F(name, field, kind) {name, (uint16_t)offsetof(xiaotai_ui_snapshot_t, field), kind, 0, NULL}
#define E(name, field, table) {name, (uint16_t)offsetof(xiaotai_ui_snapshot_t, field), K_ENUM, sizeof table / sizeof *table, table}
#define C(name, field, kind) {name, (uint16_t)offsetof(lu_clock_t, field), kind, FROM_CLOCK, NULL}
/* Fewer than 64 entries: use_states is a bit set. */
static const state_t states[] = {
    F("volume_percent", volume_percent, K_U8), F("muted", muted, K_BOOL), F("resident", resident, K_BOOL),
    F("online", online, K_BOOL), F("ptt", ptt, K_BOOL), F("no_memory", no_memory, K_BOOL),
    F("view_video", view_video, K_BOOL), F("revision", revision, K_U64), F("room_members", room_members, K_U16),
    F("device_count", device_count, K_U16), F("wechat_count", wechat_count, K_U16),
    E("provisioning", provisioning, setup), F("setup_name", setup_name, K_STR), F("setup_address", setup_address, K_STR),
    F("room_code", room_code, K_STR), F("talker", talker, K_STR), F("ai_text", ai_text, K_STR),
    F("ai_emotion", ai_emotion, K_STR), E("ai.state", ai.state, session), F("ai.elapsed_s", ai.elapsed_s, K_U32),
    E("room.state", room.state, session), F("room.elapsed_s", room.elapsed_s, K_U32),
    E("view.state", view.state, session), F("view.elapsed_s", view.elapsed_s, K_U32),
    E("call.state", call.state, call_state), F("call.peer", call.peer, K_STR), F("call.incoming", call.incoming, K_BOOL),
    F("call.ringing", call.ringing, K_BOOL), F("call.video", call.video, K_BOOL),
    F("call.talking_s", call.talking_s, K_U32), E("call.end_reason", call.end_reason, reason),
    E("call.second_reason", call.second_reason, reason), F("call.busy_rejects", call.busy_rejects, K_U32),
    F("call.cloud_connected", call.cloud_connected, K_BOOL), F("call.media_ready", call.media_ready, K_BOOL),
    F("call.previous_released", call.previous_released, K_BOOL), F("call.generation", call.generation, K_U64),
    E("binding.state", binding.state, bind_state), F("binding.code", binding.code, K_STR),
    E("binding.delivery", binding.delivery, delivery),
    {"contacts", (uint16_t)offsetof(xiaotai_ui_snapshot_t, contacts_generation), K_LIST, 0, NULL},
    {"members", (uint16_t)offsetof(xiaotai_ui_snapshot_t, revision), K_LIST, 0, NULL},
    C("clock.valid", valid, K_BOOL), C("clock.hour", hour, K_U8), C("clock.minute", minute, K_U8),
    C("clock.weekday", weekday, K_U8), C("clock.day", day, K_U32),
};
enum { STATES = sizeof states / sizeof *states };
_Static_assert(STATES <= 64, "use_states is a 64-bit set");

typedef enum { G_ZERO, G_CALL, G_AI, G_ROOM, G_VIEW, G_BINDING, G_CONTACTS } gen_t;
typedef struct { const char *name; uint8_t id, gen; } action_t;
static const action_t actions[] = {
    {"ai_start", XIAOTAI_UI_AI_START, G_ZERO}, {"ai_submit", XIAOTAI_UI_AI_SUBMIT, G_AI}, {"ai_stop", XIAOTAI_UI_AI_STOP, G_AI},
    {"dial", XIAOTAI_UI_DIAL, G_CONTACTS}, {"video_dial", XIAOTAI_UI_VIDEO_DIAL, G_CONTACTS},
    {"answer", XIAOTAI_UI_ANSWER, G_CALL}, {"reject", XIAOTAI_UI_REJECT, G_CALL}, {"hangup", XIAOTAI_UI_HANGUP, G_CALL},
    {"room_join", XIAOTAI_UI_ROOM_JOIN, G_ZERO}, {"room_talk", XIAOTAI_UI_ROOM_TALK, G_ROOM},
    {"room_listen", XIAOTAI_UI_ROOM_LISTEN, G_ROOM}, {"room_leave", XIAOTAI_UI_ROOM_LEAVE, G_ROOM},
    {"view_open", XIAOTAI_UI_VIEW_OPEN, G_ZERO}, {"view_close", XIAOTAI_UI_VIEW_CLOSE, G_VIEW},
    {"set_output", XIAOTAI_UI_SET_OUTPUT, G_ZERO}, {"bind_confirm", XIAOTAI_UI_BIND_CONFIRM, G_BINDING},
    {"bind_retry", XIAOTAI_UI_BIND_RETRY, G_BINDING}, {"bind_cancel", XIAOTAI_UI_BIND_CANCEL, G_BINDING},
    {"wechat_audio_dial", XIAOTAI_UI_WECHAT_AUDIO_DIAL, G_CONTACTS}, {"wechat_video_dial", XIAOTAI_UI_WECHAT_VIDEO_DIAL, G_CONTACTS},
    {"room_sync", XIAOTAI_UI_ROOM_SYNC, G_ZERO},
    {"device_video_sendonly", XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, G_CONTACTS},
    {"device_video_sendrecv", XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, G_CONTACTS},
};
enum { ACTIONS = sizeof actions / sizeof *actions };

const char *lua_ui_state_name(unsigned i) { return i < STATES ? states[i].name : NULL; }
const char *lua_ui_action_name(unsigned i) { return i < ACTIONS ? actions[i].name : NULL; }

int lu_state_find(const char *name)
{
    for (int i = 0; i < STATES; ++i)
        if (states[i].name[0] == name[0] && !strcmp(states[i].name, name)) return i;
    return -1;
}
int lu_action_find(const char *name)
{
    for (int i = 0; i < ACTIONS; ++i)
        if (actions[i].name[0] == name[0] && !strcmp(actions[i].name, name)) return i;
    return -1;
}
lu_gens_t lu_gens(const xiaotai_ui_snapshot_t *s)
{
    return (lu_gens_t){s->call.generation, s->ai.generation, s->room.generation, s->view.generation, s->binding.generation,
                       s->contacts_generation};
}

static uint64_t number(const lua_ui_t *ui, bool old, const state_t *d)
{
    const void *s = d->count == FROM_CLOCK ? (const void *)(old ? &ui->clock_old : &ui->clock_now) : (const void *)(old ? &ui->old : &ui->now);
    const uint8_t *p = (const uint8_t *)s + d->offset;
    uint16_t a; uint32_t b; uint64_t c;
    switch (d->kind) {
    case K_BOOL: case K_U8: case K_ENUM: return *p;
    case K_U16: memcpy(&a, p, sizeof a); return a;
    case K_U32: memcpy(&b, p, sizeof b); return b;
    default: memcpy(&c, p, sizeof c); return c;
    }
}
void lu_state_push(lua_State *L, const xiaotai_ui_snapshot_t *s, int i)
{
    const state_t *d = &states[i];
    if (d->kind == K_STR) { lua_pushstring(L, (const char *)s + d->offset); return; }
    const lua_ui_t *ui = lu_get(L); const uint64_t v = number(ui, s == &ui->old, d);
    if (d->kind == K_BOOL) lua_pushboolean(L, v != 0);
    else if (d->kind == K_ENUM) lua_pushstring(L, v < d->count ? d->names[v] : "unknown");
    else lua_pushinteger(L, (lua_Integer)v);
}
bool lu_state_changed(const lua_ui_t *ui, int i)
{
    const state_t *d = &states[i];
    if (!ui->has_old) return true;
    if (d->kind == K_STR) return strcmp((const char *)&ui->now + d->offset, (const char *)&ui->old + d->offset) != 0;
    return number(ui, false, d) != number(ui, true, d);
}
/* The contract counts these four when a snapshot is read, without a new revision. */
static const uint16_t seconds[] = {offsetof(xiaotai_ui_snapshot_t, call.talking_s), offsetof(xiaotai_ui_snapshot_t, ai.elapsed_s), offsetof(xiaotai_ui_snapshot_t, room.elapsed_s), offsetof(xiaotai_ui_snapshot_t, view.elapsed_s)};
static bool differ(const xiaotai_ui_snapshot_t *a, const xiaotai_ui_snapshot_t *b, uint16_t at) { return memcmp((const char *)a + at, (const char *)b + at, sizeof(uint32_t)) != 0; }
bool lua_ui_is_news(const xiaotai_ui_snapshot_t *then, const xiaotai_ui_snapshot_t *now)
{
    bool news = then->revision != now->revision; for (int k = 0; k < 4; ++k) news |= differ(then, now, seconds[k]);
    return news;
}
bool lu_seconds_changed(const lua_ui_t *ui, const xiaotai_ui_snapshot_t *now)
{
    for (int k = 0; k < 4; ++k) for (int i = 0; differ(&ui->now, now, seconds[k]) && i < STATES; ++i) if (states[i].offset == seconds[k] && states[i].kind == K_U32 && states[i].count != FROM_CLOCK && (ui->use_states >> i & 1)) return true;
    return false;
}
bool lu_uses_clock(const lua_ui_t *ui)
{
    for (int i = 0; i < STATES; ++i) if (states[i].count == FROM_CLOCK && (ui->use_states >> i & 1)) return true;
    return false;
}
void lu_state_check(lua_State *L, int i, const char *name)
{
    if (i < 0) lu_fail(L, LUA_UI_DENIED, "第 1 版 Lua 接口没有状态 \"%s\"", name);
    if (!(lu_get(L)->use_states >> i & 1)) lu_fail(L, LUA_UI_DENIED, "状态 \"%s\" 没写进 uses.states", name);
}

/* Read-only view: s.muted, s.call.state. Groups are created once. */
typedef struct { bool old; char prefix[9]; } view_t;
static int view_index(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    const view_t *v = luaL_checkudata(L, 1, LU_VIEW_MT);
    const char *key = luaL_checkstring(L, 2);
    if (!v->prefix[0] && lua_getiuservalue(L, 1, 1) == LUA_TTABLE) {
        lua_pushvalue(L, 2);
        if (lua_rawget(L, -2) != LUA_TNIL) return 1;
    }
    char full[40];
    snprintf(full, sizeof full, "%s%s", v->prefix, key);
    const int i = lu_state_find(full);
    lu_state_check(L, i, full);
    lu_state_push(L, v->old ? &ui->old : &ui->now, i);
    return 1;
}
static int view_write(lua_State *L) { return lu_fail(L, LUA_UI_DENIED, "状态只读，不能改 \"%s\"", luaL_tolstring(L, 2, NULL)); }
static int make_view(lua_State *L, bool old)
{
    static const char *const groups[] = {"call", "ai", "room", "view", "binding", "clock"};
    enum { GROUPS = sizeof groups / sizeof *groups };
    view_t *v = lua_newuserdatauv(L, sizeof *v, 1);
    *v = (view_t){.old = old};
    luaL_setmetatable(L, LU_VIEW_MT);
    lua_createtable(L, 0, GROUPS);
    for (unsigned i = 0; i < GROUPS; ++i) {
        view_t *g = lua_newuserdatauv(L, sizeof *g, 0);
        g->old = old;
        snprintf(g->prefix, sizeof g->prefix, "%s.", groups[i]);
        luaL_setmetatable(L, LU_VIEW_MT);
        lua_setfield(L, -2, groups[i]);
    }
    lua_setiuservalue(L, -2, 1);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}
void lu_views(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    lu_metatable(L, LU_VIEW_MT);
    lua_pushcfunction(L, view_index); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, view_write); lua_setfield(L, -2, "__newindex");
    lua_pop(L, 1);
    ui->now_ref = make_view(L, false);
    ui->old_ref = make_view(L, true);
}

static const char *post_error(xiaotai_err_t e)
{
    switch (e) {
    case XIAOTAI_ERR_BUSY: return "busy";
    case XIAOTAI_ERR_NOT_FOUND: return "not_found";
    case XIAOTAI_ERR_INVALID_STATE: return "invalid_state";
    case XIAOTAI_ERR_NOT_SUPPORTED: return "not_supported";
    case XIAOTAI_ERR_NOT_ALLOWED: return "not_allowed";
    default: return "invalid_arg";
    }
}
static int find_declared(lua_State *L, int arg)
{
    const char *name = luaL_checkstring(L, arg);
    const int i = lu_action_find(name);
    if (i < 0) return lu_fail(L, LUA_UI_DENIED, "第 1 版 Lua 接口没有动作 \"%s\"", name);
    if (!(lu_get(L)->use_actions >> i & 1)) return lu_fail(L, LUA_UI_DENIED, "动作 \"%s\" 没写进 uses.actions", name);
    return i;
}
static uint64_t integer_field(lua_State *L, int table, const char *key, uint64_t max)
{
    lua_getfield(L, table, key);
    int ok;
    const lua_Integer v = lua_tointegerx(L, -1, &ok);
    if (!ok || v < 0 || (uint64_t)v > max) luaL_error(L, "%s 要给 0 到 %d 的整数", key, (int)(max > 65535 ? 65535 : max));
    lua_pop(L, 1);
    return (uint64_t)v;
}
/* A microphone opened while something is held down must close when the hold
 * ends, even if the script never hears of it: node deleted, page left, pages
 * unloaded or the script stopped. */
static void close_forget(void);
static void mic_track(lua_ui_t *ui, const xiaotai_ui_request_t *r)
{
    switch (r->action) {
    case XIAOTAI_UI_ROOM_TALK: case XIAOTAI_UI_AI_START:
        close_forget();
        if (ui->held || ui->keys) {
            ui->mic = r->action == XIAOTAI_UI_ROOM_TALK ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_AI_STOP;
            ui->mic_generation = r->action == XIAOTAI_UI_ROOM_TALK ? r->generation : ui->press.ai;
            ui->mic_focus = ui->pressed && lu_focus_enabled(ui) && (ui->held || ui->late);
        }
        break;
    case XIAOTAI_UI_ROOM_LISTEN: case XIAOTAI_UI_ROOM_LEAVE: if (ui->mic == XIAOTAI_UI_ROOM_LISTEN) { ui->mic = 0; ui->mic_focus = false; } break;
    case XIAOTAI_UI_AI_SUBMIT: case XIAOTAI_UI_AI_STOP: if (ui->mic == XIAOTAI_UI_AI_STOP) { ui->mic = 0; ui->mic_focus = false; } break;
    default: break;
    }
}
/* A close must not get lost. While the queue is busy, or the AI session started
 * by this press has no number yet, it is tried again for a second. That outlives
 * the pages, they may be gone. One microphone, so one request; LVGL thread only. */
static struct { lv_timer_t *timer; xiaotai_ui_request_t r; uint64_t before; int left; } closing;
static void close_forget(void) { if (closing.timer) lv_timer_delete(closing.timer); closing.timer = NULL; }
static bool close_try(void)
{
    if (!closing.r.generation) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
        if (xiaotai_ui_snapshot(&s) != XIAOTAI_OK || s.ai.state == XIAOTAI_UI_SESSION_IDLE || s.ai.generation == closing.before) return false;
        closing.r.generation = s.ai.generation;
    }
    return xiaotai_ui_post(&closing.r) != XIAOTAI_ERR_BUSY;
}
static void on_close(lv_timer_t *t) { (void)t; if (close_try() || --closing.left <= 0) close_forget(); }
static void close_later(const xiaotai_ui_request_t *r, uint64_t before)
{
    close_forget(); closing.r = *r; closing.before = before; closing.left = 20; closing.timer = lv_timer_create(on_close, 50, NULL);
}
void lu_mic_off(lua_ui_t *ui)
{
    if (!ui->mic) return;
    const bool ai = ui->mic == XIAOTAI_UI_AI_STOP; /* its number comes after the press, mic_generation is the one before */
    const xiaotai_ui_request_t r = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof r, .action = ui->mic, .generation = ai ? 0 : ui->mic_generation}; ui->mic = 0; ui->mic_focus = false;
    close_later(&r, ai ? ui->mic_generation : 0); if (close_try()) close_forget();
}
int lu_post(lua_State *L, int arg)
{
    lua_ui_t *ui = lu_get(L);
    const action_t *a = &actions[find_declared(L, arg)];
    if (!ui->gesture) return lu_fail(L, LUA_UI_DENIED, "动作 \"%s\" 只能在点按、长按或按键的回调里发", a->name);
    lu_charge(L, 50);
    const lu_gens_t g = ui->pressed ? ui->press : lu_gens(&ui->now);
    xiaotai_ui_request_t r = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof r, .action = a->id};
    const int payload = arg + 1;
    switch (a->gen) {
    case G_CALL: r.generation = g.call; break;
    case G_AI: r.generation = ui->mic != XIAOTAI_UI_AI_STOP ? g.ai : ui->now.ai.generation != ui->mic_generation ? ui->now.ai.generation : 0; break; /* started by this very press: the new number or none */
    case G_ROOM: r.generation = g.room; break;
    case G_VIEW: r.generation = g.view; break;
    case G_BINDING: r.generation = g.binding; break;
    case G_CONTACTS: r.generation = g.contacts; break;
    default: break;
    }
    if (a->gen == G_CONTACTS && a->id != XIAOTAI_UI_WECHAT_AUDIO_DIAL && a->id != XIAOTAI_UI_WECHAT_VIDEO_DIAL) {
        if (lua_type(L, payload) != LUA_TTABLE) return luaL_error(L, "%s 要带 ui.contacts() 里的一项", a->name);
        r.value = (uint16_t)integer_field(L, payload, "index", UINT16_MAX);
        r.generation = integer_field(L, payload, "generation", INT64_MAX);
    }
    if (a->id == XIAOTAI_UI_SET_OUTPUT) {
        r.value = ui->now.volume_percent;
        r.muted = ui->now.muted;
        if (lua_type(L, payload) != LUA_TTABLE) return luaL_error(L, "set_output 要带 { volume=, muted= }");
        if (lua_getfield(L, payload, "volume") != LUA_TNIL) {
            const lua_Number v = luaL_checknumber(L, -1);
            if (v != v) return luaL_error(L, "volume 不是一个数");
            r.value = (uint16_t)(v < 0 ? 0 : v > 100 ? 100 : v + 0.5);
        }
        if (lua_getfield(L, payload, "muted") != LUA_TNIL) r.muted = (uint8_t)lua_toboolean(L, -1);
        lua_pop(L, 2);
    }
    xiaotai_err_t e = a->gen != G_ZERO && !r.generation ? XIAOTAI_ERR_INVALID_STATE : xiaotai_ui_post(&r);
    if (a->id == XIAOTAI_UI_ROOM_LISTEN || a->id == XIAOTAI_UI_AI_SUBMIT || a->id == XIAOTAI_UI_AI_STOP) {
        if (e == XIAOTAI_ERR_BUSY) { close_later(&r, 0); e = XIAOTAI_OK; } /* kept and sent for the script */
        else if (e == XIAOTAI_ERR_INVALID_STATE && a->gen == G_AI) lu_mic_off(ui); /* released before the session showed up: stop it when it does */
    }
    if (e == XIAOTAI_OK) mic_track(ui, &r);
    lua_pushboolean(L, e == XIAOTAI_OK);
    if (e == XIAOTAI_OK) return 1;
    lua_pushstring(L, post_error(e));
    return 2;
}
int lu_can(lua_State *L)
{
    const int i = find_declared(L, 1);
    lua_pushboolean(L, (int)(lu_get(L)->now.actions >> actions[i].id & 1));
    return 1;
}
int lu_contacts(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    lu_state_check(L, lu_state_find("contacts"), "contacts");
    lua_newtable(L);
    for (uint16_t i = 0; i < ui->now.device_count && i < 64; ++i) {
        xiaotai_ui_contact_t c;
        lu_charge(L, 40);
        if (xiaotai_ui_contact(ui->now.contacts_generation, i, &c) != XIAOTAI_OK) break;
        lua_createtable(L, 0, 4);
        lua_pushstring(L, c.name); lua_setfield(L, -2, "name");
        if (c.online_known) { lua_pushboolean(L, c.online); lua_setfield(L, -2, "online"); }
        lua_pushinteger(L, i); lua_setfield(L, -2, "index");
        lua_pushinteger(L, (lua_Integer)ui->now.contacts_generation); lua_setfield(L, -2, "generation");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
int lu_members(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    lu_state_check(L, lu_state_find("members"), "members");
    lua_newtable(L);
    for (uint16_t i = 0; i < ui->now.room_members && i < 32; ++i) {
        xiaotai_ui_room_member_t m;
        lu_charge(L, 40);
        if (xiaotai_ui_room_member(ui->now.revision, i, &m) != XIAOTAI_OK) break;
        lua_createtable(L, 0, 2);
        lua_pushstring(L, m.name); lua_setfield(L, -2, "name");
        lua_pushboolean(L, m.speaking); lua_setfield(L, -2, "speaking");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
