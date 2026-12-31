// SPDX-License-Identifier: MIT
/* 一次回调里建很多节点：电脑上建一个节点只要几微秒，看不出超时，所以这里给每次建对象、写文字、排版记一笔假耗时，
 * 宿主的 now_us 只按这笔账走。要用链接选项 --wrap 换掉三个 LVGL 函数，见 WRAP。用法：lua_ui_turn_test [用例名前缀]。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kit.h"
#include "xiaotai/ui_switch.h"

static int bad, checks; static const char *now_case = "";
#define OK(x) do { ++checks; if (!(x)) { ++bad; printf("  不对 %s:%d  %s\n", now_case, __LINE__, #x); } } while (0)

/* ---- 假耗时 ---- */
static uint64_t us; static uint32_t c_obj, c_text, c_lay, c_tick, fresh_objs; static uint64_t longest; static bool no_clock; static int no_object, no_timer, no_line, no_decoder; /* 数到第几个就建不出来，像 LVGL 的堆满了 */
lv_obj_t *__real_lv_obj_class_create_obj(const lv_obj_class_t *c, lv_obj_t *p); void __real_lv_label_set_text(lv_obj_t *o, const char *s); void __real_lv_obj_update_layout(const lv_obj_t *o);
lv_obj_t *__wrap_lv_obj_class_create_obj(const lv_obj_class_t *c, lv_obj_t *p) { us += c_obj; ++fresh_objs; return __real_lv_obj_class_create_obj(c, p); }
lv_obj_t *__real_lv_obj_create(lv_obj_t *p); lv_obj_t *__wrap_lv_obj_create(lv_obj_t *p) { return no_object && !--no_object ? NULL : __real_lv_obj_create(p); } /* LV_USE_ASSERT_NULL 开着时 LVGL 自己就停在里面，这里模拟关掉它的板子 */
lv_timer_t *__real_lv_timer_create(lv_timer_cb_t f, uint32_t ms, void *d); lv_timer_t *__wrap_lv_timer_create(lv_timer_cb_t f, uint32_t ms, void *d) { return no_timer && !--no_timer ? NULL : __real_lv_timer_create(f, ms, d); }
lv_anim_timeline_t *__real_lv_anim_timeline_create(void); lv_anim_timeline_t *__wrap_lv_anim_timeline_create(void) { return no_line && !--no_line ? NULL : __real_lv_anim_timeline_create(); }
lv_image_decoder_t *__real_lv_image_decoder_create(void); lv_image_decoder_t *__wrap_lv_image_decoder_create(void) { return no_decoder && !--no_decoder ? NULL : __real_lv_image_decoder_create(); }
void __wrap_lv_label_set_text(lv_obj_t *o, const char *s) { us += c_text; __real_lv_label_set_text(o, s); }
void __wrap_lv_obj_update_layout(const lv_obj_t *o) { us += (uint64_t)fresh_objs * c_lay; fresh_objs = 0; __real_lv_obj_update_layout(o); }
static uint64_t now_us(void *c) { (void)c; return us += c_tick; }
static void costs(void) { const char *k = getenv("COST"); const uint32_t n = k ? (uint32_t)atoi(k) : 1000; c_obj = n; c_text = n * 3 / 10; c_lay = n * 4 / 100; c_tick = 10; no_clock = false; longest = 0; } /* 一个节点 1 毫秒：和按指令数估算的真板一个量级，不是实测 */
#define ONE(call) do { const uint64_t a_ = us; call; if (us - a_ > longest) longest = us - a_; } while (0) /* LVGL 任务一口气做了多久 */
static void step(int n) { while (n--) ONE(kit_run(16)); }

/* ---- 宿主 ---- */
static size_t live; static char logs[8192];
static void *count_alloc(void *c, void *p, size_t n)
{
    (void)c; size_t *b = p ? (size_t *)p - 2 : NULL; const size_t old = b ? *b : 0; if (!n) { if (b) { live -= old; free(b); } return NULL; }
    size_t *q = realloc(b, n + 16); if (!q) return NULL;
    live += n - old; *q = n; return q + 2;
}
static const lv_font_t *font(void *c, lua_ui_font_t k, int px) { (void)c; return kit_font(px, k == LUA_UI_FONT_BOLD); }
static void log_line(void *c, const char *s) { (void)c; const size_t n = strlen(logs); snprintf(logs + n, sizeof logs - n, "%s|", s); }
static lua_ui_host_t host(void) { return (lua_ui_host_t){.font = font, .alloc = count_alloc, .log = log_line, .now_us = no_clock ? NULL : now_us, .touch = true, .keys = 0x3f}; }
static lv_obj_t *root; static lua_ui_t *ui; static size_t live0; static uint32_t anims0; static int timers0; static char why[256];
static int timers(void) { int n = 0; for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) ++n; return n; }
static void before(void)
{
    costs(); kit_touch(0, 0, false); kit_run(64); kit_state(KIT_IDLE); root = lv_obj_create(lv_screen_active()); lv_obj_remove_style_all(root); lv_obj_set_size(root, 320, 240); live0 = live; anims0 = lv_anim_count_running(); timers0 = timers(); logs[0] = 0;
}
static void close_ui(void) /* 不管在哪一步卸载，内存、动画、定时器都要回到原样 */
{
    if (ui) OK(lua_ui_close(ui));
    ui = NULL; if (root) lv_obj_delete(root); root = NULL; OK(live == live0); OK(lv_anim_count_running() == anims0); OK(timers() <= timers0); kit_touch(0, 0, false); kit_run(64);
}
static xiaotai_ui_snapshot_t snap(void) { xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s}; xiaotai_ui_snapshot(&s); return s; }
static void feed(void) { const xiaotai_ui_snapshot_t s = snap(); ONE(lua_ui_update(ui, &s)); }
static lua_ui_err_t fault(void) { const char *m; const lua_ui_err_t e = lua_ui_fault(ui, &m); snprintf(why, sizeof why, "%s", m); return e; }
static bool fine(void) { const lua_ui_err_t e = fault(); if (e) printf("  %s：%s\n", lua_ui_err_name(e), why); return !e; }
static bool said(const char *want) { if (!strcmp(logs, want)) return true; printf("  要 %s\n  得 %s\n", want, logs); return false; }

/* 三页：a 小，b 有 N 组（每组一个盒子一行字），c 有 9 组。A 是 a 页里另外加的东西。 */
#define SCRIPT "local N, p, a, hot = %d\n" \
    "local function rows(tag, n) local t = {} for i = 1, n do t[i] = ui.box{ w=36, h=18, bg='#334455', ui.text{ tag .. i, color='#ffffff' } } end return t end\n" \
    "local function page(tag, n) return function() print('搭' .. tag) hot = ui.box{ w=20, h=20, bg='#ff0000', dx=0, anim={ dx=200, ms=400, ease='linear' } } return ui.box{ w='fill', h='fill', bg='#102030', flex='row_wrap', gap=2, hot, rows(tag, n) } end end\n" \
    "return { api=1, id='s', name='s', uses={ states={'call.state','call.peer','volume_percent','room.state'}, actions={'answer','hangup','room_talk','room_listen','set_output'} },\n" \
    "mount=function(ui) p = ui.pages{ start='a', a=function() a = ui.box{ w='fill', h='fill', bg='#ffffff', %s } return a end, b=page('b', N), c=page('c', 9) } %s return p end,\n" \
    "update=function(ui, s, old) %s end, key=function(ui, k, e) %s end }"
