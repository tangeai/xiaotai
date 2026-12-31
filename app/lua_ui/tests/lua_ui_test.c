// SPDX-License-Identifier: MIT
#undef NDEBUG
/* 每条规则都有反例。用法：lua_ui_test [用例名前缀]；画面、触摸和业务数据来自 kit.c，时间是虚拟的。 */
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "kit.h"
#include "lua.h"
#include "lauxlib.h"
#include "xiaotai/live_types.h"
#include "xiaotai/ui_switch.h"
#include "xiaotai_mem_host.h"

static int bad, checks; static const char *now_case = "";
#define OK(x) do { ++checks; if (!(x)) { ++bad; printf("  不对 %s:%d  %s\n", now_case, __LINE__, #x); } } while (0)

/* ---- 宿主 ---- */
static size_t live; static int blocks; static uint64_t fake_us; static uint32_t us_step; static int saves; static char last_log[256];
static void *count_alloc(void *c, void *p, size_t n)
{
    (void)c; size_t *b = p ? (size_t *)p - 2 : NULL; const size_t old = b ? *b : 0;
    if (!n) { if (b) { live -= old; --blocks; free(b); } return NULL; }
    size_t *q = realloc(b, n + 16); if (!q) return NULL;
    if (!b) ++blocks;
    live += n - old; *q = n; return q + 2;
}
static const lv_font_t *font(void *c, lua_ui_font_t k, int px) { (void)c; return kit_font(px, k == LUA_UI_FONT_BOLD || k == LUA_UI_FONT_NUM_BOLD); }
static uint64_t clock_us(void *c) { (void)c; return fake_us += us_step; }
static void save(void *c, const char *k, int32_t v) { (void)c; (void)k; (void)v; ++saves; }
static void log_line(void *c, const char *s) { (void)c; snprintf(last_log, sizeof last_log, "%s", s); }
static lua_ui_host_t host(void) { return (lua_ui_host_t){.font = font, .alloc = count_alloc, .save = save, .log = log_line, .touch = true, .keys = 0x3f}; }

static lv_obj_t *root; static lua_ui_t *ui; static char why[256]; static size_t live0; static uint32_t anims0;
static void before(void)
{
    root = lv_obj_create(lv_screen_active()); lv_obj_remove_style_all(root); lv_obj_set_size(root, 320, 240); live0 = live; anims0 = lv_anim_count_running(); last_log[0] = 0;
}
static void close_ui(void)
{
    if (ui) lua_ui_close(ui);
    ui = NULL; if (root) lv_obj_delete(root); root = NULL; OK(live == live0); OK(lv_anim_count_running() == anims0); kit_run(64);
}
static lua_ui_err_t open_text(const char *s) { const lua_ui_host_t h = host(); return lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why); }
static xiaotai_ui_snapshot_t snap(void) { xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s}; xiaotai_ui_snapshot(&s); return s; }
static void feed(void) { const xiaotai_ui_snapshot_t s = snap(); lua_ui_update(ui, &s); }
#define HEAD "return { api=1, id='t', name='t', uses={ states={'call.state','call.peer','ai_text','muted','volume_percent','contacts','call.generation','revision'}, actions={'answer','reject','hangup','ai_start','dial','set_output'} }, "
static lua_ui_err_t run_text(const char *body)
{
    char s[8192]; snprintf(s, sizeof s, HEAD "%s }", body); lua_ui_err_t e = open_text(s); if (e) return e;
    e = lua_ui_mount(ui, root, 320, 240); const char *m; lua_ui_fault(ui, &m); snprintf(why, sizeof why, "%s", m); return e;
}
static lua_ui_err_t fault(void) { const char *m; const lua_ui_err_t e = lua_ui_fault(ui, &m); snprintf(why, sizeof why, "%s", m); return e; }
static bool says(const char *part) { if (strstr(why, part)) return true; printf("  原因是：%s\n", why); return false; }

/* ---- 滚动框 ---- */
static void drag(int x0, int y0, int x1, int y1, bool lift) { kit_touch(x0, y0, true); kit_run(48); for (int i = 1; i <= 8; ++i) { kit_touch(x0 + (x1 - x0) * i / 8, y0 + (y1 - y0) * i / 8, true); kit_run(48); } if (lift) { kit_touch(x1, y1, false); kit_run(600); } }
/* ---- 像素画放大：每格一样大，不管重画哪一块 ---- */
enum { CW = 7, CH = 5 }; static const uint16_t cell_565[] = {0xffff, 0xf800, 0x07e0, 0x001f};
static int cell(int x, int y, int f) { return (x * 7 + y * 3 + f + (x == 0 || x == CW - 1 || y == 0 || y == CH - 1)) % 4; } /* 0 是透明 */
static void cells(char *out, int f) { char *q = out; for (int y = 0; y < CH; ++y) { *q++ = '"'; for (int x = 0; x < CW; ++x) *q++ = ".rgb"[cell(x, y, f)]; memcpy(q, "\", ", 4); q += 3; } }
/* 屏上每一点和「像素中心落在哪一格」比。离格线不到 0.02 像素的点两边都算对，落在格角上的四格都算对，只有转过或缩放过的图才会有。返回不对的点数 */
static int cells_off(int px, int ox, int oy, double sx, double sy, double deg, double pivx, double pivy, int f, uint16_t tint)
{
    const double r = deg * 3.14159265358979 / 180, c = cos(r), s = sin(r), e = 0.02; int off = 0;
    for (int y = 0; y < 240; ++y) for (int x = 0; x < 320; ++x) {
        const uint16_t got = kit_pixel(x, y); bool ok = false;
        for (int k = 0; k < 9 && !ok; ++k) {
            const double dx = x + 0.5 - ox - pivx + ((k + 1) % 3 - 1) * e, dy = y + 0.5 - oy - pivy + ((k / 3 + 1) % 3 - 1) * e, qx = ((c * dx + s * dy) / sx + pivx) / px, qy = ((c * dy - s * dx) / sy + pivy) / px;
            const int v = qx >= 0 && qy >= 0 && qx < CW && qy < CH ? cell((int)qx, (int)qy, f) : 0; ok = got == (v && tint ? tint : cell_565[v]); if (deg == 0 && sx == 1 && sy == 1) break;
        }
        off += !ok;
    }
    return off;
}
static uint32_t dice = 1; static int roll(int n) { dice = dice * 1103515245U + 12345U; return (int)(dice >> 16) % n; }
static int decoders(void) { int n = 0; for (lv_image_decoder_t *d = NULL; (d = lv_image_decoder_get_next(d)) != NULL;) ++n; return n; }
static void t_sprite_cells(void)
{
    char a[200], b[200], s[1200]; cells(a, 0); cells(b, 1); uint32_t bytes = 0;
    static const char body[] = "mount=function(ui) local n = ui.sprite{ x=%d, y=%d, px=%d, pal={ r='#ff0000', g='#00ff00', b='#0000ff' }, frames={ {%s}, {%s} }, %s } return ui.box{ w='fill', h='fill', bg='#ffffff', n, on_tap=function() %s end } end";
#define AT(X, Y, PX, MORE, TAP) do { before(); snprintf(s, sizeof s, body, X, Y, PX, a, b, MORE, TAP); OK(run_text(s) == LUA_UI_OK); feed(); kit_run(48); } while (0)
    for (int px = 1; px <= 32; ++px) { /* 不转不缩放：一个点都不许差 */
        const int ox = 13 + px % 5, oy = 9 + px % 3; AT(ox, oy, px, "", "n:set{ frame=1 }"); int off = cells_off(px, ox, oy, 1, 1, 0, 0, 0, 0, 0); if (off) printf("  px=%d 整屏画差 %d 点\n", px, off); OK(!off);
        for (int k = 0; k < 12; ++k) { const int x = roll(300), y = roll(220); const lv_area_t r = {x, y, x + roll(40), y + roll(40)}; lv_obj_invalidate_area(root, &r); kit_run(16); } /* 旁边有东西动，只重画一小块 */
        off = cells_off(px, ox, oy, 1, 1, 0, 0, 0, 0, 0); if (off) printf("  px=%d 局部重画差 %d 点\n", px, off); OK(!off);
        kit_tap(300, 235); OK(!cells_off(px, ox, oy, 1, 1, 0, 0, 0, 1, 0)); /* 换一帧 */
        const uint32_t g = lua_ui_stats(ui).graphics; if (px == 1) bytes = g; OK(g == bytes); /* 放多大都不多占脚本的内存 */ OK(!fault()); close_ui();
    }
    static const struct { double sx, sy, deg; int pvx, pvy; } t[] = {{2, 2, 0, 50, 50}, {0.5, 0.5, 0, 50, 50}, {1.5, 1.5, 0, 0, 0}, {2, 0.5, 0, 100, 30}, {1, 1, 90, 50, 50}, {1, 1, 180, 0, 0}, {1, 1, 30, 50, 50}, {1, 1, -45.3, 50, 100}, {1.25, 1.25, 200, 50, 50}};
    static const int sizes[] = {1, 3, 4, 8, 20};
    for (unsigned i = 0; i < sizeof t / sizeof *t; ++i) for (unsigned j = 0; j < sizeof sizes / sizeof *sizes; ++j) { /* 又转又缩放 */
        const int px = sizes[j]; char m[160]; snprintf(m, sizeof m, "scale_x=%.2f, scale_y=%.2f, rotate=%.1f, pivot={ %.2f, %.2f }", t[i].sx, t[i].sy, t[i].deg, t[i].pvx / 100.0, t[i].pvy / 100.0);
        AT(100, 80, px, m, ""); lv_point_t p; lv_image_get_pivot(lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0), &p); int off = 0;
        for (int k = 0; k < 2; ++k) { off = cells_off(px, 100, 80, t[i].sx, t[i].sy, t[i].deg, p.x, p.y, 0, 0); if (off) printf("  px=%d %s：%s差 %d 点\n", px, m, k ? "局部重画" : "整屏画", off); OK(!off); for (int q = 0; q < 12; ++q) { const int x = roll(300), y = roll(220); const lv_area_t r = {x, y, x + roll(40), y + roll(40)}; lv_obj_invalidate_area(root, &r); kit_run(16); } }
        OK(!fault()); close_ui();
    }
    AT(40, 30, 9, "color='#ff0000'", "n:set{ px=6 }"); OK(!cells_off(9, 40, 30, 1, 1, 0, 0, 0, 0, 0xf800)); kit_tap(300, 235); kit_run(32); OK(!cells_off(6, 40, 30, 1, 1, 0, 0, 0, 0, 0xf800)); OK(!fault()); close_ui(); /* 染色；挂上以后再改 px */
    AT(40, 30, 8, "", "n:to{ rotate=90, ms=200 }"); kit_tap(300, 235); kit_run(400); OK(!cells_off(8, 40, 30, 1, 1, 90, 28, 20, 0, 0)); OK(!fault()); close_ui(); /* 转完不留残影 */
    AT(100, 80, 8, "rotate=37", "n:to{ scale=2.5, dx=-20, ms=300, back=true }"); kit_tap(300, 235); kit_run(900); OK(!cells_off(8, 100, 80, 1, 1, 37, 28, 20, 0, 0)); OK(!fault()); close_ui(); /* 放大、平移再回来也不留 */
    before(); snprintf(s, sizeof s, "mount=function(ui) return ui.box{ w='fill', h='fill', bg='#ffffff', ui.rig{ x=20, y=10, w=200, h=200, ui.sprite{ x=30, y=20, px=8, pal={ r='#ff0000', g='#00ff00', b='#0000ff' }, %s } } } end", a); OK(run_text(s) == LUA_UI_OK); feed(); kit_run(48); OK(!cells_off(8, 50, 30, 1, 1, 0, 0, 0, 0, 0)); close_ui(); /* 骨架组里 */
    before(); const int had = decoders(); AT(40, 30, 8, "", ""); OK(decoders() == had + 1); OK(!fault()); close_ui(); OK(decoders() == had); /* 关掉以后不在 LVGL 里留东西 */
}
/* ---- 写错时说人话 ---- */
static lua_ui_err_t open_file(const char *s, size_t n, const char *file) { const lua_ui_host_t h = host(); why[0] = 0; return lua_ui_open(&ui, &h, s, n, file, why, sizeof why); }
static bool whole(const char *s) /* 没有半个汉字 */
{
    for (; *s; ++s) { const unsigned char c = (unsigned char)*s; int k = c < 0x80 ? 0 : c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : -1; if (k < 0) return false; for (; k; --k) if (((unsigned char)*++s & 0xc0) != 0x80) return false; }
    return true;
}
static void t_no_return(void)
{
    static const char *const c[] = {"mount=function(ui) ui.box{} end", "mount=function(ui)\n\n ui.box{} return end"};
    for (unsigned i = 0; i < 2; ++i) { before(); OK(run_text(c[i]) == LUA_UI_SCRIPT); OK(says("t.lua:1: mount 没有返回")); OK(says("return")); OK(!strstr(why, "不支持")); close_ui(); }
    before(); OK(run_text("mount=function(ui) return nil end") == LUA_UI_SIZE); OK(says("不支持 320x240")); close_ui(); before(); OK(run_text("mount=function(ui) return false, 1 end") == LUA_UI_SIZE); close_ui();
    before(); OK(run_text("mount=function(ui) return ui.box{}, 1, 2 end") == LUA_UI_OK); close_ui(); /* 多返回的不管 */
}
#define PLAIN "return { api=1, id='b', name='b', mount=function(ui) return ui.box{} end }"
#define BOM "\xEF\xBB\xBF"
static void t_encoding(void)
{
    before(); OK(open_text(BOM PLAIN) == LUA_UI_OK); close_ui(); before(); OK(open_text(BOM "local a = 1\nlocal b = a.b.c\n" PLAIN) == LUA_UI_SCRIPT); OK(says("t.lua:2:")); close_ui(); /* 行号不变 */
    before(); OK(open_text(BOM) == LUA_UI_BAD_SOURCE); OK(open_text(BOM "\x1bLua") == LUA_UI_BAD_SOURCE); OK(says("字节码")); OK(open_text(BOM BOM PLAIN) == LUA_UI_BAD_SOURCE); close_ui(); /* 只跳一次 */
    static const char *const wrong[] = {"\xc4\xe3\xba\xc3", "\x80", "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf0\x80\x80\xaf", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xe4\xbd", "\xe4\xbdx", "\xff"}; /* GBK、多余的续字节、绕远的写法、代理区、太大、缺一截 */
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i) { char t[300]; before(); snprintf(t, sizeof t, "-- 说明\n\n-- %s\n" PLAIN, wrong[i]); OK(open_text(t) == LUA_UI_BAD_SOURCE); OK(says("t.lua:3:")); OK(says("另存为 UTF-8")); OK(!ui); close_ui(); }
    before(); OK(open_text(PLAIN "--\xe4\xbd") == LUA_UI_BAD_SOURCE); OK(says("UTF-8")); OK(open_file("\xff\xfer\0e\0", 6, "t.lua") == LUA_UI_BAD_SOURCE); OK(says("t.lua:1:")); OK(says("UTF-8")); close_ui(); /* 末尾缺一截；记事本的「Unicode」 */
    before(); OK(open_text("-- \xc2\x80 \xdf\xbf \xe0\xa0\x80 \xed\x9f\xbf \xee\x80\x80 \xef\xbf\xbf \xf0\x90\x80\x80 \xf0\x9f\x98\x80 \xf4\x8f\xbf\xbf\n" PLAIN) == LUA_UI_OK); close_ui(); /* 每一段的两头都收 */
}
static void t_unknown_member(void)
{
    static const struct { const char *body, *name; bool nil; } c[] = { /* nil：保留 Lua 原来那句，后面补上名字 */
        {"mount=function(ui) return ui.box{ ui.button{ '确定' } } end", "没有 ui.button 这个名字", 0}, {"mount=function(ui) local a = string.find('3 分', ' ') return ui.box{} end", "没有 string.find 这个名字", 0},
        {"mount=function(ui) local a = ('abc'):gsub('b', '') return ui.box{} end", "没有 string.gsub 这个名字", 0}, {"mount=function(ui) table.move({}, 1, 1, 2) return ui.box{} end", "没有 table.move 这个名字", 0},
        {"mount=function(ui) return ui.box{ w=math.pow(2, 3) } end", "没有 math.pow 这个名字", 0}, {"mount=function(ui) utf8.codes('a') return ui.box{} end", "没有 utf8.codes 这个名字", 0},
        {"mount=function(ui) return ui.box{ w=ui.widht - 20 } end", "没有 ui.widht 这个名字", 0}, {"mount=function(ui) if ui.widht > 300 then end return ui.box{} end", "没有 ui.widht 这个名字", 1},
        {"mount=function(ui) return ui.box{ w=math.min(ui.widht, 3) } end", "没有 ui.widht 这个名字", 1}, {"mount=function(ui) ui.after(50, function() ui.button{} end) return ui.box{} end", "没有 ui.button 这个名字", 0},
        {"mount=function(ui) return ui.box{ w=320, h=240, on_tap=function() ui.stat.x = 1 end } end", "没有 ui.stat 这个名字", 0}, {"mount=function(ui) return ui.box{} end, update=function(ui) ui.pages2() end", "没有 ui.pages2 这个名字", 0}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        before(); lua_ui_err_t e = run_text(c[i].body); if (!e) { feed(); kit_run(100); kit_tap(50, 50); e = fault(); } OK(e == LUA_UI_SCRIPT); OK(says("t.lua:1: ")); OK(says(c[i].name)); OK(!strstr(why, "nil") == !c[i].nil); OK(whole(why)); close_ui();
    }
    before(); OK(open_text("local w = ui.w - 20\n" PLAIN) == LUA_UI_SCRIPT); OK(says("t.lua:1: ui.w 要到 mount 里才有")); close_ui();
    /* 先问有没有再用，照旧：读到 nil，不停 */
    before(); OK(run_text("mount=function(ui) if ui.nope then ui.nope() end local f = ui.nope or ui.box assert(ui.nope == nil and not string.find and math.pow == nil) ui.mine = 5 assert(ui.mine == 5) string.trim = function(s) return s end assert(('a'):trim() == 'a')"
                       " local n = 0 for k in pairs(ui) do n = n + 1 end assert(n > 30) return f{} end") == LUA_UI_OK); feed(); kit_run(50); OK(fault() == LUA_UI_OK); OK(!why[0]); close_ui();
    /* 悄悄读到 nil 的，日志里说一句；一直读也只说几句 */
    before(); OK(run_text("mount=function(ui) return ui.box{ w=ui.widht } end") == LUA_UI_OK); OK(!strcmp(last_log, "t.lua:1: 没有 ui.widht 这个名字，读到的是 nil")); feed(); close_ui();
    before(); OK(run_text("mount=function(ui) for i = 1, 50 do local a, b = ui.aa, ui.bb end print('完') local a, b = ui.aa, ui.bb return ui.box{} end") == LUA_UI_OK); OK(!strcmp(last_log, "完")); close_ui();
    /* 别处的 nil 不赖它 */
    before(); OK(run_text("mount=function(ui)\n if ui.nope then end\n local o = {} o.nope() return ui.box{} end") == LUA_UI_SCRIPT); OK(says("t.lua:3: attempt to call a nil value (field 'nope')")); OK(!strstr(why, "ui.nope")); close_ui();
    before(); OK(run_text("mount=function(ui)\n local o = {} o.x.y = 1 return ui.box{} end") == LUA_UI_SCRIPT); OK(says("(field 'x')")); OK(!strstr(why, "没有")); close_ui();
}
static void t_long_names(void)
{
    static const char tail[] = "出门前要带的东西清单给家里每个人都用得上的那一件.lua";
    for (int i = 0; i < 4; ++i) {
        char f[128]; snprintf(f, sizeof f, "%.*s%s", i, "abc", tail); before(); OK(open_file("local a = 1\nlocal b = a.b.c", 27, f) == LUA_UI_SCRIPT); OK(whole(why)); OK(!strncmp(why, f, 24)); OK(says(":2: ")); close_ui(); /* 文件名 */
        char s[400]; snprintf(s, sizeof s, "mount=function(ui) error('%.*s%s%s%s%s') end", i, "abc", tail, tail, tail, tail); before(); OK(run_text(s) == LUA_UI_SCRIPT); OK(whole(why)); OK(strlen(why) > 180); close_ui(); /* 说明本身太长 */
        char tiny[40]; const lua_ui_host_t h = host(); before(); OK(lua_ui_open(&ui, &h, "local", 5, f, tiny, sizeof tiny) == LUA_UI_BAD_SOURCE); OK(whole(tiny)); close_ui(); /* 宿主给的地方小 */
    }
}
static void t_scroll(void)
{
    /* 后面一整块按钮，前面一个滚动框。框里拖、点、按住、拖出框外再松手，后面的都不能响；框要能滑 */
    static const char behind[] = "mount=function(ui) local t = {} for i = 1, 20 do t[i] = ui.box{ w=100, h=30, bg='#345' } end return ui.box{ w=320, h=240, ui.box{ w='fill', h='fill', on_tap=function() print('穿了') end, on_press=function() print('穿了') end, on_release=function() print('穿了') end, on_long=function() print('穿了') end }, ui.box{ x=20, y=20, w=100, h=150, scroll='%s', flex='%s', gap=4, t } } end";
    for (int side = 0; side < 2; ++side) {
        char s[900]; snprintf(s, sizeof s, behind, side ? "x" : "y", side ? "row" : "column"); before(); OK(run_text(s) == LUA_UI_OK); feed(); kit_run(48); lv_obj_t *box = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 1);
        if (side) drag(110, 80, 30, 80, true); else drag(60, 150, 60, 40, true);
        const int32_t at = side ? lv_obj_get_scroll_x(box) : lv_obj_get_scroll_y(box); OK(at > 40); kit_tap(60, 60); OK(!last_log[0]); kit_touch(60, 60, true); kit_run(800); kit_touch(60, 60, false); kit_run(64); OK(!last_log[0]);
        if (side) drag(30, 80, 300, 80, true); else drag(60, 40, 60, 230, true); /* 拖到头还往外拖，松手在后面的按钮上 */
        OK(!last_log[0]); OK((side ? lv_obj_get_scroll_x(box) : lv_obj_get_scroll_y(box)) < at); if (side) drag(60, 60, 60, 220, true); else drag(60, 60, 300, 60, true); /* 横竖反着拖，框不动，也不穿 */ OK(!last_log[0]);
        kit_tap(250, 60); OK(!strcmp(last_log, "穿了")); /* 框外面照常 */ OK(fault() == LUA_UI_OK); close_ui();
    }
    before(); OK(run_text("mount=function(ui) local t = {} for i = 1, 20 do t[i] = ui.box{ w=100, h=30, bg='#345', i == 2 and ui.box{ w=60, h=26, on_tap=function() print('里') end } } end return ui.box{ w=320, h=240, on_tap=function() print('外') end, ui.box{ x=20, y=20, w=100, h=150, scroll='y', flex='column', gap=4, t } } end") == LUA_UI_OK); feed(); kit_run(48);
    kit_tap(60, 120); OK(!strcmp(last_log, "外")); /* 点在框的空处，算点到它所在的那一块 */ last_log[0] = 0; kit_tap(40, 68); OK(!strcmp(last_log, "里")); last_log[0] = 0; drag(40, 68, 40, 24, true); OK(!last_log[0]); /* 从里面的按钮上开始拖，是滑不是点 */ OK(lv_obj_get_scroll_y(lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0)) > 10); OK(fault() == LUA_UI_OK); close_ui();
    before(); OK(run_text("mount=function(ui) local b = ui.box{ x=0, y=100, w=320, h=20, scroll='x', ui.box{ w=900, h=20 } } ui.after(300, function() b:set{ scroll='none' } end) return ui.box{ w=320, h=240, ui.box{ x=0, y=20, w=320, h=79, on_tap=function() print('上') end }, ui.box{ x=100, y=100, w=60, h=20, on_tap=function() print('后') end }, b } end") == LUA_UI_OK); feed(); kit_run(48);
    kit_tap(50, 92); OK(!strcmp(last_log, "上")); /* 只会滚的框不往外扩可触范围，不抢隔壁的 */ last_log[0] = 0; kit_tap(130, 110); OK(!last_log[0]); kit_run(300); kit_tap(130, 110); OK(!strcmp(last_log, "后")); /* 关掉滚动就不再接手指 */ OK(fault() == LUA_UI_OK); close_ui();
}
static void t_release_plain(void) /* 按下时开了话筒，又没写 on_release：正常松手，运行时要关 */
{
    static const char *const c[] = {"on_press='room_talk'", "on_press=function() ui.post('room_talk') end, on_tap=function() end"};
    for (unsigned i = 0; i < 2; ++i) { char s[600]; snprintf(s, sizeof s, "return { api=1, id='h', name='h', uses={ actions={'room_talk'} }, mount=function(ui) return ui.box{ w=320, h=240, %s } end }", c[i]); before(); kit_state(KIT_ROOM); lua_ui_err_t e = open_text(s); if (!e) e = lua_ui_mount(ui, root, 320, 240); OK(e == LUA_UI_OK); feed(); kit_run(32);
        const unsigned p = kit_posts(); kit_tap(60, 60); OK(kit_posts() == p + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN && kit_last_post().generation == 31); OK(fault() == LUA_UI_OK); close_ui(); OK(kit_posts() == p + 2); }
}

/* ---- 沙箱 ---- */
static void t_sandbox_names(void)
{
    static const char *const names[] = {"io", "os", "package", "require", "load", "loadstring", "loadfile", "dofile", "debug", "coroutine", "pcall", "xpcall", "setmetatable", "getmetatable",
        "rawset", "rawget", "collectgarbage", "string.dump", "string.gsub", "string.find", "string.match", "string.gmatch", "table.move", "math.randomseed"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) { /* 顶层名字读一下就报错并说出名字；库里的函数读出来是 nil */
        const bool top = !strchr(names[i], '.'); char s[600]; before(); snprintf(s, sizeof s, "assert(%s == nil, '露出来了')\n" HEAD "mount=function(ui) return ui.box{} end }", names[i]); const lua_ui_err_t e = open_text(s);
        OK(e == (top ? LUA_UI_SCRIPT : LUA_UI_OK)); if (top) { OK(says(names[i])); OK(says("t.lua:1")); } OK(!strstr(why, "露出来了")); close_ui();
    }
}
static void t_sandbox_io_open(void) { before(); OK(open_text("local f = io.open('/etc/passwd')\nreturn {}") == LUA_UI_SCRIPT); OK(says("t.lua:1")); OK(!ui); close_ui(); }
typedef struct { char data[4096]; size_t used; } dump_t;
static int dump_write(lua_State *L, const void *p, size_t n, void *ctx) { (void)L; dump_t *d = ctx; if (d->used + n > sizeof d->data) return 1; memcpy(d->data + d->used, p, n); d->used += n; return 0; }
static void t_sandbox_bytecode(void)
{
    /* 完整有效的字节码：同一段脚本，文本版能加载，编译后的必须拒绝 */
    static const char text[] = "return { api=1, id='b', name='b', mount=function(ui) return ui.box{} end }"; static dump_t code; code.used = 0;
    before(); const lua_ui_host_t h = host(); OK(lua_ui_open(&ui, &h, text, sizeof text - 1, "b", why, sizeof why) == LUA_UI_OK); close_ui();
    lua_State *L = luaL_newstate(); OK(L && luaL_loadbuffer(L, text, sizeof text - 1, "b") == LUA_OK && !lua_dump(L, dump_write, &code, 0) && code.used > 100); lua_close(L);
    before(); OK(lua_ui_open(&ui, &h, code.data, code.used, "b", why, sizeof why) == LUA_UI_BAD_SOURCE); OK(lua_ui_open(&ui, &h, code.data, 12, "b", why, sizeof why) == LUA_UI_BAD_SOURCE);
    OK(lua_ui_open(&ui, &h, "return {}\0x", 11, "b", why, sizeof why) == LUA_UI_BAD_SOURCE); OK(lua_ui_open(&ui, &h, "", 0, "b", why, sizeof why) == LUA_UI_BAD_SOURCE);
    char *big = malloc(LUA_UI_SOURCE_MAX + 1); memset(big, ' ', LUA_UI_SOURCE_MAX + 1); OK(lua_ui_open(&ui, &h, big, LUA_UI_SOURCE_MAX + 1, "b", why, sizeof why) == LUA_UI_BAD_SOURCE); free(big);
    OK(open_text("return {") == LUA_UI_BAD_SOURCE); OK(says("t.lua:1")); close_ui();
}
static void t_sandbox_c_loops(void) /* C 函数里指令计数停不下来，所以输入要有上限 */
{
    before(); OK(open_text("local s = ('x'):rep(1e9)") == LUA_UI_SCRIPT); close_ui(); before(); OK(open_text("local s = 'x' while true do s = s .. s end") == LUA_UI_MEMORY); close_ui();
    before(); OK(open_text("local t = {} for i = 1, 300 do t[i] = 300 - i end table.sort(t)") == LUA_UI_SCRIPT); close_ui(); before(); OK(open_text("string.format('%999999d', 1)") == LUA_UI_SCRIPT); close_ui();
    before(); OK(open_text("local t = {} for i = 1, 200 do t[i] = 200 - i end table.sort(t) assert(t[1] == 0 and t[200] == 199) return {}") == LUA_UI_BAD_MANIFEST); close_ui();
}
static void t_sandbox_recursion(void)
{
    before(); OK(open_text("local function f() return 1 + f() end f()") != LUA_UI_OK); close_ui(); char deep[4000] = "return "; for (int i = 0; i < 300; ++i) strcat(deep, "{"); before(); OK(open_text(deep) == LUA_UI_BAD_SOURCE); close_ui();
}

