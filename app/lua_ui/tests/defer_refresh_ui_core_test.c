// SPDX-License-Identifier: MIT
/* Integration regression test for lua_ui_host_t::defer_refresh wired to
 * app/ui_core's manual refresh loop (xiaotai_ui_host_defer_refresh /
 * xiaotai_ui_external_step). Public headers only; no private ui_core headers
 * and no linker --wrap tricks. */
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "xiaotai/framework.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_switch.h"
#include "xiaotai/ui_theme.h"

/* ---- minimal ui_contract stubs for linking xiaotai_lua_ui ---- */

static xiaotai_ui_snapshot_t g_snap = {
    .version = XIAOTAI_UI_CONTRACT_VERSION,
    .size = sizeof(xiaotai_ui_snapshot_t),
    .revision = 1,
    .volume_percent = 50,
    .online = 1,
    .resident = 1,
    .binding.state = XIAOTAI_UI_BOUND,
};

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    *out = g_snap;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t gen, uint16_t idx, xiaotai_ui_contact_t *out)
{
    (void)gen;
    (void)idx;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t rev, uint16_t idx, xiaotai_ui_room_member_t *out)
{
    (void)rev;
    (void)idx;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_wechat_view(uint64_t rev, xiaotai_ui_wechat_view_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (rev != g_snap.revision) return XIAOTAI_ERR_INVALID_STATE;
    memset(out, 0, sizeof(*out));
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_video_view(uint64_t rev, xiaotai_ui_video_view_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (rev != g_snap.revision) return XIAOTAI_ERR_INVALID_STATE;
    memset(out, 0, sizeof(*out));
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *req)
{
    if (!req) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

/* ---- ui_core external surface + theme harness ---- */

enum {
    PANEL_W = 128,
    PANEL_H = 128,
};

typedef struct {
    const xiaotai_ui_host_t *ui_host;
    lv_obj_t *screen;
    unsigned presents;
    unsigned refreshes;
    unsigned pointer_reads;
    unsigned timer_ticks;
    unsigned defer_true_calls;
    unsigned defer_false_calls;
    bool defer_held;
    lv_obj_t *last_holder;
    xiaotai_err_t last_defer_err;
    char logs[4096];
    uint64_t fake_us;
    uint64_t fake_step_us;
} harness_t;

static harness_t g_h;

static int surface_present(void *ctx, const xiaotai_ui_surface_rect_t *area,
                           const xiaotai_ui_surface_buffer_t *src)
{
    harness_t *h = ctx;
    assert(area && src && src->pixels);
    ++h->presents;
    return XIAOTAI_UI_SURFACE_OK;
}

static xiaotai_err_t pointer_read(void *ctx, xiaotai_ui_pointer_sample_t *out)
{
    harness_t *h = ctx;
    ++h->pointer_reads;
    *out = (xiaotai_ui_pointer_sample_t){.pressed = false, .x = 0, .y = 0};
    return XIAOTAI_OK;
}

static void on_refr_start(lv_event_t *e)
{
    harness_t *h = lv_event_get_user_data(e);
    ++h->refreshes;
}

static void probe_timer_cb(lv_timer_t *t)
{
    harness_t *h = lv_timer_get_user_data(t);
    ++h->timer_ticks;
}

static int theme_match(const xiaotai_ui_surface_t *desc)
{
    return desc->width == PANEL_W && desc->height == PANEL_H ? 100 : 0;
}

static xiaotai_err_t theme_start(const xiaotai_ui_host_t *host, void **state)
{
    g_h.ui_host = host;
    g_h.screen = lv_display_get_screen_active(xiaotai_ui_host_root(host));
    assert(g_h.screen != NULL);
    lv_display_add_event_cb(xiaotai_ui_host_root(host), on_refr_start, LV_EVENT_REFR_START, &g_h);
    *state = &g_h;
    return XIAOTAI_OK;
}

static void theme_render(void *state, const xiaotai_ui_scene_t *scene)
{
    (void)state;
    (void)scene;
}

static xiaotai_err_t ui_module_init(void)
{
    static const xiaotai_theme_t theme = {
        .name = "lua_defer_test",
        .backend = XIAOTAI_UI_BACKEND_LVGL,
        .match = theme_match,
        .start = theme_start,
        .render = theme_render,
    };
    xiaotai_err_t err = xiaotai_engine_ui_init();
    assert(err == XIAOTAI_OK);
    return xiaotai_ui_theme_register(&theme);
}

static void harness_boot(void)
{
    memset(&g_h, 0, sizeof(g_h));
    xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(surface),
        .width = PANEL_W,
        .height = PANEL_H,
        .phys_width = PANEL_W,
        .phys_height = PANEL_H,
        .strip_rows = PANEL_H,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        .flags = XIAOTAI_UI_SURFACE_HAS_TOUCH,
        .ops.present = surface_present,
        .ctx = &g_h,
    };
    xiaotai_ui_pointer_ops_t pointer = {
        .read = pointer_read,
        .ctx = &g_h,
    };
    assert(xiaotai_ui_external_register(&surface, &pointer) == XIAOTAI_OK);

    static const xiaotai_module_t ui_mod = {
        .name = "ui",
        .init = ui_module_init,
        .start = xiaotai_engine_ui_start,
    };
    const xiaotai_module_t *mods[] = {&ui_mod};
    xiaotai_framework_config_t cfg = {.modules = mods, .module_count = 1};
    assert(xiaotai_framework_start(&cfg) == XIAOTAI_OK);

    xiaotai_engine_ui_start();
    xiaotai_ui_info_t info;
    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK && info.ready);
}

static void harness_shutdown(void)
{
    assert(xiaotai_ui_external_close() == XIAOTAI_OK);
    xiaotai_framework_reset();
    xiaotai_ui_reset();
}

static void step_display(size_t pointer_reads)
{
    /* ui_lvgl_step() advances lv_timer_handler() only when ui_now_ms() moves. */
    xiaotai_delay_ms(2);
    assert(xiaotai_ui_external_step(pointer_reads) == XIAOTAI_OK);
}

static void reset_case_counters(void)
{
    g_h.defer_true_calls = 0;
    g_h.defer_false_calls = 0;
    g_h.defer_held = false;
    g_h.last_holder = NULL;
    g_h.last_defer_err = XIAOTAI_OK;
    g_h.logs[0] = '\0';
    g_h.fake_us = 1000;
    g_h.fake_step_us = 0;
}

/* ---- lua_ui_host_t callbacks ---- */

static const lv_font_t *host_font(void *ctx, lua_ui_font_t kind, int px)
{
    (void)ctx;
    (void)kind;
    (void)px;
    return &lv_font_montserrat_14;
}

static void host_log(void *ctx, const char *text)
{
    harness_t *h = ctx;
    const size_t cur = strlen(h->logs);
    if (cur + 2 < sizeof(h->logs)) {
        (void)snprintf(h->logs + cur, sizeof(h->logs) - cur, "%s|", text);
    }
}

static void host_defer_refresh(void *ctx, lv_obj_t *holder, bool defer)
{
    harness_t *h = ctx;
    /* Contract: holder is always non-NULL and live at call time. */
    assert(holder != NULL);
    assert(lv_obj_is_valid(holder));
    h->last_holder = holder;
    if (defer) {
        ++h->defer_true_calls;
        h->defer_held = true;
    } else {
        ++h->defer_false_calls;
        h->defer_held = false;
    }
    h->last_defer_err = xiaotai_ui_host_defer_refresh(h->ui_host, holder, defer);
    assert(h->last_defer_err == XIAOTAI_OK);
}

static uint64_t host_fake_now_us(void *ctx)
{
    harness_t *h = ctx;
    h->fake_us += h->fake_step_us;
    return h->fake_us;
}

static lua_ui_host_t make_host(bool with_defer, bool with_fake_clock)
{
    return (lua_ui_host_t){
        .ctx = &g_h,
        .font = host_font,
        .log = host_log,
        .now_us = with_fake_clock ? host_fake_now_us : NULL,
        .touch = true,
        .keys = LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(LUA_UI_KEY_MAIN),
        .defer_refresh = with_defer ? host_defer_refresh : NULL,
    };
}

static lv_obj_t *make_mount_root(void)
{
    lv_obj_t *r = lv_obj_create(g_h.screen);
    assert(r != NULL);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, PANEL_W, PANEL_H);
    return r;
}