static lua_ui_err_t start_n(int n, const char *in_a, const char *mount, const char *update, const char *key)
{
    static char s[16384]; snprintf(s, sizeof s, SCRIPT, n, in_a, mount, update, key); const lua_ui_host_t h = host(); lua_ui_err_t e = lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why); if (e) { printf("  装不上：%s\n", why); return e; }
    e = lua_ui_mount(ui, root, 320, 240); if (e) fine(); else feed(); step(3); longest = 0; return e;
}
static lua_ui_err_t start(const char *in_a, const char *mount, const char *update, const char *key) { return start_n(30, in_a, mount, update, key); }
static lv_obj_t *pages(void) { return lv_obj_get_child(lv_obj_get_child(root, 0), 0); }
static int page_count(void) { return (int)lv_obj_get_child_count(pages()); }
static lv_obj_t *front(void) { lv_obj_t *o = NULL; for (int i = 0; i < page_count(); ++i) { lv_obj_t *k = lv_obj_get_child(pages(), i); if (!lv_obj_has_flag(k, LV_OBJ_FLAG_HIDDEN)) o = k; } return o ? lv_obj_get_child(o, 0) : NULL; }
static int groups(void) { lv_obj_t *f = front(); return f ? (int)lv_obj_get_child_count(f) : -1; }
static bool ready(int n) { for (int i = 0; i < 60 && ui && !fault(); ++i) { if (groups() == n && page_count() == 1) { step(2); return true; } step(1); } printf("  没等到 %d 组的页面，现在 %d 组\n", n, groups()); return false; }
enum { B = 31, C = 10 }; /* b、c 两页根盒子的子节点数，多一个会动的 */
static bool short_turns(void) { if (longest < 20000) return true; printf("  最长一口气 %u 微秒\n", (unsigned)longest); return false; } /* 每口气 20 毫秒以内 */
#ifdef LUA_UI_TURN_US
static uint32_t turns(void) { return lua_ui_stats(ui).turns_peak; }
#else
static uint32_t turns(void) { return 1; }
#endif

/* ---- 谁换的页都一样：点按、长按、按键、定时器、update、watch、动画结束、时间线外再加 ---- */
static void t_go_everywhere(void)
{
    static const struct { const char *in_a, *mount, *update, *key; int how; } c[] = {{"on_tap=function() p:go('b') print('完') end", "", "", "", 1}, {"on_long=function() p:go('b', 'left', 100) print('完') end", "", "", "", 2},
        {"", "", "", "if k == 'main' and e == 'tap' then p:go('b', 'none') print('完') end", 3}, {"", "ui.after(60, function() p:go('b', 'up') print('完') end)", "", "", 0},
        {"", "", "if s.call.state == 'talking' then p:go('b') print('完') end", "", 4}, {"", "ui.watch('call.state', function(now) if now == 'talking' then p:go('b') print('完') end end)", "", "", 4},
        {"anim={ opa=0.9, ms=80, done=function() p:go('b') print('完') end }", "", "", "", 0}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        before(); OK(start(c[i].in_a, c[i].mount, c[i].update, c[i].key) == LUA_UI_OK);
        switch (c[i].how) { case 1: kit_touch(99, 99, true); step(4); kit_touch(99, 99, false); break; case 2: kit_touch(99, 99, true); step(40); kit_touch(99, 99, false); break; case 3: ONE(lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP)); break; case 4: kit_state(KIT_TALKING); feed(); break; default: break; }
        OK(ready(B)); OK(fine()); OK(short_turns()); OK(turns() > 3); if (!said("搭b|完|")) { OK(false); printf("  第 %u 种\n", i); } close_ui();
    }
}
static void t_add(void) /* 一口气加六十个节点；清空重建；改很多节点 */
{
    static const char *const c[] = {"for i = 1, 60 do a:add(ui.box{ w=5, h=5, bg='#f00' }) end", "a:add(ui.box{ w=9, h=9 }) a:clear() for i = 1, 60 do a:add(ui.box{ w=5, h=5, bg='#f00' }) end", "a:add(ui.box{ flex='row_wrap', w=200, h=100, rows('x', 30) }) for i = 1, 59 do a:add(ui.box{ w=5, h=5 }) end",
        "local t = {} for i = 1, 60 do t[i] = ui.text{ 'n' .. i } a:add(t[i]) end for i = 1, 60 do t[i]:set{ '第' .. i } end"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        char tap[600]; snprintf(tap, sizeof tap, "on_tap=function() print('始') %s print('完') end", c[i]); before(); OK(start(tap, "", "", "") == LUA_UI_OK); kit_touch(99, 99, true); step(4); kit_touch(99, 99, false);
        kit_stats_reset(); int during = 0; for (int k = 0; k < 60 && !fault(); ++k) { const bool was = strstr(logs, "始") != NULL; step(1); if (strstr(logs, "完")) break; if (was) during = (int)kit_stats().refreshes; else kit_stats_reset(); }
        OK(!during); /* 只做了一半的样子不能上屏 */ step(4); OK(fine()); OK(short_turns()); OK(said("始|完|")); OK(groups() == 60); OK(kit_stats().refreshes > 0); close_ui();
    }
}
static void t_old_page_lives(void) /* 建新页的时候旧页还在，它的动画还在动，画面还在刷新；新页一露面就是完整的，字已经断好行 */
{
    before(); OK(start("ui.box{ w=40, h=40, bg='#00ff00', anim={ dx=200, ms=2000, loop=true, ease='linear' } }, on_tap=function() p:go('b', 'none') end", "", "", "") == LUA_UI_OK); lv_obj_t *old = lv_obj_get_child(pages(), 0), *ball = lv_obj_get_child(lv_obj_get_child(old, 0), 0);
    kit_touch(99, 99, true); step(4); kit_touch(99, 99, false); int seen = 0, moved = 0, half = 0, drawn = 0; int32_t x = -1;
    for (int k = 0; k < 60 && !fault(); ++k) {
        kit_stats_reset(); step(1); if (page_count() == 1) { if (lv_obj_get_child(pages(), 0) != old) break; continue; }
        ++seen; if (lv_obj_has_flag(old, LV_OBJ_FLAG_HIDDEN) || !lv_obj_has_flag(lv_obj_get_child(pages(), 1), LV_OBJ_FLAG_HIDDEN)) ++half;
        const int32_t now = lv_obj_get_style_translate_x(ball, 0); moved += now != x; x = now; drawn += kit_stats().refreshes > 0;
    }
    OK(seen > 3); OK(!half); OK(moved > seen - 3); OK(drawn > seen / 2); OK(fine()); OK(ready(B)); close_ui();
}

static void t_lines_last(void) /* 先换页，再把外框改宽：断行按脚本跑完以后的宽度，和不分拍时一样 */
{
    char text[2][400]; for (int k = 0; k < 2; ++k) {
        before(); if (k) c_obj = c_text = c_lay = c_tick = 0; const char *s = "local p, f\nreturn { api=1, id='s', name='s', mount=function(ui) p = ui.pages{ start='a', a=function() return ui.box{} end, b=function() local t = {} for i = 1, 30 do t[i] = ui.box{ w=8, h=8 } end\n"
            "return ui.box{ w='fill', flex='column', ui.text{ 'one two three four five six seven eight nine ten' }, ui.box{ w='fill', h=20, t } } end } f = ui.box{ w=90, h='fill', p } return f end, key=function() p:go('b', 'none') f:set{ w=300 } end }";
        const lua_ui_host_t h = host(); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); step(2); ONE(lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP)); step(40); OK(fine()); OK(k ? turns() == 1 : turns() > 3); OK(short_turns());
        lv_obj_t *pg = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0), 0), *l = lv_obj_get_child(lv_obj_get_child(pg, 0), 0); snprintf(text[k], sizeof text[k], "%s", lv_label_get_text(l)); OK(lv_obj_get_width(l) > 200); close_ui();
    }
    OK(!strcmp(text[0], text[1])); if (strcmp(text[0], text[1])) printf("  %s\n  %s\n", text[0], text[1]);
}

