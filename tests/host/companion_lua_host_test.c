// SPDX-License-Identifier: MIT
/* Host regression suite for Layer-1 Lua UI host wiring (companion_lua_host).
 *
 * Covers:
 *  - Real xiaotai_at console stream path (LOAD, COVER, STOP, RESCUE, FAULT)
 *  - Hot-switching across all four built-in sample scripts (hello, rig, tour, water)
 *    even when unbound (offline bench scenario)
 *  - Real ui_core LVGL rendering (320x240 lcd320) & defer_refresh hook wiring
 *  - Real RAM cache + [owner] xiaotai_setting_set_text() persistence across reboot
 *    without touching Flash/KV on the [ui] task
 *  - Manual cover/uncover, real incoming-call auto-cover precedence, and
 *    first-frame interactive native call.incoming overlay projection
 *  - Realistic one-shot edge-bit physical main-key 700ms rescue + suppression
 *    across 3s/10s hold thresholds without triggering reprovision/factory reset
 *  - HOLD_END -> LUA_UI_KEY_RELEASE forwarding under XIAOTAI_FEATURE_ROOM=1
 *  - AUX1/AUX2 key mapping, stale exit intent filtering, and unmounted rescue safety
 *  - Sandbox fault injection (script, steps, mem, size) and auto-fallback to C UI
 *
 * Strictly NDEBUG-safe: #undef NDEBUG before <assert.h>, zero side effects in assert(). */
#undef NDEBUG
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "companion_lua_host.h"
#include "xiaotai/at.h"
#include "xiaotai/at_command.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/eventlog.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_types.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include "xiaotai/theme_lcd320.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/ui_theme.h"

/* ------------------------------------------- Thread-safe mock ui_contract */

static xiaotai_mutex_t s_snap_lock;
static xiaotai_ui_snapshot_t s_snap;
static atomic_uint s_post_count;

static void mock_snap_init(void)
{
    const xiaotai_err_t err = xiaotai_mutex_init(&s_snap_lock);
    assert(err == XIAOTAI_OK);
    memset(&s_snap, 0, sizeof s_snap);
    s_snap.version = XIAOTAI_UI_CONTRACT_VERSION;
    s_snap.size = sizeof s_snap;
    s_snap.revision = 1U;
    s_snap.binding.state = XIAOTAI_UI_UNBOUND; /* offline bench startup */
    s_snap.volume_percent = 60U;
    s_snap.actions = ~UINT64_C(0) >> 32;
    atomic_store(&s_post_count, 0U);
}

static void mock_snap_set_bound_idle(void)
{
    const bool locked = xiaotai_mutex_lock(&s_snap_lock, XIAOTAI_WAIT_FOREVER);
    assert(locked);
    ++s_snap.revision;
    s_snap.online = 1U;
    s_snap.binding.state = XIAOTAI_UI_BOUND;
    s_snap.call.state = XIAOTAI_UI_CALL_IDLE;
    s_snap.call.end_reason = XIAOTAI_UI_REASON_NONE;
    s_snap.call.peer[0] = '\0';
    s_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    s_snap.room.generation = 0U;
    s_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    xiaotai_mutex_unlock(&s_snap_lock);
}

static void mock_snap_set_ringing(const char *peer, uint64_t gen)
{
    const bool locked = xiaotai_mutex_lock(&s_snap_lock, XIAOTAI_WAIT_FOREVER);
    assert(locked);
    ++s_snap.revision;
    s_snap.online = 1U;
    s_snap.binding.state = XIAOTAI_UI_BOUND;
    s_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    s_snap.call.generation = gen;
    s_snap.call.incoming = 1U;
    s_snap.call.ringing = 1U;
    s_snap.call.end_reason = XIAOTAI_UI_REASON_NONE;
    snprintf(s_snap.call.peer, sizeof s_snap.call.peer, "%s", peer ? peer : "");
    xiaotai_mutex_unlock(&s_snap_lock);
}