static void force_c_redraw_and_verify_present(lv_obj_t *parent, uint32_t rgb)
{
    lv_obj_t *box = lv_obj_create(parent);
    assert(box != NULL);
    lv_obj_set_size(box, PANEL_W, PANEL_H);
    lv_obj_set_style_bg_color(box, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    const unsigned before_presents = g_h.presents;
    const unsigned before_refreshes = g_h.refreshes;
    step_display(0);
    assert(g_h.presents > before_presents);
    assert(g_h.refreshes > before_refreshes);
    lv_obj_delete(box);
}

/* ---- fallback face for ui_switch hot-replace test ---- */

static unsigned g_fallback_mounts;
static bool fallback_mount(lv_obj_t *root, int w, int h)
{
    ++g_fallback_mounts;
    lv_obj_t *o = lv_obj_create(root);
    assert(o != NULL);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x224466), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return true;
}
static void fallback_update(const xiaotai_ui_snapshot_t *now, const xiaotai_ui_snapshot_t *old)
{
    (void)now;
    (void)old;
}
static void fallback_unmount(void) {}
static const ui_face_t g_fallback_face = {"fallback", fallback_mount, fallback_update, fallback_unmount};

/* ---- scripts ---- */

/* Adds 32 nodes (> LUA_UI_TURN_NODES=8) in one key callback so turn 1 yields immediately. */
static const char SCRIPT_BUILD_32[] =
    "local box\n"
    "return {\n"
    "  api = 1, id = 'same_app', name = 'build32',\n"
    "  mount = function(ui)\n"
    "    box = ui.box{ w='fill', h='fill', bg='#112233', flex='row_wrap', gap=2 }\n"
    "    return box\n"
    "  end,\n"
    "  key = function(ui, k, e)\n"
    "    if k == 'main' and e == 'tap' then\n"
    "      print('start')\n"
    "      for i = 1, 32 do\n"
    "        box:add(ui.box{ w=10, h=10, bg='#44aa88' })\n"
    "      end\n"
    "      print('done')\n"
    "    end\n"
    "  end,\n"
    "}\n";

