// SPDX-License-Identifier: MIT
/* 无触摸板卡按键走框（焦点导航）主机回归测试。不使用 assert()，Release(-DNDEBUG) 下全部检查照常生效。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kit.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/ui_switch.h"

static int bad, checks;
static const char *now_case = "";
#define OK(x) do { ++checks; if (!(x)) { ++bad; printf("  不对 %s:%d  %s\n", now_case, __LINE__, #x); } } while (0)

static size_t live;
static char last_log[256];
static char log_seq[1024];
static char why[256];

static void *count_alloc(void *c, void *p, size_t n)
{
    (void)c;
    size_t *b = p ? (size_t *)p - 2 : NULL;
    const size_t old = b ? *b : 0;
    if (!n) {
        if (b) { live -= old; free(b); }
        return NULL;
    }
    size_t *q = realloc(b, n + 16);
    if (!q) return NULL;
    live += n - old;
    *q = n;
    return q + 2;
}

static const lv_font_t *font_cb(void *c, lua_ui_font_t k, int px)
{
    (void)c;
    return kit_font(px, k == LUA_UI_FONT_BOLD || k == LUA_UI_FONT_NUM_BOLD);
}

static void log_cb(void *c, const char *s)
{
    (void)c;
    snprintf(last_log, sizeof last_log, "%s", s);
    const size_t have = strlen(log_seq), add = strlen(s);
    if (have + add + 2 < sizeof log_seq) {
        memcpy(log_seq + have, s, add);
        log_seq[have + add] = '|';
        log_seq[have + add + 1] = 0;
    }
}

static lua_ui_host_t make_host(bool touch, uint32_t keys)
{
    return (lua_ui_host_t){
        .font = font_cb,
        .alloc = count_alloc,
        .log = log_cb,
        .touch = touch,
        .keys = keys,
        .full = LUA_UI_FULL_YES,
    };
}

static lv_obj_t *root;
static lua_ui_t *ui;
static size_t live0;
static uint32_t anims0;

static void before(void)
{
    kit_state(KIT_IDLE);
    kit_touch(0, 0, false);
    kit_run(32);
    root = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, 320, 240);
    live0 = live;
    anims0 = lv_anim_count_running();
    last_log[0] = 0;
    log_seq[0] = 0;
    why[0] = 0;
}

static void after(void)
{
    if (ui) {
        OK(lua_ui_close(ui));
        ui = NULL;
    }
    if (root) {
        lv_obj_delete(root);
        root = NULL;
    }
    OK(live == live0);
    OK(lv_anim_count_running() == anims0);
    kit_run(32);
}

static xiaotai_ui_snapshot_t snap(void)
{
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    xiaotai_ui_snapshot(&s);
    return s;
}

static void feed(void)
{
    const xiaotai_ui_snapshot_t s = snap();
    lua_ui_update(ui, &s);
}

static lua_ui_err_t mount_src(const lua_ui_host_t *h, const char *src)
{
    lua_ui_err_t e = lua_ui_open(&ui, h, src, strlen(src), "focus.lua", why, sizeof why);
    if (e) return e;
    e = lua_ui_mount(ui, root, 320, 240);
    if (!e) feed();
    const char *m = "";
    lua_ui_fault(ui, &m);
    snprintf(why, sizeof why, "%s", m);
    return e;
}

static lv_obj_t *find_focused(lv_obj_t *o, int *count)
{
    if (!o) return NULL;
    lv_obj_t *found = NULL;
    if (lv_obj_has_state(o, LV_STATE_FOCUSED)) {
        ++*count;
        found = o;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); ++i) {
        lv_obj_t *c = find_focused(lv_obj_get_child(o, (int32_t)i), count);
        if (c && !found) found = c;
    }
    return found;
}

static lv_obj_t *find_label_parent(lv_obj_t *o, const char *text)
{
    if (!o) return NULL;
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text))
        return lv_obj_get_parent(o);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); ++i) {
        lv_obj_t *c = find_label_parent(lv_obj_get_child(o, (int32_t)i), text);
        if (c) return c;
    }
    return NULL;
}

static bool focused_is(const char *label_text)
{
    int count = 0;
    lv_obj_t *f = find_focused(root, &count);
    if (!label_text) return count == 0 && f == NULL;
    lv_obj_t *want = find_label_parent(root, label_text);
    return count == 1 && f != NULL && want != NULL && f == want &&
           lv_obj_get_style_outline_width(f, LV_PART_MAIN) > 0 &&
           lv_obj_get_style_outline_opa(f, LV_PART_MAIN) > LV_OPA_MIN;
}

static int c_up;
static bool c_mount(lv_obj_t *r, int w, int h) { (void)r; (void)w; (void)h; ++c_up; return true; }
static void c_update(const xiaotai_ui_snapshot_t *n, const xiaotai_ui_snapshot_t *p) { (void)n; (void)p; }
static void c_unmount(void) { --c_up; }
static const ui_face_t c_face = {"builtin", c_mount, c_update, c_unmount};

static void spin(ui_switch_t *s, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 16) {
        kit_run(16);
        ui_switch_tick(s);
    }
}

/* 1. 无触摸 + 声明按键：初始聚焦首按钮、循环移焦、像素高亮、触发 on_tap 与契约动作 */
static void t_basic_ring_and_click(void)
{
    static const char src[] =
        "return { api=1, id='f', name='f', uses={ actions={'answer','reject'} }, "
        "mount=function(ui) return ui.box{ w='fill', h='fill', bg='#ffffff', flex='row', justify='evenly', items='center', "
        "  ui.box{ w=60, h=40, bg='#222222', on_tap=function() print('B1') end, ui.text{ 'B1', color='#ffffff' } }, "
        "  ui.box{ w=60, h=40, bg='#222222', on_tap='answer', ui.text{ 'B2', color='#ffffff' } }, "
        "  ui.box{ w=60, h=40, bg='#222222', on_tap=function() print('B3') end, ui.text{ 'B3', color='#ffffff' } }, "
        "} end }";
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    kit_state(KIT_INCOMING);
    OK(mount_src(&h, src) == LUA_UI_OK);
    kit_run(64);
    OK(focused_is("B1"));

    /* 验证焦点框确实画到屏幕像素（在 B1 外框上存在非白色/非底色高亮像素） */
    lv_obj_t *b1 = find_label_parent(root, "B1");
    OK(b1 != NULL);
    if (b1) {
        lv_area_t a;
        lv_obj_get_coords(b1, &a);
        bool saw_ring = false;
        for (int x = a.x1 - 4; x <= a.x2 + 4 && !saw_ring; ++x) {
            if (kit_pixel(x, a.y1 - 2) != 0xffff && kit_pixel(x, a.y1 - 2) != 0x2104) saw_ring = true;
            if (kit_pixel(x, a.y2 + 2) != 0xffff && kit_pixel(x, a.y2 + 2) != 0x2104) saw_ring = true;
        }
        OK(saw_ring);
    }

    /* 主键点击当前焦点 B1 */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "B1"));

    /* vol_down 依次循环：B1 -> B2 -> B3 -> B1 */
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B2"));
    const unsigned posts = kit_posts();
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ANSWER && kit_last_post().generation == 21);

    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B3"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "B3"));

    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B1"));

    /* vol_up 反向循环：B1 -> B3 -> B2 -> B1 */
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
    OK(focused_is("B3"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
    OK(focused_is("B2"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
    OK(focused_is("B1"));

    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();
}

/* 2. 跳过隐藏与禁用按钮（hidden、:show(false)、on_tap=false、LV_STATE_DISABLED、父容器隐藏） */
static void t_skip_hidden_and_disabled(void)
{
    static const char src[] =
        "return { api=1, id='f', name='f', mount=function(ui) "
        "  local b1, b2, b3, b4, grp "
        "  b1 = ui.box{ w=50, h=30, hidden=true, on_tap=function() print('B1') end, ui.text{ 'B1' } } "
        "  b2 = ui.box{ w=50, h=30, on_tap=function() print('B2') end, ui.text{ 'B2' } } "
        "  b3 = ui.box{ w=50, h=30, on_tap=function() print('B3') end, ui.text{ 'B3' } } "
        "  b4 = ui.box{ w=50, h=30, on_tap=function() print('B4') b4:show(false) end, ui.text{ 'B4' } } "
        "  grp = ui.box{ hidden=true, ui.box{ w=50, h=30, on_tap=function() print('BG') end, ui.text{ 'BG' } } } "
        "  ui.after(200, function() b2:set{ on_tap=false } end) "
        "  return ui.box{ w='fill', h='fill', flex='row', b1, b2, b3, b4, grp } "
        "end }";
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    OK(mount_src(&h, src) == LUA_UI_OK);
    kit_run(32);

    /* B1 隐藏 -> 初始聚焦 B2 */
    OK(focused_is("B2"));

    /* 对 B3 加 LV_STATE_DISABLED -> 移焦跳过 B3 和隐藏父容器里的 BG，直接到 B4 */
    lv_obj_t *b3 = find_label_parent(root, "B3");
    OK(b3 != NULL);
    if (b3) lv_obj_add_state(b3, LV_STATE_DISABLED);

    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B4"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B2"));

    /* 恢复 B3，移到 B4 并点击；B4 在回调里把自己藏掉，焦点安全转移 */
    if (b3) lv_obj_remove_state(b3, LV_STATE_DISABLED);
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B3"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B4"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "B4"));
    OK(focused_is("B2"));

    /* 200ms 定时器把 B2 的 on_tap 置为 false（禁用）-> 焦点自动移到唯一可用的 B3 */
    kit_run(240);
    OK(focused_is("B3"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "B3"));

    /* 把 B3 也禁用 -> 无可用按钮，焦点安全置空，再按键无崩溃无触发 */
    if (b3) lv_obj_add_state(b3, LV_STATE_DISABLED);
    last_log[0] = 0;
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is(NULL));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!last_log[0]);

    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();
}