/* ---- 清单 ---- */
static void t_manifest(void)
{
    static const struct { const char *s, *say; lua_ui_err_t e; } c[] = {
        {"return { api=1, id='t', name='t', uses={ states={'call.sate'} }, mount=function() end }", "call.sate", LUA_UI_BAD_MANIFEST},
        {"return { api=1, id='t', name='t', uses={ actions={'format_flash'} }, mount=function() end }", "format_flash", LUA_UI_BAD_MANIFEST},
        {"return { api=1, id='t', name='t', uses={ actions={'room_join_invite'} }, mount=function() end }", "room_join_invite", LUA_UI_BAD_MANIFEST},
        {"return { api=2, id='t', name='t', mount=function() end }", "api", LUA_UI_BAD_MANIFEST}, {"return { api=1, id='T!', name='t', mount=function() end }", "id", LUA_UI_BAD_MANIFEST},
        {"return { api=1, id='t', name='t' }", "mount", LUA_UI_BAD_MANIFEST}, {"return { api=1, id='t', name='t', mount=1 }", "mount", LUA_UI_BAD_MANIFEST},
        {"return { api=1, id='t', name='t', mout=1, mount=function() end }", "mout", LUA_UI_BAD_MANIFEST}, {"return 5", "return", LUA_UI_BAD_MANIFEST}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { before(); OK(open_text(c[i].s) == c[i].e); OK(says(c[i].say)); OK(!ui); close_ui(); }
    for (unsigned i = 0; lua_ui_state_name(i); ++i) { char s[256]; before(); snprintf(s, sizeof s, "return { api=1, id='t', name='t', uses={ states={'%s'} }, mount=function(ui) return ui.box{} end }", lua_ui_state_name(i)); OK(open_text(s) == LUA_UI_OK); close_ui(); }
}
static void t_undeclared(void)
{
    static const char *const c[] = {"mount=function(ui) return ui.text{ ui.bind('talker') } end", "mount=function(ui) local x = ui.state.online return ui.box{} end", "mount=function(ui) return ui.box{ on_tap='room_leave' } end",
        "mount=function(ui) return ui.box{ on_tap='nope' } end", "mount=function(ui) ui.members() return ui.box{} end", "mount=function(ui) ui.state.muted = true return ui.box{} end", "mount=function(ui) ui.watch('ptt', function() end) return ui.box{} end"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { before(); OK(run_text(c[i]) == LUA_UI_DENIED); OK(says("t.lua:1")); close_ui(); }
}

/* ---- 预算 ---- */
static void t_loop_everywhere(void)
{
    static const char *const c[] = {"mount=function(ui) while true do end end", "mount=function(ui) ui.after(50, function() while true do end end) return ui.box{} end", "mount=function(ui) return ui.box{} end, update=function() while true do end end",
        "mount=function(ui) return ui.text{ ui.bind('muted', function() while true do end end) } end", "mount=function(ui) ui.watch('call.state', function() while true do end end) return ui.box{} end",
        "mount=function(ui) return ui.box{ w=320, h=240, on_tap=function() while true do end end } end", "mount=function(ui) return ui.box{ anim={ dx=9, ms=50, done=function() while true do end end } } end",
        "mount=function(ui) return ui.box{} end, key=function() repeat until false end", "mount=function(ui) local p p = ui.pages{ start='a', a=function() return ui.box{} end, b=function() while true do end end } ui.after(50, function() p:go('b') end) return p end"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        before(); kit_state(KIT_IDLE); struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); lua_ui_err_t e = run_text(c[i]);
        if (!e) { feed(); kit_state(KIT_TALKING); feed(); kit_run(200); kit_tap(100, 100); lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_TAP); e = fault(); }
        clock_gettime(CLOCK_MONOTONIC, &b); OK(e == LUA_UI_STEPS); OK((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 1000);
        const uint32_t n = lua_ui_stats(ui).callbacks; kit_run(300); feed(); OK(lua_ui_stats(ui).callbacks == n); /* 出错后一次也不再跑 */ close_ui();
    }
}
static void t_time_limit(void)
{
    lua_ui_host_t h = host(); h.now_us = clock_us; us_step = 1500; const char *s = HEAD "mount=function(ui) return ui.box{} end, update=function() local n = 0 for i = 1, 6000 do n = n + i end end }";
    before(); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK); OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); OK(fault() == LUA_UI_TIME); OK(says("20 毫秒")); close_ui();
    us_step = 10; before(); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK); lua_ui_mount(ui, root, 320, 240); feed(); OK(fault() == LUA_UI_OK); close_ui(); us_step = 0;
}
static void t_memory(void)
{
    static const char *const c[] = {"mount=function(ui) local t = {} for i = 1, 1e6 do t[i] = i end end", "mount=function(ui) local t = {} for i = 1, 9000 do t[i] = { i } end return ui.box{} end",
        "mount=function(ui) return ui.box{ ui.shape{ w=300, h=230, d='M0 0H300V230Z', fill='#f00' }, ui.shape{ w=300, h=230, d='M0 0H300V230Z', fill='#f00' }, ui.shape{ w=300, h=230, d='M0 0H300V230Z', fill='#f00' }, ui.shape{ w=300, h=230, d='M0 0H300V230Z', fill='#f00' } } end"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { before(); OK(run_text(c[i]) == LUA_UI_MEMORY); OK(says("256 KB")); OK(lua_ui_stats(ui).memory_peak <= LUA_UI_MEMORY_MAX); close_ui(); }
    before(); lua_ui_host_t h = host(); h.memory_max = 1024 * 1024; h.steps_max = 1U << 30; const char *s = HEAD "mount=function(ui) local t = {} for i = 1, 1e6 do t[i] = i end end }"; /* 宿主不能放宽上限 */
    OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK); OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_MEMORY); close_ui();
}
static void t_memory_slow_leak(void) /* 一点点涨，最后也要被抓住 */
{
    before(); OK(run_text("mount=function(ui) local keep = {} ui.every(50, function() for i = 1, 200 do keep[#keep + 1] = { i } end end) return ui.box{} end") == LUA_UI_OK); kit_run(6000); OK(fault() == LUA_UI_MEMORY); close_ui();
}
static void t_nodes(void) { before(); OK(run_text("mount=function(ui) local t = {} for i = 1, 401 do t[i] = ui.box{ w=1, h=1 } end return ui.box{ t } end") == LUA_UI_NODES || fault() == LUA_UI_MEMORY); close_ui(); }
static void t_charge_covers_lvgl(void) /* 记账不能少于 LVGL 真实占用 */
{
    static const char *const k[] = {"ui.box{ w=9, h=9, bg='#123456', radius=4, border=1, on_tap='hangup' }", "ui.text{ '你好', color='#fff', w=60 }", "ui.icon{ 'mic', size=20, color='#fff' }", "ui.sprite{ px=2, pal={['#']='#f00'}, '##', '##' }",
        "ui.arc{ w=20, h=20, value=0.5, color='#f00', track='#eee', thick=3 }", "ui.line{ points={0,0,9,9}, color='#f00' }"};
    for (unsigned i = 0; i < 6; ++i) {
        char s[512]; before(); lv_mem_monitor_t a, b; (void)kit_font(16, false); kit_run(32); lv_mem_monitor(&a); snprintf(s, sizeof s, "mount=function(ui) local t = {} for i = 1, 100 do t[i] = %s end return ui.box{ w=320, h=240, t } end", k[i]);
        OK(run_text(s) == LUA_UI_OK); lv_mem_monitor(&b); const long real = (long)((b.total_size - b.free_size) - (a.total_size - a.free_size)), charged = (long)lua_ui_stats(ui).graphics; printf("  %-10.10s 100 个：LVGL 实占 %ld，记账 %ld\n", k[i], real, charged); OK(charged >= real); close_ui();
    }
}

/* ---- 写错变量名 ---- */
static void t_globals(void)
{
    static const struct { const char *s, *name; } c[] = {{"mount=function(ui) return ui.box{ w=wide } end", "wide"}, {"mount=function(ui) count = 1 return ui.box{} end", "count"}, {"mount=function(ui) return page(ui) end", "page"}, {"mount=function(ui) function helper() end return ui.box{} end", "helper"},
        {"mount=function(ui) ui.after(50, function() score = score + 1 end) return ui.box{} end", "score"}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { before(); lua_ui_err_t e = run_text(c[i].s); if (!e) { kit_run(100); e = fault(); } OK(e == LUA_UI_SCRIPT); if (e) { OK(says("t.lua:1")); OK(says(c[i].name)); } close_ui(); }
    before(); OK(run_text("mount=function(ui) local wide local t = {} return ui.box{ w=wide, h=t.high, on_tap=math.nothing } end") == LUA_UI_OK); close_ui(); /* 局部变量和表里的 nil 照常 */
}
static void t_shape_memory(void) /* 画一个和画十二个，峰值只差图形本身 */
{
    uint32_t peak[2]; for (int k = 0; k < 2; ++k) { char s[256]; before(); snprintf(s, sizeof s, "mount=function(ui) local t = {} for i = 1, %d do t[i] = ui.shape{ w=20, h=20, d='M0 0L20 0L20 20Z', fill='#f00' } end return ui.box{ t } end", k ? 12 : 1); OK(run_text(s) == LUA_UI_OK); peak[k] = lua_ui_stats(ui).memory_peak; close_ui(); }
    printf("  画 1 个峰值 %u，画 12 个峰值 %u\n", peak[0], peak[1]); OK(peak[1] - peak[0] < 11 * 2500);
}

/* ---- 动作 ---- */
static void t_action_needs_hand(void)
{
    static const char *const c[] = {"mount=function(ui) ui.post('answer') return ui.box{} end", "mount=function(ui) return ui.box{} end, update=function(ui) ui.post('answer') end", "mount=function(ui) ui.after(50, function() ui.post('ai_start') end) return ui.box{} end",
        "mount=function(ui) ui.watch('call.state', function() ui.post('answer') end) return ui.box{} end", "mount=function(ui) return ui.box{ anim={ dx=5, ms=30, done=function() ui.post('answer') end } } end"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { before(); kit_state(KIT_INCOMING); const unsigned p = kit_posts(); lua_ui_err_t e = run_text(c[i]); if (!e) { feed(); kit_bump(); feed(); kit_run(200); e = fault(); } OK(e == LUA_UI_DENIED); OK(kit_posts() == p); close_ui(); }
}
static void t_action_tap(void)
{
    before(); kit_state(KIT_INCOMING); OK(run_text("mount=function(ui) return ui.box{ w=320, h=240, ui.box{ x=20, y=20, w=60, h=60, on_tap='answer' }, ui.box{ x=200, y=20, w=60, h=60, on_tap=function(ui, n) local ok, e = ui.post('set_output', { volume=130, muted=true }) print(ok, e) end } } end") == LUA_UI_OK); feed(); kit_run(32);
    const unsigned p = kit_posts(); kit_tap(50, 50); OK(kit_posts() == p + 1); xiaotai_ui_request_t r = kit_last_post(); OK(r.action == XIAOTAI_UI_ANSWER && r.generation == 21 && r.version == XIAOTAI_UI_CONTRACT_VERSION && r.size == sizeof r && !r.value && !r.muted);
    kit_tap(230, 50); r = kit_last_post(); OK(kit_posts() == p + 2 && r.action == XIAOTAI_UI_SET_OUTPUT && r.value == 100 && r.muted == 1 && r.generation == 0); OK(!strcmp(last_log, "true  nil"));
    kit_touch(50, 50, true); kit_run(64); kit_touch(150, 200, true); kit_run(64); kit_touch(150, 200, false); kit_run(64); OK(kit_posts() == p + 2); /* 滑出去松手不算 */
    close_ui();
}
static void t_stale_generation(void)
{
    before(); kit_state(KIT_INCOMING); OK(run_text("mount=function(ui) return ui.box{ w=320, h=240, on_tap='answer' } end") == LUA_UI_OK); feed(); kit_run(32);
    kit_touch(100, 100, true); kit_run(64); kit_snap()->call.generation = 22; kit_bump(); feed(); /* 手指按着时换了一通电话 */ kit_touch(100, 100, false); kit_run(64); OK(kit_last_post().generation == 21);
    kit_tap(100, 100); OK(kit_last_post().generation == 22); /* 重新按就是新的 */ kit_state(KIT_IDLE); feed(); const unsigned p = kit_posts(); kit_tap(100, 100); OK(kit_posts() == p); /* 没有通话就不发 */ OK(fault() == LUA_UI_OK); close_ui();
    before(); kit_state(KIT_IDLE); OK(run_text("mount=function(ui) local c = ui.contacts() return ui.box{ w=320, h=240, on_tap=function() ui.post('dial', c[3]) end } end") == LUA_UI_OK); feed(); kit_run(32); kit_snap()->contacts_generation = 8; kit_bump(); feed(); kit_tap(9, 9);
    OK(kit_last_post().action == XIAOTAI_UI_DIAL && kit_last_post().value == 2 && kit_last_post().generation == 7); close_ui(); kit_state(KIT_IDLE); /* 旧通讯录用旧代次，由业务层拒绝 */
}
static void t_keys(void)
{
    before(); kit_state(KIT_TALKING); OK(run_text("mount=function(ui) return ui.box{} end, key=function(ui, k, e) print(k, e) if k == 'main' and e == 'tap' then ui.post('hangup') end end") == LUA_UI_OK); feed();
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_PRESS); OK(!strcmp(last_log, "vol_up  press")); last_log[0] = 0; lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_LONG); OK(!last_log[0]); const unsigned p = kit_posts(); lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); OK(kit_posts() == p + 1 && kit_last_post().action == XIAOTAI_UI_HANGUP); close_ui();
}

/* 板子声明了哪些键：没声明的一声不响，ui.keys 和 ui.full 照实说；没有声明表时也不配送 */
_Static_assert(LUA_UI_KEYS_TOLD == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT && LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) == XIAOTAI_LIVE_KEY_CAP_MAIN && LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) == XIAOTAI_LIVE_KEY_CAP_VOL_UP && LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN) == XIAOTAI_LIVE_KEY_CAP_VOL_DOWN
    && LUA_UI_KEY_BIT(LUA_UI_KEY_PTT) == XIAOTAI_LIVE_KEY_CAP_PTT && LUA_UI_KEY_BIT(LUA_UI_KEY_CALL) == XIAOTAI_LIVE_KEY_CAP_CALL && LUA_UI_KEY_BIT(LUA_UI_KEY_AUX1) == XIAOTAI_LIVE_KEY_CAP_AUX1 && LUA_UI_KEY_BIT(LUA_UI_KEY_AUX2) == XIAOTAI_LIVE_KEY_CAP_AUX2, "the host passes declared_keys on unchanged");
#define HEAD2 "local T = {} " HEAD
static lua_ui_err_t run_on(uint32_t keys, lua_ui_full_t full, bool touch, const char *body)
{
    char s[8192]; snprintf(s, sizeof s, HEAD2 "%s }", body); lua_ui_host_t h = host(); h.keys = keys; h.full = full; h.touch = touch;
    lua_ui_err_t e = lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why); if (e) return e;
    e = lua_ui_mount(ui, root, 320, 240); if (!e) feed(); const char *m; lua_ui_fault(ui, &m); snprintf(why, sizeof why, "%s", m); return e;
}
static void t_keys_declared(void)
{
#define ASK "local s = '' for _, k in ipairs{ 'main', 'vol_up', 'vol_down', 'ptt', 'call', 'aux1', 'aux2' } do s = s .. (ui.keys[k] == true and 'Y' or ui.keys[k] == false and '-' or '?') end print(s, ui.full, ui.touch)"
    static const char *const names[] = {"main", "vol_up", "vol_down", "ptt", "call", "aux1", "aux2"}, *const events[] = {"tap", "double", "long", "press", "release"};
    static const struct { uint32_t keys; lua_ui_full_t full; bool touch; const char *want; } b[] = {{0, LUA_UI_FULL_UNTOLD, true, "-------  true  true"}, {0x01, LUA_UI_FULL_NO, false, "-------  false  false"}, {0x03, LUA_UI_FULL_YES, false, "Y------  true  false"},
        {0x0f, LUA_UI_FULL_YES, false, "YYY----  true  false"}, {0x21, LUA_UI_FULL_NO, true, "----Y--  false  true"}, {0xff, LUA_UI_FULL_YES, true, "YYYYYYY  true  true"}, {0xffffff02, LUA_UI_FULL_YES, true, "-------  true  true"}}; /* 最后一种：没带「已声明」这一位，等于没说 */
    for (unsigned i = 0; i < sizeof b / sizeof *b; ++i) {
        before(); OK(run_on(b[i].keys, b[i].full, b[i].touch, "mount=function(ui) " ASK " return ui.box{} end, key=function(ui, k, e) print(k, e) end") == LUA_UI_OK); if (strcmp(last_log, b[i].want)) printf("  %x 要「%s」得「%s」\n", (unsigned)b[i].keys, b[i].want, last_log);
        OK(!strcmp(last_log, b[i].want));
        for (int k = 0; k < LUA_UI_KEYS; ++k) for (int e = 0; e <= LUA_UI_KEY_RELEASE; ++e) {
            char want[40] = ""; if (b[i].want[k] == 'Y' && (k || e != LUA_UI_KEY_LONG)) snprintf(want, sizeof want, "%s  %s", names[k], events[e]);
            last_log[0] = 0; lua_ui_key(ui, (lua_ui_key_t)k, (lua_ui_key_event_t)e); if (strcmp(last_log, want)) printf("  %x 送 %s %s：要「%s」得「%s」\n", (unsigned)b[i].keys, names[k], events[e], want, last_log);
            OK(!strcmp(last_log, want));
        }
        last_log[0] = 0; lua_ui_key(ui, LUA_UI_KEYS, LUA_UI_KEY_TAP); lua_ui_key(ui, (lua_ui_key_t)-1, LUA_UI_KEY_TAP); OK(!last_log[0]); OK(fault() == LUA_UI_OK); close_ui();
    }
    for (int touch = 0; touch <= 1; ++touch) {
        before();
        OK(run_on(0, LUA_UI_FULL_YES, touch, "mount=function(ui) return ui.box{w=100,h=100,on_tap=function() print('tap') end} end") == LUA_UI_OK);
        kit_run(64);
        kit_tap(40, 40);
        OK(!strcmp(last_log, touch ? "tap" : ""));
        close_ui();
    }
    /* 按着没声明的键卸载：不欠它一次松开，也不开话筒 */
    before(); OK(run_on(0x03, LUA_UI_FULL_YES, false, "mount=function(ui) return ui.box{} end, key=function(ui, k, e) print(k, e) end") == LUA_UI_OK); lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS); lua_ui_pause(ui, true); lua_ui_pause(ui, false); OK(!last_log[0]); close_ui(); OK(!last_log[0]);
    /* 七个键一起按着卸载，七次松开都要到 */
    before(); OK(run_on(0xff, LUA_UI_FULL_YES, false, "mount=function(ui) return ui.box{} end, key=function(ui, k, e) if e == 'release' then T[k] = (T[k] or 0) + 1 local n = 0 for _ in pairs(T) do n = n + 1 end print(n, T[k]) end end") == LUA_UI_OK);
    for (int k = 0; k < LUA_UI_KEYS; ++k) { lua_ui_key(ui, (lua_ui_key_t)k, LUA_UI_KEY_PRESS); }
    lua_ui_pause(ui, true); OK(!strcmp(last_log, "7  1")); lua_ui_pause(ui, false); close_ui(); OK(!strcmp(last_log, "7  1"));
    /* 读错名字：当场说清楚，不给 nil */
    static const struct { const char *read, *a, *b; } wrong[] = {{"ui.keys.volume_up", "volume_up", "vol_up"}, {"ui.keys.volume_down", "volume_down", "vol_down"}, {"ui.keys.contact", "contact", "call"}, {"ui.keys.mian", "mian", "main vol_up vol_down ptt call aux1 aux2"}};
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i) { char s[200]; snprintf(s, sizeof s, "mount=function(ui) if %s then print('x') end return ui.box{} end", wrong[i].read); before(); OK(run_on(0xff, LUA_UI_FULL_YES, true, s) == LUA_UI_SCRIPT); OK(says(wrong[i].a) && says(wrong[i].b) && says("t.lua:1")); close_ui(); }
    /* 只读：改不了，也绕不过去；照样能用 pairs 数一遍 */
    static const char *const writes[] = {"ui.keys.aux2 = false", "ui.keys.mine = true", "local _, t = pairs(ui.keys) t.aux2 = false if ui.keys.aux2 then ui.keys[1] = 1 end"};
    for (unsigned i = 0; i < sizeof writes / sizeof *writes; ++i) { char s[200]; snprintf(s, sizeof s, "mount=function(ui) %s return ui.box{} end", writes[i]); before(); OK(run_on(0xff, LUA_UI_FULL_YES, true, s) == LUA_UI_SCRIPT); OK(says("只读") && says("t.lua:1")); close_ui(); }
    before(); OK(run_on(0xff & ~LUA_UI_KEY_BIT(LUA_UI_KEY_PTT), LUA_UI_FULL_YES, true, "mount=function(ui) local n, yes = 0, 0 for k, v in pairs(ui.keys) do n = n + 1 if v then yes = yes + 1 end end print(n, yes) return ui.box{} end") == LUA_UI_OK); OK(!strcmp(last_log, "7  6")); close_ui();
}
/* 旧键名：打开时就报，带行号和新名；别的地方写 contact 不能误伤 */
static void t_key_old_names(void)
{
#define TOP(top) top "\nreturn { api=1, id='t', name='t', mount=function(ui) return ui.box{} end, "
    static const struct { const char *s; int line; const char *was, *now; } bad_ones[] = {
        {TOP("") "key=function(ui, k, e)\nif k == 'contact' then end end }", 3, "contact", "call"}, {TOP("") "key=function(ui, k, e)\n\nif k == \"volume_up\" then end end }", 4, "volume_up", "vol_up"}, {TOP("") "key=function(ui, k) if 'volume_down' ~= k then end end }", 2, "volume_down", "vol_down"},
        {TOP("local W = { main='主键', contact='联系人键', ptt='说话键' }") "key=function(ui, k, e) print(W[k]) end }", 1, "contact", "call"}, {TOP("local W = {\n main='主键',\n volume_up='音量加' }") "key=function(ui, k, e) print(W[k]) end }", 3, "volume_up", "vol_up"},
        {TOP("local L = { 'main', 'ptt',\n 'contact' }") "key=function(ui, k, e) print(L[1]) end }", 2, "contact", "call"}, {TOP("local on = {} on.volume_down = 1") "key=function(ui, k, e) print(on[k]) end }", 1, "volume_down", "vol_down"}, {TOP("local on = { ['contact'] = 1 }") "key=function(ui, k, e) print(on[k]) end }", 1, "contact", "call"},
        {TOP("local on = { main=function() end, contact=function() end }") "key=function(ui, k, e) on[k]() end }", 1, "contact", "call"}, {TOP("local function hit(name)\n return name == 'contact' end") "key=function(ui, k, e) hit(k) end }", 2, "contact", "call"},
        {TOP("--[[ 三\n行\n注释 ]] local s = [==[ 'contact'\n]] ]==] local x = 'volume_up'") "key=function() end }", 4, "volume_up", "vol_up"}, {TOP("local q = 'it\\'s' .. \"\\\"\" -- 'contact'\nlocal x = 'contact'") "key=function() end }", 2, "contact", "call"}};
    for (unsigned i = 0; i < sizeof bad_ones / sizeof *bad_ones; ++i) {
        before(); char at[24]; snprintf(at, sizeof at, "t.lua:%d:", bad_ones[i].line); const lua_ui_err_t e = open_text(bad_ones[i].s); if (e != LUA_UI_BAD_MANIFEST) printf("  第 %u 段没有报错\n", i); OK(e == LUA_UI_BAD_MANIFEST); OK(!ui);
        OK(e && says(at) && says(bad_ones[i].was) && says(bad_ones[i].now)); close_ui();
    }
    static const char *const fine[] = {TOP("local a = 'contact' local b = 'volume_up'") "}", /* 没有 key()：不是按键名 */
        TOP("-- 'contact' volume_up\n--[[ k == 'contact' ]]\nlocal s = [[ 'volume_up' ]]") "key=function(ui, k, e) if k == 'call' then end end }",
        TOP("local st = { contact=nil, name='x' } st.contact = 3") "key=function(ui, k, e) print(st.contact) end }", TOP("local s = 'contacts' .. 'volume_percent' .. ' contact' .. '按 contact'") "key=function(ui, k, e) end }",
        "local p return { api=1, id='t', name='t', mount=function(ui) p = ui.pages{ start='main', main=function() return ui.box{} end, contact=function() return ui.box{} end } return p end, key=function(ui, k, e) if k == 'main' then p:go('contact') end end }",
        TOP("local volume_up, contact = 1, 2") "key=function(ui, k, e) print(volume_up + contact) end }", TOP("local t = { main=1, ptt=2, { contact=3 } }") "key=function(ui, k, e) print(t[k]) end }"};
    for (unsigned i = 0; i < sizeof fine / sizeof *fine; ++i) { before(); const lua_ui_err_t e = open_text(fine[i]); if (e) printf("  第 %u 段误伤：%s\n", i, why); OK(e == LUA_UI_OK); close_ui(); }
    before(); enum { ROOM = 60000 }; char *deep = malloc(ROOM); size_t n = (size_t)snprintf(deep, ROOM, "local t = "); for (int i = 0; i < 40; ++i) deep[n++] = '{'; n += (size_t)snprintf(deep + n, ROOM - n, " main=1, contact=2 "); for (int i = 0; i < 40; ++i) deep[n++] = '}'; /* 套得再深也不越界 */
    snprintf(deep + n, ROOM - n, " %s", TOP("") "key=function() end }"); const lua_ui_err_t e = open_text(deep); OK(e == LUA_UI_BAD_MANIFEST || e == LUA_UI_OK || e == LUA_UI_BAD_SOURCE); free(deep); close_ui();
}