/* ---- 建到一半发生的事，一件都不能丢 ---- */
#define KEYS "print(k, e)"
#define SHOW "print('u ' .. s.call.state .. (old and ' ' .. old.call.state or ' -'))"
static void half(void) { for (int k = 0; k < 60 && !strstr(logs, "搭b") && !fault(); ++k) step(1); step(1); OK(!strstr(logs, "完")); OK(page_count() == 2); } /* 停在半路 */
static void t_call_midway(void)
{
    before(); OK(start("", "ui.after(50, function() p:go('b') print('完') end)", SHOW, "") == LUA_UI_OK); logs[0] = 0; half();
    kit_state(KIT_DIALING); feed(); step(1); kit_state(KIT_INCOMING); feed(); OK(ready(B)); OK(said("搭b|完|u ringing idle|")); /* 只送最新的一份，在页面建完之后 */ OK(fine()); OK(short_turns()); close_ui();
    before(); OK(start("", "ui.after(50, function() p:go('b') print('完') end)", "print('u ' .. s.call.state) if s.call.state == 'ringing' then p:go('c', 'none') end", "") == LUA_UI_OK); logs[0] = 0; half();
    kit_state(KIT_INCOMING); feed(); OK(ready(C)); OK(said("搭b|完|u ringing|搭c|")); OK(fine()); close_ui();
}
static void t_keys_midway(void)
{
    before(); OK(start("", "ui.after(50, function() p:go('b') print('完') end)", "", KEYS) == LUA_UI_OK); half();
    ONE(lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS)); step(1); ONE(lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP)); ONE(lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_RELEASE)); ONE(lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP));
    OK(ready(B)); OK(said("搭b|完|ptt  press|vol_up  tap|ptt  release|main  tap|")); OK(fine()); OK(short_turns()); close_ui();
    before(); OK(start("", "ui.after(50, function() p:go('b') print('完') end)", "", "print(e)") == LUA_UI_OK); half(); char want[400] = "搭b|完|"; /* 比队列还长也不丢，次序不乱 */
    for (int i = 0; i < 20; ++i) { lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS); lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_RELEASE); strcat(want, "press|release|"); } OK(ready(B)); OK(said(want)); OK(fine()); close_ui();
    /* 七个键和一根手指都按着，队里又排满了：暂停时该松开的一次不少，也不在暂停里补跑脚本 */
    before(); lua_ui_host_t h = host(); h.keys = 0xff; static char s[16384]; snprintf(s, sizeof s, SCRIPT, 30, "ui.box{ w=100, h=100, bg='#fff', on_press=function() end, on_release=function() print('手') end }", "ui.after(50, function() p:go('b') print('完') end)", "", "if e == 'release' then print(k) end");
    OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); step(1); kit_touch(50, 50, true); step(2); for (int k = 0; k < LUA_UI_KEYS; ++k) lua_ui_key(ui, (lua_ui_key_t)k, LUA_UI_KEY_PRESS);
    half(); for (int i = 0; i < 30; ++i) lua_ui_key(ui, LUA_UI_KEY_AUX2, LUA_UI_KEY_TAP); ONE(lua_ui_pause(ui, true)); longest = 0; ONE(lua_ui_pause(ui, false)); OK(ready(B)); OK(strstr(logs, "手|main|vol_up|vol_down|ptt|call|aux1|aux2|")); OK(fine()); kit_touch(50, 50, false); close_ui();
}
static void t_release_midway(void) /* 按着说话时开始建新页，建到一半松手：写成动作名的当场就停，写成函数的建完马上停；页面换走了也只停一次 */
{
    static const struct { const char *up; bool at_once; } c[] = {{"on_release='room_listen'", true}, {"on_release=function() ui.post('room_listen') end", false}, {"on_tap=function() end", true}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) for (int stay = 0; stay < 2; ++stay) {
        char in[300]; snprintf(in, sizeof in, "ui.box{ w=100, h=100, bg='#fff', on_press='room_talk', %s }", c[i].up); before(); kit_state(KIT_ROOM);
        OK(start_n(60, in, stay ? "ui.after(200, function() print('搭b') for i = 1, 120 do a:add(ui.box{ w=9, h=9 }) end print('完') end)" : "ui.after(200, function() p:go('b') print('完') end)", "", "") == LUA_UI_OK); const unsigned p = kit_posts();
        kit_touch(50, 50, true); for (int k = 0; k < 40 && !strstr(logs, "搭b"); ++k) step(1); OK(kit_posts() == p + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK); step(1); OK(!strstr(logs, "完"));
        kit_touch(50, 50, false); step(3); OK((kit_posts() == p + 2) == c[i].at_once); step(40); if (i < 2 || !stay) { OK(kit_posts() == p + 2); OK(kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN && kit_last_post().generation == 31); }
        OK(fine()); OK(short_turns()); close_ui(); OK(kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN && kit_posts() == p + 2);
    }
    for (unsigned i = 0; i < 2; ++i) { /* 手指一直没抬，页面换走了：换的那一刻就停，不等过场做完 */
        char in[300]; snprintf(in, sizeof in, "ui.box{ w=100, h=100, bg='#fff', on_press='room_talk', %s }", c[i].up); before(); kit_state(KIT_ROOM); OK(start(in, "ui.after(200, function() p:go('b', 'left', 1500) print('完') end)", "", "") == LUA_UI_OK);
        const unsigned p = kit_posts(); kit_touch(50, 50, true); for (int k = 0; k < 60 && !strstr(logs, "完"); ++k) step(1); step(4); OK(page_count() == 2); OK(kit_posts() == p + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN); kit_touch(50, 50, false); step(120); OK(page_count() == 1); OK(kit_posts() == p + 2); OK(fine()); close_ui();
    }
}
static void t_press_midway(void) /* 建到一半按下又松开：先开后关，不多不少 */
{
    static const char *const c[] = {"on_press='room_talk', on_release='room_listen'", "on_press=function() ui.post('room_talk') end, on_release=function() ui.post('room_listen') end", "on_press=function() ui.post('room_talk') end, on_release='room_listen'"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) for (int stay = 0; stay < 2; ++stay) {
        char in[300]; snprintf(in, sizeof in, "ui.box{ w=100, h=100, bg='#fff', %s }", c[i]); before(); kit_state(KIT_ROOM); OK(start_n(60, in, stay ? "ui.after(50, function() print('搭b') for i = 1, 120 do a:add(ui.box{ w=9, h=9 }) end print('完') end)" : "ui.after(50, function() p:go('b') print('完') end)", "", "") == LUA_UI_OK);
        const unsigned p = kit_posts(); for (int k = 0; k < 40 && !strstr(logs, "搭b"); ++k) step(1); kit_touch(50, 50, true); step(3); kit_touch(50, 50, false); step(3); OK(!strstr(logs, "完")); step(40); OK(fine());
        const unsigned n = kit_posts() - p; OK(stay || i == 0 ? n == 2 : n == 0 || n == 2); if (n) OK(kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN); close_ui(); OK(kit_posts() == p + n);
    }
}
static void t_tap_midway(void) /* 旧页还看得见，点它还算数，只算一次；连点两下换页不会乱 */
{
    before(); kit_state(KIT_TALKING); OK(start("ui.box{ w=100, h=100, bg='#fff', on_tap='hangup' }, ui.box{ x=150, y=0, w=100, h=100, bg='#fff', on_tap=function() print('点') end }", "ui.after(50, function() p:go('b') print('完') end)", "", "") == LUA_UI_OK); half(); unsigned p = kit_posts();
    kit_touch(50, 50, true); step(2); kit_touch(50, 50, false); step(2); OK(kit_posts() == p + 1 && kit_last_post().action == XIAOTAI_UI_HANGUP && kit_last_post().generation == 21); /* 挂断不等 */ OK(!strstr(logs, "完")); OK(ready(B)); OK(kit_posts() == p + 1); OK(fine()); close_ui();
    before(); OK(start("ui.box{ x=150, y=0, w=100, h=100, bg='#fff', on_tap=function() print('点') end }", "ui.after(50, function() p:go('b') print('完') end)", "", "") == LUA_UI_OK); half(); kit_touch(200, 50, true); step(2); kit_touch(200, 50, false); step(2); OK(ready(B)); OK(said("搭b|完|点|")); OK(fine()); close_ui();
    before(); OK(start("on_tap=function() print('点') p:go('b') end", "", "", "") == LUA_UI_OK); for (int i = 0; i < 2; ++i) { kit_touch(200, 50, true); step(2); kit_touch(200, 50, false); step(2); } OK(ready(B)); OK(said("点|搭b|点|")); OK(fine()); close_ui();
}
static void t_go_again_midway(void) /* 建到一半又要去别处：先建完，马上再走，两页都收干净 */
{
    before(); OK(start("on_tap=function() p:go('c', 'none') print('改去c') end", "ui.after(50, function() p:go('b') print('完') end)", "", "") == LUA_UI_OK); half(); kit_touch(200, 50, true); step(2); kit_touch(200, 50, false); step(2); OK(ready(C)); OK(said("搭b|完|搭c|改去c|")); OK(fine()); step(30); OK(page_count() == 1); OK(lua_ui_stats(ui).nodes == 1 + 1 + 1 + 9 * 2 + 1); close_ui();
    before(); OK(start("", "ui.after(50, function() p:go('b') p:go('c', 'left', 100) p:go('b', 'none') print('完') end)", "", "") == LUA_UI_OK); OK(ready(B)); OK(said("搭b|搭c|搭b|完|")); OK(fine()); step(30); OK(lua_ui_stats(ui).nodes == 1 + 1 + 1 + 30 * 2 + 1); close_ui();
}
static void t_timers_midway(void) /* 到点的定时器和做完的动画等一等，不会丢；新页的动画从露面那一刻一起开始 */
{
    before(); OK(start("ui.box{ w=9, h=9, bg='#fff', anim={ dx=9, ms=120, done=function() print('动画完') end } }", "ui.after(50, function() for i = 1, 60 do a:add(ui.box{ w=5, h=5 }) end print('完') end) ui.after(150, function() print('钟') end)", "", "") == LUA_UI_OK); for (int k = 0; k < 60 && !logs[0]; ++k) step(1); step(3); OK(fine());
    OK(!strncmp(logs, "完|", strlen("完|"))); OK(strstr(logs, "钟|")); OK(strstr(logs, "动画完|")); /* 一空下来就轮到它们，不再等一个周期 */ close_ui();
    before(); OK(start("on_tap=function() p:go('b', 'none') ui.after(50, function() print(hot:at('dx')) end) end", "", "", "") == LUA_UI_OK); kit_touch(200, 50, true); step(2); kit_touch(200, 50, false); bool first = true;
    for (int k = 0; k < 60 && !fault(); ++k) { step(1); if (groups() != B) continue; const int32_t x = lv_obj_get_style_translate_x(lv_obj_get_child(front(), 0), 0); if (first) OK(x <= 16); /* 400 毫秒走 200：露面后头一两帧 */ first = false; } OK(!first); OK(fine()); close_ui();
}