/* 3. 单键板（仅声明 main）与 aux 键、无 main 时回退 call 激活 */
static void t_key_layouts(void)
{
    static const char src[] =
        "return { api=1, id='f', name='f', mount=function(ui) return ui.box{ w='fill', h='fill', flex='row', "
        "  ui.box{ w=60, h=40, on_tap=function() print('A') end, ui.text{ 'A' } }, "
        "  ui.box{ w=60, h=40, on_tap=function() print('B') end, ui.text{ 'B' } }, "
        "} end }";

    /* 单键 main：double 切焦、tap 激活 */
    {
        const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN));
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("A"));
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_DOUBLE);
        OK(focused_is("B"));
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        OK(!strcmp(last_log, "B"));
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_DOUBLE);
        OK(focused_is("A"));
        /* 未声明的 vol_down 绝不移动焦点 */
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("A"));
        after();
    }

    /* aux1 + aux2 + main */
    {
        const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                                          LUA_UI_KEY_BIT(LUA_UI_KEY_AUX1) | LUA_UI_KEY_BIT(LUA_UI_KEY_AUX2));
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("A"));
        lua_ui_key(ui, LUA_UI_KEY_AUX2, LUA_UI_KEY_TAP);
        OK(focused_is("B"));
        lua_ui_key(ui, LUA_UI_KEY_AUX1, LUA_UI_KEY_TAP);
        OK(focused_is("A"));
        after();
    }

    /* 仅声明 aux1 + main：aux1 单键向后循环 */
    {
        const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                                          LUA_UI_KEY_BIT(LUA_UI_KEY_AUX1));
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("A"));
        lua_ui_key(ui, LUA_UI_KEY_AUX1, LUA_UI_KEY_TAP);
        OK(focused_is("B"));
        lua_ui_key(ui, LUA_UI_KEY_AUX1, LUA_UI_KEY_TAP);
        OK(focused_is("A"));
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        OK(!strcmp(last_log, "A"));
        after();
    }

    /* 无 main，仅 vol_up + vol_down + call：call 激活 */
    {
        const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_CALL) |
                                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN));
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("A"));
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("B"));
        lua_ui_key(ui, LUA_UI_KEY_CALL, LUA_UI_KEY_TAP);
        OK(!strcmp(last_log, "B"));
        after();
    }

    /* 无 main/call，仅 vol_down + ptt：ptt 回退激活 */
    {
        const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_PTT) |
                                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN));
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("A"));
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("B"));
        lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_TAP);
        OK(!strcmp(last_log, "B"));
        after();
    }
}