/* ---- 出错与清理 ---- */
static void t_errors(void)
{
    static const char *const c[] = {"mount=function(ui) return ui.box{ ui.text{ colr='#fff' } } end", "mount=function(ui) return ui.box{ bg='red' } end", "mount=function(ui) return ui.box{ ui.shape{ w=20, h=20, d='M0 0L5' } } end", "mount=function(ui) return ui.text{ '你好', font={ num=30 } } end",
        "mount=function(ui) return nil + 1 end", "mount=function(ui) return 7 end", "mount=function(ui) local b = ui.box{} return ui.box{ b, b } end", "mount=function(ui) return ui.box{ ui.icon{ '没有' } } end", "mount=function(ui) ui.box{}.x = 1 end",
        "mount=function(ui) ui.after(50, function() error('坏了') end) return ui.box{} end", "mount=function(ui) ui.after(50, function() local x = nil; x.y = 1 end) return ui.box{} end", "mount=function(ui) return ui.box{ w=320, h=240, on_tap=function() error({}) end } end",
        "mount=function(ui) return ui.rig{ w=20, h=20, ui.box{} } end", "mount=function(ui) return ui.clip{ 'x' } end", "mount=function(ui) local n = ui.box{} n:to{ x=1 } end", "mount=function(ui) return ui.box{ anim={ ms=5 } } end", "mount=function(ui) return ui.sprite{ px=2, pal={}, 'ab' } end"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { before(); lua_ui_err_t e = run_text(c[i]); if (!e) { feed(); kit_run(100); kit_tap(50, 50); e = fault(); } OK(e == LUA_UI_SCRIPT); if (e != LUA_UI_SCRIPT) printf("  第 %u 条：%s %s\n", i, lua_ui_err_name(e), why); if (i != 11) { OK(says("t.lua:1")); if (!says("t.lua:1")) printf("  第 %u 条没有行号：%s\n", i, why); } close_ui(); }
    before(); OK(run_text("mount=function(ui) return false end") == LUA_UI_SIZE); close_ui();
}
#define BUSY "mount=function(ui) local p local function page(c) return function() for i = 1, 5 do ui.every(60, function() end) end ui.watch('muted', function() end) local a = ui.box{ w=40, h=40, bg=c } ui.after(50, function() ui.timeline{ loop=true, { a, dx=40, ms=300 }, { at=300, a, dx=0, ms=300 } } end) " \
    "return ui.box{ w='fill', h='fill', bg={ '#fff', '#fca' }, a, ui.text{ ui.bind('call.peer'), anim={ opa=0.2, ms=500, back=true, loop=true } }, ui.sprite{ px=3, pal={ ['#']='#f00' }, frames={ {'#.'}, {'.#'} }, fps=5 }, ui.text{ '很长很长的一句话，要分很多行，所以会自动翻页，看看卸载时翻页的定时器有没有清掉，再多写一点，再多写一点。', w=90, lines=2, page_ms=500 }, " \
    "ui.rig{ w=60, h=60, anim={ rotate=20, ms=700, back=true, loop=true }, ui.icon{ 'heart', color='#f00', anim={ scale=1.3, ms=300, back=true, loop=true } } } } end end " \
    "p = ui.pages{ start='a', a=page('#0f0'), b=page('#00f') } local on = false ui.every(400, function() on = not on p:go(on and 'b' or 'a', 'left', 300) end) return p end"
static void t_unmount_midway(void) /* 动画、时间线、转场都没完就卸载 */
{
    kit_state(KIT_TALKING); lv_mem_monitor_t a, b; uint32_t used = 0;
    for (int i = 0; i < 24; ++i) {
        before(); OK(run_text(BUSY) == LUA_UI_OK); if (i == 0) OK(lua_ui_stats(ui).timers >= 6); feed(); kit_run(330 + (uint32_t)i * 37); OK(fault() == LUA_UI_OK); if (i % 2) { lua_ui_close(ui); ui = NULL; } else { lv_obj_delete(root); root = NULL; } /* 两种顺序都要行 */
        close_ui(); lv_mem_monitor(&a); if (i == 3) used = (uint32_t)(a.total_size - a.free_size);
    }
    lv_mem_monitor(&b); OK((uint32_t)(b.total_size - b.free_size) <= used + 256); uint32_t timers = 0; for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) ++timers;
    before(); OK(run_text(BUSY) == LUA_UI_OK); close_ui(); uint32_t after = 0; for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) ++after; OK(after == timers); kit_stats_reset(); kit_run(400); OK(!kit_stats().refreshes);
}
static void t_remove_in_callback(void)
{
    before(); kit_state(KIT_IDLE); OK(run_text("mount=function(ui) local b, p b = ui.box{ w=100, h=100, on_tap=function(ui, n) n:to{ dx=50, ms=500 } n:remove() print('删了') end } local r = ui.box{ w=320, h=240, b } ui.after(700, function() ui.after(50, function() print('还活着') end) end) return r end") == LUA_UI_OK);
    feed(); kit_run(32); kit_tap(50, 50); OK(!strcmp(last_log, "删了")); kit_tap(50, 50); kit_run(900); OK(!strcmp(last_log, "还活着")); OK(fault() == LUA_UI_OK); close_ui();
}

/* ---- 每隔一段 ---- */
static void t_every_steady(void) /* 按原定节拍走：第 k 次在开始加 k 倍间隔，来晚了不往后推 */
{
    static const int gap[] = {50, 90, 500, 1000};
    for (unsigned i = 0; i < sizeof gap / sizeof *gap; ++i) {
        char s[500]; snprintf(s, sizeof s, "mount=function(ui) local t0, n = ui.now(), 0 ui.every(%d, function() n = n + 1 local late = ui.now() - t0 - n * %d if late < 0 or late > 16 then error('第 ' .. n .. ' 次差 ' .. late) end if n %% 100 == 0 then print(n) end end) return ui.box{} end", gap[i], gap[i]);
        before(); OK(run_text(s) == LUA_UI_OK); feed(); kit_run(600000); OK(fault() == LUA_UI_OK); if (why[0]) printf("  间隔 %d：%s\n", gap[i], why); /* 10 分钟 */
        char want[16]; snprintf(want, sizeof want, "%d", 600000 / gap[i] / 100 * 100); OK(!strcmp(last_log, want)); close_ui();
    }
}
static void t_every_late(void) /* 卡住几拍只来一次，下一次还在原来的格子上 */
{
    before(); OK(run_text("mount=function(ui) local t0, n = ui.now(), 0 ui.every(500, function() n = n + 1 print(n, (ui.now() - t0) // 500, (ui.now() - t0) % 500 <= 16) end) return ui.box{} end") == LUA_UI_OK); feed();
    kit_run(1100); OK(!strcmp(last_log, "2  2  true")); kit_skip(1700); kit_run(16); OK(!strcmp(last_log, "3  5  false")); last_log[0] = 0; kit_run(150); OK(!last_log[0]); /* 不补发 */ kit_run(100); OK(!strcmp(last_log, "4  6  true")); kit_run(500); OK(!strcmp(last_log, "5  7  true")); close_ui();
}
static void t_every_stop(void)
{
    before(); OK(run_text("mount=function(ui) local t, n = nil, 0 t = ui.every(200, function() n = n + 1 print(n) if n == 3 then t:stop() end end) return ui.box{} end") == LUA_UI_OK); feed(); kit_run(3000); OK(!strcmp(last_log, "3")); OK(lua_ui_stats(ui).timers == 0); OK(fault() == LUA_UI_OK); close_ui(); /* 自己停自己 */
    before(); OK(run_text("mount=function(ui) local t, t0, n, gap = nil, ui.now(), 0, 200 local function beat() n = n + 1 local late = ui.now() - t0 - n * gap if late < 0 or late > 16 then error('差 ' .. late) end"
                       " if n == 5 then t:stop() gap, n, t0 = gap == 200 and 330 or 200, 0, ui.now() t = ui.every(gap, beat) print(gap) end end t = ui.every(gap, beat) return ui.box{} end") == LUA_UI_OK); feed(); kit_run(1100); OK(!strcmp(last_log, "330")); kit_run(60000); OK(fault() == LUA_UI_OK); OK(lua_ui_stats(ui).timers == 1); close_ui(); /* 半路换间隔 */
    before(); OK(run_text("mount=function(ui) local n = 0 ui.every(400, function() n = n + 1 print(n) end) return ui.box{} end") == LUA_UI_OK); feed(); kit_run(1000); OK(!strcmp(last_log, "2")); lua_ui_pause(ui, true); kit_run(5000); lua_ui_pause(ui, false); feed(); kit_run(380); OK(!strcmp(last_log, "2")); kit_run(40); OK(!strcmp(last_log, "3")); kit_run(392); OK(!strcmp(last_log, "4")); close_ui(); /* 被盖住再回来，从头数一个整间隔 */
}

/* ---- 刷新 ---- */
static void t_no_idle_redraw(void)
{
    before(); kit_state(KIT_TALKING); OK(run_text("mount=function(ui) return ui.box{ w='fill', h='fill', bg='#fff', ui.text{ ui.bind('call.peer'), color='#000' }, ui.box{ w=9, h=9, bg=ui.bind('muted', function(m) return m and '#f00' or '#0f0' end) } } end") == LUA_UI_OK); feed(); kit_run(200);
    kit_stats_reset(); kit_run(1000); OK(!kit_stats().refreshes); kit_snap()->call.talking_s++; kit_bump(); feed(); kit_run(100); OK(!kit_stats().refreshes); /* 没绑定的变了，不重画 */ kit_snap()->muted = 1; kit_bump(); feed(); kit_run(100); OK(kit_stats().refreshes == 1 && kit_stats().pixels < 400); close_ui();
}
static void t_save(void)
{
    before(); saves = 0; OK(run_text("mount=function(ui) local n = 0 ui.every(50, function() n = n + 1 ui.save('coins', n) end) return ui.box{} end") == LUA_UI_OK); kit_run(9500); OK(saves >= 2 && saves <= 4); const int k = saves; close_ui(); OK(saves == k + 1); /* 卸载时补写一次 */
    before(); OK(run_text("mount=function(ui) for i = 1, 17 do ui.save('k' .. i, i) end return ui.box{} end") == LUA_UI_SCRIPT); close_ui();
}
static void t_rig_pose(void) /* 子图中心要落在解析解上，误差半个像素内 */
{
    before(); OK(run_text("mount=function(ui) local r = ui.rig{ w=100, h=100, pivot={ 0.5, 0.9 }, ui.sprite{ x=70, y=10, pal={ ['#']='#f00' }, '######', '######', '######', '######', '######', '######' } } ui.after(50, function() r:to{ rotate=40, ms=2000, ease='linear' } end) return ui.box{ w='fill', h='fill', r } end") == LUA_UI_OK);
    lv_obj_t *rig = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0), *dot = lv_obj_get_child(rig, 0); float worst = 0;
    for (int i = 0; i < 60; ++i) {
        kit_run(32); const float t = (float)lv_image_get_rotation(dot) / 10 * 0.017453293f, c = cosf(t), s = sinf(t); lv_point_t p; lv_image_get_pivot(dot, &p); lv_area_t r, d; lv_obj_get_coords(rig, &r); lv_obj_get_coords(dot, &d);
        const float gx = (float)(d.x1 - r.x1 + p.x) + c * (3 - (float)p.x) - s * (3 - (float)p.y), gy = (float)(d.y1 - r.y1 + p.y) + s * (3 - (float)p.x) + c * (3 - (float)p.y); /* 画出来的中心 */
        const float wx = 50 + c * (73 - 50) - s * (13 - 90), wy = 90 + s * (73 - 50) + c * (13 - 90); const float e = hypotf(gx - wx, gy - wy); if (e > worst) worst = e;
    }
    printf("  骨架 40 度内最大偏差 %.3f 像素\n", (double)worst); OK(worst < 0.5f); close_ui();
}
static void t_uptime_and_at(void)
{
    before(); OK(run_text("mount=function(ui) local b = ui.box{ w=10, h=10, dx=3 } ui.after(500, function() b:to{ dx=103, ms=1000, ease='linear' } ui.after(500, function() print(ui.uptime() > 0, b:at('dx') > 30 and b:at('dx') < 80, b:at('opa')) end) end) return ui.box{ b } end") == LUA_UI_OK); kit_run(1500); OK(!strcmp(last_log, "true  true  1.0")); close_ui();
}
static void t_default_heap(void) /* 宿主不给分配函数：走统一内存接口；第几次要不到内存都得干净地退 */
{
    lua_ui_host_t h = host(); h.alloc = NULL; static const char s[] = HEAD "mount=function(ui) local t, b = {}, ui.box{ w=9, h=9 } for i = 1, 200 do t[i] = ('x'):rep(i) end for i = 1, 190 do t[i] = nil end ui.after(50, function() print(#table.concat({ t[199], t[200] })) end) return ui.box{ b, ui.text{ 'abc' } } end }";
    before(); xiaotai_mem_host_clear(); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); kit_run(100); OK(!strcmp(last_log, "399")); const uint32_t all = xiaotai_mem_host_allocations(); OK(all > 200); close_ui(); OK(xiaotai_mem_host_outstanding() == 0);
    int refused = 0; for (uint32_t k = 1; k <= all; k += k < 40 ? 1 : 37) {
        before(); xiaotai_mem_host_clear(); xiaotai_mem_host_fail_nth(k); lua_ui_err_t e = lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why); if (!e) e = lua_ui_mount(ui, root, 320, 240); if (!e) { kit_run(100); e = fault(); }
        refused += e == LUA_UI_MEMORY; OK(e == LUA_UI_OK || e == LUA_UI_MEMORY); close_ui(); OK(xiaotai_mem_host_outstanding() == 0); if (bad) break;
    }
    printf("  %u 次分配，挑着各失败一次，%d 次报内存不够\n", (unsigned)all, refused); OK(refused > 0); xiaotai_mem_host_clear();
    before(); xiaotai_mem_host_fail_nth(1); OK(!ui_switch_create(root, 320, 240, &(ui_face_t){0})); xiaotai_mem_host_clear(); close_ui();
}
static void t_layer_memory(void) /* 转动、缩放和圆角裁剪要一块和节点一样大的画面内存；要不到时 LVGL 会一直空等，得在画之前就跳过 */
{
    static const char *const big[] = {"ui.box{ float=true, x=-1900, y=-1900, w=4000, h=4000, bg='#f00', scale=0.01, ui.text{ '字' } }", "ui.box{ float=true, x=-1900, y=-1900, w=4000, h=4000, bg='#f00', rotate=5, scale=0.01 }", "ui.box{ float=true, x=-1900, y=-1900, w=4000, h=4000, scale=0.02, ui.box{ w=4000, h=4000, bg='#f00', rotate=30 } }"};
    for (unsigned i = 0; i < 3; ++i) {
        char s[600]; snprintf(s, sizeof s, "mount=function(ui) return ui.box{ w='fill', h='fill', bg='#000', %s, ui.box{ float=true, x=300, y=220, w=20, h=20, bg='#fff' } } end", big[i]);
        before(); OK(run_text(s) == LUA_UI_OK); kit_run(160); OK(fault() == LUA_UI_OK); OK(kit_pixel(310, 230) == 0xFFFF); OK(strstr(last_log, "t.lua:1: ") && strstr(last_log, "画面内存")); if (!last_log[0]) printf("  第 %u 组没有日志\n", i); close_ui();
    }
    before(); OK(run_text("mount=function(ui) return ui.box{ w='fill', h='fill', bg='#000', ui.text{ 'hello world 123', color='#fff', scale=0, h=4000 }, ui.box{ float=true, x=300, y=220, w=20, h=20, bg='#fff' } } end") == LUA_UI_OK); kit_run(160); OK(fault() == LUA_UI_OK); OK(kit_pixel(310, 230) == 0xFFFF); OK(!last_log[0]); close_ui(); /* 缩到 0 本来就看不见，不算毛病 */
    before(); OK(run_text("mount=function(ui) return ui.box{ w='fill', h='fill', bg='#000', ui.box{ float=true, x=60, y=40, w=160, h=120, bg='#0f0', rotate=10, radius=20, clip=true, ui.box{ w='fill', h='fill', bg='#fff' } } } end") == LUA_UI_OK); kit_run(160); OK(kit_pixel(140, 100) == 0xFFFF); OK(kit_pixel(300, 230) == 0); OK(!last_log[0]); close_ui(); /* 平常大小照画 */
}
static void t_from_percent(void) /* 位置写的是百分比，动画要从折算成的像素开始，不能拿 LVGL 的内部编码去插值 */
{
    before(); OK(run_text("mount=function(ui) local a = ui.box{ x='50%', y='50%', w=10, h=10, anim={ x=0, y=0, ms=1000, ease='linear' } } local b = ui.box{ x='25%', y='-10%', w=10, h=10 } ui.after(500, function() local x, y = a:at('x'), a:at('y') print(x > 40 and x < 60, y > 20 and y < 30, b:at('x'), b:at('y')) b:to{ x=150, ms=1000, ease='linear' } ui.after(500, function() local x = b:at('x') print(x > 90 and x < 110, a:at('x')) end) end) return ui.box{ w=200, h=100, a, b } end") == LUA_UI_OK);
    kit_run(600); OK(!strcmp(last_log, "true  true  50  -10")); if (strcmp(last_log, "true  true  50  -10")) printf("  %s\n", last_log);
    kit_run(500); OK(!strcmp(last_log, "true  0")); if (strcmp(last_log, "true  0")) printf("  %s\n", last_log); close_ui();
    static const char *const c[] = {"2, 0, 0.5, 1", "0.2, 0, -1, 1"}; /* 横着的两个数越界，曲线会折回去，LVGL 解不出来 */
    for (unsigned i = 0; i < 2; ++i) { char t[200]; snprintf(t, sizeof t, "mount=function(ui) return ui.box{ w=9, h=9, anim={ dx=9, ease={ %s } } } end", c[i]); before(); OK(run_text(t) == LUA_UI_SCRIPT); OK(says("0 到 1 之间")); close_ui(); }
    before(); OK(run_text("mount=function(ui) return ui.box{ w=9, h=9, anim={ dx=9, ease={ 0, -1.5, 1, 3 } } } end") == LUA_UI_OK); kit_run(400); OK(!fault()); close_ui();
}

/* ---- 热切换与救援 ---- */
static int c_up, c_updates; static const xiaotai_ui_snapshot_t *c_prev; static uint64_t c_generation;
static bool c_mount(lv_obj_t *r, int w, int h) { (void)w; (void)h; lv_obj_t *l = lv_label_create(r); lv_label_set_text(l, "C"); ++c_up; return true; }
static void c_update(const xiaotai_ui_snapshot_t *n, const xiaotai_ui_snapshot_t *p) { ++c_updates; c_prev = p; c_generation = n->call.generation; }
static void c_unmount(void) { --c_up; }
static const ui_face_t c_face = {"c", c_mount, c_update, c_unmount};
static lua_ui_err_t show(ui_switch_t *s, const lua_ui_host_t *h, const char *body) { char t[8192]; snprintf(t, sizeof t, HEAD "%s }", body); return ui_switch_to_lua(s, h, t, strlen(t), "t.lua"); }
static void spin(ui_switch_t *s, uint32_t ms) { for (uint32_t t = 0; t < ms; t += 16) { ui_switch_tick(s); kit_run(16); } }

static void t_replace_pixels(void)
{
    static const char red[] = "mount=function(ui) return ui.box{w=320,h=240,bg='#ff0000'} end";
    static const char green[] = "mount=function(ui) return ui.box{w=320,h=240,bg='#00ff00',"
                                "on_tap=function() error('broken tap') end} end";
    before();
    const lua_ui_host_t h = host();
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    spin(s, 64);
    const uint16_t home = kit_pixel(160, 120);
    const unsigned posts = kit_posts();
    for (unsigned i = 1; i <= 3; ++i) {
        OK(show(s, &h, red) == LUA_UI_OK);
        spin(s, 64);
        OK(kit_pixel(160, 120) == 0xf800);
        /* A rejected replacement must leave the last good screen usable. */
        OK(show(s, &h, "mount=function(") != LUA_UI_OK);
        spin(s, 64);
        OK(ui_switch_lua_active(s) && kit_pixel(160, 120) == 0xf800);
        OK(show(s, &h, green) == LUA_UI_OK);
        spin(s, 64);
        OK(kit_pixel(160, 120) == 0x07e0);
        kit_tap(160, 120);
        ui_switch_tick(s);
        OK(!ui_switch_lua_active(s) && c_up == 1);
        OK(ui_switch_report(s).reason == LUA_UI_SCRIPT && ui_switch_report(s).fallbacks == i);
        OK(strstr(ui_switch_report(s).message, "t.lua:1:"));
        const int updates = c_updates;
        kit_bump();
        spin(s, 512);
        OK(c_updates > updates && kit_pixel(160, 120) == home);
        OK(show(s, &h, red) == LUA_UI_OK);
        spin(s, 64);
        ui_switch_to_c(s, NULL);
        spin(s, 64);
        OK(!ui_switch_lua_active(s) && c_up == 1 && kit_pixel(160, 120) == home);
        OK(kit_posts() == posts && ui_switch_report(s).fallbacks == i);
    }
    ui_switch_destroy(s);
    close_ui();
}
/* 真固件的样子：四个秒数读的时候现算，只有它们变的时候 revision 不涨 */
static void t_seconds(void)
{
    static const struct { kit_state_t state; const char *name; } c[] = {{KIT_TALKING, "call.talking_s"}, {KIT_SPEAKING, "ai.elapsed_s"}, {KIT_ROOM, "room.elapsed_s"}, {KIT_IDLE, "view.elapsed_s"}};
    const lua_ui_host_t h = host(); char t[1500];
    for (int i = 0; i < 4; ++i) for (int lua = 0; lua < 2; ++lua) {
        before(); kit_state(c[i].state); xiaotai_ui_snapshot_t *n = kit_snap(); uint32_t *sec = i == 0 ? &n->call.talking_s : i == 1 ? &n->ai.elapsed_s : i == 2 ? &n->room.elapsed_s : &n->view.elapsed_s; ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
        snprintf(t, sizeof t, "local w, u, r = 0, 0, 0 return { api=1, id='t', name='t', uses={ states={ '%s', 'revision', 'call.state' }, actions={ 'answer', 'reject', 'hangup' } }, mount=function(ui) ui.watch('%s', function() w = w + 1 end) ui.watch('revision', function() r = r + 1 end)"
                                 " return ui.box{ w='fill', h='fill', bg='#fff', ui.text{ ui.bind('%s', function(n) print(n, w, u, r) return 'n' .. n end), color='#000' } } end, update=function() u = u + 1 end }", c[i].name, c[i].name, c[i].name);
        if (lua) { OK(ui_switch_to_lua(s, &h, t, strlen(t), "t.lua") == LUA_UI_OK); }
        spin(s, 160); const uint32_t was = *sec; const int up = c_updates; kit_stats_reset(); last_log[0] = 0;
        for (int k = 1; k <= 30; ++k) { *sec = was + (uint32_t)k; spin(s, 1008); } /* 30 秒，每秒看六十来次 */
        char want[80]; snprintf(want, sizeof want, "%u  31  30  1", was + 30); if (lua) { OK(!strcmp(last_log, want)); if (strcmp(last_log, want)) printf("  %s：%s，应当是 %s\n", c[i].name, last_log, want); OK(kit_stats().refreshes == 30); } else OK(c_updates == up + 30);
        const uint32_t drawn = kit_stats().refreshes; const int seen = c_updates; last_log[0] = 0; spin(s, 3008); OK(!last_log[0]); OK(kit_stats().refreshes == drawn && c_updates == seen); /* 秒数不动就什么也不做 */
        *sec = 2; spin(s, 32); if (lua) { snprintf(want, sizeof want, "2  32  31  1"); OK(!strcmp(last_log, want)); } else OK(c_updates == seen + 1); /* 换了一通，秒数变小，跟着走 */
        OK(ui_switch_report(s).fallbacks == 0); ui_switch_destroy(s); close_ui();
    }
    before(); kit_state(KIT_TALKING); OK(run_text("mount=function(ui) ui.watch('revision', function() print('版本') end) return ui.box{ w='fill', h='fill', bg='#fff' } end, update=function() print('来了') end") == LUA_UI_OK); feed(); kit_run(100); last_log[0] = 0; kit_stats_reset();
    for (int k = 0; k < 5; ++k) { ++kit_snap()->call.talking_s; feed(); kit_run(1000); } OK(!last_log[0]); OK(!kit_stats().refreshes); kit_bump(); feed(); OK(!strcmp(last_log, "来了")); close_ui(); /* 没声明秒数的脚本，不为它跑 */
}
static void t_switch_in_call(void)
{
    before(); kit_state(KIT_TALKING); const uint64_t g = kit_snap()->call.generation; const unsigned p = kit_posts(); const lua_ui_host_t h = host(); ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face); lv_mem_monitor_t m; uint32_t used = 0; size_t heap = 0;
    for (int i = 0; i < 30; ++i) {
        kit_snap()->call.talking_s++; kit_bump(); OK(show(s, &h, BUSY) == LUA_UI_OK); OK(ui_switch_lua_active(s) && c_up == 0); spin(s, 200 + (uint32_t)i * 16); OK(ui_switch_report(s).fallbacks == 0);
        kit_snap()->call.talking_s++; kit_bump(); ui_switch_to_c(s, NULL); OK(!ui_switch_lua_active(s) && c_up == 1 && c_generation == g && c_prev == NULL); spin(s, 48); lv_mem_monitor(&m); if (i == 4) { used = (uint32_t)(m.total_size - m.free_size); heap = live; }
    }
    OK(kit_snap()->call.generation == g && kit_snap()->call.state == XIAOTAI_UI_CALL_TALKING && kit_posts() == p); lv_mem_monitor(&m); OK((uint32_t)(m.total_size - m.free_size) <= used + 256); OK(live == heap); OK(ui_switch_report(s).switches == 60); ui_switch_destroy(s); OK(c_up == 0); close_ui();
}
static void t_switch_faults(void) /* 坏脚本：装不上就不动，跑坏了 1 秒内回来 */
{
    static const struct { const char *s; lua_ui_err_t e; bool late; } c[] = {{"mount=function(ui) while true do end end", LUA_UI_STEPS, false}, {"mount=function(ui) return ui.text{ ui.bind('talker') } end", LUA_UI_DENIED, false}, {"mount=function(ui) local f = io.open('x') end", LUA_UI_SCRIPT, false},
        {"mount=function(ui) ui.after(60, function() while true do end end) return ui.box{} end", LUA_UI_STEPS, true}, {"mount=function(ui) ui.after(60, function() local t = {} while true do t[#t + 1] = {} end end) return ui.box{} end", LUA_UI_MEMORY, true},
        {"mount=function(ui) ui.after(60, function() error('x') end) return ui.box{ anim={ dx=99, ms=5000, loop=true } } end", LUA_UI_SCRIPT, true}};
    before(); kit_state(KIT_TALKING); const lua_ui_host_t h = host(); ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        const uint32_t f = ui_switch_report(s).fallbacks; const lua_ui_err_t e = show(s, &h, c[i].s); if (c[i].late) { OK(e == LUA_UI_OK); struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); spin(s, 160); clock_gettime(CLOCK_MONOTONIC, &b); OK((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 1000); OK(ui_switch_report(s).fallbacks == f + 1); } else { OK(e == c[i].e); OK(ui_switch_report(s).fallbacks == f); }
        OK(ui_switch_report(s).reason == c[i].e && ui_switch_report(s).message[0]); OK(!ui_switch_lua_active(s) && c_up == 1 && c_generation == 21); if (ui_switch_report(s).reason != c[i].e) printf("  第 %u 条：%s\n", i, ui_switch_report(s).message);
    }
    OK(kit_snap()->call.state == XIAOTAI_UI_CALL_TALKING); OK(show(s, &h, "mount=function(ui) return ui.box{} end") == LUA_UI_OK); OK(show(s, &h, "mount=function(ui) error('x') end") == LUA_UI_SCRIPT); OK(ui_switch_lua_active(s)); /* 换坏包时旧脚本还在 */
    ui_switch_destroy(s); close_ui();
}
static ui_switch_t *rescue_target; static int rescue_in;
static uint64_t rescue_clock(void *c) { (void)c; if (rescue_in && !--rescue_in) ui_switch_rescue(rescue_target); return 0; } /* 在脚本跑到一半时，由「另一个任务」按下长按 */
static void t_rescue(void)
{
    before(); kit_state(KIT_TALKING); lua_ui_host_t h = host(); h.now_us = rescue_clock; ui_switch_t *s = rescue_target = ui_switch_create(root, 320, 240, &c_face);
    OK(show(s, &h, "mount=function(ui) ui.every(50, function() for i = 1, 9000 do end end) return ui.box{} end") == LUA_UI_OK); spin(s, 100); OK(ui_switch_lua_active(s)); rescue_in = 5; spin(s, 80); OK(!ui_switch_lua_active(s) && c_up == 1 && ui_switch_report(s).reason == LUA_UI_ABORTED); OK(c_generation == 21);
    rescue_in = 40; OK(show(s, &h, "mount=function(ui) local n = 0 for i = 1, 100000 do n = n + 1 end return ui.box{} end") == LUA_UI_ABORTED); spin(s, 32); OK(c_up == 1 && !ui_switch_lua_active(s)); /* 搭页面时也能打断 */
    rescue_in = 0; OK(show(s, &h, "mount=function(ui) return ui.box{} end") == LUA_UI_OK); ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_LONG); spin(s, 16); OK(!ui_switch_lua_active(s)); /* 救援后还能再进 */ ui_switch_destroy(s); close_ui();
}
static void *presser(void *a) { struct timespec t = {0, 2000000}; nanosleep(&t, NULL); ui_switch_rescue(a); return NULL; }
static void t_rescue_thread(void)
{
    before(); const lua_ui_host_t h = host(); ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face); OK(show(s, &h, "mount=function(ui) ui.every(50, function() for i = 1, 15000 do end end) return ui.box{} end") == LUA_UI_OK); pthread_t t; pthread_create(&t, NULL, presser, s); struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    int n = 0; while (ui_switch_lua_active(s) && n < 100000) { spin(s, 16); ++n; } clock_gettime(CLOCK_MONOTONIC, &b); pthread_join(t, NULL); OK(!ui_switch_lua_active(s)); OK((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 1000); ui_switch_destroy(s); close_ui();
}