static const char SCRIPT_BUILD_24_ALT[] =
    "local box\n"
    "return {\n"
    "  api = 1, id = 'same_app', name = 'build24_alt',\n"
    "  mount = function(ui)\n"
    "    box = ui.box{ w='fill', h='fill', bg='#223311', flex='row_wrap', gap=2 }\n"
    "    return box\n"
    "  end,\n"
    "  key = function(ui, k, e)\n"
    "    if k == 'main' and e == 'tap' then\n"
    "      print('alt_start')\n"
    "      for i = 1, 24 do\n"
    "        box:add(ui.box{ w=10, h=10, bg='#eeaa22' })\n"
    "      end\n"
    "      print('alt_done')\n"
    "    end\n"
    "  end,\n"
    "}\n";

/* Crosses at least one yield (> LUA_UI_TURN_NODES) then throws a Lua error. */
static const char SCRIPT_MID_ERROR[] =
    "local box\n"
    "return {\n"
    "  api = 1, id = 'err_app', name = 'err',\n"
    "  mount = function(ui)\n"
    "    box = ui.box{ w='fill', h='fill', bg='#101010', flex='row_wrap' }\n"
    "    return box\n"
    "  end,\n"
    "  key = function(ui, k, e)\n"
    "    if k == 'main' and e == 'tap' then\n"
    "      print('start')\n"
    "      for i = 1, 20 do\n"
    "        box:add(ui.box{ w=8, h=8, bg='#cc3333' })\n"
    "        if i == 16 then error('mid_turn_boom') end\n"
    "      end\n"
    "      print('done')\n"
    "    end\n"
    "  end,\n"
    "}\n";

/* Yields on turn 1, then runs enough VM instructions to trigger hook/check timeout. */
static const char SCRIPT_MID_TIMEOUT[] =
    "local box\n"
    "return {\n"
    "  api = 1, id = 'timeout_app', name = 'timeout',\n"
    "  mount = function(ui)\n"
    "    box = ui.box{ w='fill', h='fill', bg='#101010', flex='row_wrap' }\n"
    "    return box\n"
    "  end,\n"
    "  key = function(ui, k, e)\n"
    "    if k == 'main' and e == 'tap' then\n"
    "      print('start')\n"
    "      for i = 1, 20 do\n"
    "        box:add(ui.box{ w=8, h=8, bg='#3366cc' })\n"
    "        if i == 2 then\n"
    "          local acc = 0\n"
    "          for j = 1, 10000 do acc = acc + j end\n"
    "        end\n"
    "      end\n"
    "      print('done')\n"
    "    end\n"
    "  end,\n"
    "}\n";