/* 4. 切页、重建、回调中自删、热替换、卸载与救援（零 UAF、零泄漏） */
static void t_pages_rebuild_and_rescue(void)
{
    static const char src[] =
        "local p, box "
        "return { api=1, id='p', name='p', mount=function(ui) "
        "  p = ui.pages{ start='a', "
        "    a=function() "
        "      local b1, b2 "
        "      b1 = ui.box{ w=60, h=30, on_tap=function() print('GO_B') p:go('b', 'left', 200) end, ui.text{ 'A1' } } "
        "      b2 = ui.box{ w=60, h=30, on_tap=function() print('DEL_SELF') b2:remove() end, ui.text{ 'A2' } } "
        "      return ui.box{ w='fill', h='fill', flex='row', b1, b2 } "
        "    end, "
        "    b=function() "
        "      box = ui.box{ flex='row', "
        "        ui.box{ w=60, h=30, on_tap=function() print('REBUILD') box:clear() "
        "          box:add(ui.box{ w=60, h=30, on_tap=function() print('GO_C') p:go('c', 'none') end, ui.text{ 'R1' } }) "
        "          box:add(ui.box{ w=60, h=30, on_tap=function() print('R2') end, ui.text{ 'R2' } }) end, ui.text{ 'B1' } }, "
        "        ui.box{ w=60, h=30, on_tap=function() print('B2') end, ui.text{ 'B2' } }, "
        "      } "
        "      return ui.box{ w='fill', h='fill', box } "
        "    end, "
        "    c=function() return ui.box{ w='fill', h='fill', ui.text{ 'EMPTY' } } end "
        "  } "
        "  return p "
        "end }";

    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    OK(mount_src(&h, src) == LUA_UI_OK);
    kit_run(32);
    OK(focused_is("A1"));

    /* 移到 A2 并在回调中删除自身 -> 焦点安全回到 A1，无 UAF */
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("A2"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "DEL_SELF"));
    OK(focused_is("A1"));

    /* 点击 A1 带转场动画切换到 B 页 -> 即使旧页仍在动画中，焦点立即重置为 B1 */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "GO_B"));
    OK(focused_is("B1"));
    kit_run(300);
    OK(focused_is("B1"));

    /* 点击 B1 触发 clear()+add() 重建 -> 焦点安全重置到 R1 */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "REBUILD"));
    OK(focused_is("R1"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("R2"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
    OK(focused_is("R1"));

    /* 切到无按钮的 C 页 -> 焦点安全置空 */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "GO_C"));
    OK(focused_is(NULL));
    last_log[0] = 0;
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!last_log[0]);
    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);

    /* 外部先删 root 再 lua_ui_close：无 UAF、无泄漏 */
    lv_obj_delete(root);
    root = NULL;
    after();

    /* 热替换 + 长按主键救援 + 重复切换零 LVGL 堆泄漏 */
    before();
    c_up = 0;
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    OK(s != NULL);
    lv_mem_monitor_t m;
    uint32_t heap_base = 0;
    for (int i = 0; i < 8; ++i) {
        OK(ui_switch_to_lua(s, &h, src, sizeof src - 1, "p.lua") == LUA_UI_OK);
        spin(s, 48);
        OK(focused_is("A1"));
        ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("A2"));
        /* 长按主键必须立即走 ui_switch_rescue() 退回内置界面，绝不被走框抢占 */
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_LONG);
        spin(s, 32);
        OK(!ui_switch_lua_active(s) && c_up == 1 && ui_switch_report(s).reason == LUA_UI_ABORTED);
        lv_mem_monitor(&m);
        if (i == 2) heap_base = (uint32_t)(m.total_size - m.free_size);
    }
    lv_mem_monitor(&m);
    OK((uint32_t)(m.total_size - m.free_size) <= heap_base + 256);
    ui_switch_destroy(s);
    OK(c_up == 0);
    after();
}