/* 没给全的参数只能得到「不行」，不能崩 */
static void t_switch_nulls(void)
{
    before(); const lua_ui_host_t h = host(); ui_face_t half = c_face; half.mount = NULL; OK(!ui_switch_create(root, 320, 240, &half)); half = c_face; half.update = NULL; OK(!ui_switch_create(root, 320, 240, &half)); half = c_face; half.unmount = NULL; OK(!ui_switch_create(root, 320, 240, &half));
    OK(!ui_switch_create(NULL, 320, 240, &c_face)); OK(!ui_switch_create(root, 320, 240, NULL)); OK(c_up == 0);
    ui_switch_destroy(NULL); ui_switch_to_c(NULL, NULL); ui_switch_tick(NULL); ui_switch_key(NULL, LUA_UI_KEY_MAIN, LUA_UI_KEY_LONG); ui_switch_key(NULL, LUA_UI_KEY_CALL, LUA_UI_KEY_TAP); ui_switch_rescue(NULL); OK(!ui_switch_lua_active(NULL)); OK(!ui_switch_lua(NULL)); OK(ui_switch_report(NULL).switches == 0); OK(ui_switch_to_lua(NULL, &h, "x", 1, "x") == LUA_UI_BAD_SOURCE);
    OK(!lua_ui_uses(NULL, "muted")); OK(!lua_ui_id(NULL)[0] && !lua_ui_name(NULL)[0]); OK(lua_ui_stats(NULL).memory == 0); OK(lua_ui_fault(NULL, NULL) == LUA_UI_OK); OK(lua_ui_close(NULL));
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face); OK(s && c_up == 1); lua_ui_host_t bare = {0}; OK(ui_switch_to_lua(s, NULL, "x", 1, "x") == LUA_UI_BAD_SOURCE); OK(ui_switch_report(s).message[0]); OK(ui_switch_to_lua(s, &bare, "x", 1, "x") == LUA_UI_BAD_SOURCE); OK(ui_switch_to_lua(s, &h, NULL, 0, NULL) == LUA_UI_BAD_SOURCE); OK(ui_switch_report(s).message[0]);
    OK(!lua_ui_uses(ui_switch_lua(s), "muted")); OK(show(s, &h, "mount=function(ui) return ui.box{} end") == LUA_UI_OK); OK(!lua_ui_uses(ui_switch_lua(s), NULL)); half = c_face; half.update = NULL; ui_switch_to_c(s, &half); OK(c_up == 1 && !ui_switch_lua_active(s)); spin(s, 48); ui_switch_destroy(s); OK(c_up == 0); close_ui(); /* 不全的页面换成内置的 */
}
/* 一个脚本的回调还没完，宿主换上另一个，它又在自己的回调里被换掉：两个都要收干净 */
static ui_switch_t *nested; static int nested_step;
static void nested_log(void *c, const char *text)
{
    (void)c; const lua_ui_host_t h = {.font = font, .alloc = count_alloc, .log = nested_log, .touch = true};
    if (!strcmp(text, "甲") && nested_step == 0) { nested_step = 1; OK(show(nested, &h, "mount=function(ui) return ui.box{ bg='#0f0', w=50, h=50 } end, update=function() print('乙') end") == LUA_UI_OK); }
    else if (!strcmp(text, "乙") && nested_step == 1) { nested_step = 2; ui_switch_to_c(nested, NULL); }
}
static void t_switch_nested(void)
{
    before(); nested_step = 0; lua_ui_host_t h = host(); h.log = nested_log; ui_switch_t *s = nested = ui_switch_create(root, 320, 240, &c_face);
    OK(show(s, &h, "mount=function(ui) ui.after(60, function() print('甲') end) return ui.box{} end") == LUA_UI_OK); spin(s, 400); OK(nested_step == 2); OK(!ui_switch_lua_active(s) && c_up == 1); OK(show(s, &h, "mount=function(ui) return ui.box{} end") == LUA_UI_OK); spin(s, 48); OK(ui_switch_lua_active(s)); ui_switch_destroy(s); OK(c_up == 0); close_ui();
}

/* ---- 插件没管的状态由内置界面接管 ---- */
static int p_up; static xiaotai_ui_snapshot_t p_now;
static void p_tap(lv_event_t *e)
{
    xiaotai_ui_request_t r = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof r, .action = (xiaotai_ui_action_t)(intptr_t)lv_event_get_user_data(e), .generation = p_now.call.generation}; xiaotai_ui_post(&r);
}
static bool p_mount(lv_obj_t *r, int w, int h)
{
    static const xiaotai_ui_action_t a[] = {XIAOTAI_UI_ANSWER, XIAOTAI_UI_REJECT, XIAOTAI_UI_HANGUP}; (void)w; (void)h; ++p_up;
    for (int i = 0; i < 3; ++i) { lv_obj_t *b = lv_obj_create(r); lv_obj_set_pos(b, 20 + i * 100, 20); lv_obj_set_size(b, 80, 80); lv_obj_add_event_cb(b, p_tap, LV_EVENT_CLICKED, (void *)(intptr_t)a[i]); }
    return true;
}
static void p_update(const xiaotai_ui_snapshot_t *n, const xiaotai_ui_snapshot_t *p) { (void)p; p_now = *n; }
static void p_unmount(void) { --p_up; }
static const ui_face_t p_face = {"phone", p_mount, p_update, p_unmount};
static bool pressed(int x, xiaotai_ui_action_t want) { const unsigned p = kit_posts(); kit_tap(x, 60); return kit_posts() == p + 1 && kit_last_post().action == want && kit_last_post().generation == 21; }
#define GAME "return { api=1, id='g', name='g', mount=function(ui) local n = 0 ui.every(100, function() n = n + 1 print(n) end) return ui.box{ w=320, h=240, bg='#224466', anim={ bg_opa=0.5, ms=900, back=true, loop=true }, on_release=function() print('松手') end } end }"
static void t_cover_call(void) /* 完全不处理来电的脚本：来电时必须能接、能拒、能挂，挂断回到原处 */
{
    before(); const lua_ui_host_t h = host(); ui_switch_t *s = ui_switch_create(root, 320, 240, &p_face); OK(ui_switch_to_lua(s, &h, GAME, strlen(GAME), "g.lua") == LUA_UI_OK); spin(s, 340); OK(p_up == 0); const int n = atoi(last_log); OK(n >= 2);
    kit_state(KIT_INCOMING); spin(s, 48); OK(p_up == 1 && ui_switch_lua_active(s)); OK(pressed(60, XIAOTAI_UI_ANSWER)); OK(pressed(160, XIAOTAI_UI_REJECT)); const int at = atoi(last_log);
    kit_state(KIT_TALKING); spin(s, 600); OK(p_up == 1); OK(pressed(260, XIAOTAI_UI_HANGUP)); OK(atoi(last_log) == at); /* 接管期间插件停住 */
    kit_state(KIT_ENDED); spin(s, 600); OK(p_up == 1); /* 先让人看清挂断原因 */ spin(s, 1800); OK(p_up == 0 && ui_switch_lua_active(s)); spin(s, 200); OK(atoi(last_log) > at && atoi(last_log) <= at + 6); /* 接着原来的数，不是重新开始 */
    kit_state(KIT_IDLE); spin(s, 32); kit_touch(60, 60, true); spin(s, 64); kit_state(KIT_INCOMING); spin(s, 96); OK(!strcmp(last_log, "松手")); const unsigned p = kit_posts(); kit_touch(60, 60, false); spin(s, 64); OK(p_up == 1 && kit_posts() == p); /* 手指本来就按着，不能误接 */ OK(pressed(60, XIAOTAI_UI_ANSWER));
    lv_mem_monitor_t m; uint32_t used = 0; for (int i = 0; i < 20; ++i) { kit_state(KIT_IDLE); spin(s, 2100); OK(p_up == 0); kit_state(KIT_INCOMING); spin(s, 48); OK(p_up == 1); lv_mem_monitor(&m); if (i == 4) used = (uint32_t)(m.total_size - m.free_size); } OK((uint32_t)(m.total_size - m.free_size) <= used + 256);
    ui_switch_rescue(s); spin(s, 32); OK(p_up == 1 && !ui_switch_lua_active(s)); /* 接管时按救援：插件彻底退出 */ OK(ui_switch_to_lua(s, &h, GAME, strlen(GAME), "g.lua") == LUA_UI_OK); spin(s, 32); OK(p_up == 1); /* 来电中装上新插件，也先让来电页在前面 */
    ui_switch_destroy(s); OK(p_up == 0); close_ui();
}
/* 3.0 的界面引擎有触点才喂一次输入，没有触点就一直没有「松开」：换页以后的第一下也要算数 */
static void touch_once(lv_indev_t *in, int x, int y) { kit_touch(x, y, true); lv_indev_read(in); kit_run(64); kit_touch(x, y, false); lv_indev_read(in); }
static void t_first_touch(void)
{
    before(); const lua_ui_host_t h = host(); lv_indev_t *in = lv_indev_get_next(NULL); lv_indev_set_mode(in, LV_INDEV_MODE_EVENT); ui_switch_t *s = ui_switch_create(root, 320, 240, &p_face); unsigned p = kit_posts();
    spin(s, 48); touch_once(in, 60, 60); OK(kit_posts() == ++p); OK(ui_switch_to_lua(s, &h, GAME, strlen(GAME), "g.lua") == LUA_UI_OK); spin(s, 48); touch_once(in, 60, 60); OK(!strcmp(last_log, "松手")); OK(kit_posts() == p);
    kit_state(KIT_INCOMING); spin(s, 48); OK(p_up == 1); touch_once(in, 60, 60); OK(kit_posts() == ++p && kit_last_post().action == XIAOTAI_UI_ANSWER); /* 来电一盖上来就按接听 */
    kit_state(KIT_IDLE); spin(s, 2100); OK(p_up == 0); last_log[0] = 0; touch_once(in, 60, 60); OK(!strcmp(last_log, "松手"));
    kit_touch(60, 60, true); lv_indev_read(in); spin(s, 48); kit_state(KIT_INCOMING); spin(s, 48); OK(p_up == 1); kit_touch(60, 60, false); lv_indev_read(in); spin(s, 48); OK(kit_posts() == p); touch_once(in, 60, 60); OK(kit_posts() == ++p); /* 本来就按着的那一下仍然不算 */
    ui_switch_rescue(s); kit_state(KIT_IDLE); spin(s, 48); OK(p_up == 1 && !ui_switch_lua_active(s)); touch_once(in, 60, 60); OK(kit_posts() == ++p); /* 救援之后 */
    ui_switch_destroy(s); lv_indev_set_mode(in, LV_INDEV_MODE_TIMER); lv_timer_set_period(lv_indev_get_read_timer(in), 16); close_ui();
}
static void t_cover_setup(void)
{
    static const char *const own = "return { api=1, id='o', name='o', uses={ states={'setup_name','binding.code'}, actions={'answer','reject','hangup'} }, mount=function(ui) return ui.box{} end }";
    before(); const lua_ui_host_t h = host(); ui_switch_t *s = ui_switch_create(root, 320, 240, &p_face); OK(ui_switch_to_lua(s, &h, GAME, strlen(GAME), "g.lua") == LUA_UI_OK);
    kit_state(KIT_SETUP); spin(s, 32); OK(p_up == 1); kit_state(KIT_IDLE); spin(s, 32); OK(p_up == 0); kit_state(KIT_BINDING); spin(s, 32); OK(p_up == 1); kit_state(KIT_IDLE); spin(s, 32); OK(p_up == 0);
    OK(ui_switch_to_lua(s, &h, own, strlen(own), "o.lua") == LUA_UI_OK); for (int k = 0; k < KIT_STATES; ++k) { kit_state((kit_state_t)k); spin(s, 32); OK(p_up == 0); } /* 声明了自己会画的，一律不接管 */
    ui_switch_destroy(s); close_ui();
}

/* ---- 按着的时候页面没了，也要松手 ---- */
#define HOLD "return { api=1, id='h', name='h', uses={ states={'room.state'}, actions={'room_talk','room_listen','ai_start','ai_submit','ai_stop','answer','reject','hangup'} }, mount=function(ui) local p, b " \
    "local function talk() return ui.box{ w=320, h=240, ui.box{ x=20, y=20, w=100, h=100, on_press='room_talk', on_release='room_listen' } } end " \
    "local function first() local r = talk() %s return r end p = ui.pages{ start='a', a=first, b=function() return ui.box{} end } return p end, " \
    "key=function(ui, k, e) if k == 'ptt' and e == 'press' then ui.post('room_talk') elseif k == 'ptt' and e == 'release' then ui.post('room_listen') end end }"