/* ---- 建到一半收场 ---- */
static void t_close_midway(void) /* 卸载、脚本出错、救援、超节点，停在每一拍都试一遍 */
{
    static const struct { const char *mount; lua_ui_err_t e; } c[] = {{"ui.after(50, function() p:go('b') print('完') end)", LUA_UI_OK}, {"ui.after(50, function() for i = 1, 60 do a:add(ui.box{ w=5, h=5, i == 25 and ui.box{ colr=1 } }) end end)", LUA_UI_SCRIPT}, {"ui.after(50, function() for i = 1, 40 do a:add(ui.box{ w=ui.bind('volume_percent', function(v) if i == 25 then error('x') end return v end) }) end end)", LUA_UI_SCRIPT}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) for (int stop = 1; stop < 14; stop += 1) {
        before(); OK(start("ui.box{ w=100, h=100, on_press=function() end }", c[i].mount, "", "") == LUA_UI_OK); kit_touch(50, 50, true); step(stop); if (stop == 13 && c[i].e) { OK(fault() == c[i].e); OK(strstr(why, "t.lua:")); } if (stop & 1) { kit_state(KIT_INCOMING); feed(); lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS); } close_ui();
    }
    for (int i = 0; i < 4; ++i) { /* 按着说话，建到一半卸载：松手补上，话筒关掉，只一次。0 动作名 1 函数 2 没写 3 实体键 */
        static const char *const up[] = {", on_release='room_listen'", ", on_release=function() print('松手') ui.post('room_listen') end", "", ""}; char in[200]; snprintf(in, sizeof in, "ui.box{ w=100, h=100, bg='#fff'%s%s }", i < 3 ? ", on_press='room_talk'" : "", up[i]); before(); kit_state(KIT_ROOM);
        OK(start(in, "ui.after(200, function() p:go('b') print('完') end)", "", "if k == 'ptt' then print(e) ui.post(e == 'press' and 'room_talk' or 'room_listen') end") == LUA_UI_OK); const unsigned p = kit_posts(); if (i < 3) kit_touch(50, 50, true); else lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS);
        half(); OK(kit_posts() == p + 1); OK(lua_ui_close(ui)); ui = NULL; if (i == 1) OK(strstr(logs, "松手|")); if (i == 3) OK(strstr(logs, "release|")); /* 脚本自己也听到了 */ OK(kit_posts() == p + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN && kit_last_post().generation == 31); close_ui(); OK(kit_posts() == p + 2);
    }
    before(); OK(start("", "ui.after(50, function() p:go('b') print('完') end)", "", "") == LUA_UI_OK); half(); lua_ui_abort(ui); step(1); OK(fault() == LUA_UI_ABORTED); OK(!strstr(logs, "完")); step(5); close_ui(); /* 长按主键马上生效 */
    before(); OK(start("", "ui.after(50, function() for i = 1, 500 do a:add(ui.box{ w=1, h=1 }) end end)", "", "") == LUA_UI_OK); c_obj = c_obj / 5; step(60); OK(fault() == LUA_UI_NODES || fault() == LUA_UI_STEPS); close_ui();
    before(); OK(start("", "ui.after(50, function() p:go('b') end)", "", "") == LUA_UI_OK); half(); lv_obj_delete(root); root = NULL; step(5); OK(lua_ui_close(ui)); ui = NULL; close_ui(); /* 外面先把根节点删了 */
}
static int p_up; static bool p_mount(lv_obj_t *r, int w, int h) { (void)w; (void)h; ++p_up; lv_obj_create(r); return true; } static void p_update(const xiaotai_ui_snapshot_t *n, const xiaotai_ui_snapshot_t *o) { (void)n; (void)o; } static void p_unmount(void) { --p_up; } static const ui_face_t p_face = {"phone", p_mount, p_update, p_unmount};
static void t_cover_midway(void) /* 建到一半来电，脚本不会接：内置来电页马上盖上；挂断后回来，那一页接着建完；按着说话的先停 */
{
    for (int fn = 0; fn < 2; ++fn) { /* 松手写成动作名、写成函数 */
    static char s[16384]; snprintf(s, sizeof s, SCRIPT, 30, fn ? "ui.box{ w=100, h=100, bg='#fff', on_press='room_talk', on_release=function() print('松手') ui.post('room_listen') end }" : "ui.box{ w=100, h=100, bg='#fff', on_press='room_talk', on_release='room_listen' }", "ui.after(400, function() p:go('b') print('完') end)", "", KEYS); char *q = strstr(s, "'answer',"); memset(q, ' ', 9); before(); kit_state(KIT_ROOM); const lua_ui_host_t h = host();
    ui_switch_t *w = ui_switch_create(root, 320, 240, &p_face); OK(ui_switch_to_lua(w, &h, s, strlen(s), "t.lua") == LUA_UI_OK); ui = ui_switch_lua(w); step(3); const unsigned p = kit_posts(); kit_touch(50, 50, true); for (int k = 0; k < 60 && !strstr(logs, "搭b"); ++k) { ui_switch_tick(w); step(1); } step(1); OK(!strstr(logs, "完")); OK(kit_posts() == p + 1); longest = 0;
    ui_switch_key(w, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP); kit_state(KIT_INCOMING); ONE(ui_switch_tick(w)); OK(p_up == 1); OK(ui_switch_report(w).cover == UI_COVER_CALL); OK(kit_posts() == p + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN); /* 当场 */
    for (int k = 0; k < 30; ++k) { ui_switch_tick(w); step(1); } OK(!strstr(logs, "完")); kit_touch(50, 50, false); step(3); kit_state(KIT_IDLE); for (int k = 0; k < 60; ++k) { ui_switch_tick(w); step(1); } OK(p_up == 0); OK(strstr(logs, "完")); OK(!strstr(logs, "vol_up")); /* 接管前没来得及处理的按键作废，不能隔了一通电话再生效 */
    OK(ui_switch_lua(w) == ui && fine()); OK(short_turns()); lv_obj_t *pg = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, (int32_t)lv_obj_get_child_count(root) - 1), 0), 0); OK(pg && lv_obj_get_child_count(pg) == 1 && lv_obj_get_child_count(lv_obj_get_child(lv_obj_get_child(pg, 0), 0)) == B); OK(kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN); if (fn) OK(strstr(logs, "完|松手|")); /* 脚本回来以后还是会听到那次松手 */ else OK(kit_posts() == p + 2);
    ui = NULL; ui_switch_destroy(w); close_ui(); }
}