/* 5. app.key 显式消费优先级 + 按住说话松手安全关闭话筒 */
static void t_app_key_priority_and_hold(void)
{
    static const char src[] =
        "return { api=1, id='k', name='k', uses={ actions={'room_talk','room_listen'} }, "
        "mount=function(ui) return ui.box{ w='fill', h='fill', flex='row', "
        "  ui.box{ w=60, h=30, on_tap=function() print('BTN1') end, on_press='room_talk', on_release='room_listen', ui.text{ 'K1' } }, "
        "  ui.box{ w=60, h=30, on_tap=function() print('BTN2') end, ui.text{ 'K2' } }, "
        "} end, "
        "key=function(ui, k, e) "
        "  if k == 'vol_up' and e == 'tap' then print('APP_CONSUMED') return true end "
        "  if k == 'vol_down' and e == 'tap' then print('APP_PASS') return false end "
        "end }";
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    kit_state(KIT_ROOM);
    OK(mount_src(&h, src) == LUA_UI_OK);
    OK(focused_is("K1"));

    /* app.key 返回 true 消费 vol_up -> 不移动焦点 */
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "APP_CONSUMED"));
    OK(focused_is("K1"));

    /* app.key 返回 false 放行 vol_down -> 先执行 app.key 再执行默认走框移到 K2 */
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "APP_PASS"));
    OK(focused_is("K2"));

    /* 移回 K1 并按住 main -> 触发 room_talk，松开/暂停关闭话筒 */
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("K1"));
    unsigned posts = kit_posts();
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
    OK(kit_posts() == posts + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN);

    /* 按住时突然暂停 -> 自动补发 room_listen 关话筒 */
    posts = kit_posts();
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
    lua_ui_pause(ui, true);
    OK(kit_posts() == posts + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN);
    lua_ui_pause(ui, false);

    after();
}

/* 6. 未声明按键门禁 & 有触摸板卡零变化 */
static void t_undeclared_and_touch_unchanged(void)
{
    static const char src[] =
        "return { api=1, id='u', name='u', mount=function(ui) return ui.box{ w='fill', h='fill', flex='row', "
        "  ui.box{ x=10, y=10, w=80, h=80, on_tap=function() print('T1') end, ui.text{ 'T1' } }, "
        "  ui.box{ x=120, y=10, w=80, h=80, on_tap=function() print('T2') end, ui.text{ 'T2' } }, "
        "} end }";

    /* 无声明表（keys=0）、声明 0 键（keys=TOLD）、缺 TOLD 位 -> 无焦点框、按键无反应 */
    const uint32_t no_keys[] = {0, LUA_UI_KEYS_TOLD, LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN)};
    for (size_t i = 0; i < sizeof no_keys / sizeof *no_keys; ++i) {
        const lua_ui_host_t h = make_host(false, no_keys[i]);
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is(NULL));
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        OK(!last_log[0] && focused_is(NULL));
        after();
    }

    /* 有触摸（touch=true）+ 声明全部按键 -> 不画焦点框、按键不走框、触摸完全照旧 */
    {
        const lua_ui_host_t h = make_host(true, 0xff);
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        kit_run(64);
        OK(focused_is(NULL));
        lv_obj_t *t1 = find_label_parent(root, "T1");
        OK(t1 != NULL && lv_obj_get_style_outline_width(t1, LV_PART_MAIN) == 0);
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        OK(!last_log[0] && focused_is(NULL));
        kit_tap(40, 40);
        OK(!strcmp(last_log, "T1"));
        OK(focused_is(NULL));
        after();
    }
}

/* 7. 真实示例 hello.lua 在无触摸板上完整走框操作 + 长按主键救援 */
static void t_hello_example_nontouch(void)
{
#ifdef LUA_UI_HELLO_FILE
    FILE *f = fopen(LUA_UI_HELLO_FILE, "rb");
    OK(f != NULL);
    if (!f) return;
    static char src[65536];
    const size_t n = fread(src, 1, sizeof src - 1, f);
    fclose(f);
    src[n] = 0;

    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    c_up = 0;
    ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
    OK(ui_switch_to_lua(s, &h, src, n, "hello.lua") == LUA_UI_OK);
    spin(s, 120);

    /* 首页默认聚焦主圆球 -> 按主键发起 ai_start */
    int cnt = 0;
    OK(find_focused(root, &cnt) != NULL && cnt == 1);
    unsigned posts = kit_posts();
    ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    spin(s, 32);
    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_AI_START);

    /* AI 通话中露出“结束”按钮 -> vol_down 走框到“结束”并激活 ai_stop */
    kit_state(KIT_SPEAKING);
    spin(s, 120);
    ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("结束"));
    posts = kit_posts();
    ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    spin(s, 32);
    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_AI_STOP &&
       kit_last_post().generation == kit_snap()->ai.generation);

    /* 来电自动切到 call 页 -> 焦点重置到第 1 个按钮（拒绝），vol_down 到接听并激活 answer */
    kit_state(KIT_INCOMING);
    spin(s, 400);
    cnt = 0;
    OK(find_focused(root, &cnt) != NULL && cnt == 1);
    ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    posts = kit_posts();
    ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    spin(s, 32);
    OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ANSWER &&
       kit_last_post().generation == kit_snap()->call.generation);

    /* 长按主键救援回退内置界面 */
    ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_LONG);
    spin(s, 32);
    OK(!ui_switch_lua_active(s) && c_up == 1 && ui_switch_report(s).reason == LUA_UI_ABORTED);
    ui_switch_destroy(s);
    OK(c_up == 0);
    after();