static bool closed_mic(unsigned from, uint64_t g) { const xiaotai_ui_request_t r = kit_last_post(); const bool ok = kit_posts() == from + 2 && r.action == XIAOTAI_UI_ROOM_LISTEN && r.generation == g; if (!ok) printf("  发了 %u 个动作，最后是 %d，代次 %d\n", kit_posts() - from, (int)r.action, (int)r.generation); return ok; }
static void t_release_owed(void) /* 换页（带转场、不带转场、先删后换）、删节点、出错、卸载：最后一个动作都必须是停止说话，用按下时的代次 */
{
    static const struct { const char *body; bool broken; } c[] = {{"ui.after(100, function() p:go('b', 'left', 300) end)", false}, {"ui.after(100, function() p:go('b', 'none') end)", false}, {"ui.after(100, function() p:go('b', 'fade', 0) end)", false},
        {"b = ui.box{ x=20, y=20, w=100, h=100, bg='#fff', on_press='room_talk', on_release='room_listen' } r = ui.box{ w=320, h=240, b } ui.after(100, function() b:remove() end)", false},
        {"b = ui.box{ x=20, y=20, w=100, h=100, bg='#fff', on_press='room_talk', on_release='room_listen' } r = ui.box{ w=320, h=240, b } ui.after(100, function() r:clear() end)", false},
        {"ui.after(100, function() error('坏了') end)", true}, {"ui.after(100, function() while true do end end)", true}, {"ui.after(100, function() local t = {} while true do t[#t + 1] = {} end end)", true},
        {"r = ui.box{ w=320, h=240, on_press='room_talk', on_release=function() error('松手时坏了') end } ui.after(100, function() p:go('b') end)", true},
        {"r = ui.box{ w=320, h=240, on_press='room_talk' } ui.after(100, function() p:go('b') end)", false}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        char s[4096]; snprintf(s, sizeof s, HOLD, c[i].body); before(); kit_state(KIT_ROOM); lua_ui_err_t e = open_text(s); if (!e) e = lua_ui_mount(ui, root, 320, 240); OK(e == LUA_UI_OK); feed(); kit_run(32);
        const unsigned p = kit_posts(); kit_touch(60, 60, true); kit_run(48); OK(kit_posts() == p + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK); kit_snap()->room.generation = 32; kit_bump(); feed(); /* 中途房间换了代次 */
        kit_run(600); OK(closed_mic(p, 31)); OK((fault() != LUA_UI_OK) == c[i].broken); kit_touch(60, 60, false); kit_run(64); OK(closed_mic(p, 31)); /* 真松手时不再发一遍 */ close_ui(); OK(closed_mic(p, 31));
    }
}
static void t_release_unload(void)
{
    char s[4096]; snprintf(s, sizeof s, HOLD, ""); const lua_ui_host_t h = host();
    for (int i = 0; i < 6; ++i) { /* 0 卸载 1 救援 2 切到 C 3 来电接管 4 实体键按着时卸载 5 实体键按着时救援 */
        const bool key = i >= 4; char own[4096]; strcpy(own, s); if (i == 3) { char *q = strstr(own, "'answer',"); memset(q, ' ', 9); }
        before(); kit_state(KIT_ROOM); ui_switch_t *w = ui_switch_create(root, 320, 240, &p_face); OK(ui_switch_to_lua(w, &h, own, strlen(own), "h.lua") == LUA_UI_OK); spin(w, 32);
        const unsigned p = kit_posts(); if (key) ui_switch_key(w, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS); else kit_touch(60, 60, true);
        spin(w, 64); OK(kit_posts() == p + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
        if (i == 1 || i == 5) { ui_switch_rescue(w); spin(w, 32); } else if (i == 2) ui_switch_to_c(w, NULL); else if (i == 3) { kit_snap()->call.state = XIAOTAI_UI_CALL_RINGING; kit_snap()->call.generation = 21; kit_bump(); spin(w, 32); OK(p_up == 1); } else ui_switch_destroy(w);
        OK(closed_mic(p, 31)); if (key) { if (i == 5) ui_switch_key(w, LUA_UI_KEY_PTT, LUA_UI_KEY_RELEASE); } else kit_touch(60, 60, false);
        kit_run(64); OK(closed_mic(p, 31)); if (i != 0 && i != 4) ui_switch_destroy(w); close_ui();
    }
}
static void t_release_ai(void) /* 按住说话：会话代次在按下之后才有，停的必须是这一次会话 */
{
    static const struct { const char *up; xiaotai_ui_action_t want; } c[] = {{"on_release='ai_submit'", XIAOTAI_UI_AI_SUBMIT}, {"on_release=function() error('x') end", XIAOTAI_UI_AI_STOP}, {"on_long=function() end", XIAOTAI_UI_AI_STOP}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        char s[1024]; snprintf(s, sizeof s, "return { api=1, id='h', name='h', uses={ actions={'ai_start','ai_submit','ai_stop'} }, mount=function(ui) return ui.box{ w=320, h=240, on_press='ai_start', %s } end }", c[i].up);
        before(); kit_state(KIT_IDLE); lua_ui_err_t e = open_text(s); if (!e) e = lua_ui_mount(ui, root, 320, 240); OK(e == LUA_UI_OK); feed(); kit_run(32); const unsigned p = kit_posts(); kit_touch(60, 60, true); kit_run(48); OK(kit_posts() == p + 1 && kit_last_post().action == XIAOTAI_UI_AI_START);
        kit_state(KIT_LISTENING); feed(); kit_run(48); lua_ui_close(ui); ui = NULL; const xiaotai_ui_request_t r = kit_last_post(); OK(kit_posts() == p + 2 && r.action == c[i].want && r.generation == 11); kit_touch(60, 60, false); kit_run(64); close_ui();
    }
    before(); kit_state(KIT_ROOM); char s[4096]; snprintf(s, sizeof s, HOLD, ""); OK(open_text(s) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); kit_run(32); const unsigned p = kit_posts(); kit_tap(60, 60); OK(closed_mic(p, 31)); lua_ui_close(ui); ui = NULL; OK(closed_mic(p, 31)); /* 正常松过手的，卸载时不再补 */ close_ui();
}
static void t_release_busy(void) /* 动作队列正忙，或者会话号还没出来：关话筒不能丢 */
{
    char s[4096]; snprintf(s, sizeof s, HOLD, ""); static const char ai[] = "return { api=1, id='h', name='h', uses={ actions={'ai_start','ai_submit','ai_stop'} }, mount=function(ui) ui.after(200, function() error('x') end) return ui.box{ w=320, h=240, on_press='ai_start', on_release='ai_submit' } end }";
    for (int i = 0; i < 3; ++i) { /* 0 松手时忙 1 卸载时忙，界面已经没了也要补上 2 忙的时候又按下，旧的停止不能再发 */
        before(); kit_state(KIT_ROOM); OK(open_text(s) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); kit_run(32); const unsigned p = kit_posts(); kit_touch(60, 60, true); kit_run(48); OK(kit_posts() == p + 1);
        kit_refuse(i == 2 ? 1 : 3); if (i == 1) { lua_ui_close(ui); ui = NULL; } kit_touch(60, 60, false); kit_run(32); OK(kit_posts() == p + 1);
        if (i == 2) { kit_touch(60, 60, true); kit_run(500); OK(kit_posts() == p + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK); kit_touch(60, 60, false); kit_run(300); OK(kit_posts() == p + 3 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN); } else { kit_run(400); OK(closed_mic(p, 31)); }
        kit_run(1500); OK(kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN && kit_posts() == p + (i == 2 ? 3 : 2)); close_ui(); kit_refuse(0);
    }
    before(); kit_state(KIT_IDLE); OK(open_text(ai) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); kit_run(32); const unsigned p = kit_posts(); kit_touch(60, 60, true); kit_run(400); OK(fault() == LUA_UI_SCRIPT && kit_posts() == p + 1); /* 会话号还没有，停不了 */
    kit_state(KIT_LISTENING); kit_run(200); OK(kit_posts() == p + 2 && kit_last_post().action == XIAOTAI_UI_AI_STOP && kit_last_post().generation == 11); kit_touch(60, 60, false); kit_run(1500); OK(kit_posts() == p + 2); close_ui();
    before(); kit_state(KIT_IDLE); kit_snap()->ai.generation = 10; kit_bump(); char quick[sizeof ai]; strcpy(quick, ai); memcpy(strstr(quick, "ui.after(200,"), "ui.after(9e4,", 13); OK(open_text(quick) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); kit_run(32); /* 点一下就松开，那时还是上一次会话的旧号 */
    const unsigned a = kit_posts(); kit_tap(60, 60); OK(kit_posts() == a + 1 && kit_last_post().action == XIAOTAI_UI_AI_START); kit_state(KIT_LISTENING); feed(); kit_run(200); OK(kit_posts() == a + 2 && kit_last_post().action == XIAOTAI_UI_AI_STOP && kit_last_post().generation == 11); OK(fault() == LUA_UI_OK); close_ui();
    before(); kit_state(KIT_ROOM); kit_refuse(9999); OK(open_text(s) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); feed(); kit_refuse(0); kit_run(32); kit_touch(60, 60, true); kit_run(48); kit_refuse(9999); kit_touch(60, 60, false); kit_run(3000); kit_refuse(0); const unsigned q = kit_posts(); kit_run(2000); OK(kit_posts() == q); /* 一直忙：试一阵就停，不会没完没了 */ close_ui();
}
static void t_rotate_sign(void) /* -16 度读回来还是 -16；从 -16 转到 16 经过 0，不绕远路 */
{
    static const char *const k[] = {"ui.box{ w=40, h=40, bg='#fff', %s }", "ui.sprite{ px=2, pal={ ['#']='#f00' }, '##', '##', %s }", "ui.rig{ w=40, h=40, %s, ui.icon{ 'heart' } }", "ui.arc{ w=40, h=40, %s }"};
    for (unsigned i = 0; i < 4; ++i) {
        char n[200], s[900]; snprintf(n, sizeof n, k[i], "rotate=-16"); snprintf(s, sizeof s, "mount=function(ui) local n = %s ui.after(50, function() print(n:at('rotate')) n:to{ rotate=16, ms=1000, ease='linear' } end) ui.after(560, function() local r = n:at('rotate') print(r > -6 and r < 6, r) end) return ui.box{ w='fill', h='fill', n } end", n);
        before(); OK(run_text(s) == LUA_UI_OK); kit_run(150); OK(!strncmp(last_log, "-16", 3)); kit_run(500); OK(!strncmp(last_log, "true", 4)); if (strncmp(last_log, "true", 4)) printf("  第 %u 种：%s\n", i, last_log); close_ui();
    }
}

/* ---- 极端值：只能报错带行号，或者正常显示 ---- */
static const char *crash_text = ""; static void on_crash(int sig) { char b[64]; const int n = snprintf(b, sizeof b, "\n  信号 %d，脚本是：", sig); (void)!write(1, b, (size_t)n); (void)!write(1, crash_text, strlen(crash_text)); (void)!write(1, "\n", 1); _exit(99); }
/* 单独的进程里跑，崩了或卡死都算没通过，不连累别的用例。want 是该有的结局，ANY 是正常或者报错带行号；报错时话里要有 say */
enum { ANY = -1 };
static bool trial(const char *body, int want, const char *say)
{
    fflush(stdout); const pid_t id = fork();
    if (!id) {
        crash_text = body; signal(SIGSEGV, on_crash); signal(SIGABRT, on_crash); signal(SIGALRM, on_crash); signal(SIGBUS, on_crash); alarm(6); before(); lua_ui_err_t e = run_text(body); if (!e) { feed(); kit_run(400); kit_touch(100, 100, true); kit_run(200); kit_touch(100, 100, false); kit_run(200); e = fault(); }
        const bool ok = want == ANY ? e == LUA_UI_OK || strstr(why, "t.lua:1") : (int)e == want && (!e || strstr(why, say)); if (!ok || getenv("SAY")) printf("  %s：%s\n", lua_ui_err_name(e), why);
        const int was = bad; close_ui(); fflush(stdout); _exit(ok && bad == was ? 0 : 1);
    }
    int st = 1; waitpid(id, &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st)) printf("  没撑住（%s %d）：%.300s\n", WIFEXITED(st) ? "退出码" : "信号", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st), body); return st == 0;
}
static bool survives(const char *body, bool must_load) { return trial(body, must_load ? LUA_UI_OK : ANY, ""); }
static void t_radius_huge(void) /* LVGL 的圆角表在实际半径 922 起会越界，900 以内没有坏值 */
{
    static const struct { const char *s; bool load; } c[] = {{"ui.box{ x=-900, y=20, w=1844, h=1844, radius=922, bg='#22aa66' }", true}, {"ui.box{ x=-900, y=20, w=1844, h=1844, radius='full', bg='#22aa66' }", true}, {"ui.box{ x=-900, y=20, w=1844, h=1844, radius=922, border={ width=4, color='#f00' } }", true},
        {"ui.box{ x=-900, y=20, w=1844, h=1844, radius='full', clip=true, ui.box{ w='fill', h='fill', bg='#22aa66' } }", true}, {"ui.box{ x=-900, y=20, w=1844, h=1844, radius='full', shadow={ size=20, color='#000' }, bg='#22aa66' }", true}, {"ui.box{ x=-900, y=20, w=1844, h=1844, radius='full', shadow={ size=90, spread=20, x=5, y=9, opa=1 } }", true},
        {"ui.box{ x=-900, y=20, w=1844, h=1844, bg='#22aa66', anim={ radius=1000, ms=200 } }", true}, {"ui.box{ x=-900, y=20, w=20, h=20, radius='full', bg='#22aa66', anim={ { w=1844, ms=100 }, { h=1844, ms=100 } } }", true}, {"ui.box{ x=-900, y=20, w=1844, h=1844, bg='#22aa66', on_tap='hangup', pressed={ radius=922 } }", true},
        {"ui.box{ w=200, h=200, x=20, y=20, radius='full', bg='#22aa66', anim={ scale=9.22, ms=200 } }", true}, {"ui.box{ x=-900, y=20, w=1700, h=1700, ui.box{ w='110%', h='110%', radius='full', bg='#22aa66' } }", true}, {"ui.box{ x=-900, y=20, w=1700, h=1700, pad=72, radius='full', bg='#22aa66', ui.box{ w=1700, h=1700 } }", true},
        {"ui.arc{ x=-900, y=20, w=1844, h=1844, thick=8, color='#f00', track='#0f0' }", true}, {"ui.arc{ x=-900, y=20, w=100, h=100, thick=8, color='#f00', track='#0f0', anim={ { w=1844, ms=100 }, { h=1844, ms=100 } } }", true}, {"ui.arc{ x=-900, y=20, w=100, h=100, min_w=1844, min_h=1844, thick=200, round=true, color='#f00', track='#0f0' }", false},
        {"ui.box{ x=-900, y=20, w=1700, h=1700, ui.arc{ w='110%', h='110%', color='#f00', track='#0f0' } }", true}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { char s[600]; snprintf(s, sizeof s, "mount=function(ui) return ui.box{ w='fill', h='fill', bg='#ffffff', %s } end", c[i].s); OK(survives(s, c[i].load)); }
}
static uint32_t seed = 20261224; static uint32_t pick(uint32_t k) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % k; }
static void t_extremes(void) /* 固定种子随机组合；每一组单独限时，崩了会打印那段脚本 */
{
    static const char *const nums[] = {"0", "-1", "1", "-32768", "32767", "32768", "65535", "65537", "99999", "-99999", "1e9", "-1e9", "2^31", "2^53", "0/0", "1/0", "-1/0", "0.001", "922", "1844", "4000", "-8000", "'50%'", "'1000%'", "'-1000%'", "'99999999999%'", "'fill'", "'fit'", "'full'", "true", "{}", "''"};
    /* 每个属性自己的下限、上限和常用值：多数组合要真的画出来，不能全靠报错过关 */
    static const struct { const char *name, *v[4]; } plain[] = {{"x", {"-8000", "8000", "'-200%'", "10"}}, {"y", {"-8000", "8000", "'200%'", "10"}}, {"w", {"0", "4000", "'200%'", "'fit'"}}, {"h", {"0", "4000", "'200%'", "'fill'"}}, {"min_w", {"0", "4000", "'200%'", "50"}}, {"max_w", {"0", "4000", "'0%'", "50"}}, {"min_h", {"0", "4000", "'200%'", "50"}}, {"max_h", {"0", "4000", "'0%'", "50"}},
        {"gap", {"-200", "1000", "0", "8"}}, {"grow", {"0", "100", "1", "2"}}, {"pad", {"0", "1000", "8", "40"}}, {"margin", {"-1000", "1000", "-8", "8"}}, {"overflow", {"0", "400", "true", "9"}}, {"bg_opa", {"0", "1", "0.5", "0.001"}}, {"opa", {"0", "1", "0.5", "0.001"}}, {"radius", {"0", "8000", "'full'", "922"}}, {"border", {"0", "200", "1", "40"}}, {"dx", {"-8000", "8000", "0", "9"}}, {"dy", {"-8000", "8000", "0", "9"}},
        {"rotate", {"-36000", "36000", "0.1", "45"}}, {"scale", {"0", "16", "0.001", "1.5"}}, {"scale_x", {"0", "16", "0.001", "1.5"}}, {"scale_y", {"0", "16", "0.001", "1.5"}}, {"line_gap", {"-100", "400", "0", "4"}}, {"letter_gap", {"-50", "200", "-1", "2"}}, {"lines", {"1", "20", "2", "3"}}, {"page_ms", {"500", "30000", "800", "900"}}, {"size", {"8", "200", "24", "40"}}, {"thick", {"0", "200", "0.1", "3"}},
        {"from", {"-720", "720", "0", "90"}}, {"to", {"-720", "720", "0", "90"}}, {"value", {"0", "1", "0.5", "0.001"}}, {"px", {"1", "32", "2", "3"}}, {"frame", {"-10000", "10000", "0", "1"}}, {"fps", {"0.1", "30", "1", "5"}}, {"tint_opa", {"0", "1", "0.5", "0.001"}}},
      ranged[] = {{"shadow={ size=%s, spread=%s }", {"0", "100", "1", "20"}}, {"shadow={ size=100, x=%s, y=%s }", {"-200", "200", "0", "3"}}, {"border={ width=%s, color='#f00', opa=0.5 }", {"0", "200", "1", "9"}}, {"pad={ %s, %s, 1, 1 }", {"0", "1000", "1", "9"}}, {"pivot={ %s, %s }", {"-10", "10", "0", "0.5"}}, {"view={ %s, %s }", {"1", "4000", "24", "40"}}, {"dash={ %s, %s }", {"0", "1000", "1", "6"}}, {"points={ 0, 0, %s, %s }", {"-8000", "8000", "0", "50"}},
        {"bg={ '#fff', '#000', stops={ %s, %s } }", {"0", "1", "0.5", "0.001"}}, {"pressed={ radius=%s, border=%s }", {"0", "200", "1", "40"}}};
    static const char *const tables[] = {"shadow={ size=%s, color='#000' }", "shadow={ size=20, spread=%s }", "shadow={ size=20, x=%s, y=%s }", "border={ width=%s, color='#f00' }", "pad={ %s, %s, 1, 1 }", "pivot={ %s, %s }", "view={ %s, %s }", "dash={ %s, %s }", "points={ 0, 0, %s, %s }", "bg={ '#fff', '#000', stops={ %s, %s } }", "font={ size=%s }", "pressed={ radius=%s, scale=%s }"},
        *const anims[] = {"x", "y", "w", "h", "dx", "dy", "opa", "bg_opa", "rotate", "scale", "scale_x", "scale_y", "radius", "border_width", "value", "arc_from", "arc_to", "letter_gap", "frame"},
        *const kinds[] = {"ui.box{ w=80, h=60, bg='#22aa66', radius=8, %s ui.text{ 'abc' } }", "ui.text{ 'hello world 123', color='#000', %s }", "ui.icon{ 'heart', color='#f00', %s }", "ui.arc{ w=80, h=80, color='#f00', track='#0f0', %s }", "ui.line{ points={ 0, 0, 50, 50 }, color='#00f', %s }",
            "ui.sprite{ px=2, pal={ ['#']='#f00' }, frames={ { '##', '##' }, { '#.', '.#' } }, %s }", "ui.shape{ w=40, h=40, d='M0 0H40V40Z', fill='#f00', %s }", "ui.rig{ w=80, h=80, %s ui.icon{ 'heart', color='#f00' } }", "ui.box{ flex='row', w='fill', h='fit', bg='#eee', %s ui.box{ grow=1, h=20, bg='#f00' }, ui.box{ w=20, h=20 } }"};
    const int total = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 800; if (getenv("SEED")) seed = (uint32_t)atoi(getenv("SEED")) * 2654435761U + 1;
    enum { BATCH = 40 }; int shown = 0, refused = 0;
    for (int b = 0; b < total; b += BATCH) { /* 一个子进程跑一批，省掉反复起进程 */
        int fd[2]; if (pipe(fd)) { OK(false); return; } fflush(stdout); const pid_t id = fork();
        if (!id) {
            signal(SIGSEGV, on_crash); signal(SIGABRT, on_crash); signal(SIGALRM, on_crash); signal(SIGBUS, on_crash); int n[2] = {0}, wrong = 0; seed += (uint32_t)b * 7919U;
            for (int i = 0; i < BATCH; ++i) {
                char props[700] = "", one[200], node[1200], s[2600];
                for (uint32_t k = pick(3) + 1; k; --k) {
                    const uint32_t how = pick(10); const char *v = nums[pick(sizeof nums / sizeof *nums)], *u = nums[pick(sizeof nums / sizeof *nums)]; const bool sane = pick(5) > 0;
                    if (how < 6) { const uint32_t j = pick(sizeof plain / sizeof *plain); snprintf(one, sizeof one, "%s=%s, ", plain[j].name, sane ? plain[j].v[pick(4)] : v); }
                    else if (how < 8) { const uint32_t j = pick(sizeof ranged / sizeof *ranged); if (sane) snprintf(one, sizeof one - 3, ranged[j].name, ranged[j].v[pick(4)], ranged[j].v[pick(4)]); else snprintf(one, sizeof one - 3, tables[pick(sizeof tables / sizeof *tables)], v, u); strcat(one, ", "); }
                    else { const char *key = anims[pick(sizeof anims / sizeof *anims)]; uint32_t j = 0; while (j < sizeof plain / sizeof *plain - 1 && strcmp(plain[j].name, key)) ++j; snprintf(one, sizeof one, "anim={ %s=%s, ms=%s }, ", key, sane ? plain[j].v[pick(4)] : v, pick(3) ? "100" : u); }
                    strcat(props, one);
                }
                snprintf(node, sizeof node, kinds[pick(sizeof kinds / sizeof *kinds)], props); snprintf(s, sizeof s, "mount=function(ui) return ui.box{ w='fill', h='fill', bg='#fff', %s } end", node);
                crash_text = s; alarm(6); const int was = bad; before(); lua_ui_err_t e = run_text(s); if (!e) { feed(); kit_run(160); kit_tap(40, 30); e = fault(); }
                if (e && !strstr(why, "t.lua:1")) { ++wrong; printf("  没带行号：%s %s\n    %s\n", lua_ui_err_name(e), why, s); } ++n[e != LUA_UI_OK]; close_ui(); if (bad != was) { ++wrong; printf("  清不干净：%s\n", s); }
            }
            (void)!write(fd[1], n, sizeof n); fflush(stdout); _exit(wrong ? 1 : 0);
        }
        close(fd[1]); int n[2] = {0}, st = 1; if (read(fd[0], n, sizeof n) != (ssize_t)sizeof n) n[0] = n[1] = 0; close(fd[0]); waitpid(id, &st, 0); OK(st == 0); shown += n[0]; refused += n[1];
    }
    printf("  极端值 %d 组：%d 组正常显示，%d 组报错带行号\n", total, shown, refused); OK(shown + refused >= total && shown >= total / 4);
}
static void t_out_of_range(void) /* 超一点就要拒绝，不能悄悄绕回成别的数 */
{
    static const char *const c[] = {"ui.box{ w=4001 }", "ui.box{ w=-1 }", "ui.box{ w='201%' }", "ui.box{ x=8001 }", "ui.box{ y=-8001 }", "ui.box{ pad=-1 }", "ui.box{ gap=1001 }", "ui.box{ grow=257 }", "ui.box{ radius=-1 }", "ui.box{ border=201 }", "ui.box{ shadow={ size=101 } }", "ui.box{ shadow={ size=9, spread=101 } }", "ui.box{ scale=17 }", "ui.box{ rotate=36001 }", "ui.box{ dx=65536 }", "ui.box{ pivot={ 330, 0 } }",
        "ui.text{ 'a', lines=65537 }", "ui.text{ 'a', page_ms=66036 }", "ui.text{ 'a', letter_gap=201 }", "ui.icon{ 'heart', size=65560 }", "ui.arc{ from=721 }", "ui.arc{ thick=201 }", "ui.sprite{ px=65537, pal={ ['#']='#f00' }, '#' }", "ui.shape{ view={ 65560, 24 }, d='M0 0H9V9Z' }", "ui.line{ points={ 0, 0, 8001, 0 } }", "ui.box{ anim={ w=4001 } }", "ui.box{ anim={ radius=1, from={ radius=8001 } } }"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { char s[400]; snprintf(s, sizeof s, "mount=function(ui) return ui.box{ %s } end", c[i]); before(); OK(run_text(s) == LUA_UI_SCRIPT); OK(says("t.lua:1")); OK(says("之间")); if (!strstr(why, "之间")) printf("  %s\n", c[i]); close_ui(); }
    static const char *const words[] = {"ui.box{ min_w='fit' }", "ui.box{ x='fill' }", "ui.box{ y='fit' }", "ui.arc{ min_w=10 }", "ui.box{ w=0/0 }", "ui.box{ w=1/0 }", "ui.box{ w={} }", "ui.box{ w='99999999999%' }"};
    for (unsigned i = 0; i < sizeof words / sizeof *words; ++i) { char s[400]; snprintf(s, sizeof s, "mount=function(ui) return ui.box{ %s } end", words[i]); before(); OK(run_text(s) == LUA_UI_SCRIPT); OK(says("t.lua:1")); close_ui(); }
    before(); OK(run_text("mount=function(ui) local b = ui.box{} for i = 1, 19 do b = ui.box{ b } end return b end") == LUA_UI_OK); close_ui(); before(); OK(run_text("mount=function(ui) local b = ui.box{} for i = 1, 20 do b = ui.box{ b } end return b end") == LUA_UI_SCRIPT); OK(says("最多 20 层")); close_ui();
    before(); OK(run_text("mount=function(ui) local p = ui.box{} local r, b = ui.box{ p }, p ui.every(50, function() local n = ui.box{} b:add(n) b = n end) return r end") == LUA_UI_OK); kit_run(1500); OK(fault() == LUA_UI_SCRIPT); OK(says("最多 20 层")); close_ui(); /* 分多次往下加也算 */
}
/* ---- 脚本给的表和数不可信：每一条都曾经让 C 这边出错 ---- */
/* 页面一直有东西在动，出错以后 LVGL 也还在画：画到放掉的图会被内存检查抓住 */
#define MOVING "ui.box{ x=0, y=0, w=60, h=60, bg='#eee', anim={ dx=90, ms=120, loop=true, back=true } }"
#define SHOW(name, node, later) "mount=function(ui) local " name " = " node " ui.after(50, function() " later " end) return ui.box{ w='fill', h='fill', bg='#fff', " MOVING ", " name " } end"
typedef struct { const char *body; int want; const char *say; } trial_t;
#define TRIALS(c) for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) OK(trial(c[i].body, c[i].want, c[i].say))
static void t_timeline_keeps(void) /* 时间线自己留住要动的节点，脚本改掉或扔掉那张表都不要紧 */
{
#define CHURN "ui.every(50, function() local g = {} for i = 1, 300 do g[i] = { i, i, i } end end) "
    static const trial_t c[] = {
        {"mount=function(ui) local a = ui.box{ w=9, h=9 } " CHURN "ui.after(50, function() local step = { at=0, a, dx=40, ms=200 } local spec = { loop=true, step } ui.timeline(spec) step[1] = nil spec[1] = nil a:remove() a = nil end) return ui.box{ w='fill', h='fill', a } end", LUA_UI_OK, ""},
        {"mount=function(ui) local a, b = ui.box{ w=9, h=9 }, ui.box{ w=9, h=9 } " CHURN "ui.after(50, function() local spec = { loop=true, { a, dx=40, ms=90 }, { b, at=50, dy=40, ms=90 } } ui.timeline(spec) spec[1][1], spec[2][1] = 1, {} a:remove() b:remove() a, b, spec = nil end) return ui.box{ w='fill', h='fill', a, b } end", LUA_UI_OK, ""},
        {"mount=function(ui) local p p = ui.pages{ start='a', a=function() local a = ui.box{ w=9, h=9 } ui.after(50, function() local spec = { loop=true, { a, dx=40, ms=90 } } ui.timeline(spec) spec[1] = nil a = nil end) return ui.box{ a } end, b=function() return ui.box{} end } " CHURN "ui.after(150, function() p:go('b', 'none') end) return p end", LUA_UI_OK, ""}};
    TRIALS(c);
    /* 停掉以后不再占着 */
    before(); OK(run_text("mount=function(ui) local n = ui.box{ w=9, h=9 } ui.every(50, function() local t = ui.timeline{ { n, dx=9, ms=30 } } t:stop() end) return ui.box{ n } end") == LUA_UI_OK); kit_run(1000); const uint32_t was = lua_ui_stats(ui).graphics; kit_run(3000); OK(lua_ui_stats(ui).graphics == was); OK(!fault()); close_ui();
}
static void t_not_a_table(void) /* 该是列表的地方给了别的东西 */
{
    static const trial_t c[] = {
        {"mount=function(ui) return ui.box{ w=40, h=40, bg={ '#fff', '#000', stops=123 } } end", LUA_UI_SCRIPT, "table expected"}, {"mount=function(ui) return ui.box{ w=40, h=40, bg={ '#fff', '#000', stops='ab' } } end", LUA_UI_SCRIPT, "table expected"},
        {"mount=function(ui) return ui.box{ w=40, h=40, bg={ '#fff', '#000', stops=true } } end", LUA_UI_SCRIPT, "table expected"}, {"mount=function(ui) return ui.box{ w=40, h=40, bg={ '#fff', '#000', stops=ui.bind('muted') } } end", LUA_UI_SCRIPT, "table expected"},
        {"mount=function(ui) return ui.sprite{ pal={ ['#']='#f00' }, frames='hello' } end", LUA_UI_SCRIPT, "table expected"}, {"mount=function(ui) return ui.sprite{ pal={ ['#']='#f00' }, frames=7 } end", LUA_UI_SCRIPT, "table expected"},
        {"mount=function(ui) return ui.sprite{ pal={ ['#']='#f00' }, frames=ui.bind('contacts', function() return {} end) } end", LUA_UI_SCRIPT, "t.lua:1"}, {"mount=function(ui) return ui.sprite{ pal={ ['#']='#f00' }, frames={ 'ab', 'cd' } } end", LUA_UI_SCRIPT, "table expected"},
        {"mount=function(ui) return ui.sprite{ pal='#', '#' } end", LUA_UI_SCRIPT, "table expected"}};
    TRIALS(c);
}
static void t_picture_swap(void) /* 换图失败时，屏上那张不能已经放掉 */
{
#define SH "ui.shape{ x=20, y=20, w=40, h=40, fill='#f00', d='M0 0H40V40Z' }"
#define SP "ui.sprite{ x=20, y=20, px=4, pal={ ['#']='#f00' }, '##', '##' }"
    static const trial_t c[] = {
        {SHOW("s", SH, "s:set{ w=700, h=400, d='M0 0H40V40Z' }"), LUA_UI_MEMORY, "256 KB"}, {SHOW("s", SH, "s:set{ d='BAD' }"), LUA_UI_SCRIPT, "不认识"}, {SHOW("s", SH, "s:set{ d='M0 0L9' }"), LUA_UI_SCRIPT, "少一个数字"},
        {SHOW("s", SH, "s:set{ d='M0 0' .. ('L9 9'):rep(500) .. 'L' }"), LUA_UI_SCRIPT, "少一个数字"}, {SHOW("s", SH, "s:set{ w=900, d='M0 0H9V9Z' }"), LUA_UI_SCRIPT, "图形大小"},
        {SHOW("s", SP, "s:set{ x=5, pal={ ['#']='#f00' }, 'XX', 'XX' }"), LUA_UI_SCRIPT, "pal 里没有"}, {SHOW("s", SP, "s:set{ pal={ ['#']='#f00' }, '##', {} }"), LUA_UI_SCRIPT, "每一行要是字符串"},
        {SHOW("s", SP, "s:set{ pal={ ['#']='#f00' }, frames={ { '##' }, { '#?' } } }"), LUA_UI_SCRIPT, "pal 里没有"}, {SHOW("s", SP, "local r, f = ('#'):rep(128), {} for i = 1, 128 do r = r f[i] = r end s:set{ pal={ ['#']='#f00' }, frames={ f, f, f, f, f, f } }"), LUA_UI_MEMORY, "256 KB"},
        {SHOW("s", "ui.icon{ 'heart', x=20, y=20 }", "s:set{ 'nothing' }"), LUA_UI_SCRIPT, "没有图标"},
        {SHOW("s", "ui.line{ points={ 0, 0, 50, 50 }, color='#00f' }", "s:set{ points={ 0, 0, 50, {} } }"), LUA_UI_SCRIPT, "points 要给数字"}};
    TRIALS(c);
    /* 好好换：一直换也不漏；大图换大图不要两份内存 */
    before(); OK(run_text("mount=function(ui) local n, s, p = 0, " SH ", " SP " ui.every(50, function() n = n + 1 s:set{ w=20 + n % 3, d=n % 2 == 0 and 'M0 0H9V9Z' or 'M9 9H0V0Z' } p:set{ pal={ a='#0f0' }, n % 2 == 0 and 'aa' or 'aaa' } end) return ui.box{ s, p } end") == LUA_UI_OK);
    kit_run(1000); const uint32_t was = lua_ui_stats(ui).graphics; kit_run(3000); const uint32_t now = lua_ui_stats(ui).graphics; OK(now < was + 200 && was < now + 200); OK(!fault()); close_ui();
    before(); OK(run_text("mount=function(ui) local s = ui.shape{ w=400, h=400, d='M0 0H400V400Z' } ui.after(50, function() s:set{ d='M0 0H400V200Z' } end) ui.after(90, function() s:set{ h=399, d='M0 0H400V200Z' } end) return ui.box{ s } end") == LUA_UI_OK); kit_run(300); OK(!fault()); close_ui();
}
static void t_steep_edges(void) /* 几乎水平的边：斜率除到无穷大 */
{
#define EDGE(d) "mount=function(ui) return ui.box{ w='fill', h='fill', bg='#fff', ui.shape{ x=0, y=0, w=40, h=40, view={ 1, 1 }, fill='#f00', d='" d "' } } end"
    static const char *const c[] = {EDGE("M0 0 L99999 1e-35 L0 40 Z"), EDGE("M0 1e-38L-99999 0L9 9Z"), EDGE("M99999 3.0000001L-99999 3L0 1Z"), EDGE("M0 0L99999 1e-30L99999 0L0 1e-30Z"), EDGE("M-99999 -99999L99999 99999L-99999 99999Z"), EDGE("M1 1l99999 1e-9l-99999 1e-9l99999 99999z"), EDGE("O0 0 99999 M0 0C99999 1e-20 -99999 1e-20 1 1Z")};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) OK(trial(c[i], LUA_UI_OK, ""));
    before(); OK(run_text(EDGE("M0 0H1V1e-30L0 0.5Z")) == LUA_UI_OK); feed(); kit_run(48); OK(kit_pixel(5, 8) == 0xf800); OK(kit_pixel(5, 30) == 0xffff); OK(kit_pixel(38, 30) == 0xffff); close_ui(); /* 去掉平边，别的照画 */
}
/* 画粗线也算在限额里，画到一半也停得下来 */
static uint32_t stop_now; static int asks, stop_after; static uint64_t clock_stop(void *c) { (void)c; if (asks++ == stop_after) stop_now = 1; return 1; }
static void t_stroke_budget(void)
{
#define WIDE_LINE(size) "ui.shape{ " size ", view={ 1, 1 }, thick=200, stroke='#f00', d='M0 0' .. ('L1 1L0 0'):rep(200) }"
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); before(); OK(run_text("mount=function(ui) local s = " SH " ui.after(50, function() s:set{ w=400, h=300, view={ 1, 1 }, thick=200, d='M0 0' .. ('L1 1L0 0'):rep(200) } end) return ui.box{ s } end") == LUA_UI_OK); kit_run(200); OK(fault() == LUA_UI_STEPS); close_ui();
    before(); OK(run_text("mount=function(ui) return ui.box{ " WIDE_LINE("w=400, h=300") " } end") == LUA_UI_STEPS); close_ui(); clock_gettime(CLOCK_MONOTONIC, &b); const long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000; if (ms >= 200) printf("  用了 %ld 毫秒\n", ms); OK(ms < 200);
    /* 主键救援：一条线就铺满全图时，也在画的半路上停 */
    for (int fill = 0; fill < 2; ++fill) {
        lua_ui_host_t h = host(); h.now_us = clock_stop; h.stop = &stop_now; stop_now = 0; asks = 0; stop_after = 1 << 30; char s[2048]; snprintf(s, sizeof s, HEAD "mount=function(ui) local s = ui.shape{ w=9, h=9, d='M0 0H9V9Z' } ui.after(50, function() s:set{ w=500, h=300, view={ 1, 1 }, %s } end) return ui.box{ s } end }", fill ? "d='M0 0H1V1Z'" : "thick=200, d='M0 0L1 1'");
        before(); OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK); OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); kit_run(16); asks = 0; kit_run(100); OK(!fault()); const int all = asks; close_ui(); if (all < 20) printf("  画一张只问了 %d 次\n", all); OK(all >= 20);
        before(); stop_now = 0; asks = 0; stop_after = 1 << 30; OK(lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK); OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK); kit_run(16); asks = 0; stop_after = all / 2; kit_run(100); OK(fault() == LUA_UI_ABORTED); OK(asks <= stop_after + 4); close_ui();
    }
    /* 平常的图不能变贵：满屏对角线、一页图标 */
    before(); OK(run_text("mount=function(ui) local s = ui.shape{ w=320, h=240, thick=3, d='M0 0L320 240M0 240L320 0' } ui.after(50, function() s:set{ d='M0 0L320 240M0 240L320 0M0 120H320M160 0V240' } end) return ui.box{ s } end") == LUA_UI_OK); kit_run(200); OK(!fault()); OK(lua_ui_stats(ui).steps_last < 6000); close_ui();
    before(); OK(run_text("mount=function(ui) local b = ui.box{ flex='row_wrap' } ui.after(50, function() for _, k in ipairs{ 'mic', 'video', 'volume', 'user', 'home', 'wifi', 'bell', 'chat', 'settings', 'sun' } do b:add(ui.icon{ k, size=36 }) end end) return b end") == LUA_UI_OK); kit_run(400); OK(!fault()); printf("  十个图标 %u 步\n", lua_ui_stats(ui).steps_last); OK(lua_ui_stats(ui).steps_last < 36000); close_ui();
}
static void t_sprite_rows(void) /* 第一项不是一行字：要说清楚，参数表还在原处 */
{
    static const trial_t c[] = {{"mount=function(ui) return ui.sprite{ { 'a' }, pal={ a='#f00' } } end", LUA_UI_SCRIPT, "每一行要是字符串"}, {"mount=function(ui) return ui.sprite{ {}, {}, pal={ a='#f00' }, fps=5 } end", LUA_UI_SCRIPT, "每一行要是字符串"},
        {"mount=function(ui) return ui.sprite{ pal={ a='#f00' }, frames=ui.box{} } end", LUA_UI_SCRIPT, "table expected"}, {"mount=function(ui) local s = ui.sprite{ px=4, pal={ a='#f00' }, 'a' } ui.after(50, function() for i = 1, 300 do s:set{ x=i } end s:set{ px=5 } s:set{ frame=0 } end) return ui.box{ s } end", LUA_UI_OK, ""}};
    TRIALS(c);
}
static void t_print_nothing(void) /* 不带参数的 print 不能把栈里的旧东西写进日志 */
{
    before(); OK(run_text("mount=function(ui) print(('A'):rep(150)) print() return ui.box{} end") == LUA_UI_OK); if (last_log[0]) printf("  日志里是「%s」\n", last_log); OK(!last_log[0]); close_ui();
    before(); OK(run_text("mount=function(ui) print(('字'):rep(100)) return ui.box{} end") == LUA_UI_OK); OK(whole(last_log)); OK(strlen(last_log) > 150); close_ui(); /* 太长就截，不留半个字 */
}
static void t_number_edges(void) /* 不是数、无穷大和整数两头：说参数不对，或者照数学算 */
{
    static const trial_t c[] = {
        {"mount=function(ui) math.random(-0x4000000000000000, 0x4000000000000000) return ui.box{} end", LUA_UI_SCRIPT, "范围不对"}, {"mount=function(ui) ui.random(-0x7fffffffffffffff, 0x7fffffffffffffff) return ui.box{} end", LUA_UI_SCRIPT, "范围不对"}, {"mount=function(ui) math.random(5, 4) return ui.box{} end", LUA_UI_SCRIPT, "范围不对"},
        {"mount=function(ui) for i = 1, 200 do local r = math.random(0x7ffffffffffffff0, 0x7fffffffffffffff) assert(r >= 0x7ffffffffffffff0) r = math.random(-3, 3) assert(r >= -3 and r <= 3) end return ui.box{} end", LUA_UI_OK, ""},
        {"mount=function(ui) ui.dp(0/0) return ui.box{} end", LUA_UI_SCRIPT, "ui.dp"}, {"mount=function(ui) ui.dp(1/0) return ui.box{} end", LUA_UI_SCRIPT, "ui.dp"}, {"mount=function(ui) ui.dp(-1e300) return ui.box{} end", LUA_UI_SCRIPT, "ui.dp"},
        {"mount=function(ui) assert(ui.dp(3) == 3 and ui.dp(-3) == -3 and ui.dp(0) == 0 and ui.dp(2.6) == 3 and ui.dp(-2.6) == -3, 'dp') return ui.box{} end", LUA_UI_OK, ""},
        {"mount=function(ui) return ui.box{ w=320, h=240, on_tap=function() ui.post('set_output', { volume=0/0 }) end } end", LUA_UI_SCRIPT, "volume"},
        {"mount=function(ui) local p p = ui.pages{ start='a', a=function() return ui.box{} end, b=function() return ui.box{} end } ui.after(50, function() p:go('b', 'left', 0/0) end) return p end", LUA_UI_SCRIPT, "毫秒"},
        {"mount=function(ui) local p p = ui.pages{ start='a', a=function() return ui.box{} end, b=function() return ui.box{} end } ui.after(50, function() p:go('b', 'left', 1/0) end) ui.after(100, function() p:go('a', 'left', -1/0) end) return p end", LUA_UI_OK, ""},
        {"mount=function(ui) local f, t = ipairs({}) assert(f(t, 0x7fffffffffffffff) == nil) return ui.box{} end", LUA_UI_OK, ""}, {"mount=function(ui) assert(select('#', table.unpack({}, 0x7fffffffffffffff, 0x7fffffffffffffff)) == 1) return ui.box{} end", LUA_UI_OK, ""},
        {"mount=function(ui) return ui.box{ w=9, h=9, anim={ rotate=36000, from={ rotate=-36000 }, ease={ 0, 4, 1, 4 }, ms=200, back=true } } end", LUA_UI_OK, ""}, {"mount=function(ui) return ui.box{ ui.text{ 'a', letter_gap=0, anim={ dx=8000, from={ dx=-8000 }, ease={ 1, -4, 0, 4 }, ms=200, loop=true } } } end", LUA_UI_OK, ""}};
    TRIALS(c);
}
/* 板上界面任务的栈只有几十 KB：脚本不能让 C 函数一层层套下去，源码里的括号也不能 */
static void t_nesting(void)
{
    static const trial_t c[] = {
        {"mount=function(ui) local function f() table.sort({ 1, 2 }, f) return false end f() return ui.box{} end", LUA_UI_SCRIPT, "函数里套函数最多 8 层"},
        {"mount=function(ui) local t = ui.text{ '' } local function f() t:set{ ui.bind({ 'muted' }, function() f() return '' end) } end ui.after(50, f) return ui.box{ t } end", LUA_UI_SCRIPT, "函数里套函数最多 8 层"},
        {"mount=function(ui) local b = ui.box{} local function f() b:add(ui.text{ ui.bind({ 'muted' }, function() table.sort({ 1, 2 }, function() f() return false end) return '' end) }) end ui.after(50, f) return b end", LUA_UI_SCRIPT, "函数里套函数最多 8 层"},
        /* 正好 8 层可以，用完要还：反复来也不会越攒越多 */
        {"mount=function(ui) local n, most = 0, 0 local function f() n = n + 1 if n > most then most = n end if n < 9 then table.sort({ 1, 2 }, f) end n = n - 1 return false end for i = 1, 40 do f() end assert(most == 9 and n == 0, 'depth') return ui.box{} end", LUA_UI_OK, ""},
        {"mount=function(ui) local t = ui.text{ '' } local n = 0 local function f() n = n + 1 if n < 9 then t:set{ ui.bind({ 'muted' }, function() f() return '' end) } end n = n - 1 end ui.after(50, function() for i = 1, 10 do f() end end) return ui.box{ t } end", LUA_UI_OK, ""}};
    TRIALS(c);
    static const struct { const char *open, *close; } deep[] = {{"(", ")"}, {"{", "}"}, {"f{ a=", " }"}, {"f(function() return ", " end)"}, {"- ", ""}, {"'' .. ", ""}};
    for (unsigned i = 0; i < sizeof deep / sizeof *deep; ++i) for (int n = 8; n <= 300; n += 292) { /* 8 层是平常写法，300 层要说清楚，不能是一句看不懂的话 */
        static char src[8192]; char *q = src + snprintf(src, sizeof src, "local f = function(t) return t end local x = function() return ");
        for (int k = 0; k < n; ++k) { memcpy(q, deep[i].open, strlen(deep[i].open)); q += strlen(deep[i].open); }
        *q++ = '1'; for (int k = 0; k < n; ++k) { memcpy(q, deep[i].close, strlen(deep[i].close)); q += strlen(deep[i].close); }
        strcpy(q, " end return { api=1, id='t', name='t', mount=function(ui) return ui.box{} end }"); before(); const lua_ui_err_t e = open_text(src);
        if (n == 8) OK(e == LUA_UI_OK); else { OK(e == LUA_UI_BAD_SOURCE); OK(says("套得太深")); }
        close_ui();
    }
}
static void t_format_strict(void) /* 只放行 C 里写明了意思的格式 */
{
    static const struct { const char *call, *say; } wrong[] = {{"'%..d', 1", "格式"}, {"'%1-2d', 1", "格式"}, {"'%#s', 'a'", "格式"}, {"'%9999f', 1", "格式"}, {"'%100d', 1", "格式"}, {"'%.100f', 1", "格式"}, {"'%1.2.3f', 1", "格式"}, {"'%#d', 1", "格式"}, {"'%0s', 'a'", "格式"}, {"'%+x', 1", "格式"}, {"'% s', 'a'", "格式"}, {"'%------d', 1", "格式"},
        {"'%'", "格式"}, {"'%5'", "格式"}, {"'%n', 1", "格式"}, {"'%5\\0d', 1", "格式"}, {"'%c', 1", "格式"}, {"'%s'", "缺"}, {"'%d %d', 1", "缺"}, {"('%s'):rep(50)", "缺"}, {"'%5s'", "缺"}, {"'%d', 1.5", "integer"}, {"'%d', 'x'", "number expected"}};
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i) { char s[300]; snprintf(s, sizeof s, "mount=function(ui) string.format(%s) return ui.box{} end", wrong[i].call); OK(trial(s, LUA_UI_SCRIPT, wrong[i].say)); }
    static const struct { const char *call, *want; } right[] = {{"'%02d:%02d', 7, 5", "07:05"}, {"'%5.1f|%-6s|%s', 3.14159, 'ab', true", "  3.1|ab    |true"}, {"'%+d % d %-4d|', 3, 4, 5", "+3  4 5   |"}, {"'%#x %X %08x', 255, 255, 255", "0xff FF 000000ff"}, {"'%x', -1", "ffffffffffffffff"}, {"'%.3s', 'abcdef'", "abc"}, {"'%g %.2g %%', 0.5, 1234", "0.5 1.2e+03 %"}, {"'%i', 3.0", "3"}, {"'%s %s', nil, 1.5", "nil 1.5"}, {"'%5.2d|%-08.3f|', 7, 1.5", "   07|1.500   |"}};
    for (unsigned i = 0; i < sizeof right / sizeof *right; ++i) { char s[300]; snprintf(s, sizeof s, "mount=function(ui) print(string.format(%s)) return ui.box{} end", right[i].call); before(); OK(run_text(s) == LUA_UI_OK); if (strcmp(last_log, right[i].want)) printf("  %s 得「%s」\n", right[i].call, last_log); OK(!strcmp(last_log, right[i].want)); close_ui(); }
    before(); OK(run_text("mount=function(ui) local n = string.format('%99.99f', -1.7976931348623157e308) assert(#n == 410, #n) return ui.box{} end") == LUA_UI_OK); close_ui(); /* 最长的一个数，一位不少 */
    before(); OK(run_text("mount=function(ui) return ui.box{} end, update=function() for i = 1, 2000 do string.format('%.99f%.99f%.99f', 1e300, 1e300, 1e300) end end") == LUA_UI_OK); feed(); OK(fault() == LUA_UI_STEPS); close_ui(); /* 排版也算工作量 */
}
/* 字窄得不像话的字体：收窄行宽的那一步不能是 0 */
static bool thin_glyph(const lv_font_t *f, lv_font_glyph_dsc_t *g, uint32_t c, uint32_t n) { (void)f; (void)c; (void)n; memset(g, 0, sizeof *g); g->adv_w = 1; return true; }
static const void *thin_bitmap(lv_font_glyph_dsc_t *g, lv_draw_buf_t *b) { (void)g; (void)b; return NULL; }
static const lv_font_t *thin_font(void *c, lua_ui_font_t k, int px) { (void)c; (void)k; (void)px; static const lv_font_t f = {.get_glyph_dsc = thin_glyph, .get_glyph_bitmap = thin_bitmap, .line_height = 10}; return &f; }
static void t_thin_font(void)
{
    fflush(stdout); const pid_t id = fork();
    if (!id) { alarm(5); before(); lua_ui_host_t h = host(); h.font = thin_font; const char *s = HEAD "mount=function(ui) return ui.box{ w=60, h=100, ui.text{ ('字'):rep(152), w=50 } } end }"; const bool ok = lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why) == LUA_UI_OK && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK; kit_run(100); close_ui(); fflush(stdout); _exit(ok ? 0 : 1); }
    int st = 1; waitpid(id, &st, 0); OK(WIFEXITED(st) && !WEXITSTATUS(st));
}
/* 回调跑到一半，它所在的页没了：之后再建的定时器不能认到放掉的那一页头上 */
static void t_owner_gone(void)
{
#define GARBAGE "for k = 1, 60 do local g = {} for i = 1, 60 do g[i] = { i } end end "
#define AWAY(first, then) "mount=function(ui) local n, top, p = 0, ui.box{} p = ui.pages{ start='a', a=function() " first " return ui.box{ w='fill', h='fill', on_tap=function() " then " end } end, b=function() return ui.box{ w='fill', h='fill' } end } return ui.box{ w='fill', h='fill', p, top } end"
#define LEAVE "top:add(ui.text{ ui.bind('muted', function() p:go('b', 'none') return 'x' end) }) "
#define AFTERWARDS GARBAGE "ui.every(50, function() n = n + 1 end) ui.watch('muted', function() end) ui.after(50, function() end) "
    static const trial_t c[] = {{AWAY("ui.after(50, function() " LEAVE AFTERWARDS "end)", ""), LUA_UI_OK, ""}, {AWAY("", LEAVE AFTERWARDS), LUA_UI_OK, ""}, {AWAY("ui.watch('revision', function() " LEAVE AFTERWARDS "end)", ""), LUA_UI_OK, ""}};
    TRIALS(c);
    before(); OK(run_text(AWAY("", LEAVE AFTERWARDS)) == LUA_UI_OK); feed(); kit_run(48); kit_tap(100, 100); kit_run(300); OK(!fault()); if (lua_ui_stats(ui).timers != 1) printf("  还有 %u 个定时器\n", lua_ui_stats(ui).timers); OK(lua_ui_stats(ui).timers == 1); lv_obj_delete(root); root = NULL; close_ui(); /* 宿主先删了画面也一样收得干净 */
}
static void t_scale_far(void) /* 骨架套骨架、放大加远处的支点：LVGL 用 32 位算，超出去的先封住 */
{
    static const trial_t c[] = {
        {"mount=function(ui) local n = ui.sprite{ x=50, y=30, px=8, pal={ ['#']='#f00' }, '####' } for i = 1, 17 do n = ui.rig{ w=300, h=200, x=i, scale=16, rotate=i * 7, n } end return ui.box{ n } end", LUA_UI_OK, ""},
        {"mount=function(ui) local n = ui.sprite{ x=8000, y=-8000, scale=16, px=32, pal={ ['#']='#f00' }, ('#'):rep(128) } for i = 1, 3 do n = ui.rig{ w=300, h=200, x=8000, scale=16, rotate=i * 7, pivot={ 10, -10 }, n } end return ui.box{ n } end", LUA_UI_OK, ""},
        {"mount=function(ui) return ui.box{ ui.shape{ w=400, h=400, d='M0 0H400V400Z', scale=16, rotate=45, pivot={ 10, -10 } } } end", LUA_UI_OK, ""}, {"mount=function(ui) return ui.box{ ui.shape{ w=800, h=100, d='M0 0H800V100Z', anim={ rotate=360, scale=16, ms=300 } } } end", LUA_UI_OK, ""},
        {"mount=function(ui) local s = ui.sprite{ px=2, pal={ ['#']='#f00' }, scale=16, rotate=30, ('#'):rep(128), '#', '#' } ui.after(50, function() s:set{ px=32 } end) ui.after(90, function() s:set{ pivot={ 10, 10 } } end) return ui.box{ s } end", LUA_UI_OK, ""},
        {"mount=function(ui) local s = ui.shape{ w=40, h=40, d='M0 0H40V40Z', scale=16, rotate=45 } ui.after(50, function() s:set{ w=700, h=300 } end) ui.after(90, function() s:to{ w=4000, h=4000, ms=100 } end) return ui.box{ s } end", LUA_UI_OK, ""}};
    before(); OK(run_text("mount=function(ui) return ui.box{ w='fill', h='fill', ui.shape{ x=150, y=100, w=20, h=20, d='M0 0H20V20H0Z', fill='#f00', scale=4 }, ui.shape{ x=10, y=10, w=20, h=20, d='M0 0H20V20H0Z', fill='#f00', pivot={ 10, 10 } } } end") == LUA_UI_OK); feed(); kit_run(48);
    OK(kit_pixel(125, 75) == 0xf800 && kit_pixel(195, 145) == 0xf800 && kit_pixel(115, 100) != 0xf800); OK(kit_pixel(11, 11) == 0xf800 && kit_pixel(28, 28) == 0xf800); close_ui(); /* 平常的放大照旧；没放大的不因为支点远就变小 */
    for (int k = 0; k < 5; ++k) TRIALS(c); /* 属性表的次序每次开都不一样 */
}
static void t_grad_pair(void) /* 平时和按下各有一份渐变，互不相干 */
{
    before(); OK(run_text("mount=function(ui) return ui.box{ x=0, y=0, w=100, h=100, bg={ '#f00', '#f00' }, pressed={ bg={ '#00f', '#00f' } } } end") == LUA_UI_OK); feed(); kit_run(48);
    OK(kit_pixel(50, 50) == 0xf800); kit_touch(50, 50, true); kit_run(400); OK(kit_pixel(50, 50) == 0x001f); kit_touch(50, 50, false); kit_run(400); OK(kit_pixel(50, 50) == 0xf800); close_ui();
    static const trial_t c[] = {{"mount=function(ui) local b = ui.box{ w=300, h=200, bg={ '#f00', '#0f0' } } ui.after(50, function() b:set{ pressed={ bg={ '#00f', '#zzz' } } } end) return ui.box{ " MOVING ", b } end", LUA_UI_SCRIPT, "不是颜色"}};
    TRIALS(c);
}
static void t_extreme_shapes(void)
{
    static char s[70000]; static const char *const c[] = {"local s = ('字'):rep(300) return ui.box{ w='fill', h='fill', ui.text{ s, color='#000', w=200 } }", "local s = ('x'):rep(20000) return ui.box{ w='fill', h='fill', ui.text{ s, color='#000', w=200 } }", "local s = ('字'):rep(20000) return ui.text{ s, w=1 }",
        "local b = ui.box{ w=9, h=9, bg='#f00' } for i = 1, 300 do b = ui.box{ b } end return b", "local b = ui.box{ w=9, h=9 } for i = 1, 60 do b = ui.box{ w='200%', h='200%', b } end return b", "local r = ui.rig{ w=50, h=50, ui.icon{ 'heart' } } for i = 1, 60 do r = ui.rig{ w=50, h=50, scale=16, rotate=45, r } end return r",
        "local t = {} for i = 1, 60 do t = { t } end return ui.box{ t }", "local t = {} t[1] = t return ui.box{ t }", "return ui.box{ ui.shape{ w=99999, h=99999, d='M0 0H9V9Z' } }", "return ui.box{ ui.shape{ w=40, h=40, d='M0 0L1e30 1e30 -1e30 5Z', fill='#f00' } }", "return ui.box{ ui.shape{ w=40, h=40, d='M0 0A1e9 1e9 0 1 1 1e9 -1e9', stroke='#f00', thick=3 } }"};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { snprintf(s, sizeof s, "mount=function(ui) %s end", c[i]); OK(survives(s, i == 0)); }
}