/* ---- Case 1: Multi-turn build suppresses half-built frames, keeps timers/input alive,
 *              then commits 1 full frame once complete ---- */
static void test_multi_turn_defer_and_commit(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lv_timer_t *probe = lv_timer_create(probe_timer_cb, 1, &g_h);
    assert(probe != NULL);

    lua_ui_host_t host = make_host(true, false);
    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_BUILD_32, sizeof(SCRIPT_BUILD_32) - 1,
                       "build32.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);

    /* Present the initial mounted empty page cleanly before triggering multi-turn build. */
    step_display(0);

    const unsigned initial_presents = g_h.presents;
    const unsigned initial_refreshes = g_h.refreshes;
    const unsigned initial_timers = g_h.timer_ticks;
    const unsigned initial_reads = g_h.pointer_reads;

    /* Key tap starts the 32-node callback; turn 1 adds LUA_UI_TURN_NODES and yields. */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(strstr(g_h.logs, "start|") != NULL);
    assert(strstr(g_h.logs, "done|") == NULL);

    unsigned mid_turns = 0;
    bool finished = false;
    for (int i = 0; i < 32; ++i) {
        const unsigned t_before = g_h.timer_ticks;
        const unsigned p_before = g_h.pointer_reads;
        step_display(1);
        assert(g_h.timer_ticks > t_before);
        assert(g_h.pointer_reads == p_before + 1);
        if (strstr(g_h.logs, "done|") != NULL) {
            finished = true;
            break;
        }
        ++mid_turns;
        /* Half-built turns MUST produce 0 flushes (the legacy refr_timer path leaks here). */
        assert(g_h.presents == initial_presents);
        assert(g_h.refreshes == initial_refreshes);
        assert(g_h.defer_held);
    }

    assert(finished);
    assert(mid_turns >= 2);
    assert(g_h.timer_ticks > initial_timers + mid_turns);
    assert(g_h.pointer_reads > initial_reads + mid_turns);
    assert(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    assert(lua_ui_stats(ui).turns_peak >= 4);
    /* Released on completion, and the final step presented exactly 1 complete frame. */
    assert(g_h.defer_true_calls >= 1);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 1);
    assert(g_h.refreshes == initial_refreshes + 1);
    assert(g_h.presents > initial_presents);

    /* One more idle step must not spuriously flush pixels (no dirty areas left). */
    const unsigned after_presents = g_h.presents;
    step_display(0);
    assert(g_h.presents == after_presents);

    assert(lua_ui_close(ui));
    lv_timer_delete(probe);
    lv_obj_delete(root);
}

/* ---- Case 2: Mid-turn Lua script error releases defer immediately ---- */
static void test_mid_turn_script_error_releases_defer(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(true, false);
    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_MID_ERROR, sizeof(SCRIPT_MID_ERROR) - 1,
                       "err.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);
    step_display(0);

    /* Turn 1 yields mid-build and holds defer. */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(strstr(g_h.logs, "start|") != NULL);
    assert(g_h.defer_held);
    assert(lua_ui_fault(ui, NULL) == LUA_UI_OK);

    /* Advance until the script raises 'mid_turn_boom'. */
    for (int i = 0; i < 16 && lua_ui_fault(ui, NULL) == LUA_UI_OK; ++i) {
        step_display(0);
    }
    const char *why = NULL;
    assert(lua_ui_fault(ui, &why) == LUA_UI_SCRIPT);
    assert(why && strstr(why, "mid_turn_boom") != NULL);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 1);

    /* Fallback C UI renders immediately with zero deadlock. */
    force_c_redraw_and_verify_present(g_h.screen, 0x00ff00);

    assert(lua_ui_close(ui));
    lv_obj_delete(root);
}