#endif
}

/* 8. 滚动容器内按钮走框自动滚入视野 + 分拍回调（app.key 切大页）后走框衔接 */
static void t_scroll_and_yielding_key(void)
{
    static const char src[] =
        "local p "
        "return { api=1, id='sc', name='sc', mount=function(ui) "
        "  local items = {} "
        "  for i = 1, 8 do "
        "    local idx = i "
        "    items[i] = ui.box{ w=180, h=50, bg='#334455', on_tap=function() print('I' .. idx) end, ui.text{ 'I' .. idx } } "
        "  end "
        "  p = ui.pages{ start='list', "
        "    list=function() return ui.box{ w='fill', h='fill', ui.box{ w=200, h=110, scroll='y', flex='column', gap=8, items } } end, "
        "    big=function() "
        "      local t = {} "
        "      for i = 1, 24 do local k = i t[i] = ui.box{ w=24, h=20, on_tap=function() print('G' .. k) end, ui.text{ 'G' .. k } } end "
        "      return ui.box{ w='fill', h='fill', flex='row_wrap', t } "
        "    end } "
        "  return p "
        "end, "
        "key=function(ui, k, e) "
        "  if k == 'aux1' and e == 'tap' then p:go('big', 'none') return true end "
        "end }";

    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN) | LUA_UI_KEY_BIT(LUA_UI_KEY_AUX1);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    OK(mount_src(&h, src) == LUA_UI_OK);
    kit_run(32);
    OK(focused_is("I1"));

    /* 连续向后移焦到视野外的 I6，验证滚动框滚动且点击 I6 生效 */
    for (int i = 0; i < 5; ++i) lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    kit_run(32);
    OK(focused_is("I6"));
    lv_obj_t *i6 = find_label_parent(root, "I6");
    lv_obj_t *scroller = i6 ? lv_obj_get_parent(i6) : NULL;
    OK(scroller != NULL && lv_obj_get_scroll_y(scroller) > 0);
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "I6"));

    /* app.key 返回 true 触发分拍构建 big 页（24 个节点 > LUA_UI_TURN_NODES），完成后自动聚焦 G1 */
    lua_ui_key(ui, LUA_UI_KEY_AUX1, LUA_UI_KEY_TAP);
    kit_run(160);
    OK(focused_is("G1"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("G2"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(last_log, "G2"));
    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();
}

/* 9. P0-1 回归：按住无 on_release 的焦点节点期间隐藏/禁用/删除/换页及双键叠加松手均立即自动关话筒且不重复发 */
static void t_hold_no_release_auto_mic_off(void)
{
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN) | LUA_UI_KEY_BIT(LUA_UI_KEY_PTT);
    const lua_ui_host_t h = make_host(false, keys);

    /* 9a. 隐藏、禁用、删除、换页（无动画与有动画）四场景 */
    static const char *const triggers[] = {
        "b1:show(false)",
        "b1:set{ on_press=false }",
        "b1:remove()",
        "p:go('b', 'none')",
        "p:go('b', 'left', 200)",
    };
    for (size_t i = 0; i < sizeof triggers / sizeof *triggers; ++i) {
        char src[1024];
        snprintf(src, sizeof src,
            "local p, b1 "
            "return { api=1, id='m', name='m', uses={ actions={'room_talk'} }, mount=function(ui) "
            "  p = ui.pages{ start='a', "
            "    a=function() "
            "      b1 = ui.box{ w=60, h=30, on_press='room_talk', ui.text{ 'M1' } } "
            "      return ui.box{ w='fill', h='fill', flex='row', b1, "
            "        ui.box{ w=60, h=30, on_tap=function() print('M2') end, ui.text{ 'M2' } } } "
            "    end, "
            "    b=function() return ui.box{ w='fill', h='fill', ui.box{ w=60, h=30, on_tap=function() end, ui.text{ 'B1' } } } end } "
            "  ui.after(100, function() %s end) "
            "  return p "
            "end }", triggers[i]);
        before();
        kit_state(KIT_ROOM);
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("M1"));
        const unsigned posts = kit_posts();
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
        OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
        /* 保持 main 按住不松，触发隐藏/禁用/删除/换页 -> 立即自动补发 room_listen */
        kit_run(140);
        OK(kit_posts() == posts + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN &&
           kit_last_post().generation == 31);
        /* 转场结束后再松开 main -> 绝不重复发 room_listen */
        kit_run(260);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 2);
        OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
        after();
    }

    /* 9b. 双键叠加交错松手（main 按住开麦 + vol_down 叠加按住，先松 main 立即关麦，再松 vol_down 不重复发） */
    {
        static const char src[] =
            "return { api=1, id='m2', name='m2', uses={ actions={'room_talk'} }, mount=function(ui) "
            "  return ui.box{ w='fill', h='fill', flex='row', "
            "    ui.box{ w=60, h=30, on_press='room_talk', ui.text{ 'M1' } }, "
            "    ui.box{ w=60, h=30, on_tap=function() end, ui.text{ 'M2' } } } "
            "end }";
        before();
        kit_state(KIT_ROOM);
        OK(mount_src(&h, src) == LUA_UI_OK);
        unsigned posts = kit_posts();
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
        OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_PRESS);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN);
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 2);

        /* 先按 vol_down、再按 main、先松 vol_down 保持持麦、后松 main 关麦 */
        posts = kit_posts();
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_PRESS);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
        OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 1);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN);
        after();
    }

    /* 9c. 独立非焦点持麦键（app.key 监听 ptt 开麦）不被焦点节点隐藏误关 */
    {
        static const char src[] =
            "local b1 "
            "return { api=1, id='m3', name='m3', uses={ actions={'room_talk','room_listen'} }, mount=function(ui) "
            "  b1 = ui.box{ w=60, h=30, on_press=function() b1:show(false) end, ui.text{ 'M1' } } "
            "  return ui.box{ w='fill', h='fill', flex='row', b1, ui.box{ w=60, h=30, on_tap=function() end, ui.text{ 'M2' } } } "
            "end, key=function(ui, k, e) "
            "  if k == 'ptt' then ui.post(e == 'press' and 'room_talk' or 'room_listen') return true end "
            "end }";
        before();
        kit_state(KIT_ROOM);
        OK(mount_src(&h, src) == LUA_UI_OK);
        const unsigned posts = kit_posts();
        lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_PRESS);
        OK(kit_posts() == posts + 1 && kit_last_post().action == XIAOTAI_UI_ROOM_TALK);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 1); /* ptt 独立持麦仍保持 */
        lua_ui_key(ui, LUA_UI_KEY_PTT, LUA_UI_KEY_RELEASE);
        OK(kit_posts() == posts + 2 && kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN);
        after();
    }
}