/* ---- 假片段播放器 ---- */
typedef struct { lv_obj_t *o; char now[16]; bool loop; lua_ui_clip_done_t done; void *user; } fake_t; static fake_t fake; static uint32_t clip_bytes = 95000; static uint8_t dot_px[4 * 4 * 2]; static const lv_image_dsc_t dot = {.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 4, .h = 4, .stride = 8}, .data = dot_px, .data_size = sizeof dot_px};
static lv_obj_t *clip_create(void *c, lv_obj_t *parent, const char *name, lua_ui_clip_done_t done, void *user, void **player, uint32_t *bytes) { (void)c; if (strcmp(name, "pet")) return NULL; fake = (fake_t){.o = lv_image_create(parent), .done = done, .user = user}; lv_image_set_src(fake.o, &dot); *player = &fake; *bytes = clip_bytes; return fake.o; }
static bool clip_play(void *p, const char *clip, bool loop, bool now, bool queue) { fake_t *f = p; (void)now; if (!strcmp(clip, "none")) return false; if (queue) return true; char old[16]; strcpy(old, f->now); snprintf(f->now, sizeof f->now, "%s", clip); f->loop = loop; if (old[0]) f->done(f->user, old, false); return true; }
static int clip_held; static void clip_pause(void *p, bool on) { (void)p; clip_held = on; } static const char *clip_now(void *p) { return ((fake_t *)p)->now; }
static const lua_ui_clips_t clips = {clip_create, clip_play, clip_pause, clip_now};
static lua_ui_err_t clip_text(const char *body) { char s[2048]; snprintf(s, sizeof s, HEAD2 "%s }", body); lua_ui_host_t h = host(); h.clips = &clips; const lua_ui_err_t e = lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why); return e ? e : lua_ui_mount(ui, root, 320, 240); }
static void t_clip(void)
{
    before(); OK(clip_text("mount=function(ui) local n = ui.clip{ 'pet', play='idle', loop=true } ui.after(50, function() n:play('speak', { done=function(ui, n, ok) print('完', n.now, ok) end }) end) ui.after(120, function() n:play('sad') end) return ui.box{ n } end") == LUA_UI_OK);
    OK(!strcmp(fake.now, "idle") && fake.loop); OK(lua_ui_stats(ui).graphics > 95000); kit_run(80); OK(!strcmp(fake.now, "speak") && !last_log[0]); kit_run(100); OK(!strcmp(last_log, "完  sad  false")); last_log[0] = 0; fake.done(fake.user, "sad", true); OK(!last_log[0]); close_ui();
    before(); clip_bytes = 300000; OK(clip_text("mount=function(ui) return ui.box{ ui.clip{ 'pet', play='idle' } } end") == LUA_UI_MEMORY); close_ui(); clip_bytes = 95000;
    before(); OK(clip_text("mount=function(ui) return ui.box{ ui.clip{ 'none' } } end") == LUA_UI_SCRIPT); close_ui(); before(); OK(clip_text("mount=function(ui) return ui.box{ ui.clip{ 'pet', play='none' } } end") == LUA_UI_SCRIPT); close_ui();
    before(); OK(clip_text("mount=function(ui) local n = ui.clip{ 'pet', play='idle' } ui.after(50, function() n:play('a', { done=function(ui, n) n:remove() end }) n:play('b') end) return ui.box{ n } end") == LUA_UI_OK); kit_run(120); OK(fault() == LUA_UI_OK); close_ui(); /* 回调里删自己 */
    before(); clip_held = 0; OK(clip_text("mount=function(ui) local n = ui.clip{ 'pet', play='idle' } ui.after(400, function() n:pause(true) end) return ui.box{ n } end") == LUA_UI_OK); lua_ui_pause(ui, true); OK(clip_held == 1); lua_ui_pause(ui, false); OK(clip_held == 0); /* 被接管时片段也停 */
    kit_run(500); OK(clip_held == 1); lua_ui_pause(ui, true); lua_ui_pause(ui, false); OK(clip_held == 1); /* 脚本自己停的，回来后还是停着 */ close_ui();
}

/* 页面函数里再开页、片段的 done 里再播片段，也是函数套函数。时钟不走，一拍不让，真的一层压一层；正好 8 层可以，用完要还 */
static uint64_t still(void *c) { (void)c; return 1; }
static bool stacked(const char *body, bool deep)
{
    char s[2048]; snprintf(s, sizeof s, HEAD2 "mount=function(ui) %s end }", body); before(); lua_ui_host_t h = host(); h.clips = &clips; h.now_us = still;
    lua_ui_err_t e = lua_ui_open(&ui, &h, s, strlen(s), "t.lua", why, sizeof why); if (!e) { lua_ui_mount(ui, root, 320, 240); kit_run(200); e = fault(); }
    const bool ok = e == (deep ? LUA_UI_SCRIPT : LUA_UI_OK) && (!deep || says("函数里套函数最多 8 层")) && !strcmp(last_log, deep ? "" : "完"); if (!ok) printf("  %s %s [%s]\n", lua_ui_err_name(e), why, last_log); close_ui(); return ok;
}
static void t_nesting_pages(void)
{
#define GOES(n) "local ps = {} for i = 1, " n " do local function page(to) return function() if ps[i + 1] then ps[i + 1]:go(to, 'none') end return ui.box{} end end ps[i] = ui.pages{ start='a', a=function() return ui.box{} end, b=page('b'), c=page('c') } end "
#define ADDS "local b, n = ui.box{}, 0 local function f(max) n = n + 1 if n <= max then b:add(ui.pages{ start='a', a=function() f(max) return ui.box{} end }) end n = n - 1 end "
#define DONES "local n = ui.clip{ 'pet', play='k0' } local function f(max) for i = 0, max - 1 do n:queue('k' .. i, { done=function() n:play('k' .. i + 2) end }) end n:play('k1') n:play('k0') end "
    OK(stacked(GOES("8") "ui.after(50, function() for i = 1, 12 do ps[1]:go(i % 2 == 1 and 'b' or 'c', 'none') end print('完') end) return ui.box{ ps }", false));
    OK(stacked(GOES("9") "ui.after(50, function() ps[1]:go('b', 'none') print('完') end) return ui.box{ ps }", true)); OK(stacked(GOES("40") "ui.after(50, function() ps[1]:go('b', 'none') print('完') end) return ui.box{ ps }", true));
    OK(stacked(ADDS "ui.after(50, function() for i = 1, 12 do f(8) b:clear() end print('完') end) return b", false)); OK(stacked(ADDS "ui.after(50, function() f(9) print('完') end) return b", true)); OK(stacked(ADDS "ui.after(50, function() f(60) print('完') end) return b", true));
    OK(stacked(DONES "ui.after(50, function() for i = 1, 12 do f(8) end print('完') end) return ui.box{ n }", false)); OK(stacked(DONES "ui.after(50, function() f(9) print('完') end) return ui.box{ n }", true)); OK(stacked(DONES "ui.after(50, function() f(35) print('完') end) return ui.box{ n }", true));
    /* 几种混着套，合起来数 */
    OK(stacked(DONES "local k = 0 local function g() k = k + 1 if k < 4 then table.sort({ 1, 2 }, g) end k = k - 1 return false end ui.after(50, function() for i = 0, 3 do n:queue('k' .. i, { done=function() if i < 3 then n:play('k' .. i + 2) else g() table.sort({ 1, 2 }, g) end end }) end n:play('k1') print('完') end) return ui.box{ n }", false));
    OK(stacked(DONES "local k = 0 local function g() k = k + 1 if k < 6 then table.sort({ 1, 2 }, g) end k = k - 1 return false end ui.after(50, function() for i = 0, 3 do n:queue('k' .. i, { done=function() if i < 3 then n:play('k' .. i + 2) else g() end end }) end n:play('k1') print('完') end) return ui.box{ n }", true));
}