/* ---- Case 3: Mid-turn timeout (LUA_UI_SPREAD_US) releases defer immediately ---- */
static void test_mid_turn_timeout_releases_defer(void)
{
    reset_case_counters();
    /* Each clock read advances 2500 us so turn 1 yields at TURN_US (8000 us). */
    g_h.fake_step_us = 2500;
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(true, true);
    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_MID_TIMEOUT, sizeof(SCRIPT_MID_TIMEOUT) - 1,
                       "timeout.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);
    step_display(0);

    /* Turn 1 yields due to TURN_US and holds defer_refresh. */
    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(g_h.defer_held);
    assert(lua_ui_fault(ui, NULL) == LUA_UI_OK);

    /* Keep per-read step below LUA_UI_TURN_US so build_on progresses into the loop
     * where repeated hook checks cross LUA_UI_CALLBACK_US (20 ms) and trip LUA_UI_TIME. */
    g_h.fake_step_us = 600;
    for (int i = 0; i < 16 && lua_ui_fault(ui, NULL) == LUA_UI_OK; ++i) {
        step_display(0);
    }
    assert(lua_ui_fault(ui, NULL) == LUA_UI_TIME);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 1);

    force_c_redraw_and_verify_present(g_h.screen, 0x0088ff);

    assert(lua_ui_close(ui));
    lv_obj_delete(root);
}

/* ---- Case 4: Pause (cover) releases defer so overlay renders; resume re-holds ---- */
static void test_pause_cover_and_resume(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(true, false);
    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_BUILD_32, sizeof(SCRIPT_BUILD_32) - 1,
                       "pause.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);
    step_display(0);

    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(strstr(g_h.logs, "start|") != NULL);
    assert(strstr(g_h.logs, "done|") == NULL);
    assert(g_h.defer_held);

    /* Cover pauses Lua -> must release defer immediately so cover page commits. */
    lua_ui_pause(ui, true);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 1);
    force_c_redraw_and_verify_present(g_h.screen, 0xff4400);
    assert(strstr(g_h.logs, "done|") == NULL);

    /* Uncover resumes Lua -> must re-acquire defer while half-built work finishes. */
    const unsigned true_before = g_h.defer_true_calls;
    lua_ui_pause(ui, false);
    assert(g_h.defer_held);
    assert(g_h.defer_true_calls == true_before + 1);

    const unsigned presents_before = g_h.presents;
    const unsigned refreshes_before = g_h.refreshes;
    bool finished = false;
    for (int i = 0; i < 32; ++i) {
        step_display(0);
        if (strstr(g_h.logs, "done|") != NULL) {
            finished = true;
            break;
        }
        assert(g_h.presents == presents_before);
        assert(g_h.refreshes == refreshes_before);
        assert(g_h.defer_held);
    }
    assert(finished);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 2);
    assert(g_h.refreshes == refreshes_before + 1);
    assert(g_h.presents > presents_before);
    assert(lua_ui_fault(ui, NULL) == LUA_UI_OK);

    assert(lua_ui_close(ui));
    lv_obj_delete(root);
}

/* ---- Case 5: Same-id hot-replace via ui_switch while old script holds defer ---- */
static void test_same_id_hot_replace_releases_old_holder(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(true, false);
    ui_switch_t *sw = ui_switch_create(root, PANEL_W, PANEL_H, &g_fallback_face);
    assert(sw != NULL);

    assert(ui_switch_to_lua(sw, &host, SCRIPT_BUILD_32, sizeof(SCRIPT_BUILD_32) - 1,
                            "v1.lua") == LUA_UI_OK);
    step_display(0);
    ui_switch_key(sw, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(strstr(g_h.logs, "start|") != NULL);
    assert(strstr(g_h.logs, "done|") == NULL);
    assert(g_h.defer_held);
    lv_obj_t *const old_holder = g_h.last_holder;
    assert(old_holder != NULL);

    /* Hot-replace with another script bearing the same id ('same_app').
     * Old instance must release its hold before deleting old_holder so the new
     * instance can cleanly acquire single-holder defer without XIAOTAI_ERR_BUSY. */
    assert(ui_switch_to_lua(sw, &host, SCRIPT_BUILD_24_ALT, sizeof(SCRIPT_BUILD_24_ALT) - 1,
                            "v2.lua") == LUA_UI_OK);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 1);
    assert(g_h.last_holder == old_holder);
    step_display(0);

    const unsigned presents_before = g_h.presents;
    const unsigned refreshes_before = g_h.refreshes;
    ui_switch_key(sw, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(strstr(g_h.logs, "alt_start|") != NULL);
    assert(strstr(g_h.logs, "alt_done|") == NULL);
    assert(g_h.defer_held);

    bool finished = false;
    for (int i = 0; i < 32; ++i) {
        step_display(0);
        if (strstr(g_h.logs, "alt_done|") != NULL) {
            finished = true;
            break;
        }
        assert(g_h.presents == presents_before);
        assert(g_h.refreshes == refreshes_before);
        assert(g_h.defer_held);
    }
    assert(finished);
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 2);
    assert(g_h.refreshes == refreshes_before + 1);
    assert(g_h.presents > presents_before);

    ui_switch_destroy(sw);
    lv_obj_delete(root);
}