static void mock_snap_set_room_active(uint64_t gen)
{
    const bool locked = xiaotai_mutex_lock(&s_snap_lock, XIAOTAI_WAIT_FOREVER);
    assert(locked);
    ++s_snap.revision;
    s_snap.online = 1U;
    s_snap.binding.state = XIAOTAI_UI_BOUND;
    s_snap.call.state = XIAOTAI_UI_CALL_IDLE;
    s_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    s_snap.room.generation = gen;
    snprintf(s_snap.room_code, sizeof s_snap.room_code, "123456");
    xiaotai_mutex_unlock(&s_snap_lock);
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof *out) return XIAOTAI_ERR_INVALID_SIZE;
    if (!xiaotai_mutex_lock(&s_snap_lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_FAIL;
    *out = s_snap;
    xiaotai_mutex_unlock(&s_snap_lock);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    if (!request) return XIAOTAI_ERR_INVALID_ARG;
    if (request->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (request->size != sizeof *request) return XIAOTAI_ERR_INVALID_SIZE;
    atomic_fetch_add(&s_post_count, 1U);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t g, uint16_t i, xiaotai_ui_contact_t *o)
{
    (void)g; (void)i; (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_contact_id(uint64_t g, uint8_t ch, uint16_t i, xiaotai_ui_contact_id_t *o)
{
    (void)g; (void)ch; (void)i; (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_find_contact(uint64_t g, uint8_t ch, const xiaotai_ui_contact_id_t *id, uint16_t *o)
{
    (void)g; (void)ch; (void)id; (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t rev, uint16_t i, xiaotai_ui_wechat_contact_t *o)
{
    (void)rev; (void)i; (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_recent_call(uint64_t rev, uint16_t i, xiaotai_ui_recent_call_t *o)
{
    (void)rev; (void)i; (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t rev, uint16_t i, xiaotai_ui_room_member_t *o)
{
    (void)rev; (void)i; (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_wechat_view(uint64_t rev, xiaotai_ui_wechat_view_t *o)
{
    (void)rev;
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    memset(o, 0, sizeof *o);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_video_view(uint64_t rev, xiaotai_ui_video_view_t *o)
{
    (void)rev;
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    memset(o, 0, sizeof *o);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_settings_view(uint64_t rev, xiaotai_ui_settings_view_t *o)
{
    (void)rev;
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    memset(o, 0, sizeof *o);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_network_view(uint64_t rev, xiaotai_ui_network_view_t *o)
{
    (void)rev;
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    memset(o, 0, sizeof *o);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_diag_view(uint64_t rev, xiaotai_ui_diag_view_t *o)
{
    (void)rev;
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    memset(o, 0, sizeof *o);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *o)
{
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    memset(o, 0, sizeof *o);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *o)
{
    (void)room_generation;
    (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

/* ------------------------------------------- Offscreen 320x240 display */

static atomic_uint s_presents;
static atomic_uint s_nonzero_strips;

static int test_present(void *ctx, const xiaotai_ui_surface_rect_t *rect,
                        const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    if (!rect || !src || !src->pixels || !rect->width || !rect->height) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    atomic_fetch_add(&s_presents, 1U);
    const uint8_t *p = src->pixels;
    const size_t n = (size_t)rect->width * rect->height * 2U;
    for (size_t i = 0U; i < n; i += 16U) {
        if (p[i] != 0U) {
            atomic_fetch_add(&s_nonzero_strips, 1U);
            break;
        }
    }
    return XIAOTAI_UI_SURFACE_OK;
}

static xiaotai_err_t test_pointer_read(void *ctx, xiaotai_ui_pointer_sample_t *out)
{
    (void)ctx;
    *out = (xiaotai_ui_pointer_sample_t){0};
    return XIAOTAI_OK;
}

/* ------------------------------------------- Real console IO & reply buf */

typedef struct {
    char buf[4096];
    size_t used;
} reply_buf_t;

typedef struct {
    const char *input;
    size_t used;
    char text[4096];
} console_sink_t;

static console_sink_t s_console;

static size_t console_read(void *ctx, uint8_t *data, size_t capacity, uint32_t timeout_ms)
{
    console_sink_t *c = ctx;
    const size_t n = c->input ? strlen(c->input) : 0U;
    if (!n) {
        if (timeout_ms) xiaotai_delay_ms(timeout_ms < 5U ? timeout_ms : 5U);
        return 0U;
    }
    const size_t take = n < capacity ? n : capacity;
    memcpy(data, c->input, take);
    c->input += take;
    return take;
}

static xiaotai_err_t console_write(void *ctx, const char *text, size_t length)
{
    console_sink_t *c = ctx;
    if (c->used + length >= sizeof c->text) return XIAOTAI_ERR_NO_MEM;
    memcpy(c->text + c->used, text, length);
    c->used += length;
    c->text[c->used] = '\0';
    return XIAOTAI_OK;
}

static const xiaotai_at_io_t s_console_io = {
    .name = "test_uart",
    .read = console_read,
    .write = console_write,
    .self = &s_console,
};

static void run_console(const char *cmd, reply_buf_t *out)
{
    char line[128];
    const int n = snprintf(line, sizeof line, "%s\r\n", cmd);
    assert(n > 0 && (size_t)n < sizeof line);
    s_console.input = line;
    s_console.used = 0U;
    s_console.text[0] = '\0';
    bool done = false;
    for (unsigned i = 0U; i < 400U; ++i) {
        const xiaotai_err_t err = xiaotai_at_service(5U);
        assert(err == XIAOTAI_OK);
        if (strstr(s_console.text, "\r\nOK\r\n") ||
            strncmp(s_console.text, "OK\r\n", 4U) == 0 ||
            strstr(s_console.text, "ERROR:")) {
            done = true;
            break;
        }
    }
    assert(done);
    if (out) {
        memset(out, 0, sizeof *out);
        const size_t copy = s_console.used < sizeof out->buf - 1U ? s_console.used : sizeof out->buf - 1U;
        memcpy(out->buf, s_console.text, copy);
        out->buf[copy] = '\0';
        out->used = copy;
    }
}

static void capture_write(void *ctx, const char *text)
{
    reply_buf_t *rb = ctx;
    if (!rb || !text) return;
    const size_t n = strlen(text);
    const size_t rem = sizeof rb->buf - 1U - rb->used;
    const size_t take = n < rem ? n : rem;
    if (take) {
        memcpy(rb->buf + rb->used, text, take);
        rb->used += take;
    }
    if (rb->used + 1U < sizeof rb->buf) rb->buf[rb->used++] = '\n';
    rb->buf[rb->used] = '\0';
}

static xiaotai_err_t run_at(const char *cmd, reply_buf_t *rb)
{
    memset(rb, 0, sizeof *rb);
    const xiaotai_reply_t rep = {.write = capture_write, .ctx = rb};
    return xiaotai_command_run(cmd, &rep, 2000U);
}

static bool wait_status_contains(const char *needle1, const char *needle2, reply_buf_t *out)
{
    for (unsigned i = 0U; i < 150U; ++i) {
        const xiaotai_err_t err = run_at("AT+LUA STATUS", out);
        assert(err == XIAOTAI_OK);
        if (strstr(out->buf, needle1) && (!needle2 || strstr(out->buf, needle2))) {
            return true;
        }
        xiaotai_delay_ms(20U);
    }
    fprintf(stderr, "TIMEOUT waiting for [%s] [%s], last status:\n%s\n",
            needle1, needle2 ? needle2 : "", out->buf);
    return false;
}

static bool wait_saves_contains(const char *needle, reply_buf_t *out)
{
    /* lua_ui coalesces ui.save() with SAVE_MS=3000 before calling host.save(). */
    for (unsigned i = 0U; i < 250U; ++i) {
        const xiaotai_err_t err = run_at("AT+LUA SAVES", out);
        assert(err == XIAOTAI_OK);
        if (strstr(out->buf, needle)) return true;
        xiaotai_delay_ms(20U);
    }
    fprintf(stderr, "TIMEOUT waiting for save [%s], last saves:\n%s\n", needle, out->buf);
    return false;
}

static uint32_t parse_u32_field(const char *text, const char *key)
{
    const char *p = strstr(text, key);
    assert(p != NULL);
    p += strlen(key);
    char *ep = NULL;
    const unsigned long v = strtoul(p, &ep, 10);
    assert(ep != p);
    return (uint32_t)v;
}

/* ------------------------------------------- Boot / Reboot helper */

static xiaotai_err_t test_themes_init(void)
{
    xiaotai_err_t err = xiaotai_engine_theme_lcd320_init();
    if (err == XIAOTAI_OK) err = companion_lua_host_register_template();
    return err;
}

static void boot_stack(void)
{
    atomic_store(&s_presents, 0U);
    atomic_store(&s_nonzero_strips, 0U);
    memset(&s_console, 0, sizeof s_console);

    const xiaotai_at_config_t at_cfg = {
        .task_stack_bytes = XIAOTAI_AT_NO_TASK,
        .no_platform_console = true,
        .stream_timeout_ms = 3000U,
    };
    xiaotai_err_t err = xiaotai_eventlog_init(NULL);
    assert(err == XIAOTAI_OK);
    err = xiaotai_at_configure(&at_cfg);
    assert(err == XIAOTAI_OK);
    err = xiaotai_at_attach(&s_console_io);
    assert(err == XIAOTAI_OK);

    const xiaotai_companion_ui_config_t ui_cfg = {
        .display = 0U,
        .full_ui_capable = true,
        .has_touch = true,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |
                         XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_AUX1 |
                         XIAOTAI_LIVE_KEY_CAP_AUX2,
    };
    err = xiaotai_companion_ui_configure(&ui_cfg);
    assert(err == XIAOTAI_OK);

    const xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof surface,
        .width = 320U,
        .height = 240U,
        .strip_rows = 24U,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE | XIAOTAI_UI_SURFACE_HAS_TOUCH,
        .ops = {.present = test_present},
    };
    const xiaotai_ui_pointer_ops_t ptr = {.read = test_pointer_read};
    err = xiaotai_ui_surface_register(&surface, &ptr, NULL);
    assert(err == XIAOTAI_OK);

    static xiaotai_application_t s_app;
    memset(&s_app, 0, sizeof s_app);
    err = xiaotai_companion_ui_app(&s_app);
    assert(err == XIAOTAI_OK);

    static const xiaotai_module_t mod_at = {
        .name = "at",
        .init = xiaotai_engine_at_init,
        .start = xiaotai_engine_at_start,
    };
    static const xiaotai_module_t mod_ui = {
        .name = "ui",
        .init = xiaotai_engine_ui_init,
        .start = xiaotai_engine_ui_start,
    };
    static const xiaotai_module_t mod_themes = {
        .name = "lcd_themes",
        .init = test_themes_init,
    };
    static const xiaotai_module_t *const mods[] = {&mod_at, &mod_ui, &mod_themes};
    static const xiaotai_application_t *s_apps[1];
    s_apps[0] = &s_app;
    const xiaotai_framework_config_t fw = {
        .modules = mods,
        .module_count = sizeof mods / sizeof mods[0],
        .applications = s_apps,
        .application_count = 1U,
        .home = s_app.name,
    };
    err = xiaotai_framework_start(&fw);
    assert(err == XIAOTAI_OK);

    /* Drain initial +READY line from the console engine. */
    err = xiaotai_at_service(5U);
    assert(err == XIAOTAI_OK);

    /* Wait for display 0 to become ready. */
    bool ready = false;
    for (unsigned i = 0U; i < 100U; ++i) {
        xiaotai_ui_info_t info = {0};
        if (xiaotai_ui_inspect(0U, &info) == XIAOTAI_OK && info.ready) {
            ready = true;
            break;
        }
        xiaotai_delay_ms(10U);
    }
    assert(ready);
}

static void shutdown_stack(void)
{
    xiaotai_framework_reset();
    xiaotai_at_reset();
    xiaotai_eventlog_reset();
    xiaotai_ui_reset();
    xiaotai_companion_ui_reset();
}

/* ------------------------------------------- [owner] test callbacks */

static void owner_sync_now(void *ctx)
{
    atomic_bool *done = ctx;
    const xiaotai_err_t err = xiaotai_companion_ui_sync();
    assert(err == XIAOTAI_OK);
    atomic_store(done, true);
}

typedef struct {
    const char *s0;
    const char *s1;
    atomic_bool done;
} owner_corrupt_saves_t;

static void owner_write_save_slots_cb(void *ctx)
{
    owner_corrupt_saves_t *c = ctx;
    xiaotai_err_t err = xiaotai_setting_set_text("companion.lua.s0", c->s0);
    assert(err == XIAOTAI_OK);
    err = xiaotai_setting_set_text("companion.lua.s1", c->s1);
    assert(err == XIAOTAI_OK);
    atomic_store(&c->done, true);
}

static void write_save_slots_on_owner(const char *s0, const char *s1)
{
    owner_corrupt_saves_t req = {.s0 = s0, .s1 = s1, .done = false};
    const xiaotai_err_t err = xiaotai_run(owner_write_save_slots_cb, &req);
    assert(err == XIAOTAI_OK);
    for (unsigned i = 0U; i < 50U && !atomic_load(&req.done); ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&req.done));
}

static void run_owner_sync(void)
{
    atomic_bool synced = false;
    const xiaotai_err_t err = xiaotai_run(owner_sync_now, &synced);
    assert(err == XIAOTAI_OK);
    for (unsigned i = 0U; i < 50U && !atomic_load(&synced); ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&synced));
}

/* P0-2: realistic one-shot PRESSED -> 0U... -> 700ms rescue -> 3s/10s hold suppression -> RELEASED. */
static void owner_trigger_long_main(void *ctx)
{
    atomic_bool *done = ctx;
    const unsigned posts_before = atomic_load(&s_post_count);
    size_t actions = 0U;

    xiaotai_err_t err = xiaotai_companion_ui_poll_keys(0U, 100U, &actions);
    assert(err == XIAOTAI_OK && actions == 0U);

    /* Single one-shot PRESSED edge at t=200. */
    err = xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PRESSED, 200U, &actions);
    assert(err == XIAOTAI_OK && actions == 0U);

    /* Subsequent 20 ms polls while held have raw_keys == 0U. */
    for (uint32_t t = 220U; t < 900U; t += 20U) {
        err = xiaotai_companion_ui_poll_keys(0U, t, &actions);
        assert(err == XIAOTAI_OK && actions == 0U);
    }

    /* Exact 700 ms threshold (t=900) triggers rescue once and suppresses main key. */
    err = xiaotai_companion_ui_poll_keys(0U, 900U, &actions);
    assert(err == XIAOTAI_OK && actions >= 1U);

    /* Continued hold past 3 s (reprovision) and 10 s (factory reset) must stay suppressed. */
    err = xiaotai_companion_ui_poll_keys(0U, 3500U, &actions);
    assert(err == XIAOTAI_OK && actions == 0U);
    err = xiaotai_companion_ui_poll_keys(0U, 11000U, &actions);
    assert(err == XIAOTAI_OK && actions == 0U);

    /* Final RELEASED edge must not emit short click or reprovision. */
    err = xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_RELEASED, 11200U, &actions);
    assert(err == XIAOTAI_OK && actions == 0U);
    assert(atomic_load(&s_post_count) == posts_before);

    atomic_store(done, true);
}

/* P1-3: HOLD_END must reach Lua (LUA_UI_KEY_RELEASE) when st->ptt_generation == 0 under ROOM=1. */
static void owner_test_ptt_hold_release(void *ctx)
{
    atomic_bool *done = ctx;
    const unsigned posts_before = atomic_load(&s_post_count);
    size_t actions = 0U;

    xiaotai_err_t err = xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PTT_PRESSED, 20000U, &actions);
    assert(err == XIAOTAI_OK && actions == 1U);
    err = xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PTT_RELEASED, 20200U, &actions);
    assert(err == XIAOTAI_OK && actions == 1U);
    assert(atomic_load(&s_post_count) == posts_before);

    /* P2-2: AUX1 and AUX2 must map cleanly into Lua key events. */
    const xiaotai_key_gesture_event_t ev_aux1 = {.key = XIAOTAI_KEY_ID_AUX1, .kind = XIAOTAI_KEY_GESTURE_SHORT};
    const xiaotai_key_gesture_event_t ev_aux2 = {.key = XIAOTAI_KEY_ID_AUX2, .kind = XIAOTAI_KEY_GESTURE_SHORT};
    const bool ok_aux1 = companion_lua_host_dispatch_key(&ev_aux1);
    const bool ok_aux2 = companion_lua_host_dispatch_key(&ev_aux2);
    assert(ok_aux1 && ok_aux2);

    atomic_store(done, true);
}

/* ------------------------------------------------------------------- Main */

int main(void)
{
    mock_snap_init();
    boot_stack();

    reply_buf_t rb;
    xiaotai_err_t err;
    bool ok;

    /* 1. Initial LIST / STATUS and invalid argument checks */
    err = run_at("AT+LUA LIST", &rb);
    assert(err == XIAOTAI_OK);
    assert(strstr(rb.buf, "+LUA-LIST: scripts=hello,rig,tour,water,focus,habits") != NULL);

    err = run_at("AT+LUA STATUS", &rb);
    assert(err == XIAOTAI_OK);
    assert(strstr(rb.buf, "active=0") != NULL);

    err = run_at("AT+LUA LOAD unknown", &rb);
    assert(err == XIAOTAI_ERR_INVALID_ARG);
    err = run_at("AT+LUA FAULT unknown", &rb);
    assert(err == XIAOTAI_ERR_INVALID_ARG);
    err = run_at("AT+LUA KEY bad tap", &rb);
    assert(err == XIAOTAI_ERR_INVALID_ARG);

    /* Ensure clean initial saves */
    err = run_at("AT+LUA SAVE CLEAR", &rb);
    assert(err == XIAOTAI_OK);
    ok = wait_saves_contains("count=0 s0=- s1=-", &rb);
    assert(ok);

    /* 2. P1-4: Unmounted rescue must NOT leak s_rescue_pending to the next LOAD */
    err = run_at("AT+LUA KEY main long", &rb);
    assert(err == XIAOTAI_OK);
    run_console("AT+LUA LOAD hello", &rb);
    assert(strstr(rb.buf, "+LUA-LOAD: script=hello ok=1") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);
    xiaotai_delay_ms(80U);
    err = run_at("AT+LUA STATUS", &rb);
    assert(err == XIAOTAI_OK);
    assert(strstr(rb.buf, "active=1") != NULL);
    assert(strstr(rb.buf, "script=hello") != NULL);
    assert(strstr(rb.buf, "fault=0") != NULL);

    /* 3. P0-4: Full real console stream E2E (COVER, STOP, LOAD, RESCUE, FAULT) with zero timeout */
    run_console("AT+LUA COVER 1", &rb);
    assert(strstr(rb.buf, "+LUA-COVER: covered=1 reason=manual") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);

    run_console("AT+LUA COVER 0", &rb);
    assert(strstr(rb.buf, "+LUA-COVER: covered=0 reason=none") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);

    run_console("AT+LUA STOP", &rb);
    assert(strstr(rb.buf, "+LUA-STOP: active=0") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);
    assert(strstr(rb.buf, "TIMEOUT") == NULL);

    run_console("AT+LUA LOAD rig", &rb);
    assert(strstr(rb.buf, "+LUA-LOAD: script=rig ok=1") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);

    run_console("AT+LUA RESCUE", &rb);
    assert(strstr(rb.buf, "+LUA-RESCUE:") != NULL);
    assert(strstr(rb.buf, "active=0") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);
    assert(strstr(rb.buf, "TIMEOUT") == NULL);

    run_console("AT+LUA FAULT script", &rb);
    assert(strstr(rb.buf, "+LUA-FAULT: kind=script") != NULL);
    assert(strstr(rb.buf, "fault_name=script") != NULL);
    assert(strstr(rb.buf, "active=0") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);

    /* 4. Hot-switch across all 6 built-in samples while UNBOUND (offline bench) */
    static const char *const k_samples[] = {"hello", "rig", "tour", "focus", "habits", "water"};
    for (size_t i = 0U; i < sizeof k_samples / sizeof k_samples[0]; ++i) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "AT+LUA LOAD %s", k_samples[i]);
        run_console(cmd, &rb);
        char expected_script[40];
        snprintf(expected_script, sizeof expected_script, "script=%s ok=1", k_samples[i]);
        assert(strstr(rb.buf, expected_script) != NULL);
        assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);
    }
    assert(atomic_load(&s_presents) > 0U);
    assert(atomic_load(&s_nonzero_strips) > 0U);
    err = run_at("AT+LUA STATUS", &rb);
    assert(err == XIAOTAI_OK);
    const uint32_t switches = parse_u32_field(rb.buf, "switches=");
    assert(switches >= 6U);

    /* 5. P1-4: Stale exit intent from earlier load generation must NOT kill active script */
    {
        const xiaotai_args_t stale_args = {.value = 1};
        err = xiaotai_intent_post("companion.lua.exited", &stale_args);
        assert(err == XIAOTAI_OK);
        xiaotai_delay_ms(60U);
        err = run_at("AT+LUA STATUS", &rb);
        assert(err == XIAOTAI_OK);
        assert(strstr(rb.buf, "active=1") != NULL);
        assert(strstr(rb.buf, "script=water") != NULL);
        assert(companion_lua_host_active());
    }

    /* 6. Key injection on water.lua + RAM-cache -> [owner] KV save persistence */
    err = run_at("AT+LUA KEY main tap", &rb);
    assert(err == XIAOTAI_OK);
    assert(strstr(rb.buf, "queued=1") != NULL);
    err = run_at("AT+LUA KEY main tap", &rb);
    assert(err == XIAOTAI_OK);
    ok = wait_saves_contains("cups=2;", &rb);
    assert(ok);

    err = run_at("AT+LUA SAVE bench_k 42", &rb);
    assert(err == XIAOTAI_OK);
    ok = wait_saves_contains("bench_k=42;", &rb);
    assert(ok);

    /* Reboot simulation: tear down & restart framework/UI/companion, verify saves reload */
    shutdown_stack();
    boot_stack();
    ok = wait_saves_contains("cups=2;", &rb);
    assert(ok);
    assert(strstr(rb.buf, "bench_k=42;") != NULL);

    /* Reload water.lua and tap once more: must increment persisted cups=2 -> cups=3 */
    run_console("AT+LUA LOAD water", &rb);
    assert(strstr(rb.buf, "script=water ok=1") != NULL);
    err = run_at("AT+LUA KEY main tap", &rb);
    assert(err == XIAOTAI_OK);
    ok = wait_saves_contains("cups=3;", &rb);
    assert(ok);

    /* 7. P1-3 & P2-2: HOLD_END -> LUA_UI_KEY_RELEASE under XIAOTAI_FEATURE_ROOM=1 + AUX1/AUX2 */
    mock_snap_set_room_active(99U);
    run_owner_sync();
    {
        atomic_bool done = false;
        err = xiaotai_run(owner_test_ptt_hold_release, &done);
        assert(err == XIAOTAI_OK);
        for (unsigned i = 0U; i < 50U && !atomic_load(&done); ++i) xiaotai_delay_ms(5U);
        assert(atomic_load(&done));
    }
    mock_snap_set_bound_idle();
    run_owner_sync();

    /* 8. P1-2: First-frame interactive incoming call overlay on water.lua (NO prior manual cover) */
    mock_snap_set_ringing("爸爸", 70U);
    run_owner_sync();
    {
        xiaotai_companion_ui_info_t info = {0};
        err = xiaotai_companion_ui_inspect(&info);
        assert(err == XIAOTAI_OK);
        assert(strcmp(info.overlay_id, "call.incoming") == 0);
    }
    ok = wait_status_contains("covered=1", "cover_reason=call", &rb);
    assert(ok);
    mock_snap_set_bound_idle();
    run_owner_sync();
    ok = wait_status_contains("covered=0", "script=water", &rb);
    assert(ok);
    {
        xiaotai_companion_ui_info_t info = {0};
        err = xiaotai_companion_ui_inspect(&info);
        assert(err == XIAOTAI_OK);
        assert(info.overlay_id[0] == '\0');
    }

    /* 9. P1-2: Manual cover auto-revoked when real incoming call arrives; COVER 0 cannot unpause */
    run_console("AT+LUA COVER 1", &rb);
    assert(strstr(rb.buf, "covered=1 reason=manual") != NULL);
    const uint32_t covers_after_manual = parse_u32_field(rb.buf, "covers=");
    assert(covers_after_manual >= 1U);

    mock_snap_set_ringing("妈妈", 77U);
    run_owner_sync();
    {
        xiaotai_companion_ui_info_t info = {0};
        err = xiaotai_companion_ui_inspect(&info);
        assert(err == XIAOTAI_OK);
        assert(strcmp(info.overlay_id, "call.incoming") == 0);
    }
    ok = wait_status_contains("covered=1", "cover_reason=call", &rb);
    assert(ok);
    const uint32_t covers_after_call = parse_u32_field(rb.buf, "covers=");
    assert(covers_after_call > covers_after_manual);

    /* Removing manual cover while real call is active must keep real call cover & Lua paused. */
    run_console("AT+LUA COVER 0", &rb);
    assert(strstr(rb.buf, "covered=1 reason=call") != NULL);

    mock_snap_set_bound_idle();
    run_owner_sync();
    ok = wait_status_contains("covered=0", "script=water", &rb);
    assert(ok);

    /* 10. P0-2: Physical main-key realistic edge-bit long-press rescue + 3s/10s hold suppression */
    {
        atomic_bool done = false;
        err = xiaotai_run(owner_trigger_long_main, &done);
        assert(err == XIAOTAI_OK);
        for (unsigned i = 0U; i < 50U && !atomic_load(&done); ++i) xiaotai_delay_ms(5U);
        assert(atomic_load(&done));
    }
    ok = wait_status_contains("active=0", "fault_name=aborted", &rb);
    assert(ok);
    uint32_t fb_prev = parse_u32_field(rb.buf, "fallbacks=");
    assert(fb_prev >= 1U);
    assert(!companion_lua_host_active());

    /* 11. Controlled sandbox faults & automatic fallback to built-in C UI */
    static const struct {
        const char *kind;
        const char *expected_fault;
        bool expects_fallback_inc;
    } k_faults[] = {
        {"script", "fault_name=script", true},
        {"steps", "fault_name=steps", true},
        {"mem", "fault_name=memory", true},
        {"size", "fault_name=bad_source", false},
    };
    for (size_t i = 0U; i < sizeof k_faults / sizeof k_faults[0]; ++i) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "AT+LUA FAULT %s", k_faults[i].kind);
        run_console(cmd, &rb);
        assert(strstr(rb.buf, k_faults[i].expected_fault) != NULL);
        assert(strstr(rb.buf, "active=0") != NULL);
        assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);
        const uint32_t fb_now = parse_u32_field(rb.buf, "fallbacks=");
        if (k_faults[i].expects_fallback_inc) {
            assert(fb_now > fb_prev);
            fb_prev = fb_now;
        }
    }
    /* Sandbox-legal time probe must trip time or steps hook, never a nil-call script error. */
    run_console("AT+LUA FAULT time", &rb);
    assert(strstr(rb.buf, "fault_name=time") != NULL || strstr(rb.buf, "fault_name=steps") != NULL);
    assert(strstr(rb.buf, "fault_name=script") == NULL);
    assert(strstr(rb.buf, "active=0") != NULL);
    assert(strstr(rb.buf, "\r\nOK\r\n") != NULL);
    {
        const uint32_t fb_now = parse_u32_field(rb.buf, "fallbacks=");
        assert(fb_now > fb_prev);
    }

    /* 12. Corrupt / truncated / JSON save slot recovery across reboot */
    {
        write_save_slots_on_owner(";cups=5;{\"bad\":1};day=20000;trunc=",
                                  "bad=999999999999;sp= 3;min=-2147483648;tail");
        shutdown_stack();
        boot_stack();
        err = run_at("AT+LUA SAVES", &rb);
        assert(err == XIAOTAI_OK);
        assert(strstr(rb.buf, "count=3") != NULL);

        /* Saving a new value rewrites clean serialized slots without corrupt garbage. */
        err = run_at("AT+LUA SAVE clean_k 9", &rb);
        assert(err == XIAOTAI_OK);
        ok = wait_saves_contains("clean_k=9;", &rb);
        assert(ok);
        assert(strstr(rb.buf, "cups=5;") != NULL);
        assert(strstr(rb.buf, "day=20000;") != NULL);
        assert(strstr(rb.buf, "min=-2147483648;") != NULL);
        assert(strstr(rb.buf, "bad") == NULL && strstr(rb.buf, "trunc") == NULL);

        /* Pure broken JSON slots recover cleanly to 0 entries without crashing. */
        write_save_slots_on_owner("{\"cups\":3,\"broken\":[", "not_a_kv_entry_at_all");
        shutdown_stack();
        boot_stack();
        err = run_at("AT+LUA SAVES", &rb);
        assert(err == XIAOTAI_OK);
        assert(strstr(rb.buf, "count=0") != NULL);
    }

    /* 13. Stale queued keys from a stopped/unmounted session must NOT leak into next LOAD */
    {
        err = run_at("AT+LUA SAVE CLEAR", &rb);
        assert(err == XIAOTAI_OK);
        ok = wait_saves_contains("count=0 s0=- s1=-", &rb);
        assert(ok);

        run_console("AT+LUA LOAD hello", &rb);
        assert(strstr(rb.buf, "script=hello ok=1") != NULL);
        run_console("AT+LUA STOP", &rb);
        assert(strstr(rb.buf, "+LUA-STOP: active=0") != NULL);
        ok = wait_status_contains("active=0", "mounted=0", &rb);
        assert(ok);

        /* Any key sent while unmounted must return XIAOTAI_ERR_BUSY and never sit in key_q. */
        err = run_at("AT+LUA KEY main tap", &rb);
        assert(err == XIAOTAI_ERR_BUSY);
        assert(strstr(rb.buf, "queued=0") != NULL);
        err = run_at("AT+LUA KEY main tap", &rb);
        assert(err == XIAOTAI_ERR_BUSY);
        assert(strstr(rb.buf, "queued=0") != NULL);

        run_console("AT+LUA LOAD water", &rb);
        assert(strstr(rb.buf, "script=water ok=1") != NULL);
        xiaotai_delay_ms(80U);
        run_console("AT+LUA STOP", &rb);
        err = run_at("AT+LUA SAVES", &rb);
        assert(err == XIAOTAI_OK);
        assert(strstr(rb.buf, "cups=") == NULL);

        /* P2-1: Switching scripts via CMD_LOAD must clear any pending keys queued for previous script. */
        run_console("AT+LUA LOAD hello", &rb);
        assert(strstr(rb.buf, "script=hello ok=1") != NULL);
        for (int i = 0; i < 4; ++i) {
            err = run_at("AT+LUA KEY main tap", &rb);
            assert(err == XIAOTAI_OK);
            assert(strstr(rb.buf, "queued=1") != NULL);
        }
        run_console("AT+LUA LOAD water", &rb);
        assert(strstr(rb.buf, "script=water ok=1") != NULL);
        xiaotai_delay_ms(80U);
        run_console("AT+LUA STOP", &rb);
        err = run_at("AT+LUA SAVES", &rb);
        assert(err == XIAOTAI_OK);
        assert(strstr(rb.buf, "cups=") == NULL);

        /* P2-1: Switching via CMD_FAULT also clears pending keys before fault exit / next LOAD. */
        run_console("AT+LUA LOAD hello", &rb);
        assert(strstr(rb.buf, "script=hello ok=1") != NULL);
        for (int i = 0; i < 4; ++i) {
            err = run_at("AT+LUA KEY main tap", &rb);
            assert(err == XIAOTAI_OK);
            assert(strstr(rb.buf, "queued=1") != NULL);
        }
        run_console("AT+LUA FAULT script", &rb);
        assert(strstr(rb.buf, "fault_name=script") != NULL);
        assert(strstr(rb.buf, "active=0") != NULL);
        run_console("AT+LUA LOAD water", &rb);
        assert(strstr(rb.buf, "script=water ok=1") != NULL);
        xiaotai_delay_ms(80U);
        run_console("AT+LUA STOP", &rb);
        err = run_at("AT+LUA SAVES", &rb);
        assert(err == XIAOTAI_OK);
        assert(strstr(rb.buf, "cups=") == NULL);
    }

    /* 14. Final STOP & clean save clear */
    run_console("AT+LUA LOAD hello", &rb);
    assert(strstr(rb.buf, "script=hello ok=1") != NULL);
    run_console("AT+LUA STOP", &rb);
    assert(strstr(rb.buf, "+LUA-STOP: active=0") != NULL);
    ok = wait_status_contains("active=0", "mounted=0", &rb);
    assert(ok);

    err = run_at("AT+LUA SAVE CLEAR", &rb);
    assert(err == XIAOTAI_OK);
    ok = wait_saves_contains("count=0 s0=- s1=-", &rb);
    assert(ok);

    shutdown_stack();
    printf("companion_lua_host_test: ALL PASS\n");
    return 0;
}