/* ---- 六套样板：照常用、存档、坏了退回 ---- */
static const char *const examples[] = {"hello", "rig", "tour", "water", "focus", "habits"};
#define EXAMPLES (sizeof examples / sizeof *examples)
static size_t example(const char *name, char *out, size_t room) /* 和 hello.lua 放在一起 */
{
#ifdef LUA_UI_FUZZ_FILE
    char path[600]; snprintf(path, sizeof path, "%s", LUA_UI_FUZZ_FILE); char *cut = strrchr(path, '/'); if (!cut) return 0;
    snprintf(cut + 1, sizeof path - (size_t)(cut + 1 - path), "%s.lua", name); FILE *f = fopen(path, "rb"); if (!f) { printf("  打不开 %s\n", path); return 0; }
    const size_t n = fread(out, 1, room - 1, f); fclose(f); out[n] = 0; return n;
#else
    (void)name; (void)out; (void)room; return 0;
#endif
}
static struct { char key[16]; int32_t v; } store[16]; static int64_t wall; static bool wall_ok; static int chimes[3], stops;
static bool store_load(void *c, const char *k, int32_t *v) { (void)c; for (int i = 0; i < 16; ++i) if (!strcmp(store[i].key, k)) { *v = store[i].v; return true; } return false; }
static void store_save(void *c, const char *k, int32_t v) { (void)c; for (int i = 0; i < 16; ++i) if (!store[i].key[0] || !strcmp(store[i].key, k)) { snprintf(store[i].key, sizeof store[i].key, "%s", k); store[i].v = v; return; } }
static int32_t stored(const char *k) { int32_t v = -1; store_load(NULL, k, &v); return v; }
static bool wall_read(void *c, int64_t *s) { (void)c; *s = wall; return wall_ok; }
static lua_ui_chime_result_t ring_it(void *c, lua_ui_chime_t k) { (void)c; ++chimes[k]; return LUA_UI_CHIME_OK; } static void ring_off(void *c) { (void)c; ++stops; }
static lua_ui_host_t full_host(void) { lua_ui_host_t h = host(); h.load = store_load; h.save = store_save; h.clock = wall_read; h.chime = ring_it; h.chime_stop = ring_off; return h; }
static int timer_count(void) { int n = 0; for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) ++n; return n; }
static lv_obj_t *showing(lv_obj_t *o, const char *part) /* 屏上写着这几个字的那个标签；=3 是整个标签只有一个 3 */
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (lv_obj_check_type(o, &lv_label_class) && (*part == '=' ? !strcmp(lv_label_get_text(o), part + 1) : strstr(lv_label_get_text(o), part) != NULL)) return o;
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); ++i) { lv_obj_t *f = showing(lv_obj_get_child(o, (int32_t)i), part); if (f) return f; }
    return NULL;
}
static void press(ui_switch_t *s, const char *part) { lv_obj_t *o = showing(root, part); OK(o); if (!o) return; lv_area_t a; lv_obj_get_coords(o, &a); kit_tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2); spin(s, 400); }
static void t_examples(void) /* 每套都走一遍全部场景，乱点乱按，不出错、不漏 */
{
    static char src[65536];
    for (unsigned i = 0; i < EXAMPLES; ++i) {
        before(); kit_state(KIT_IDLE); memset(store, 0, sizeof store); wall_ok = true; wall = 20000LL * 86400 + 9 * 3600; const size_t n = example(examples[i], src, sizeof src); OK(n > 0); if (!n) { close_ui(); continue; }
        const lua_ui_host_t h = full_host(); ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face); const size_t base = live; const lua_ui_err_t e = ui_switch_to_lua(s, &h, src, n, examples[i]); if (e) printf("  %s：%s\n", examples[i], ui_switch_report(s).message);
        OK(e == LUA_UI_OK); spin(s, 200); kit_stats_reset(); spin(s, 3000); if (!strcmp(examples[i], "hello") || !strcmp(examples[i], "rig") || !strcmp(examples[i], "water")) OK(kit_stats().refreshes > 0); /* 真的在画 */
        for (int k = 0; k < KIT_STATES; ++k) {
            kit_state((kit_state_t)k); spin(s, 400);
            if (!strcmp(examples[i], "hello") && k == KIT_BINDING) {
                OK(showing(root, "添加设备"));
                OK(showing(root, "=048213"));
                OK(!showing(root, "https://"));
            }
            if (!strcmp(examples[i], "hello") && kit_snap()->ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
                OK(!showing(root, "说完"));
                OK(showing(root, "=结束"));
                if (k == KIT_SPEAKING) {
                    OK(showing(root, "今天多云"));
                    const unsigned posts = kit_posts();
                    press(s, "=结束");
                    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_AI_STOP &&
                       kit_last_post().generation == kit_snap()->ai.generation);
                }
            }
            for (int y = 20; y < 240; y += 50) { kit_tap(40 + (y * 7 + k * 31) % 240, y); spin(s, 32); }
            for (int b = 0; b < LUA_UI_KEYS; ++b) { ui_switch_key(s, (lua_ui_key_t)b, LUA_UI_KEY_TAP); spin(s, 16); } ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_DOUBLE); spin(s, 48);
        }
        kit_state(KIT_IDLE); spin(s, 2500); if (!ui_switch_lua_active(s)) printf("  %s：%s\n", examples[i], ui_switch_report(s).message);
        OK(ui_switch_lua_active(s) && !ui_switch_report(s).fallbacks); OK(!ui_switch_report(s).cover && c_up == 0); OK(lua_ui_stats(ui_switch_lua(s)).memory_peak < LUA_UI_MEMORY_MAX);
        printf("  %s：内存最多 %u 字节，指令最多 %u，节点最多 %u\n", examples[i], lua_ui_stats(ui_switch_lua(s)).memory_peak, lua_ui_stats(ui_switch_lua(s)).steps_peak, lua_ui_stats(ui_switch_lua(s)).nodes_peak);
        ui_switch_to_c(s, NULL); OK(c_up == 1 && live == base); ui_switch_destroy(s); OK(c_up == 0); close_ui();
    }
}
static void t_example_water(void) /* 存档、跨日、倒计时、按键 */
{
    static char src[65536]; const size_t n = example("water", src, sizeof src); before(); memset(store, 0, sizeof store); memset(chimes, 0, sizeof chimes); wall_ok = true; wall = 20000LL * 86400 + 9 * 3600; lua_ui_host_t h = full_host();
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face); OK(ui_switch_to_lua(s, &h, src, n, "water") == LUA_UI_OK); spin(s, 1200); OK(showing(root, "09:00")); press(s, "=0"); spin(s, 200); press(s, "=1"); press(s, "=2"); OK(showing(root, "=3")); OK(chimes[LUA_UI_CHIME_TAP] == 3);
    OK(showing(root, "下一杯 4")); char was[64]; snprintf(was, sizeof was, "%s", lv_label_get_text(showing(root, "下一杯"))); spin(s, 2100); OK(showing(root, "下一杯") && strcmp(was, lv_label_get_text(showing(root, "下一杯")))); /* 每秒在走 */
    press(s, "撤回一杯"); OK(showing(root, "=2")); press(s, "=2"); ui_switch_destroy(s); OK(stored("cups") == 3 && stored("day") == 20000); /* 卸载时也写了下去 */
    s = ui_switch_create(root, 320, 240, &c_face); OK(ui_switch_to_lua(s, &h, src, n, "water") == LUA_UI_OK); spin(s, 200); OK(showing(root, "=3")); /* 重新打开，接着上次 */
    kit_state(KIT_INCOMING); spin(s, 200); OK(ui_switch_report(s).cover == UI_COVER_CALL && c_up == 1); kit_state(KIT_IDLE); spin(s, 2600); OK(ui_switch_report(s).cover == UI_COVER_NONE && showing(root, "=3")); /* 来电盖住再回来 */
    kit_skip(46 * 60 * 1000); spin(s, 2200); OK(showing(root, "该喝水了")); OK(chimes[LUA_UI_CHIME_ALERT] == 1); spin(s, 5000); OK(chimes[LUA_UI_CHIME_ALERT] == 1); /* 只提醒一次 */
    wall += 86400; spin(s, 2200); OK(!showing(root, "=3") && showing(root, "=0")); wall_ok = false; spin(s, 2200); OK(showing(root, "--:--")); press(s, "=0"); OK(showing(root, "=1")); ui_switch_destroy(s); OK(stored("cups") == 1 && stored("day") == 20001);
    s = ui_switch_create(root, 320, 240, &c_face); h.touch = false; OK(ui_switch_to_lua(s, &h, src, n, "water") == LUA_UI_OK); spin(s, 200); OK(showing(root, "=1") && !showing(root, "撤回一杯")); /* 没校时：先记着，不清零 */
    for (int k = 0; k < 7; ++k) { ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); spin(s, 900); } OK(showing(root, "=8") && showing(root, "今天喝够了")); OK(chimes[LUA_UI_CHIME_DONE] == 1); ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_DOUBLE); spin(s, 400); OK(showing(root, "=7")); ui_switch_destroy(s); wall_ok = false; close_ui();
}
static void t_example_focus(void) /* 专注番茄钟：多分辨率、开始/暂停/完成、模式切换、持久化、跨日重置、来电覆盖 */
{
    static char src[65536];
    const size_t n = example("focus", src, sizeof src);
    OK(n > 0);
    if (!n) return;
    static const struct { int w, h; } sizes[] = {{320, 240}, {320, 480}, {480, 480}};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        before();
        memset(store, 0, sizeof store);
        wall_ok = true;
        wall = 20000LL * 86400 + 10 * 3600 + 30 * 60;
        const lua_ui_host_t h = full_host();
        ui_switch_t *s = ui_switch_create(root, sizes[i].w, sizes[i].h, &c_face);
        OK(ui_switch_to_lua(s, &h, src, n, "focus") == LUA_UI_OK);
        spin(s, 200);
        OK(showing(root, "=25:00") && showing(root, "10:30") && showing(root, "今日 0 · 累计 0"));
        ui_switch_destroy(s);
        close_ui();
    }

    before();
    memset(store, 0, sizeof store);
    memset(chimes, 0, sizeof chimes);
    wall_ok = true;
    wall = 20000LL * 86400 + 9 * 3600;
    const lua_ui_host_t h = full_host();
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "focus") == LUA_UI_OK);
    spin(s, 200);
    /* 开始倒计时并推进 2 秒 */
    press(s, "=开始");
    OK(showing(root, "=暂停") && showing(root, "=专注中") && chimes[LUA_UI_CHIME_TAP] >= 1);
    kit_skip(2000);
    spin(s, 1100);
    OK(showing(root, "=24:5") || showing(root, "24:5"));
    /* 推进至 25 分钟完成：自动记今日 1 / 累计 1、发 done 提示音并切到短休 05:00 */
    kit_skip(25 * 60 * 1000);
    spin(s, 1200);
    OK(showing(root, "=05:00") && showing(root, "今日 1 · 累计 1") && chimes[LUA_UI_CHIME_DONE] == 1);
    /* 切回专注 + 重置 + 来电覆盖恢复 */
    press(s, "=切专注");
    OK(showing(root, "=25:00"));
    kit_state(KIT_INCOMING);
    spin(s, 200);
    OK(ui_switch_report(s).cover == UI_COVER_CALL && c_up == 1);
    kit_state(KIT_IDLE);
    spin(s, 2600);
    OK(ui_switch_report(s).cover == UI_COVER_NONE && showing(root, "今日 1 · 累计 1"));
    ui_switch_destroy(s);
    OK(stored("fm_done") == 1 && stored("fm_all") == 1 && stored("fm_day") == 20000);

    /* 重启恢复后跨日：fm_done 清零，fm_all 保留 */
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "focus") == LUA_UI_OK);
    spin(s, 200);
    OK(showing(root, "今日 1 · 累计 1"));
    wall += 86400;
    spin(s, 2200);
    OK(showing(root, "今日 0 · 累计 1"));
    ui_switch_destroy(s);
    OK(stored("fm_done") == 0 && stored("fm_all") == 1 && stored("fm_day") == 20001);
    wall_ok = false;
    close_ui();
}
static void t_example_habits(void) /* 日常打卡：多分辨率、4 项打卡、位掩码持久化、多页统计切换、跨日重置、来电覆盖 */
{
    static char src[65536];
    const size_t n = example("habits", src, sizeof src);
    OK(n > 0);
    if (!n) return;
    static const struct { int w, h; } sizes[] = {{320, 240}, {320, 480}, {480, 480}};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        before();
        memset(store, 0, sizeof store);
        wall_ok = true;
        wall = 20000LL * 86400 + 8 * 3600;
        const lua_ui_host_t h = full_host();
        ui_switch_t *s = ui_switch_create(root, sizes[i].w, sizes[i].h, &c_face);
        OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
        spin(s, 200);
        OK(showing(root, "=0/4") && showing(root, "晨间拉伸") && showing(root, "=统计"));
        ui_switch_destroy(s);
        close_ui();
    }

    before();
    memset(store, 0, sizeof store);
    memset(chimes, 0, sizeof chimes);
    wall_ok = true;
    wall = 20000LL * 86400 + 8 * 3600;
    const lua_ui_host_t h = full_host();
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
    spin(s, 200);
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    OK(showing(root, "=3/4") && chimes[LUA_UI_CHIME_TAP] == 3);
    press(s, "早睡复盘");
    OK(showing(root, "=4/4") && chimes[LUA_UI_CHIME_DONE] == 1);
    /* 切换统计页校验 100% 与累计达标 1 天 */
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "=100%") && showing(root, "今日已完成 4 / 4") && showing(root, "累计达标 1 天"));
    /* 切回列表页后取消再重勾，同日不得重复 +1 */
    press(s, "=返回");
    spin(s, 300);
    OK(showing(root, "=4/4"));
    press(s, "早睡复盘");
    OK(showing(root, "=3/4"));
    press(s, "早睡复盘");
    OK(showing(root, "=4/4") && chimes[LUA_UI_CHIME_DONE] == 1);
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "=100%") && showing(root, "累计达标 1 天"));
    press(s, "=返回");
    spin(s, 300);
    ui_switch_destroy(s);
    OK(stored("hb_mask") == 15 && stored("hb_days") == 1 && stored("hb_day") == 20000 && stored("hb_done") == 1);

    /* 重启恢复 -> 来电覆盖恢复 -> 统计页重置今日 -> 同日重集齐4项不得重复 +1 */
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
    spin(s, 200);
    OK(showing(root, "=4/4"));
    kit_state(KIT_INCOMING);
    spin(s, 200);
    OK(ui_switch_report(s).cover == UI_COVER_CALL && c_up == 1);
    kit_state(KIT_IDLE);
    spin(s, 2600);
    OK(ui_switch_report(s).cover == UI_COVER_NONE && showing(root, "=4/4"));
    press(s, "=统计");
    spin(s, 300);
    press(s, "=重置今日");
    OK(showing(root, "=0%") && showing(root, "累计达标 1 天"));
    press(s, "=返回");
    spin(s, 300);
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    press(s, "早睡复盘");
    OK(showing(root, "=4/4") && chimes[LUA_UI_CHIME_DONE] == 1);
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "=100%") && showing(root, "累计达标 1 天"));
    /* 同日再次重置并重启，重集齐 4 项仍不得重复 +1 */
    press(s, "=重置今日");
    OK(showing(root, "=0%") && showing(root, "累计达标 1 天"));
    ui_switch_destroy(s);
    OK(stored("hb_mask") == 0 && stored("hb_days") == 1 && stored("hb_done") == 1);

    s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
    spin(s, 200);
    OK(showing(root, "=0/4"));
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    press(s, "早睡复盘");
    OK(showing(root, "=4/4") && chimes[LUA_UI_CHIME_DONE] == 1);
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "累计达标 1 天"));
    press(s, "=返回");
    spin(s, 300);
    /* 跨日重置后（day=20001），重新集齐 4 项应正常 +1 至累计达标 2 天 */
    wall += 86400;
    spin(s, 2200);
    OK(showing(root, "=0/4"));
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    press(s, "早睡复盘");
    OK(showing(root, "=4/4") && chimes[LUA_UI_CHIME_DONE] == 2);
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "累计达标 2 天"));
    ui_switch_destroy(s);
    OK(stored("hb_mask") == 15 && stored("hb_days") == 2 && stored("hb_day") == 20001 && stored("hb_done") == 1);

    /* 重启进入新一天（day=20002）自动清零 mask 与 hb_done，集齐 4 项正常 +1 至 3 天 */
    wall += 86400;
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
    spin(s, 200);
    OK(showing(root, "=0/4"));
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    press(s, "早睡复盘");
    OK(showing(root, "=4/4") && chimes[LUA_UI_CHIME_DONE] == 3);
    ui_switch_destroy(s);
    OK(stored("hb_mask") == 15 && stored("hb_days") == 3 && stored("hb_day") == 20002 && stored("hb_done") == 1);

    /* 旧存档兼容（无 hb_done 键、同日已全选 hb_mask=15）：取消重勾与重置重勾均不重复 +1 */
    memset(store, 0, sizeof store);
    store_save(NULL, "hb_mask", 15);
    store_save(NULL, "hb_days", 4);
    store_save(NULL, "hb_day", 20005);
    wall = 20005LL * 86400 + 9 * 3600;
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
    spin(s, 200);
    OK(showing(root, "=4/4"));
    press(s, "晨间拉伸");
    press(s, "晨间拉伸");
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "累计达标 4 天"));
    press(s, "=重置今日");
    press(s, "=返回");
    spin(s, 300);
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    press(s, "早睡复盘");
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "累计达标 4 天"));
    ui_switch_destroy(s);
    OK(stored("hb_days") == 4 && stored("hb_done") == 1);

    /* 损坏/越界存档兼容：负值/越界 mask、days、day、hb_done 不崩溃且可正常打卡 */
    memset(store, 0, sizeof store);
    store_save(NULL, "hb_mask", -99);
    store_save(NULL, "hb_days", -5);
    store_save(NULL, "hb_day", -1);
    store_save(NULL, "hb_done", 77);
    wall = 20010LL * 86400 + 9 * 3600;
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "habits") == LUA_UI_OK);
    spin(s, 200);
    OK(showing(root, "=0/4"));
    press(s, "晨间拉伸");
    press(s, "阅读 20 分");
    press(s, "户外散步");
    press(s, "早睡复盘");
    press(s, "=统计");
    spin(s, 300);
    OK(showing(root, "累计达标 1 天"));
    ui_switch_destroy(s);
    OK(stored("hb_mask") == 15 && stored("hb_days") == 1 && stored("hb_day") == 20010 && stored("hb_done") == 1);
    wall_ok = false;
    close_ui();
}
static void t_example_faults(void) /* 四套各注入一遍：语法错、运行错、死循环、一帧太久、内存用光。都要停下、退回、收干净，内置界面照常走 */
{
    static const struct { const char *name, *code; lua_ui_err_t why; uint32_t step; } bads[] = {{"运行错", "local t = nil t.x = 1", LUA_UI_SCRIPT, 0}, {"指令超限", "while true do end", LUA_UI_STEPS, 0}, {"一帧太久", "while true do end", LUA_UI_TIME, 1000}, {"内存超限", "local t = {} while true do t[#t + 1] = { 1, 2, 3, 4, 5, 6, 7, 8 } end", LUA_UI_MEMORY, 0}};
    static char src[65536], t[66000]; const char *const at = "mount = function(ui)"; double worst = 0; int worst_ticks = 0; uint32_t heap = 0; int trips = 0;
    for (int round = 0; round < 3; ++round) for (unsigned i = 0; i < EXAMPLES; ++i) {
        const size_t n = example(examples[i], src, sizeof src); const char *in = n ? strstr(src, at) : NULL; OK(in); if (!in) continue; const int cut = (int)(in - src + (ptrdiff_t)strlen(at));
        before(); us_step = 0; const lua_ui_host_t plain = full_host(); lua_ui_host_t h = plain; h.now_us = clock_us; ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face); spin(s, 64); const size_t base = live; const uint32_t anims = lv_anim_count_running(); const int timers = timer_count();
        OK(ui_switch_to_lua(s, &h, src, n * 2 / 3, examples[i]) == LUA_UI_BAD_SOURCE); OK(ui_switch_report(s).message[0] && c_up == 1 && !ui_switch_lua_active(s) && live == base); ++trips; /* 语法错：文件只传到一半 */
        for (unsigned b = 0; b < sizeof bads / sizeof *bads; ++b) for (int late = 0; late < 2; ++late) {
            const int m = snprintf(t, sizeof t, late ? "%.*s ui.after(60, function() %s end) %s" : "%.*s do %s end %s", cut, src, bads[b].code, src + cut); us_step = late ? 0 : bads[b].step * 50; lua_ui_err_t e = ui_switch_to_lua(s, &h, t, (size_t)m, examples[i]);
            if (late) { OK(e == LUA_UI_OK && c_up == 0); us_step = bads[b].step; int ticks = 0;
                while (ui_switch_lua_active(s) && ticks < 40) { struct timespec x, y; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &x); spin(s, 16); clock_gettime(CLOCK_THREAD_CPUTIME_ID, &y); const double ms = (double)(y.tv_sec - x.tv_sec) * 1e3 + (double)(y.tv_nsec - x.tv_nsec) / 1e6; if (ms > worst) worst = ms; ++ticks; }
                if (ticks > worst_ticks) worst_ticks = ticks;
                e = ui_switch_report(s).reason; }
            us_step = 0; ++trips; if (e != bads[b].why) printf("  %s %s：%s，%s\n", examples[i], bads[b].name, lua_ui_err_name(e), ui_switch_report(s).message);
            OK(e == bads[b].why); OK(ui_switch_report(s).message[0]); OK(!ui_switch_lua_active(s) && c_up == 1); OK(live == base); OK(lv_anim_count_running() == anims); OK(timer_count() == timers);
            const int seen = c_updates; kit_bump(); spin(s, 32); OK(c_updates > seen); /* 内置界面活着 */
        }
        OK(ui_switch_report(s).fallbacks == sizeof bads / sizeof *bads); OK(ui_switch_to_lua(s, &plain, src, n, examples[i]) == LUA_UI_OK); spin(s, 300); OK(ui_switch_lua_active(s)); /* 换回好的照样能开 */ ui_switch_destroy(s); close_ui();
        if (i == EXAMPLES - 1) { const uint32_t now = kit_stats().mem_used; if (round == 1) heap = now; if (round == 2) { if (now != heap) printf("  LVGL 堆 %u → %u\n", heap, now); OK(now == heap); } }
    }
    OK(worst < 1000); printf("  注入 %d 次；从出错到退回最多 %d 拍，单拍最久 %.1f 毫秒处理器时间\n", trips, worst_ticks, worst);
}

/* ---- 随机变异：怎么改都不能崩、不能漏 ---- */
static void t_fuzz(void)
{
    const char *file = getenv("FUZZ");
#ifdef LUA_UI_FUZZ_FILE
    if (!file) file = LUA_UI_FUZZ_FILE;
#endif
    FILE *f = file ? fopen(file, "rb") : NULL; if (!f) { printf("  跳过：没有给 FUZZ\n"); return; }
    static char src[65536], t[65600]; const size_t n = fread(src, 1, sizeof src - 1, f); fclose(f); uint32_t x = (uint32_t)(getenv("SEED") ? atoi(getenv("SEED")) : 1) * 2654435761U + 1; int loaded = 0, ran = 0; const int total = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 300;
    static const char *const bits[] = {"nil", "0", "-1", "1e9", "{}", "''", "ui", "ui.box{}", "function() end", "true", "..", "[1]", "#", "(", ")", "end ", "=", ",", "ui.pages", ":remove()", "\"fill\"", "0.5", "99999"};
#define R(k) ((x ^= x << 13, x ^= x >> 17, x ^= x << 5) % (uint32_t)(k))
    for (int i = 0; i < total; ++i) {
        size_t m = n; memcpy(t, src, n);
        for (uint32_t e = R(3) + 1; e; --e) { const size_t at = R(m); const char *b = bits[R(sizeof bits / sizeof *bits)]; const size_t k = strlen(b); size_t cut = R(3); if (cut) cut = R(12); if (at + cut > m || m + k >= sizeof t) continue; memmove(t + at + k, t + at + cut, m - at - cut); memcpy(t + at, b, k); m = m - cut + k; }
        before(); const lua_ui_host_t h = host(); if (lua_ui_open(&ui, &h, t, m, "f.lua", why, sizeof why) == LUA_UI_OK) { ++loaded; if (lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK) { ++ran; for (int k = 0; k < 5; ++k) { kit_state((kit_state_t)R(KIT_STATES)); feed(); kit_run(48); const int x0 = (int)R(320), y0 = (int)R(240); kit_tap(x0, y0); } } } close_ui();
    }
    printf("  变异 %d 个：%d 个能加载，%d 个能搭页面，没有崩溃和泄漏\n", total, loaded, ran); OK(loaded > 0);
}

/* ---- 手指：没按在它上面，就没有长按和松开 ---- */
/* 每个按钮收到什么就往后记一个字母：按下 a、长按 b、松开 c、点按 d；第二个按钮用大写 */
#define FINGER "local s = '' local function log(c) return function() s = s .. c print(s) end end\n" \
    "local function one(t, a) t.bg, t.on_press, t.on_long, t.on_release, t.on_tap = '#345', log(a), log(string.char(a:byte() + 1)), log(string.char(a:byte() + 2)), log(string.char(a:byte() + 3)) return ui.box(t) end\n" \
    "local function A(t) return one(t, 'a') end local function B(t) return one(t, 'A') end\n" \
    "return { api=1, id='f', name='f', uses={ states={'call.state'}, actions={'answer'} }, mount=function(ui) %s end, key=function(ui, k, e) %s end }"
static lua_ui_err_t finger(const char *mount, const char *key)
{
    char t[4096]; snprintf(t, sizeof t, FINGER, mount, key); before(); lua_ui_err_t e = open_text(t); if (!e) { e = lua_ui_mount(ui, root, 320, 240); feed(); kit_run(48); } if (e) printf("  装不上：%s\n", why); return e;
}
/* 手势写成一串：x 移到（按下）哪里、停多久；最后松手 */
typedef struct { int16_t x, y; uint16_t ms; } spot_t;
static bool got(const spot_t *p, const char *want)
{
    last_log[0] = 0; int x = 0, y = 0; for (; p->ms; ++p) { x = p->x; y = p->y; kit_touch(x, y, true); kit_run(p->ms); } kit_touch(x, y, false); kit_run(700);
    const bool ok = !strcmp(last_log, want) && !fault(); if (!ok) printf("  要「%s」得「%s」%s\n", want, last_log, fault() ? why : ""); return ok;
}
static void t_slide_in(void)
{
    static const char two[] = "return ui.box{ w='fill', h='fill', A{ x=0, y=0, w=140, h=240 }, B{ x=180, y=0, w=140, h=240 } }";
    static const struct { spot_t p[5]; const char *want; } c[] = {
        {{{60, 120, 200}, {240, 120, 900}}, "ac"}, /* 滑进来停住 */ {{{60, 120, 200}, {240, 120, 100}}, "ac"}, /* 滑进来就松 */
        {{{240, 120, 900}}, "ABC"}, {{{60, 120, 100}}, "acd"}, /* 直接按：和原来一样 */
        {{{160, 120, 100}, {240, 120, 900}}, ""}, /* 从空处滑进来 */ {{{60, 120, 200}, {160, 120, 900}}, "ac"}, /* 滑出去 */
        {{{60, 120, 200}, {160, 120, 100}, {60, 120, 900}}, "ac"}, /* 滑出去又滑回来：松开已经说过了 */ {{{60, 120, 700}, {160, 120, 300}}, "abc"}, /* 长按过后滑走 */
        {{{60, 120, 700}, {240, 120, 900}}, "abc"}, {{{60, 120, 700}, {240, 120, 700}, {60, 120, 900}}, "abc"}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { OK(finger(two, "") == LUA_UI_OK); OK(got(c[i].p, c[i].want)); close_ui(); }
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) { /* 前一次滑过，不影响下一次好好按 */
        OK(finger(two, "") == LUA_UI_OK); char want[40]; got(c[i].p, c[i].want); snprintf(want, sizeof want, "%sABC", c[i].want); OK(got((spot_t[]){{240, 120, 900}, {0}}, want)); close_ui(); }
    /* 只写了一样的按钮，同样不许 */
    OK(finger("return ui.box{ w='fill', h='fill', ui.box{ x=180, y=0, w=140, h=240, on_long=log('L') } }", "") == LUA_UI_OK); OK(got((spot_t[]){{60, 120, 200}, {240, 120, 900}, {0}}, "")); OK(got((spot_t[]){{240, 120, 900}, {0}}, "L")); close_ui();
    OK(finger("return ui.box{ w='fill', h='fill', ui.box{ x=180, y=0, w=140, h=240, on_release=log('R') } }", "") == LUA_UI_OK); OK(got((spot_t[]){{60, 120, 200}, {240, 120, 300}, {0}}, "")); OK(got((spot_t[]){{240, 120, 100}, {0}}, "R")); close_ui();
    /* 动作名写的也一样：滑过来停住，不能接电话 */
    before(); kit_state(KIT_INCOMING); OK(run_text("mount=function(ui) return ui.box{ w='fill', h='fill', ui.box{ x=180, y=0, w=140, h=240, on_long='answer' } } end") == LUA_UI_OK); feed(); kit_run(48);
    unsigned p = kit_posts(); kit_touch(60, 120, true); kit_run(200); kit_touch(240, 120, true); kit_run(900); kit_touch(240, 120, false); kit_run(64); OK(kit_posts() == p); kit_touch(240, 120, true); kit_run(900); kit_touch(240, 120, false); kit_run(64); OK(kit_posts() == p + 1); close_ui(); kit_state(KIT_IDLE);
}
static void t_slide_scroll(void) /* 滚动框里的按钮，和框的空处 */
{
    static const char list[] = "return ui.box{ w='fill', h='fill', ui.box{ x=0, y=0, w=200, h=200, scroll='y', flex='column', gap=10, A{ w=200, h=90 }, B{ w=200, h=90 }, ui.box{ w=200, h=400, bg='#222' } } }";
    OK(finger(list, "") == LUA_UI_OK); OK(got((spot_t[]){{60, 40, 900}, {0}}, "abc")); close_ui();
    OK(finger(list, "") == LUA_UI_OK); OK(got((spot_t[]){{60, 60, 100}, {60, 50, 48}, {60, 30, 48}, {60, 10, 900}, {0}}, "ac")); close_ui(); /* 按着按钮开始滚：松开一次，不长按，不点 */
    OK(finger(list, "") == LUA_UI_OK); OK(got((spot_t[]){{260, 40, 100}, {60, 40, 900}, {0}}, "")); close_ui(); /* 从框外滑进来 */
    static const char lay[] = "return ui.box{ w='fill', h='fill', ui.box{ x=0, y=0, w=200, h=200, %s, ui.box{ w='fill', h='fill', scroll='y', ui.box{ w=20, h=400 } } } }"; char m[600];
    snprintf(m, sizeof m, lay, "on_tap=log('T'), on_long=log('L')"); /* 点在框的空处，算点到装着它的那一层；长按也是，只要手指真按在这里 */
    OK(finger(m, "") == LUA_UI_OK); OK(got((spot_t[]){{100, 100, 900}, {0}}, "L")); OK(got((spot_t[]){{100, 100, 100}, {0}}, "LT")); close_ui(); OK(finger(m, "") == LUA_UI_OK); OK(got((spot_t[]){{260, 100, 100}, {100, 100, 900}, {0}}, "")); close_ui();
    snprintf(m, sizeof m, lay, "on_press=log('P'), on_long=log('L'), on_release=log('R')"); /* 这一层没听到按下，就也听不到长按 */ OK(finger(m, "") == LUA_UI_OK); OK(got((spot_t[]){{100, 100, 900}, {0}}, "")); close_ui();
}
static void t_slide_gone(void) /* 按住的时候，按钮没了、页面换了、被来电盖住：松开只来一次；露出来的新按钮什么也收不到 */
{
    static const struct { const char *what, *mount; } c[] = {
        {"删掉", "local a = A{ x=0, y=0, w=200, h=240 } ui.after(200, function() a:remove() end) return ui.box{ w='fill', h='fill', B{ x=0, y=0, w=200, h=240 }, a }"},
        {"藏起来", "local a = A{ x=0, y=0, w=200, h=240 } ui.after(200, function() a:show(false) end) return ui.box{ w='fill', h='fill', B{ x=0, y=0, w=200, h=240 }, a }"},
        {"直接换页", "local p p = ui.pages{ start='a', a=function() return A{ w='fill', h='fill' } end, b=function() return B{ w='fill', h='fill' } end } ui.after(200, function() p:go('b', 'none') end) return p"},
        {"滑动换页", "local p p = ui.pages{ start='a', a=function() return A{ w='fill', h='fill' } end, b=function() return B{ w='fill', h='fill' } end } ui.after(200, function() p:go('b', 'left', 200) end) return p"},
        {"来电换页", "local p p = ui.pages{ start='a', a=function() return A{ w='fill', h='fill' } end, b=function() return B{ w='fill', h='fill' } end } ui.watch('call.state', function(s) if s == 'ringing' then p:go('b', 'up', 200) end end) return p"},
        {"盖住", "return A{ w='fill', h='fill' }"}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) for (int late = 0; late < 2; ++late) { /* late：长按已经来过才出事 */
        char m[900]; snprintf(m, sizeof m, "%s", c[i].mount); char *q = strstr(m, "200, function"); if (q && late) q[0] = '7'; OK(finger(m, "") == LUA_UI_OK);
        kit_touch(60, 120, true); kit_run(late ? 650 : 100); if (i == 4) { kit_state(KIT_INCOMING); feed(); } if (i == 5) lua_ui_pause(ui, true); kit_run(900); if (i == 5) { lua_ui_pause(ui, false); kit_run(900); }
        kit_touch(60, 120, false); kit_run(300); OK(!fault()); const char *want = late ? "abc" : "ac"; const bool ok = !strcmp(last_log, want); if (!ok) printf("  %s：要「%s」得「%s」\n", c[i].what, want, last_log); OK(ok);
        if (i < 5) { char all[20]; snprintf(all, sizeof all, "%sABC", want); OK(got((spot_t[]){{60, 120, 900}, {0}}, all)); } /* 抬手再按，新按钮照常 */
        close_ui(); kit_state(KIT_IDLE);
    }
}
/* ---- key() 里建的定时器，算在当时那一页头上 ---- */
static void t_key_owner(void)
{
#define PAGES "local n, p p = ui.pages{ start='a', a=function() n = ui.box{ w=9, h=9 } return ui.box{ n } end, b=function() return ui.box{ w=9, h=9 } end } "
    static const struct { const char *what, *mount, *want; } c[] = {
        {"之后", PAGES "go = function(k) if k == 'main' then ui.after(400, function() n:set{ w=20 } log('x')() end) else p:go('b', 'none') end end return p", ""},
        {"每隔", PAGES "go = function(k) if k == 'main' then ui.every(400, function() n:set{ w=20 } end) else p:go('b', 'left', 200) end end return p", ""},
        {"状态", PAGES "go = function(k) if k == 'main' then ui.watch('call.state', function() n:set{ w=20 } end) else p:go('b', 'none') end end return p", ""},
        {"没换页", PAGES "go = function(k) if k == 'main' then ui.after(400, function() n:set{ w=20 } log('x')() end) end end return p", "x"},
        {"换页之后才建", PAGES "go = function(k) if k ~= 'main' then p:go('b', 'left', 200) ui.after(400, function() log('y')() end) end end return p", "y"},
        {"先换页再建、直接换", PAGES "go = function(k) if k ~= 'main' then p:go('b', 'none') ui.after(400, function() log('y')() end) end end return p", "y"},
        {"没有页", "go = function(k) if k == 'main' then ui.after(400, function() log('z')() end) end end return ui.box{ w=9, h=9 }", "z"},
        {"页中页", "local n, p, q p = ui.pages{ start='a', a=function() n = ui.box{ w=9, h=9 } q = ui.pages{ start='c', c=function() return ui.box{ n } end } return ui.box{ q } end, b=function() return ui.box{ w=9, h=9 } end } go = function(k) if k == 'main' then ui.after(400, function() q:go('c') end) else p:go('b', 'none') end end return p", ""},
        {"并排两组页", PAGES "local q = ui.pages{ start='c', c=function() return ui.box{ w=9, h=9 } end } go = function(k) if k == 'main' then ui.after(400, function() log('w')() end) else p:go('b', 'none') end end return ui.box{ q, p }", "w"}};
    for (unsigned i = 0; i < sizeof c / sizeof *c; ++i) {
        char m[1200], *g; snprintf(m, sizeof m, "%s", c[i].mount); while ((g = strstr(m, "go = function(k)")) != NULL) memcpy(g, "K1 = function(k)", 16);
        char t[4096]; snprintf(t, sizeof t, "local K1\n" FINGER, m, "if e == 'tap' then K1(k) end"); before(); lua_ui_err_t e = open_text(t); if (!e) e = lua_ui_mount(ui, root, 320, 240); OK(e == LUA_UI_OK); if (e) printf("  %s\n", why); feed(); kit_run(48);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP); kit_run(100); if (strcmp(c[i].what, "没换页")) lua_ui_key(ui, LUA_UI_KEY_CALL, LUA_UI_KEY_TAP); kit_run(300); kit_state(KIT_INCOMING); feed(); kit_run(900);
        const bool ok = !fault() && !strcmp(last_log, c[i].want); if (!ok) printf("  %s：要「%s」得「%s」%s\n", c[i].what, c[i].want, last_log, fault() ? why : ""); OK(ok); close_ui(); kit_state(KIT_IDLE);
    }
}