/* ---- 写坏了的照样停 ---- */
static void t_still_limited(void)
{
    static const struct { const char *body; lua_ui_err_t e, or_e; bool builds; } c[] = {{"p:go('b') while true do end", LUA_UI_STEPS, LUA_UI_TIME, false}, {"while true do a:add(ui.box{ w=1, h=1 }) a:clear() end", LUA_UI_TIME, LUA_UI_STEPS, true}, {"while true do p:go('b', 'none') p:go('c', 'none') end", LUA_UI_TIME, LUA_UI_STEPS, true}, {"while true do a:set{ bg='#123' } end", LUA_UI_STEPS, LUA_UI_TIME, false},
        {"local function f() a:add(ui.box{ w=1, h=1 }) return f() end f()", LUA_UI_TIME, LUA_UI_STEPS, true}, {"while true do end", LUA_UI_STEPS, LUA_UI_TIME, false}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { char m[300]; snprintf(m, sizeof m, "ui.after(50, function() %s end)", c[i].body); before(); OK(start("", m, "", "") == LUA_UI_OK); const uint64_t from = us; step(80); const lua_ui_err_t e = fault(); OK(e == c[i].e || e == c[i].or_e); OK(strstr(why, "t.lua:")); OK(us - from < (c[i].builds ? 1200000U : 500000U)); /* 光转圈的和以前一样快停；边转边建节点的封在 1 秒上下，中间一直让出 */ if (longest > 30000) printf("  第 %u 个最长一口气 %u 微秒\n", i, (unsigned)longest); OK(longest <= 30000); close_ui(); }
    before(); c_tick = 600; OK(start("", "ui.after(50, function() p:go('b') local n = 0 for i = 1, 14000 do n = n + 1 end end)", "", "") == LUA_UI_OK); step(60); OK(fault() == LUA_UI_TIME); OK(strstr(why, "20 毫秒")); close_ui(); /* 建完以后脚本自己慢，20 毫秒照样算 */
    before(); OK(start("", "ui.after(50, function() a:add(ui.box{ w=ui.bind('volume_percent', function(v) local n = 0 for i = 1, 14000 do n = n + 1 end return v end) }) end)", "", "") == LUA_UI_OK); c_tick = 600; step(60); OK(fault() == LUA_UI_TIME); OK(strstr(why, "20 毫秒")); close_ui(); /* 绑定函数是脚本的代码，不算建节点 */
    before(); no_clock = true; OK(start("", "ui.after(50, function() while true do a:add(ui.box{ w=1, h=1 }) a:clear() end end)", "", "") == LUA_UI_OK); step(200); OK(fault() == LUA_UI_STEPS); close_ui(); /* 没有时钟：指令数跨拍累计，分了拍也逃不掉 */
    /* 分拍也有总数：0.9 秒做得完，中间一直让出；1.1 秒停。一个节点 1 毫秒、2 毫秒各量一次，算出要多慢 */
    static const uint32_t want[] = {0, 0, 900, 1100}; uint64_t took[4];
    for (int k = 0; k < 4; ++k) {
        const uint32_t cost = k < 2 ? 1000U * (uint32_t)(k + 1) : 1000U + (uint32_t)((want[k] * 1000ULL - took[0]) * 1000 / (took[1] - took[0]));
        before(); OK(start_n(60, "", "ui.after(50, function() p:go('b', 'none') end)", "", "") == LUA_UI_OK); c_obj = cost; c_text = cost * 3 / 10; c_lay = cost * 4 / 100;
        const uint64_t from = us; step(200); took[k] = us - from; if (k < 3) { OK(fine()); OK(groups() == 61); OK(turns() > 20); if (k == 2) OK(took[k] > 890000 && took[k] < 910000); } else { OK(fault() == LUA_UI_TIME); OK(strstr(why, "1000 毫秒")); } close_ui();
    }
}

/* ---- 只写描述、还没建控件，也算脚本时间：写得长的页面中间也要让出 ---- */
static void t_long_to_write(void)
{
    /* 每看一次钟 0.4 毫秒：慢板上写一个节点的描述差不多这么久。三种写法：搭页面的函数里、点一下当场写好再加、函数里再套函数 */
    static const struct { const char *in_a, *mount; int groups; } c[] = {{"on_tap=function() p:go('b') print('完') end", "", 61}, {"on_tap=function() for _, v in ipairs(rows('x', 60)) do a:add(v) end print('完') end", "", 60},
        {"on_tap=function() local function deep(n) if n == 0 then return rows('y', 60) end return deep(n - 1) end for _, v in ipairs(deep(9)) do a:add(v) end print('完') end", "", 60}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        before(); OK(start_n(60, c[i].in_a, c[i].mount, "", "") == LUA_UI_OK); c_obj = c_text = c_lay = 0; c_tick = 400; kit_touch(99, 99, true); step(4); longest = 0; kit_touch(99, 99, false);
        for (int k = 0; k < 200 && !fault() && !strstr(logs, "完"); ++k) step(1);
        OK(fine()); OK(strstr(logs, "完")); step(20); if (turns() <= 5) { OK(false); printf("  第 %u 种只分了 %u 拍\n", i, (unsigned)turns()); } OK(groups() == c[i].groups); OK(short_turns()); close_ui();
    }
    /* 让出的时候页面函数还没写完：旧页照旧在屏上，这期间来的键排队，页面里建的定时器归新页 */
    before(); OK(start_n(60, "", "ui.after(50, function() p:go('b') print('完') end)", "", KEYS) == LUA_UI_OK); c_obj = c_text = c_lay = 0; c_tick = 400; logs[0] = 0; for (int k = 0; k < 60 && !strstr(logs, "搭b"); ++k) step(1);
    OK(!strstr(logs, "完")); OK(page_count() == 2); OK(lv_obj_has_flag(lv_obj_get_child(pages(), 1), LV_OBJ_FLAG_HIDDEN)); OK(!lv_obj_has_flag(lv_obj_get_child(pages(), 0), LV_OBJ_FLAG_HIDDEN)); lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); OK(!strstr(logs, "main"));
    for (int k = 0; k < 200 && !fault() && !strstr(logs, "main"); ++k) step(1);
        OK(fine()); OK(said("搭b|完|main  tap|")); step(20); OK(groups() == 61 && page_count() == 1); close_ui();
    /* 半路关掉，什么都不漏 */
    for (int k = 1; k < 12; ++k) { before(); OK(start_n(60, "", "ui.after(50, function() p:go('b') end)", "", "") == LUA_UI_OK); c_obj = c_text = c_lay = 0; c_tick = 400; for (int j = 0; j < 60 && !strstr(logs, "搭b"); ++j) step(1); step(k); close_ui(); }
    /* 页面函数返回的不是节点：让出过以后照样说得清是哪一页 */
    before(); OK(start("", "ui.after(50, function() p:go('b') end)", "", "") == LUA_UI_OK); close_ui(); before(); { const char *s = "local p\nreturn { api=1, id='s', name='s', mount=function(ui) p = ui.pages{ start='a', a=function() return ui.box{} end,\nb=function() for i = 1, 60 do local _ = ui.box{ w=1 } end return 5 end } ui.after(50, function() p:go('b') end) return p end }"; const lua_ui_host_t h = host();
        OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); c_tick = 400; step(60); OK(fault() == LUA_UI_SCRIPT); if (!strstr(why, "t.lua:3") || !strstr(why, "页面 \"b\" 的函数要返回一个节点")) { OK(false); printf("  %s\n", why); } close_ui(); }
}

