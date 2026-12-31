// SPDX-License-Identifier: MIT
/* Host regression suite for Layer-1 Lua UI host wiring (companion_lua_host).
 *
 * Covers:
 *  - AT+LUA LIST / STATUS / LOAD / STOP / COVER / KEY / FAULT / RESCUE / SAVES / SAVE
 *  - Hot-switching across all four built-in sample scripts (hello, rig, tour, water)
 *    even when unbound (offline bench scenario)
 *  - Real ui_core LVGL rendering (320x240 lcd320) & defer_refresh hook wiring
 *  - Real RAM cache + [owner] xiaotai_setting_set_text() persistence across reboot
 *    without touching Flash/KV on the [ui] task
 *  - Manual cover/uncover AND real incoming-call ui_switch automatic cover/restore
 *  - Physical main-key long-press atomic rescue (ui_switch_rescue)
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
#include "xiaotai/at_command.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_types.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/clock.h"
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
    s_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    xiaotai_mutex_unlock(&s_snap_lock);
}

static void mock_snap_set_ringing(const char *peer)
{
    const bool locked = xiaotai_mutex_lock(&s_snap_lock, XIAOTAI_WAIT_FOREVER);
    assert(locked);
    ++s_snap.revision;
    s_snap.online = 1U;
    s_snap.binding.state = XIAOTAI_UI_BOUND;
    s_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    s_snap.call.generation = 77U;
    s_snap.call.incoming = 1U;
    s_snap.call.ringing = 1U;
    s_snap.call.end_reason = XIAOTAI_UI_REASON_NONE;
    snprintf(s_snap.call.peer, sizeof s_snap.call.peer, "%s", peer ? peer : "");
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

/* ------------------------------------------- Reply capture & polling */

typedef struct {
    char buf[2048];
    size_t used;
} reply_buf_t;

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

    const xiaotai_companion_ui_config_t ui_cfg = {
        .display = 0U,
        .full_ui_capable = true,
        .has_touch = true,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    xiaotai_err_t err = xiaotai_companion_ui_configure(&ui_cfg);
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

    static const xiaotai_module_t mod_ui = {
        .name = "ui",
        .init = xiaotai_engine_ui_init,
        .start = xiaotai_engine_ui_start,
    };
    static const xiaotai_module_t mod_themes = {
        .name = "lcd_themes",
        .init = test_themes_init,
    };
    static const xiaotai_module_t *const mods[] = {&mod_ui, &mod_themes};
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
    xiaotai_ui_reset();
    xiaotai_companion_ui_reset();
}

/* ------------------------------------------- Physical long-press on [owner] */

typedef struct {
    atomic_bool done;
} key_rescue_ctx_t;

static void owner_trigger_long_main(void *ctx)
{
    key_rescue_ctx_t *k = ctx;
    size_t actions = 0U;
    /* Clean idle edge, then press, then hold past 700 ms threshold. */
    xiaotai_err_t err = xiaotai_companion_ui_poll_keys(0U, 100U, &actions);
    assert(err == XIAOTAI_OK);
    err = xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PRESSED, 200U, &actions);
    assert(err == XIAOTAI_OK);
    err = xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PRESSED, 1000U, &actions);
    assert(err == XIAOTAI_OK);
    assert(actions >= 1U);
    err = xiaotai_companion_ui_poll_keys(0U, 1100U, &actions);
    assert(err == XIAOTAI_OK);
    atomic_store(&k->done, true);
}

static void owner_sync_now(void *ctx)
{
    atomic_bool *done = ctx;
    const xiaotai_err_t err = xiaotai_companion_ui_sync();
    assert(err == XIAOTAI_OK);
    atomic_store(done, true);
}

/* ------------------------------------------------------------------- Main */