/* 10. P0-2 回归：on_press 隐藏自身并构建 > LUA_UI_TURN_NODES 个节点触发分拍，零同步重入乱序 */
static void t_yielding_press_no_sync_reentry(void)
{
    static const char src[] =
        "local b1, tray "
        "return { api=1, id='yp', name='yp', mount=function(ui) "
        "  tray = ui.box{ flex='row_wrap' } "
        "  b1 = ui.box{ w=60, h=30, "
        "    on_press=function() "
        "      print('P_START') "
        "      b1:show(false) "
        "      for i = 1, 16 do tray:add(ui.box{ w=10, h=10, ui.text{ 'X' } }) end "
        "      print('P_END') "
        "    end, "
        "    on_release=function() "
        "      print('REL_START') "
        "      for i = 1, 12 do tray:add(ui.box{ w=8, h=8 }) end "
        "      print('REL_END') "
        "    end, "
        "    ui.text{ 'B1' } } "
        "  return ui.box{ w='fill', h='fill', flex='column', b1, "
        "    ui.box{ w=60, h=30, on_tap=function() print('B2') end, ui.text{ 'B2' } }, tray } "
        "end }";
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);
    before();
    OK(mount_src(&h, src) == LUA_UI_OK);
    OK(focused_is("B1"));

    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
    /* 首拍挂起时，绝不可提前重入 on_release */
    OK(strstr(log_seq, "REL_START") == NULL);
    kit_run(240);
    OK(!strcmp(log_seq, "P_START|P_END|REL_START|REL_END|"));
    OK(focused_is("B2"));
    /* 后续松手不应重复触发 on_release */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
    kit_run(64);
    OK(!strcmp(log_seq, "P_START|P_END|REL_START|REL_END|"));
    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();
}

/* 11. P0-3 回归：app.key 分拍删除/隐藏正按住节点并返回 false/nil（含 on_release 自身分拍），默认走框不丢失 */
static void t_yielding_app_key_focus_pending(void)
{
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);

    /* 4 种组合：{删除(lu_late), 隐藏(lu_focus_sync)} x {同步 on_release, 分拍 on_release} */
    for (int mode = 0; mode < 4; ++mode) {
        const bool hide = (mode & 1) != 0;
        const bool split_rel = (mode & 2) != 0;
        char src[1400];
        snprintf(src, sizeof src,
            "local b1, tray "
            "return { api=1, id='yk', name='yk', mount=function(ui) "
            "  tray = ui.box{ flex='row_wrap' } "
            "  b1 = ui.box{ w=60, h=30, "
            "    on_press=function() print('PRESS') end, "
            "    on_release=function() print('REL_IN') %s print('REL_OUT') end, "
            "    ui.text{ 'B1' } } "
            "  return ui.box{ w='fill', h='fill', flex='column', b1, "
            "    ui.box{ w=60, h=30, on_tap=function() print('B2') end, ui.text{ 'B2' } }, "
            "    ui.box{ w=60, h=30, on_tap=function() print('B3') end, ui.text{ 'B3' } }, tray } "
            "end, "
            "key=function(ui, k, e) "
            "  if k == 'vol_down' and e == 'tap' then "
            "    print('KEY_IN') "
            "    %s "
            "    for i = 1, 14 do tray:add(ui.box{ w=8, h=8 }) end "
            "    print('KEY_OUT') "
            "    return %s "
            "  end "
            "end }",
            split_rel ? "for i = 1, 14 do tray:add(ui.box{ w=6, h=6 }) end" : "",
            hide ? "b1:show(false)" : "b1:remove()",
            (mode & 1) ? "nil" : "false");
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("B1"));
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
        OK(!strcmp(log_seq, "PRESS|"));
        /* app.key 分拍隐藏/删掉 B1 并放行 vol_down tap：B1 释放后首焦点落到 B2，再执行被挂起的 vol_down tap 移到 B3 */
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        kit_run(320);
        OK(!strcmp(log_seq, "PRESS|KEY_IN|KEY_OUT|REL_IN|REL_OUT|"));
        OK(focused_is("B3"));
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
        kit_run(64);
        OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
        after();
    }
}