/* ---- 加载和首页：不分拍，单独一档 ---- */
/* 慢板上打开一个作品：mount 里建 60 组，或者读文件时算一阵，正好花 want 毫秒 */
static uint64_t opening(uint32_t cost, uint32_t tick, const char *script, lua_ui_err_t *e)
{
    before(); c_obj = cost; c_text = cost * 3 / 10; c_lay = cost * 4 / 100; c_tick = tick; const lua_ui_host_t h = host(); const uint64_t from = us;
    *e = lua_ui_open(&ui, &h, script, strlen(script), "t.lua", why, sizeof why); if (!*e) { *e = lua_ui_mount(ui, root, 320, 240); fault(); } else ui = NULL;
    const uint64_t took = us - from; if (!*e) { feed(); step(3); OK(fine()); } close_ui(); return took;
}
static void t_open_slowly(void)
{
    static const char build[] = "return { api=1, id='s', name='s', mount=function(ui) local t = {} for i = 1, 60 do t[i] = ui.box{ w=36, h=18, ui.text{ 'n' .. i } } end return ui.box{ w='fill', h='fill', flex='row_wrap', t } end }",
        count[] = "local n = 0 for i = 1, 90000 do n = n + 1 end return { api=1, id='s', name='s', mount=function(ui) return ui.box{} end }";
    static const uint32_t want[] = {379, 1400, 1600}; lua_ui_err_t e;
    const uint64_t b = opening(1000, 0, build, &e); OK(!e); const uint64_t n = opening(0, 100, count, &e); OK(!e); OK(b > 60000 && n > 10000);
    for (unsigned i = 0; i < sizeof want / sizeof *want; ++i) {
        uint64_t took = opening((uint32_t)(want[i] * 1000000ULL / b), 0, build, &e); if (want[i] < 1500) { OK(!e); OK(took / 1000 >= want[i] - 5 && took / 1000 <= want[i] + 5); } else { OK(e == LUA_UI_TIME); OK(strstr(why, "1500 毫秒")); OK(took < 1560000); }
        took = opening(0, (uint32_t)(want[i] * 100000ULL / n), count, &e); if (want[i] < 1500) { OK(!e); OK(took / 1000 >= want[i] - 25 && took / 1000 <= want[i] + 25); } else { OK(e == LUA_UI_TIME); OK(strstr(why, "1500 毫秒")); OK(took < 1560000); }
    }
    /* 写成死循环的，时限放宽以后还是在 400000 条指令那里停：每 250 条 100 微秒，光转圈 0.16 秒，和以前一样 */
    static const char *const stuck[] = {"while true do end", "return { api=1, id='s', name='s', mount=function(ui) while true do end end }"};
    for (unsigned i = 0; i < sizeof stuck / sizeof *stuck; ++i) { const uint64_t took = opening(0, 100, stuck[i], &e); OK(e == LUA_UI_STEPS); OK(took < 300000); }
    /* 没完没了建节点的，花的不是指令：最迟 1.5 秒停 */
    const uint64_t took = opening(5000, 10, "return { api=1, id='s', name='s', mount=function(ui) while true do ui.box{ w=1, h=1 } end end }", &e); OK(e == LUA_UI_TIME || e == LUA_UI_NODES || e == LUA_UI_MEMORY || e == LUA_UI_STEPS); OK(took < 1560000);
}

/* ---- 不分拍的情形 ---- */
static void t_small_is_whole(void) /* 小页面还是一次做完，下一帧就在 */
{
    before(); c_obj = 100; c_text = 30; OK(start("", "", "", "if e == 'tap' then p:go('c', 'none') print('完') end") == LUA_UI_OK); lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); OK(said("搭c|完|")); OK(groups() == C && page_count() == 1); OK(turns() == 1); OK(fine()); close_ui();
}
static void t_no_clock(void) /* 宿主没有时钟：按个数分拍，每次结果一样 */
{
    before(); no_clock = true; OK(start("on_tap=function() p:go('b') print('完') end", "", SHOW, KEYS) == LUA_UI_OK); logs[0] = 0; kit_touch(99, 99, true); step(3); kit_touch(99, 99, false); half(); kit_state(KIT_INCOMING); feed(); lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); OK(ready(B)); OK(said("搭b|完|main  tap|u ringing idle|")); OK(turns() >= 8); OK(short_turns()); OK(fine()); close_ui();
}
static void t_first_update(void) /* 第一次 update 就建很多：做完之前不上屏 */
{
    before(); static char s[16384]; snprintf(s, sizeof s, SCRIPT, 30, "", "", "if not old then for i = 1, 40 do a:add(ui.box{ w=9, h=9 }) end print('完') end", ""); const lua_ui_host_t h = host(); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK);
    kit_stats_reset(); feed(); int early = 0; for (int k = 0; k < 40 && !strstr(logs, "完") && !fault(); ++k) { early = (int)kit_stats().refreshes; step(1); } OK(!early); step(3); OK(kit_stats().refreshes > 0); OK(groups() == 40); OK(fine()); close_ui();
    before(); snprintf(s, sizeof s, SCRIPT, 30, "", "", "if not old then p:go('b', 'none') print('完') end", ""); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); /* 一上来就换页：不先闪一下起始页 */
    kit_stats_reset(); feed(); early = 0; for (int k = 0; k < 40 && !strstr(logs, "完") && !fault(); ++k) { early = (int)kit_stats().refreshes; step(1); } OK(strstr(logs, "完")); OK(!early); OK(ready(B)); OK(fine()); close_ui();
}