static void t_open_fail_cleanup(void) /* 打开失败时，顶层创建的 saver/定时器/时间线必须全部清理，不能 UAF 或落盘 */
{
    /* 1. 顶层 ui.save + 非法清单：推进超过 SAVE_MS(3000ms) 不能 UAF、不能回调 host.save、不留定时器 */
    before();
    const int timers0 = timer_count();
    saves = 0;
    OK(open_text("ui.save('coins', 42)\nreturn {}") == LUA_UI_BAD_MANIFEST);
    OK(!ui);
    OK(timer_count() == timers0);
    kit_run(3500);
    OK(saves == 0);
    close_ui();

    /* 2. 顶层 ui.save + 顶层运行时报错 */
    before();
    saves = 0;
    OK(open_text("ui.save('coins', 7)\nerror('boom')") == LUA_UI_SCRIPT);
    OK(!ui);
    OK(timer_count() == timers0);
    kit_run(3500);
    OK(saves == 0);
    close_ui();

    /* 3. 顶层 ui.after / ui.every + 非法清单：推进定时器不能 UAF、不漏资源 */
    before();
    OK(open_text("ui.after(50, function() end)\nui.every(50, function() end)\nreturn {}") == LUA_UI_BAD_MANIFEST);
    OK(!ui);
    OK(timer_count() == timers0);
    kit_run(200);
    close_ui();

    /* 4. 顶层 ui.timeline 失败路径：资源与 LVGL timeline 不漏 */
    before();
    OK(open_text("ui.timeline({ { ui.box{} } })\nreturn {}") == LUA_UI_SCRIPT);
    OK(!ui);
    OK(timer_count() == timers0);
    close_ui();

    /* 5. 顶层 ui.save + 合法脚本：正常挂载后仍按期保存 */
    before();
    saves = 0;
    OK(open_text("ui.save('coins', 99)\nreturn { api=1, id='t', name='t', mount=function(ui) return ui.box{} end }") == LUA_UI_OK);
    OK(ui && lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK);
    kit_run(3500);
    OK(saves == 1);
    OK(fault() == LUA_UI_OK);
    close_ui();

    /* 6. 顶层 ui.after / ui.every + 合法脚本：未 mount 前推进 timer 不得提前触发，mount 后正常执行 */
    before();
    OK(open_text("local a, e = 0, 0\n"
                 "ui.after(50, function() a = a + 1 print('a=' .. a .. ',e=' .. e) end)\n"
                 "ui.every(50, function() e = e + 1 print('a=' .. a .. ',e=' .. e) end)\n"
                 "return { api=1, id='t', name='t', mount=function(ui) return ui.box{} end }") == LUA_UI_OK);
    OK(ui != NULL);
    kit_run(200);
    OK(!last_log[0]);
    OK(lua_ui_mount(ui, root, 320, 240) == LUA_UI_OK);
    kit_run(200);
    OK(strstr(last_log, "a=1,e=") != NULL && strcmp(last_log, "a=1,e=0") != 0);
    OK(fault() == LUA_UI_OK);
    close_ui();
}

static void t_page_line_gap(void) /* 分页文本负行距：lh == 0 不除零，lh < 0 不出负高度或正向错滚，动态改回照常翻页 */
{
    const int32_t fh = lv_font_get_line_height(kit_font(16, false));
    const int32_t bad_gaps[] = {-fh, -fh - 1, -100};
    for (unsigned i = 0; i < sizeof bad_gaps / sizeof *bad_gaps; ++i) {
        char s[1024];
        snprintf(s, sizeof s,
                 "mount=function(ui) return ui.box{ w=120, h=200, "
                 "ui.text{ 'line1 line2 line3 line4 line5 line6 line7 line8 line9 line10 line11 line12', "
                 "w=100, lines=2, page_ms=500, line_gap=%d } } end",
                 (int)bad_gaps[i]);
        before();
        const int timers0 = timer_count();
        OK(run_text(s) == LUA_UI_OK);
        feed();
        kit_run(1600);
        OK(fault() == LUA_UI_OK);
        lv_obj_t *box = lv_obj_get_child(lv_obj_get_child(root, 0), 0);
        lv_obj_t *paged = lv_obj_get_child(box, 0);
        lv_obj_t *label = lv_obj_get_child(paged, 0);
        OK(paged && label);
        if (paged && label) {
            OK(lv_obj_get_style_height(paged, 0) >= 0);
            OK(lv_obj_get_y(label) == 0);
        }
        OK(timer_count() == timers0 + 1); /* 仅 ui->worker，锁死 n->pager == NULL */
        close_ui();
        OK(timer_count() == timers0);
    }

    /* 最小合法正行距 lh == 1，及空字符串 */
    for (int empty = 0; empty < 2; ++empty) {
        char s[1024];
        snprintf(s, sizeof s,
                 "mount=function(ui) return ui.box{ w=120, h=200, "
                 "ui.text{ '%s', w=100, lines=2, page_ms=500, line_gap=%d } } end",
                 empty ? "" : "word1 word2 word3 word4 word5 word6 word7 word8 word9 word10",
                 (int)(-fh + 1));
        before();
        OK(run_text(s) == LUA_UI_OK);
        feed();
        kit_run(1200);
        OK(fault() == LUA_UI_OK);
        lv_obj_t *paged = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0);
        lv_obj_t *label = lv_obj_get_child(paged, 0);
        OK(paged && label);
        if (paged && label) {
            OK(lv_obj_get_style_height(paged, 0) >= 0);
            OK(lv_obj_get_y(label) <= 0);
        }
        close_ui();
    }

    /* 动态切换：正常翻页 -> 负行距停止并归零 -> 恢复正常继续翻页 */
    {
        char s[1200];
        snprintf(s, sizeof s,
                 "mount=function(ui) local t = ui.text{ 'word1 word2 word3 word4 word5 word6 word7 word8 word9 word10 word11 word12', "
                 "w=90, lines=2, page_ms=500 } "
                 "ui.after(600, function() t:set{ line_gap=%d } end) "
                 "ui.after(1200, function() t:set{ line_gap=-100 } end) "
                 "ui.after(1800, function() t:set{ line_gap=0 } end) "
                 "return ui.box{ w=120, h=200, t } end",
                 (int)(-fh));
        before();
        OK(run_text(s) == LUA_UI_OK);
        feed();
        lv_obj_t *paged = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0);
        lv_obj_t *label = lv_obj_get_child(paged, 0);
        kit_run(560);
        OK(paged && label && lv_obj_get_y(label) < 0); /* 正常已翻页 */
        kit_run(300);
        OK(paged && label && lv_obj_get_y(label) == 0); /* lh == 0 归零停翻页 */
        kit_run(600);
        OK(paged && label && lv_obj_get_y(label) == 0); /* lh < 0 归零停翻页 */
        kit_run(1100);
        OK(paged && label && lv_obj_get_y(label) < 0); /* 恢复 line_gap=0 后照常翻页 */
        OK(fault() == LUA_UI_OK);
        close_ui();
    }

    /* 非分页 lines 限制遇负行距：max_height 不为负 */
    before();
    OK(run_text("mount=function(ui) return ui.box{ w=120, h=200, ui.text{ 'a b c d e f g h i j k', w=90, lines=3, line_gap=-100 } } end") == LUA_UI_OK);
    feed();
    kit_run(100);
    lv_obj_t *plain = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(root, 0), 0), 0);
    OK(plain && lv_obj_get_style_max_height(plain, 0) >= 0);
    OK(fault() == LUA_UI_OK);
    close_ui();
}

/* 残留 rescue 不误杀新脚本、ui.mmss 负数钳位、绑定初值 nil->false 不跳过更新 */
static void t_stale_rescue_and_edges(void)
{
    /* 1. 内置界面上触发 ui_switch_rescue 后未经过 tick，立即 ui_switch_to_lua 必须成功 */
    before();
    const lua_ui_host_t h = host();
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    OK(s && c_up == 1);
    ui_switch_rescue(s);
    OK(show(s, &h, "mount=function(ui) return ui.box{ w=40, h=40 } end") == LUA_UI_OK);
    OK(ui_switch_lua_active(s));
    spin(s, 32);
    OK(ui_switch_lua_active(s));
    ui_switch_destroy(s);
    close_ui();

    /* 2. mount 阶段被 rescue 打断后，不经过 tick 立刻再次加载健康脚本必须成功 */
    before();
    lua_ui_host_t hr = host();
    hr.now_us = rescue_clock;
    s = rescue_target = ui_switch_create(root, 320, 240, &c_face);
    rescue_in = 40;
    OK(show(s, &hr, "mount=function(ui) local n = 0 for i = 1, 100000 do n = n + 1 end return ui.box{} end") == LUA_UI_ABORTED);
    rescue_in = 0;
    OK(show(s, &hr, "mount=function(ui) return ui.box{ w=40, h=40 } end") == LUA_UI_OK);
    OK(ui_switch_lua_active(s));
    ui_switch_destroy(s);
    close_ui();

    /* 3. ui.mmss 负数（含 INT64_MIN）钳位为 00:00，非负数正常格式 */
    before();
    OK(run_text(
        "mount=function(ui) "
        "assert(ui.mmss(0) == '00:00', ui.mmss(0)) "
        "assert(ui.mmss(65) == '01:05', ui.mmss(65)) "
        "assert(ui.mmss(59999) == '999:59', ui.mmss(59999)) "
        "assert(ui.mmss(-1) == '00:00', ui.mmss(-1)) "
        "assert(ui.mmss(-65) == '00:00', ui.mmss(-65)) "
        "assert(ui.mmss(-0x7fffffffffffffff - 1) == '00:00', ui.mmss(-0x7fffffffffffffff - 1)) "
        "return ui.box{} end") == LUA_UI_OK);
    close_ui();

    /* 4. 绑定初值返回 nil 后再变为 false，不得因哨兵与 false 混淆而跳过更新 */
    before();
    kit_state(KIT_IDLE);
    kit_snap()->muted = 0;
    kit_bump();
    OK(run_text(
        "uses={ states={ 'muted' } }, "
        "mount=function(ui) "
        "local b = ui.box{ w=60, h=30, hidden=true, ui.text{ 'shown' } } "
        "ui.after(60, function() "
        "  b:set{ hidden=ui.bind('muted', function(m) if m then return false end end) } "
        "end) "
        "return ui.box{ w='fill', h='fill', b } end") == LUA_UI_OK);
    feed();
    kit_run(120);
    OK(!showing(root, "=shown")); /* 初始 muted=false -> 绑定返回 nil -> 保持 hidden=true */
    kit_snap()->muted = 1;
    kit_bump();
    feed();
    kit_run(120);
    OK(showing(root, "=shown")); /* muted=true -> 绑定返回 false -> 必须显现 */
    close_ui();

    /* 5. P1-1: 活跃脚本态触发 ui_switch_rescue 后、未 tick 前调用 ui_switch_to_lua 失败路径，下一拍必须仍退回内置界面 */
    before();
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(s && c_up == 1);
    OK(show(s, &h, "mount=function(ui) return ui.box{ w=40, h=40 } end") == LUA_UI_OK);
    OK(ui_switch_lua_active(s) && c_up == 0);
    {
        const uint32_t fb0 = ui_switch_report(s).fallbacks;
        ui_switch_rescue(s);
        OK(ui_switch_to_lua(s, &h, "", 0, "bad.lua") == LUA_UI_BAD_SOURCE);
        OK(show(s, &h, "mount=function(ui) error('boom') end") != LUA_UI_OK);
        OK(ui_switch_lua_active(s));
        ui_switch_tick(s);
        OK(!ui_switch_lua_active(s) && c_up == 1);
        OK(ui_switch_report(s).reason == LUA_UI_ABORTED && ui_switch_report(s).fallbacks == fb0 + 1);
    }
    ui_switch_destroy(s);
    close_ui();

    /* 6. P1-1: 活跃脚本态触发 ui_switch_rescue 后、未 tick 前调用 ui_switch_to_lua 正常脚本路径，不得吞掉救援 */
    before();
    s = ui_switch_create(root, 320, 240, &c_face);
    OK(s && c_up == 1);
    OK(show(s, &h, "mount=function(ui) return ui.box{ w=40, h=40 } end") == LUA_UI_OK);
    OK(ui_switch_lua_active(s) && c_up == 0);
    {
        const uint32_t fb0 = ui_switch_report(s).fallbacks;
        ui_switch_rescue(s);
        OK(show(s, &h, "mount=function(ui) return ui.box{ w=80, h=80, bg='#0f0' } end") == LUA_UI_ABORTED);
        ui_switch_tick(s);
        OK(!ui_switch_lua_active(s) && c_up == 1);
        OK(ui_switch_report(s).reason == LUA_UI_ABORTED && ui_switch_report(s).fallbacks == fb0 + 1);
        /* 退回内置界面后（!s->lua && !s->dead），再次加载正常脚本仍可恢复 */
        OK(show(s, &h, "mount=function(ui) return ui.box{ w=40, h=40 } end") == LUA_UI_OK);
        spin(s, 32);
        OK(ui_switch_lua_active(s) && c_up == 0);
    }
    ui_switch_destroy(s);
    close_ui();

    /* 7. P1-2: lu_refresh 中 nil->nil 刷新后立刻创建 ui.after，再切回 false 并触发定时器，注册表槽位零冲突 */
    before();
    kit_state(KIT_IDLE);
    kit_snap()->muted = 0;
    kit_snap()->volume_percent = 50;
    kit_bump();
    OK(run_text(
        "mount=function(ui) "
        "  local b = ui.box{ w=60, h=30, hidden=ui.bind({ 'muted', 'volume_percent' }, function(m) if m then return false end end), ui.text{ 'slot_a' } } "
        "  return ui.box{ w='fill', h='fill', b } "
        "end, "
        "update=function(ui) "
        "  if ui.state.volume_percent == 51 and not ui.state.muted then "
        "    ui.after(120, function() print('after_nil_nil_ok') end) "
        "  end "
        "end") == LUA_UI_OK);
    feed();
    kit_run(32);
    /* nil -> nil 刷新并在紧随其后的 update 中立刻 luaL_ref 分配 ui.after 回调 */
    kit_snap()->volume_percent = 51;
    kit_bump();
    feed();
    kit_run(32);
    /* 在定时器触发前让绑定由 nil -> false，若槽位复用了 r->last_ref 将覆写 ui.after 回调 */
    kit_snap()->muted = 1;
    kit_bump();
    feed();
    kit_run(160);
    OK(fault() == LUA_UI_OK);
    OK(showing(root, "=slot_a"));
    OK(!strcmp(last_log, "after_nil_nil_ok"));
    close_ui();

    /* 8. P1-2: lu_refresh 中 false->nil 刷新后立刻创建 ui.after，再切回 false 并触发定时器，注册表槽位零冲突 */
    before();
    kit_state(KIT_IDLE);
    kit_snap()->muted = 1;
    kit_bump();
    OK(run_text(
        "mount=function(ui) "
        "  local b = ui.box{ w=60, h=30, hidden=ui.bind('muted', function(m) if m then return false end end), ui.text{ 'slot_b' } } "
        "  return ui.box{ w='fill', h='fill', b } "
        "end, "
        "update=function(ui) "
        "  if not ui.state.muted then "
        "    ui.after(120, function() print('after_false_nil_ok') end) "
        "  end "
        "end") == LUA_UI_OK);
    feed();
    kit_run(32);
    OK(showing(root, "=slot_b"));
    /* false -> nil 刷新并在紧随其后的 update 中立刻创建 ui.after */
    kit_snap()->muted = 0;
    kit_bump();
    feed();
    kit_run(32);
    /* 定时器触发前再切回 false，不得覆写定时器回调 */
    kit_snap()->muted = 1;
    kit_bump();
    feed();
    kit_run(160);
    OK(fault() == LUA_UI_OK);
    OK(showing(root, "=slot_b"));
    OK(!strcmp(last_log, "after_false_nil_ok"));
    close_ui();
}

/* 压测加固：高频开闭循环、极端 UTF-8/空文本、长列表重建、连续异常风暴 0 泄漏恢复 */
static void t_stress_hardening(void)
{
    /* 1. 高频开闭循环（覆盖 320x240 / 320x480 / 480x480）零泄漏 */
    static const struct { int w, h; } sizes[] = {{320, 240}, {320, 480}, {480, 480}};
    static const char cycle_src[] =
        "return { api=1, id='cyc', name='cyc', uses={ states={ 'muted', 'clock.valid' } }, "
        "mount=function(ui) "
        "  local n = ui.load('cyc_n', 0) "
        "  ui.save('cyc_n', n + 1) "
        "  local p = ui.pages{ start='a', "
        "    a=function() return ui.box{ w='fill', h='fill', flex='column', "
        "      ui.text{ ui.bind('muted', function(m) return m and 'M' or 'O' end), lines=2, page_ms=600 }, "
        "      ui.arc{ w=ui.dp(60), h=ui.dp(60), value=0.6 } } end, "
        "    b=function() return ui.box{ w='fill', h='fill', ui.text{ 'B' } } end } "
        "  ui.after(60, function() p:go('b', 'fade', 120) end) "
        "  return p "
        "end }";
    uint32_t heap_after_warmup = 0;
    for (int i = 0; i < 60; ++i) {
        before();
        const size_t base = live;
        const int timers0 = timer_count();
        const uint32_t anims0 = lv_anim_count_running();
        const lua_ui_host_t h = full_host();
        OK(lua_ui_open(&ui, &h, cycle_src, strlen(cycle_src), "cyc.lua", why, sizeof why) == LUA_UI_OK);
        const int idx = i % 3;
        OK(lua_ui_mount(ui, root, sizes[idx].w, sizes[idx].h) == LUA_UI_OK);
        feed();
        kit_run(100);
        kit_snap()->muted = (uint8_t)(i & 1);
        kit_bump();
        feed();
        kit_run(80);
        OK(fault() == LUA_UI_OK);
        close_ui();
        OK(live == base && timer_count() == timers0 && lv_anim_count_running() == anims0);
        if (i == 10) heap_after_warmup = kit_stats().mem_used;
        if (i == 59) OK(kit_stats().mem_used == heap_after_warmup);
    }

    /* 2. 极端 UTF-8 / 截断字节 / 嵌入 NUL / 空文本与 3000 字节长文本往返切换 */
    before();
    OK(run_text(
        "mount=function(ui) "
        "  local half = string.sub('你好世界', 1, 2) "
        "  local cont = string.char(0x80, 0x80, 0xF0, 0x9F) "
        "  local nul = 'abc' .. string.char(0) .. 'def' "
        "  local emoji = utf8.char(0x1F600) .. '，。（）【】HelloWorld1234567890' "
        "  assert(utf8.len('') == 0 and utf8.sub('', 1, 1) == '') "
        "  assert(utf8.len(half) >= 1 and utf8.sub(half, 1, 1) == half) "
        "  assert(utf8.sub('你好世界', -2, -1) == '世界') "
        "  local t = ui.text{ string.rep(emoji, 30), w=140, lines=2, page_ms=500 } "
        "  ui.after(60, function() t:set{ '' } end) "
        "  ui.after(120, function() t:set{ half .. cont } end) "
        "  ui.after(180, function() t:set{ nul } end) "
        "  ui.after(240, function() t:set{ string.rep('中文标点，测试！', 80) } end) "
        "  ui.after(300, function() t:set{ '' } end) "
        "  return ui.box{ w='fill', h='fill', t } "
        "end") == LUA_UI_OK);
    feed();
    kit_run(600);
    OK(fault() == LUA_UI_OK);
    close_ui();

    /* 3. 长列表反复清空重建（120 节点 x 8 轮，不超 400 节点上限、0 泄漏） */
    before();
    OK(run_text(
        "mount=function(ui) "
        "  local list = ui.box{ w='fill', h='fill', flex='column', scroll='y', gap=2 } "
        "  local round = 0 "
        "  local function rebuild() "
        "    list:clear() "
        "    round = round + 1 "
        "    for i = 1, 60 do "
        "      list:add(ui.box{ w='fill', h=20, on_tap=function() end, ui.text{ 'R' .. round .. '-' .. i, lines=1 } }) "
        "    end "
        "  end "
        "  for k = 0, 7 do ui.after(k * 60, rebuild) end "
        "  return list "
        "end") == LUA_UI_OK);
    feed();
    kit_run(900);
    OK(fault() == LUA_UI_OK);
    OK(lua_ui_stats(ui).nodes <= 125);
    close_ui();

    /* 4. 连续配额耗尽/超时/递归爆栈/节点超限风暴后 0 泄漏恢复 */
    static const struct { const char *src; lua_ui_err_t want; uint32_t step; } storm[] = {
        {"return { api=1, id='s1', name='s1', mount=function(ui) local function f(n) return n + f(n + 1) end f(1) return ui.box{} end }", LUA_UI_MEMORY, 0},
        {"return { api=1, id='s2', name='s2', mount=function(ui) ui.after(50, function() local function f(n) return n + f(n + 1) end f(1) end) return ui.box{} end }", LUA_UI_MEMORY, 0},
        {"return { api=1, id='s3', name='s3', mount=function(ui) local function cmp() table.sort({1,2}, cmp) return false end table.sort({1,2}, cmp) return ui.box{} end }", LUA_UI_SCRIPT, 0},
        {"return { api=1, id='s4', name='s4', mount=function(ui) local t = {} while true do t[#t+1] = string.rep('X', 2048) end end }", LUA_UI_MEMORY, 0},
        {"return { api=1, id='s5', name='s5', mount=function(ui) ui.after(50, function() while true do end end) return ui.box{} end }", LUA_UI_STEPS, 0},
        {"return { api=1, id='s6', name='s6', mount=function(ui) ui.after(50, function() while true do end end) return ui.box{} end }", LUA_UI_TIME, 1000},
        {"return { api=1, id='s7', name='s7', mount=function(ui) local t, e = {}, {} for i = 1, 401 do t[i] = ui.box(e) end return ui.box(t) end }", LUA_UI_NODES, 0},
    };
    before();
    lua_ui_host_t hs = full_host();
    hs.now_us = clock_us;
    ui_switch_t *sw = ui_switch_create(root, 320, 240, &c_face);
    spin(sw, 64);
    const size_t base = live;
    const int timers0 = timer_count();
    const uint32_t anims0 = lv_anim_count_running();
    uint32_t storm_heap = 0;
    for (int round = 0; round < 3; ++round) {
        for (size_t i = 0; i < sizeof storm / sizeof *storm; ++i) {
            us_step = 0;
            lua_ui_err_t e = ui_switch_to_lua(sw, &hs, storm[i].src, strlen(storm[i].src), "storm.lua");
            if (e == LUA_UI_OK) {
                us_step = storm[i].step;
                for (int k = 0; k < 20 && ui_switch_lua_active(sw); ++k) spin(sw, 16);
                e = ui_switch_report(sw).reason;
            }
            us_step = 0;
            const bool ok_err = (e == storm[i].want) ||
                                (storm[i].want == LUA_UI_NODES && e == LUA_UI_MEMORY);
            if (!ok_err) printf("  storm[%zu] got %s want %s (%s)\n", i, lua_ui_err_name(e), lua_ui_err_name(storm[i].want), ui_switch_report(sw).message);
            OK(ok_err);
            OK(!ui_switch_lua_active(sw) && c_up == 1);
            OK(live == base && timer_count() == timers0 && lv_anim_count_running() == anims0);
        }
        /* 每轮风暴后立刻切回健康脚本必须 100% 可用 */
        OK(show(sw, &hs, "mount=function(ui) return ui.box{ w='fill', h='fill', ui.text{ 'OK' } } end") == LUA_UI_OK);
        spin(sw, 64);
        OK(ui_switch_lua_active(sw) && showing(root, "=OK"));
        ui_switch_to_c(sw, NULL);
        OK(live == base && timer_count() == timers0 && lv_anim_count_running() == anims0);
        if (round == 0) storm_heap = kit_stats().mem_used;
        if (round == 2) OK(kit_stats().mem_used == storm_heap);
    }
    ui_switch_destroy(sw);
    close_ui();
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } all[] = {{"sandbox_names", t_sandbox_names}, {"sandbox_io_open", t_sandbox_io_open}, {"sandbox_bytecode", t_sandbox_bytecode}, {"sandbox_c_loops", t_sandbox_c_loops}, {"sandbox_recursion", t_sandbox_recursion}, {"manifest", t_manifest}, {"undeclared", t_undeclared},
        {"replace_pixels", t_replace_pixels},
        {"loop_everywhere", t_loop_everywhere}, {"time_limit", t_time_limit}, {"memory", t_memory}, {"memory_slow_leak", t_memory_slow_leak}, {"nodes", t_nodes}, {"charge_covers_lvgl", t_charge_covers_lvgl}, {"action_needs_hand", t_action_needs_hand}, {"action_tap", t_action_tap}, {"stale_generation", t_stale_generation}, {"keys", t_keys}, {"key_declared", t_keys_declared}, {"key_old_names", t_key_old_names},
        {"examples", t_examples}, {"example_water", t_example_water}, {"example_focus", t_example_focus}, {"example_habits", t_example_habits}, {"example_faults", t_example_faults}, {"slide_in", t_slide_in}, {"slide_scroll", t_slide_scroll}, {"slide_gone", t_slide_gone}, {"key_owner", t_key_owner}, {"errors", t_errors}, {"unmount_midway", t_unmount_midway}, {"remove_in_callback", t_remove_in_callback}, {"no_idle_redraw", t_no_idle_redraw}, {"save", t_save}, {"rig_pose", t_rig_pose}, {"uptime_and_at", t_uptime_and_at}, {"switch_in_call", t_switch_in_call}, {"switch_faults", t_switch_faults}, {"rescue", t_rescue}, {"rescue_thread", t_rescue_thread}, {"clip", t_clip}, {"cover_call", t_cover_call}, {"first_touch", t_first_touch}, {"cover_setup", t_cover_setup}, {"globals", t_globals}, {"shape_memory", t_shape_memory}, {"release_owed", t_release_owed}, {"release_unload", t_release_unload}, {"release_ai", t_release_ai}, {"release_busy", t_release_busy}, {"rotate_sign", t_rotate_sign}, {"radius_huge", t_radius_huge}, {"default_heap", t_default_heap}, {"layer_memory", t_layer_memory}, {"from_percent", t_from_percent}, {"extremes", t_extremes}, {"out_of_range", t_out_of_range}, {"extreme_shapes", t_extreme_shapes}, {"timeline_keeps", t_timeline_keeps}, {"not_a_table", t_not_a_table}, {"picture_swap", t_picture_swap}, {"steep_edges", t_steep_edges}, {"stroke_budget", t_stroke_budget}, {"sprite_rows", t_sprite_rows}, {"print_nothing", t_print_nothing}, {"number_edges", t_number_edges}, {"nesting", t_nesting}, {"nesting_pages", t_nesting_pages}, {"format_strict", t_format_strict}, {"owner_gone", t_owner_gone}, {"scale_far", t_scale_far}, {"grad_pair", t_grad_pair}, {"thin_font", t_thin_font}, {"switch_nulls", t_switch_nulls}, {"switch_nested", t_switch_nested}, {"fuzz", t_fuzz}, {"scroll", t_scroll}, {"sprite_cells", t_sprite_cells}, {"release_plain", t_release_plain}, {"no_return", t_no_return}, {"encoding", t_encoding}, {"unknown_member", t_unknown_member}, {"long_names", t_long_names}, {"every_steady", t_every_steady}, {"every_late", t_every_late}, {"every_stop", t_every_stop}, {"seconds", t_seconds}, {"open_fail_cleanup", t_open_fail_cleanup}, {"page_line_gap", t_page_line_gap}, {"stale_rescue_and_edges", t_stale_rescue_and_edges}, {"stress_hardening", t_stress_hardening}};
    setvbuf(stdout, NULL, _IOLBF, 0); kit_open(320, 240); int ran = 0, part = 0, parts = 1; if (getenv("PART")) sscanf(getenv("PART"), "%d/%d", &part, &parts); /* PART=0/6：只跑其中一份，几份可以同时跑 */
    for (unsigned i = 0; i < sizeof all / sizeof *all; ++i) { if ((argc > 1 && strncmp(all[i].name, argv[1], strlen(argv[1]))) || (int)(i % (unsigned)parts) != part) continue; now_case = all[i].name; const int was = bad; kit_state(KIT_IDLE); all[i].fn(); printf("%s %s\n", bad == was ? "通过" : "失败", now_case); ++ran; }
    printf("%d 个用例，%d 项检查，%d 项不对\n", ran, checks, bad); return bad ? 1 : ran ? 0 : 2;
}