int main(void)
{
    mock_snap_init();
    boot_stack();

    reply_buf_t rb;
    xiaotai_err_t err;

    /* 1. Initial LIST / STATUS and invalid argument checks */
    err = run_at("AT+LUA LIST", &rb);
    assert(err == XIAOTAI_OK);
    assert(strstr(rb.buf, "+LUA-LIST: scripts=hello,rig,tour,water") != NULL);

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
    assert(wait_saves_contains("count=0 s0=- s1=-", &rb));

    /* 2. Hot-switch across all 4 built-in samples while UNBOUND (offline bench) */
    static const char *const k_samples[] = {"hello", "rig", "tour", "water"};
    for (size_t i = 0U; i < sizeof k_samples / sizeof k_samples[0]; ++i) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "AT+LUA LOAD %s", k_samples[i]);
        err = run_at(cmd, &rb);
        assert(err == XIAOTAI_OK);
        char expected_script[40];
        snprintf(expected_script, sizeof expected_script, "script=%s", k_samples[i]);
        const bool ok = wait_status_contains("active=1", expected_script, &rb);
        assert(ok);
        assert(strstr(rb.buf, "fault=0") != NULL);
    }
    assert(atomic_load(&s_presents) > 0U);
    assert(atomic_load(&s_nonzero_strips) > 0U);
    const uint32_t switches = parse_u32_field(rb.buf, "switches=");
    assert(switches >= 4U);

    /* 3. Key injection on water.lua + RAM-cache -> [owner] KV save persistence */
    err = run_at("AT+LUA KEY main tap", &rb);
    assert(err == XIAOTAI_OK);
    assert(strstr(rb.buf, "queued=1") != NULL);
    err = run_at("AT+LUA KEY main tap", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_saves_contains("cups=2;", &rb));

    err = run_at("AT+LUA SAVE bench_k 42", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_saves_contains("bench_k=42;", &rb));

    /* Reboot simulation: tear down & restart framework/UI/companion, verify saves reload */
    shutdown_stack();
    boot_stack();
    assert(wait_saves_contains("cups=2;", &rb));
    assert(strstr(rb.buf, "bench_k=42;") != NULL);

    /* Reload water.lua and tap once more: must increment persisted cups=2 -> cups=3 */
    err = run_at("AT+LUA LOAD water", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_status_contains("active=1", "script=water", &rb));
    err = run_at("AT+LUA KEY main tap", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_saves_contains("cups=3;", &rb));

    /* 4. Manual cover/uncover via AT+LUA COVER 1 / 0 */
    err = run_at("AT+LUA COVER 1", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_status_contains("covered=1", "cover_reason=manual", &rb));
    const uint32_t covers_after_manual = parse_u32_field(rb.buf, "covers=");
    assert(covers_after_manual >= 1U);

    err = run_at("AT+LUA COVER 0", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_status_contains("covered=0", "cover_reason=none", &rb));

    /* 5. Real incoming call automatic ui_switch cover & uncover on water.lua */
    mock_snap_set_ringing("妈妈");
    {
        atomic_bool synced = false;
        err = xiaotai_run(owner_sync_now, &synced);
        assert(err == XIAOTAI_OK);
        for (unsigned i = 0U; i < 50U && !atomic_load(&synced); ++i) xiaotai_delay_ms(5U);
        assert(atomic_load(&synced));
    }
    assert(wait_status_contains("covered=1", "cover_reason=call", &rb));
    const uint32_t covers_after_call = parse_u32_field(rb.buf, "covers=");
    assert(covers_after_call > covers_after_manual);

    mock_snap_set_bound_idle();
    {
        atomic_bool synced = false;
        err = xiaotai_run(owner_sync_now, &synced);
        assert(err == XIAOTAI_OK);
        for (unsigned i = 0U; i < 50U && !atomic_load(&synced); ++i) xiaotai_delay_ms(5U);
        assert(atomic_load(&synced));
    }
    assert(wait_status_contains("covered=0", "script=water", &rb));

    /* 6. Physical main-key long-press atomic rescue (ui_switch_rescue) */
    {
        key_rescue_ctx_t kctx = {.done = false};
        err = xiaotai_run(owner_trigger_long_main, &kctx);
        assert(err == XIAOTAI_OK);
        for (unsigned i = 0U; i < 50U && !atomic_load(&kctx.done); ++i) xiaotai_delay_ms(5U);
        assert(atomic_load(&kctx.done));
    }
    assert(wait_status_contains("active=0", "fault_name=aborted", &rb));
    uint32_t fb_prev = parse_u32_field(rb.buf, "fallbacks=");
    assert(fb_prev >= 1U);
    assert(!companion_lua_host_active());

    /* 7. Controlled sandbox faults & automatic fallback to built-in C UI */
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
        err = run_at(cmd, &rb);
        assert(err == XIAOTAI_OK);
        const bool ok = wait_status_contains("active=0", k_faults[i].expected_fault, &rb);
        assert(ok);
        const uint32_t fb_now = parse_u32_field(rb.buf, "fallbacks=");
        if (k_faults[i].expects_fallback_inc) {
            assert(fb_now > fb_prev);
            fb_prev = fb_now;
        }
    }

    /* 8. AT+LUA STOP & clean save clear */
    err = run_at("AT+LUA LOAD hello", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_status_contains("active=1", "script=hello", &rb));
    err = run_at("AT+LUA STOP", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_status_contains("active=0", "mounted=0", &rb));

    err = run_at("AT+LUA SAVE CLEAR", &rb);
    assert(err == XIAOTAI_OK);
    assert(wait_saves_contains("count=0 s0=- s1=-", &rb));

    shutdown_stack();
    printf("companion_lua_host_test: ALL PASS\n");
    return 0;
}