/* ---- 随便来：固定种子，什么时候发生什么都行 ---- */
static uint32_t seed; static uint32_t pick(uint32_t n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % n; }
static void t_random(void)
{
    static const char *const in_a[] = {"on_tap=function() p:go('b') end", "ui.box{ w=160, h=240, bg='#fff', on_press='room_talk', on_release='room_listen' }, ui.box{ x=160, w=160, h=240, bg='#eee', on_tap=function() p:go('c', 'right', 120) end }", "ui.box{ w=160, h=240, bg='#fff', on_press=function() ui.post('room_talk') end, on_release=function() ui.post('room_listen') end, on_long=function() p:go('b', 'none') end }"};
    static const char *const mount[] = {"ui.every(170, function() p:go(p.now == 'a' and 'b' or p.now == 'b' and 'c' or 'a') end)", "ui.every(300, function() hot = nil p:go(p.now == 'a' and 'c' or 'a', 'left', 60) end) ui.every(90, function() if p.now == 'a' then a:add(ui.box{ w=3, h=3 }) end end)", "ui.after(100, function() p:go('b', 'up', 300) p:go('a', 'none') end)"};
    static const char *const update[] = {"", "p:go(s.call.state == 'idle' and 'a' or 'b')", "if s.call.state == 'ringing' then p:go('c', 'none') end"}; const int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 60; uint32_t most = 0;
    for (int r = 0; r < rounds; ++r) {
        seed = (uint32_t)r * 2654435761U + (getenv("SEED") ? (uint32_t)atoi(getenv("SEED")) : 1U); before(); kit_state(KIT_ROOM); no_clock = pick(4) == 0; const int was = bad; OK(start_n(12 + (int)pick(24), in_a[pick(3)], mount[pick(3)], update[pick(3)], "if k == 'ptt' then ui.post(e == 'press' and 'room_talk' or 'room_listen') elseif e == 'tap' then p:go('b') end") == LUA_UI_OK);
        bool down = false, ptt = false, off = false;
        for (int i = 0; i < 120; ++i) {
            switch (pick(12)) {
            case 0: case 1: down = !down; kit_touch((int)pick(320), (int)pick(240), down); break;
            case 2: ptt = !ptt; lua_ui_key(ui, LUA_UI_KEY_PTT, ptt ? LUA_UI_KEY_PRESS : LUA_UI_KEY_RELEASE); break;
            case 3: lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); break;
            case 4: kit_state(pick(2) ? KIT_ROOM : pick(2) ? KIT_INCOMING : KIT_IDLE); feed(); break;
            case 5: if (pick(3) == 0) { off = !off; lua_ui_pause(ui, off); } break;
            default: step(1 + (int)pick(3)); break;
            }
        }
        if (off) lua_ui_pause(ui, false);
        if (down) kit_touch(0, 0, false);
        step(40); OK(fine()); OK(longest < 20000); if (turns() > most) most = turns(); close_ui(); if (bad != was) printf("  第 %d 轮\n", r);
    }
    printf("  随机 %d 轮，最多分 %u 拍\n", rounds, (unsigned)most); OK(most > 3);
}
static void t_no_leak(void) /* 来回换两百次，内存、定时器不涨。脚本堆什么时候回收说不准，所以比头二十次和末二十次各自的最高点；每次漏 45 字节就能看出来 */
{
    before(); OK(start("", "", "", "p:go(p.now == 'a' and 'b' or 'a', 'fade', 60)") == LUA_UI_OK); size_t top[2] = {0}; int t[2] = {0};
    for (int i = 0; i < 200; ++i) { ONE(lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP)); step(20); const int k = i < 20 ? 0 : i >= 180 ? 1 : -1; if (k >= 0 && live > top[k]) top[k] = live; if (k >= 0) t[k] = timers(); }
    OK(fine()); OK(page_count() == 1); printf("  最高点 %u → %u 字节\n", (unsigned)top[0], (unsigned)top[1]); OK(top[1] < top[0] + 8192); OK(t[0] == t[1]); OK(short_turns()); close_ui();
}

static void t_slide_midway(void) /* 回调分拍做到一半时：滑进来的没有长按和松开；好好按的一样不少、先后不乱；没说过按下的也不说长按 */
{
    static const char two[] = "ui.box{ x=0, y=0, w=100, h=100, bg='#fff', on_press=function() print('a') end, on_long=function() print('b') end, on_release=function() print('c') end }, ui.box{ x=120, y=0, w=100, h=100, bg='#fff', on_press=function() print('A') end, on_long=function() print('B') end, on_release=function() print('C') end }";
    static const char busy[] = "ui.every(50, function() local x = ui.box{ w=9, h=9, hidden=true } a:add(x) for i = 1, 100 do x:add(ui.box{ w=9, h=9 }) end x:remove() end)"; /* 一轮接一轮，几乎没有空的时候 */
    static const struct { int from, first, to, then; const char *want; } c[] = {{50, 100, 170, 700, "a|c|"}, {170, 700, 170, 16, "A|B|C|"}, {110, 100, 170, 700, ""}, {50, 700, 170, 700, "a|b|c|"}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) for (int shift = 0; shift < 5; ++shift) {
        before(); OK(start(two, busy, "", "") == LUA_UI_OK); step(6 + shift * 3); logs[0] = 0; kit_touch(c[i].from, 50, true); step(c[i].first / 16); kit_touch(c[i].to, 50, true); step(c[i].then / 16); kit_touch(c[i].to, 50, false); step(40);
        OK(fine()); OK(turns() > 5); OK(said(c[i].want)); close_ui();
    }
    for (int stay = 0; stay < 2; ++stay) { /* 建新页的时候按住旧页的按钮：页面换走了，露出来的不能收到长按和松开 */
        before(); OK(start_n(60, two, "ui.after(50, function() p:go('b', 'none') print('完') end)", "", "") == LUA_UI_OK); for (int k = 0; k < 40 && !strstr(logs, "搭b"); ++k) step(1); kit_touch(50, 50, true); step(stay ? 80 : 4); kit_touch(50, 50, false); step(60); OK(fine());
        const char *p = strstr(logs, "a|"), *l = strstr(logs, "|b|"), *r = strstr(logs, "|c|"); OK((p != NULL) == (r != NULL)); OK(!l || p); OK(!strstr(logs, "A|") && !strstr(logs, "B|") && !strstr(logs, "C|")); close_ui();
    }
}
static void t_no_object(void) /* LVGL 一时建不出对象：不崩，也不丢，留在原处，下一拍再试 */
{
    static const char good[] = "return { api=1, id='s', name='s', uses={}, mount=function(ui) ui.after(100, function() error('坏了') end) return ui.box{ w=50, h=50 } end }";
    before(); const lua_ui_host_t h = host(); no_object = 1; OK(!ui_switch_create(root, 320, 240, &p_face)); OK(p_up == 0); ui_switch_t *w = ui_switch_create(root, 320, 240, &p_face); OK(w && p_up == 1);
    no_object = 1; OK(ui_switch_to_lua(w, &h, good, sizeof good - 1, "t.lua") == LUA_UI_MEMORY); OK(ui_switch_report(w).message[0]); OK(p_up == 1 && !ui_switch_lua_active(w)); OK(ui_switch_to_lua(w, &h, good, sizeof good - 1, "t.lua") == LUA_UI_OK); OK(p_up == 0);
    kit_state(KIT_INCOMING); no_object = 1; ui_switch_tick(w); OK(p_up == 0 && ui_switch_lua_active(w) && ui_switch_report(w).cover == UI_COVER_NONE); ui_switch_tick(w); OK(p_up == 1 && ui_switch_report(w).cover == UI_COVER_CALL); kit_state(KIT_IDLE); ui_switch_tick(w); OK(p_up == 0); /* 来电页 */
    for (int k = 0; k < 60 && ui_switch_lua(w) && !lua_ui_fault(ui_switch_lua(w), NULL); ++k) step(1);
    no_object = 1; ui_switch_tick(w); OK(p_up == 0 && !ui_switch_lua_active(w)); step(1); ui_switch_key(w, LUA_UI_KEY_CALL, LUA_UI_KEY_TAP); ui_switch_tick(w); OK(p_up == 1); OK(ui_switch_report(w).fallbacks == 1 && ui_switch_report(w).reason == LUA_UI_SCRIPT); step(3); /* 出错退回 */
    static const char many[] = "return { api=1, id='s', name='s', uses={states={'clock.minute'}}, mount=function(ui) local b = ui.box{ w=50, h=50, ui.box{ w=9, h=9 } } ui.every(100, function() end) ui.after(100, function() b:add(ui.box{ w=9, h=9 }) end) return b end }";
    for (int k = 1; k <= 4; ++k) { no_object = k; OK(ui_switch_to_lua(w, &h, many, sizeof many - 1, "t.lua") == LUA_UI_MEMORY); OK(!no_object); OK(p_up == 1 && !ui_switch_lua_active(w)); OK(ui_switch_report(w).message[0]); step(1); } /* 外框、底板、每一个节点 */
    for (int k = 1; k <= 4; ++k) { no_timer = k; OK(ui_switch_to_lua(w, &h, many, sizeof many - 1, "t.lua") == LUA_UI_MEMORY); OK(!no_timer); OK(p_up == 1 && !ui_switch_lua_active(w)); step(1); } /* 分拍、时钟、脚本的两个 */
    OK(ui_switch_to_lua(w, &h, many, sizeof many - 1, "t.lua") == LUA_UI_OK); no_object = 1; for (int k = 0; k < 40 && ui_switch_lua_active(w); ++k) { step(1); ui_switch_tick(w); } OK(!no_object); OK(!ui_switch_lua_active(w) && p_up == 1 && ui_switch_report(w).reason == LUA_UI_MEMORY); /* 上屏以后才不够 */
    static const char line[] = "return { api=1, id='s', name='s', uses={}, mount=function(ui) local b = ui.box{ w=50, h=50, ui.sprite{ px=2, pal={ x='#ff0000' }, 'xx', 'xx' } } ui.after(100, function() ui.timeline{ { b, dx=9, ms=100 } } end) return b end }";
    no_line = 1; OK(ui_switch_to_lua(w, &h, line, sizeof line - 1, "t.lua") == LUA_UI_OK); for (int k = 0; k < 40 && ui_switch_lua_active(w); ++k) { step(1); ui_switch_tick(w); } OK(!no_line); OK(!ui_switch_lua_active(w) && p_up == 1 && ui_switch_report(w).reason == LUA_UI_MEMORY); OK(strstr(ui_switch_report(w).message, "内存不够")); /* 时间线 */
    for (int k = 0; k < 2; ++k) { no_decoder = 1; OK(ui_switch_to_lua(w, &h, line, sizeof line - 1, "t.lua") == LUA_UI_MEMORY); OK(!no_decoder); OK(p_up == 1 && !ui_switch_lua_active(w)); step(1); } /* 像素画的解码器 */
    OK(ui_switch_to_lua(w, &h, line, sizeof line - 1, "t.lua") == LUA_UI_OK); step(4); OK(kit_pixel(1, 1) == 0xf800); for (int k = 0; k < 40; ++k) { step(1); ui_switch_tick(w); } OK(ui_switch_lua_active(w));
    ui_switch_destroy(w); OK(p_up == 0); OK(!no_object); close_ui();
}
/* 页面函数停在半路、下几拍接着做，层数也要还上：来回十二次以后，8 层还是 8 层 */
static void t_nest_midway(void)
{
    static const char s[] = "return { api=1, id='s', name='s', uses={}, mount=function(ui) local p, top = nil, ui.box{ w=50, h=50 } local function page(tag) return function() top:clear() for i = 1, 30 do top:add(ui.box{ w=9, h=9 }) end print(tag) return ui.box{ w=20, h=20 } end end "
        "p = ui.pages{ start='a', a=function() return ui.box{} end, b=page('b'), c=page('c') } local k, n = 0, 0 local function f() k = k + 1 if k < 9 then table.sort({ 1, 2 }, f) end k = k - 1 return false end "
        "local function on() n = n + 1 p:go(n % 2 == 1 and 'b' or 'c', 'none') f() if n < 12 then ui.after(50, on) else print('完') end end ui.after(50, on) return ui.box{ w='fill', h='fill', p, top } end }";
    before(); const lua_ui_host_t h = host(); OK(lua_ui_open(&ui, &h, s, sizeof s - 1, "t.lua", why, sizeof why) == LUA_UI_OK); OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK);
    for (int k = 0; k < 600 && !strstr(logs, "完") && !lua_ui_fault(ui, NULL); ++k) step(1);
    OK(fine()); OK(said("b|c|b|c|b|c|b|c|b|c|b|c|完|")); OK(lua_ui_stats(ui).turns_peak > 2); close_ui();
}