/* 12. P2 回归：call/ptt 长按防误派、异常重复 PRESS 清理旧按住态 */
static void t_fallback_long_and_press_cleanup(void)
{
    static const char src[] =
        "local a "
        "return { api=1, id='p2', name='p2', mount=function(ui) "
        "  a = ui.box{ w=60, h=30, on_press=function() print('PA') end, on_long=function() print('LA') end, ui.text{ 'A' } } "
        "  return ui.box{ w='fill', h='fill', flex='row', a, "
        "    ui.box{ w=60, h=30, on_long=function() print('LB') end, on_tap=function() print('TB') end, ui.text{ 'B' } } } "
        "end }";

    const lua_ui_key_t act_keys[] = {LUA_UI_KEY_CALL, LUA_UI_KEY_PTT};
    for (size_t i = 0; i < sizeof act_keys / sizeof *act_keys; ++i) {
        const lua_ui_key_t ak = act_keys[i];
        const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(ak) |
                                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN));
        before();
        OK(mount_src(&h, src) == LUA_UI_OK);
        OK(focused_is("A"));

        /* 正常按住原焦点 A 后触发 LONG -> 命中 A 的 on_long */
        lua_ui_key(ui, ak, LUA_UI_KEY_PRESS);
        lua_ui_key(ui, ak, LUA_UI_KEY_LONG);
        OK(!strcmp(log_seq, "PA|LA|"));
        lua_ui_key(ui, ak, LUA_UI_KEY_RELEASE);

        /* 按住 A 期间中途用 vol_down 切焦到 B 再触发 LONG -> 绝不误派给 B */
        log_seq[0] = 0;
        lua_ui_key(ui, ak, LUA_UI_KEY_PRESS);
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("B"));
        lua_ui_key(ui, ak, LUA_UI_KEY_LONG);
        OK(!strcmp(log_seq, "PA|"));

        /* 异常连续 PRESS（未先 RELEASE）：覆盖 focus_held 前清理旧节点 A 的 LV_STATE_PRESSED */
        lv_obj_t *a_obj = find_label_parent(root, "A");
        lv_obj_t *b_obj = find_label_parent(root, "B");
        OK(a_obj != NULL && lv_obj_has_state(a_obj, LV_STATE_PRESSED));
        lua_ui_key(ui, ak, LUA_UI_KEY_PRESS);
        OK(a_obj != NULL && !lv_obj_has_state(a_obj, LV_STATE_PRESSED));
        OK(b_obj != NULL && lv_obj_has_state(b_obj, LV_STATE_PRESSED));
        /* 现在 B 是当前按住目标，LONG 正常命中 B */
        lua_ui_key(ui, ak, LUA_UI_KEY_LONG);
        OK(!strcmp(log_seq, "PA|LB|"));
        lua_ui_key(ui, ak, LUA_UI_KEY_RELEASE);
        OK(b_obj != NULL && !lv_obj_has_state(b_obj, LV_STATE_PRESSED));
        OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
        after();
    }
}