/* ---- Case 6: Unload (lua_ui_close) mid-build releases before deleting holder ---- */
static void test_close_mid_build_releases_before_holder_delete(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(true, false);
    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_BUILD_32, sizeof(SCRIPT_BUILD_32) - 1,
                       "close.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);
    step_display(0);

    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(g_h.defer_held);

    /* host_defer_refresh() asserts lv_obj_is_valid(holder) && return XIAOTAI_OK,
     * proving release happens while holder is still alive. */
    assert(lua_ui_close(ui));
    assert(!g_h.defer_held);
    assert(g_h.defer_false_calls == 1);

    force_c_redraw_and_verify_present(g_h.screen, 0xaa00aa);
    lv_obj_delete(root);
}

/* ---- Case 7: External root delete (LV_EVENT_DELETE) before lua_ui_close -> 0 UAF ---- */
static void test_holder_deleted_first_no_uaf_and_no_deadlock(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(true, false);
    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_BUILD_32, sizeof(SCRIPT_BUILD_32) - 1,
                       "delroot.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);
    step_display(0);

    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(g_h.defer_held);

    /* Caller destroys mount root directly while defer is held. */
    lv_obj_delete(root);
    const unsigned false_after_delete = g_h.defer_false_calls;

    /* Closing afterwards must NOT call defer_refresh with NULL or freed holder. */
    assert(lua_ui_close(ui));
    assert(g_h.defer_false_calls == false_after_delete);

    /* ui_core released its refresh_holder via LV_EVENT_DELETE, so redraw works. */
    force_c_redraw_and_verify_present(g_h.screen, 0xffff00);
}

/* ---- Case 8: defer_refresh == NULL keeps legacy fallback path regression-free ---- */
static void test_null_defer_refresh_fallback_compatible(void)
{
    reset_case_counters();
    lv_obj_t *root = make_mount_root();
    lua_ui_host_t host = make_host(false, false);
    assert(host.defer_refresh == NULL);

    lua_ui_t *ui = NULL;
    char msg[192] = {0};
    assert(lua_ui_open(&ui, &host, SCRIPT_BUILD_32, sizeof(SCRIPT_BUILD_32) - 1,
                       "null_defer.lua", msg, sizeof(msg)) == LUA_UI_OK);
    assert(lua_ui_mount(ui, root, PANEL_W, PANEL_H) == LUA_UI_OK);
    lua_ui_update(ui, &g_snap);
    step_display(0);

    lua_ui_key(ui, LUA_UI_KEY_MAIN, LUA_UI_KEY_TAP);
    assert(strstr(g_h.logs, "start|") != NULL);
    assert(strstr(g_h.logs, "done|") == NULL);

    /* Exercise pause/resume and completion with NULL hook. */
    lua_ui_pause(ui, true);
    lua_ui_pause(ui, false);
    for (int i = 0; i < 32 && strstr(g_h.logs, "done|") == NULL; ++i) {
        step_display(0);
    }
    assert(strstr(g_h.logs, "done|") != NULL);
    assert(lua_ui_fault(ui, NULL) == LUA_UI_OK);
    assert(lua_ui_stats(ui).turns_peak >= 4);
    assert(g_h.defer_true_calls == 0);
    assert(g_h.defer_false_calls == 0);

    assert(lua_ui_close(ui));
    lv_obj_delete(root);
}

int main(void)
{
    harness_boot();
    test_multi_turn_defer_and_commit();
    test_mid_turn_script_error_releases_defer();
    test_mid_turn_timeout_releases_defer();
    test_pause_cover_and_resume();
    test_same_id_hot_replace_releases_old_holder();
    test_close_mid_build_releases_before_holder_delete();
    test_holder_deleted_first_no_uaf_and_no_deadlock();
    test_null_defer_refresh_fallback_compatible();
    harness_shutdown();
    return 0;
}