static void t_mount_partial_fail(void) /* lua_ui_mount 部分分配失败后 close（含先删 root 场景）：不得悬垂或 double-free */
{
    static const char s[] = "return { api=1, id='m', name='m', uses={states={'clock.minute'}}, mount=function(ui) return ui.box{ w=50, h=50 } end }";
    const lua_ui_host_t h = host();
    for (int mode = 0; mode < 3; ++mode) for (int root_first = 0; root_first < 2; ++root_first) {
        before();
        OK(lua_ui_open(&ui, &h, s, sizeof s - 1, "t.lua", why, sizeof why) == LUA_UI_OK);
        if (mode == 0) no_timer = 1;       /* ui->worker 失败 */
        else if (mode == 1) no_timer = 2;  /* ui->ticker 失败 */
        else no_decoder = 1;               /* ui->cells 失败 */
        OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_MEMORY);
        OK(!no_timer && !no_decoder);
        OK(lv_obj_get_child_count(root) == 0);
        lv_obj_t *probe1 = NULL, *probe2 = NULL;
        if (root_first) {
            lv_obj_delete(root);
            root = NULL;
            probe1 = lv_obj_create(lv_screen_active());
            probe2 = lv_obj_create(lv_screen_active());
            OK(probe1 != NULL && probe2 != NULL);
        }
        OK(lua_ui_close(ui));
        ui = NULL;
        if (probe1 || probe2) {
            OK(lv_obj_is_valid(probe1));
            OK(lv_obj_is_valid(probe2));
            if (lv_obj_is_valid(probe2)) lv_obj_delete(probe2);
            if (lv_obj_is_valid(probe1)) lv_obj_delete(probe1);
        }
        close_ui();
    }
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } all[] = {{"go_everywhere", t_go_everywhere}, {"add", t_add}, {"old_page_lives", t_old_page_lives}, {"lines_last", t_lines_last}, {"call_midway", t_call_midway}, {"keys_midway", t_keys_midway}, {"release_midway", t_release_midway}, {"press_midway", t_press_midway}, {"tap_midway", t_tap_midway}, {"go_again_midway", t_go_again_midway},
        {"slide_midway", t_slide_midway}, {"timers_midway", t_timers_midway}, {"close_midway", t_close_midway}, {"cover_midway", t_cover_midway}, {"still_limited", t_still_limited}, {"open_slowly", t_open_slowly}, {"long_to_write", t_long_to_write}, {"small_is_whole", t_small_is_whole}, {"no_clock", t_no_clock}, {"first_update", t_first_update}, {"random", t_random}, {"no_leak", t_no_leak}, {"no_object", t_no_object}, {"nest_midway", t_nest_midway}, {"mount_partial_fail", t_mount_partial_fail}};
    setvbuf(stdout, NULL, _IOLBF, 0); kit_open(320, 240); int ran = 0, part = 0, parts = 1; if (getenv("PART")) sscanf(getenv("PART"), "%d/%d", &part, &parts);
    for (unsigned i = 0; i < sizeof all / sizeof *all; ++i) { if ((argc > 1 && strncmp(all[i].name, argv[1], strlen(argv[1]))) || (int)(i % (unsigned)parts) != part) continue; now_case = all[i].name; const int was = bad; all[i].fn(); printf("%s %s\n", bad == was ? "通过" : "失败", now_case); ++ran; }
    printf("%d 个用例，%d 项检查，%d 项不对\n", ran, checks, bad); return bad ? 1 : ran ? 0 : 2;
}