/* 13. 焦点越界与按住切焦重按补发 on_release 回归 */
static void t_focus_press_switch_release_and_oob(void)
{
    const lua_ui_host_t h = make_host(false, LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                                      LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN));

    /* 1. 按住 A（带 on_release + 打开话筒）期间移焦到 B 再收到 PRESS，A 必须先收到 on_release */
    static const char pair_src[] =
        "return { api=1, id='pair', name='pair', uses={ actions={ 'room_talk', 'room_listen' } }, "
        "mount=function(ui) "
        "  return ui.box{ w='fill', h='fill', flex='row', "
        "    ui.box{ w=80, h=40, on_press=function() print('PA') ui.post('room_talk') end, "
        "      on_release=function() print('RA') ui.post('room_listen') end, ui.text{ 'A' } }, "
        "    ui.box{ w=80, h=40, on_press=function() print('PB') end, "
        "      on_release=function() print('RB') end, ui.text{ 'B' } } } "
        "end }";
    before();
    kit_state(KIT_ROOM);
    OK(mount_src(&h, pair_src) == LUA_UI_OK);
    OK(focused_is("A"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
    OK(!strcmp(log_seq, "PA|"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("B"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
    OK(!strcmp(log_seq, "PA|RA|PB|"));
    OK(kit_last_post().action == XIAOTAI_UI_ROOM_LISTEN);
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
    OK(!strcmp(log_seq, "PA|RA|PB|RB|"));
    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();

    /* 2. 0 节点、1 节点、动态清除 on_tap 与 50 节点滚动列表环绕不越界 */
    static const char zero_src[] =
        "return { api=1, id='z', name='z', mount=function(ui) return ui.box{ w='fill', h='fill', ui.text{ 'empty' } } end }";
    before();
    OK(mount_src(&h, zero_src) == LUA_UI_OK);
    for (int i = 0; i < 8; ++i) {
        lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_PRESS);
        lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_RELEASE);
    }
    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();

    static const char list_src[] =
        "return { api=1, id='lst', name='lst', mount=function(ui) "
        "  local items = {} "
        "  for i = 1, 40 do "
        "    local idx = i "
        "    items[i] = ui.box{ w='fill', h=24, on_tap=function() print('I' .. idx) end, ui.text{ 'N' .. idx } } "
        "  end "
        "  return ui.box{ w='fill', h='fill', flex='column', scroll='y', items } "
        "end }";
    before();
    OK(mount_src(&h, list_src) == LUA_UI_OK);
    OK(focused_is("N1"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP); /* 首项反向环绕到末项 */
    OK(focused_is("N40"));
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    OK(!strcmp(log_seq, "I40|"));
    lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP); /* 末项正向环绕回首项 */
    OK(focused_is("N1"));
    for (int i = 0; i < 45; ++i) lua_ui_key(ui, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
    OK(focused_is("N6"));
    OK(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    after();
}

/* 14. 真实示例 focus.lua 与 habits.lua 在无触摸板上完整走框导航、切页与救援 */
static size_t load_sibling_example(const char *name, char *out, size_t room)
{
#ifdef LUA_UI_HELLO_FILE
    char path[600];
    snprintf(path, sizeof path, "%s", LUA_UI_HELLO_FILE);
    char *cut = strrchr(path, '/');
    if (!cut) return 0;
    snprintf(cut + 1, sizeof path - (size_t)(cut + 1 - path), "%s.lua", name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t n = fread(out, 1, room - 1, f);
    fclose(f);
    out[n] = 0;
    return n;
#else
    (void)name; (void)out; (void)room;
    return 0;
#endif
}

static void t_focus_and_habits_examples_nontouch(void)
{
    static char src[65536];
    const uint32_t keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN) |
                          LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_UP) | LUA_UI_KEY_BIT(LUA_UI_KEY_VOL_DOWN);
    const lua_ui_host_t h = make_host(false, keys);

    /* focus.lua：初始聚焦圆环 -> 主键开始 -> vol_down 到切短休 -> 激活 -> 主键长按救援 */
    size_t n = load_sibling_example("focus", src, sizeof src);
    OK(n > 0);
    if (n > 0) {
        before();
        c_up = 0;
        ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
        OK(ui_switch_to_lua(s, &h, src, n, "focus.lua") == LUA_UI_OK);
        spin(s, 120);
        int cnt = 0;
        OK(find_focused(root, &cnt) != NULL && cnt == 1);
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        spin(s, 64);
        OK(find_label_parent(root, "暂停") != NULL);
        ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("暂停"));
        ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("切短休"));
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        spin(s, 64);
        OK(find_label_parent(root, "05:00") != NULL);
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_LONG);
        spin(s, 64);
        OK(!ui_switch_lua_active(s) && c_up == 1);
        ui_switch_destroy(s);
        after();
    }

    /* habits.lua：初始聚焦“统计” -> vol_down 移焦到第一项卡片并打卡 -> 切回“统计”进入统计页并自动重聚焦 -> 返回 */
    n = load_sibling_example("habits", src, sizeof src);
    OK(n > 0);
    if (n > 0) {
        before();
        c_up = 0;
        ui_switch_t *s = ui_switch_create(root, 320, 240, &c_face);
        OK(ui_switch_to_lua(s, &h, src, n, "habits.lua") == LUA_UI_OK);
        spin(s, 120);
        OK(focused_is("统计"));
        ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("晨间拉伸"));
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        spin(s, 64);
        OK(find_label_parent(root, "1/4") != NULL);
        ui_switch_key(s, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_TAP);
        OK(focused_is("统计"));
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        spin(s, 300);
        OK(focused_is("重置今日"));
        ui_switch_key(s, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_TAP);
        OK(focused_is("返回"));
        ui_switch_key(s, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
        spin(s, 300);
        OK(focused_is("统计") && find_label_parent(root, "1/4") != NULL);
        ui_switch_destroy(s);
        after();
    }
}

int main(void)
{
    static const struct { const char *name; void (*fn)(void); } cases[] = {
        {"basic_ring_and_click", t_basic_ring_and_click},
        {"skip_hidden_and_disabled", t_skip_hidden_and_disabled},
        {"key_layouts", t_key_layouts},
        {"pages_rebuild_and_rescue", t_pages_rebuild_and_rescue},
        {"app_key_priority_and_hold", t_app_key_priority_and_hold},
        {"undeclared_and_touch_unchanged", t_undeclared_and_touch_unchanged},
        {"hello_example_nontouch", t_hello_example_nontouch},
        {"scroll_and_yielding_key", t_scroll_and_yielding_key},
        {"hold_no_release_auto_mic_off", t_hold_no_release_auto_mic_off},
        {"yielding_press_no_sync_reentry", t_yielding_press_no_sync_reentry},
        {"yielding_app_key_focus_pending", t_yielding_app_key_focus_pending},
        {"fallback_long_and_press_cleanup", t_fallback_long_and_press_cleanup},
        {"focus_press_switch_release_and_oob", t_focus_press_switch_release_and_oob},
        {"focus_and_habits_examples_nontouch", t_focus_and_habits_examples_nontouch},
    };
    setvbuf(stdout, NULL, _IOLBF, 0);
    kit_open(320, 240);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        now_case = cases[i].name;
        const int was = bad;
        cases[i].fn();
        printf("%s %s\n", bad == was ? "通过" : "失败", now_case);
    }
    printf("%zu 个用例，%d 项检查，%d 项不对\n", sizeof cases / sizeof *cases, checks, bad);
    return bad ? 1 : 0;
}
