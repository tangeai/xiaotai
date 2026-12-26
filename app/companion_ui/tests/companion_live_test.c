// SPDX-License-Identifier: MIT
#include "xiaotai/companion_ui.h"
#include "xiaotai/live_assembly.h"
#include "../src/companion_video.h"
#include <assert.h>
#include <string.h>

#ifdef COMPANION_WRAP_INPUT
#include "../src/companion_ui_internal.h"
static xiaotai_ui_surface_t surface;
static xiaotai_ui_pointer_ops_t pointer;
static xiaotai_timer_fn_t tick;
static xiaotai_key_gesture_state_t gesture;
static unsigned reads, steps, now, long_keys, hold_ends, video_sets, video_clears;
static bool active, busy, reject_surface;

bool __wrap_xiaotai_framework_active(void) { return active; }

xiaotai_err_t __wrap_xiaotai_ui_surface_register(const xiaotai_ui_surface_t *s,
                                                 const xiaotai_ui_pointer_ops_t *p, uint8_t *index)
{
    if (reject_surface) return XIAOTAI_ERR_NO_MEM;
    surface = *s;
    if (p) pointer = *p;
    if (index) *index = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_ui_video_set(uint8_t display, const xiaotai_ui_video_source_t *src, uint32_t gen)
{
    assert(display == 1 && src && gen);
    ++video_sets;
    return XIAOTAI_OK;
}

void __wrap_xiaotai_ui_video_clear(uint8_t display, uint32_t gen)
{
    assert(display == 1 && gen);
    ++video_clears;
}

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(delay && !ctx);
    *id = 1;
    tick = fn;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_companion_ui_poll_keys(uint32_t keys, uint32_t ms, size_t *actions)
{
    (void)ms;
    assert(!(keys & XIAOTAI_LIVE_INPUT_MORE));
    xiaotai_key_gesture_event_t events[XIAOTAI_KEY_EVENTS_MAX];
    *actions = xiaotai_key_gesture_step(&gesture, keys, now,
                                        reads <= 2 ? XIAOTAI_KEY_CTX_AI : XIAOTAI_KEY_CTX_ROOM_ACTIVE,
                                        events, XIAOTAI_KEY_EVENTS_MAX);
    for (size_t i = 0; i < *actions; ++i) {
        if (events[i].kind == XIAOTAI_KEY_GESTURE_LONG_700) ++long_keys;
        if (events[i].kind == XIAOTAI_KEY_GESTURE_HOLD_END) ++hold_ends;
    }
    ++steps;
    return XIAOTAI_OK;
}

static xiaotai_err_t input_poll(xiaotai_live_input_t *out)
{
    ++reads;
    if (reads == 2) return XIAOTAI_ERR_BUSY;
    *out = (xiaotai_live_input_t){.x = reads % 6, .y = 1, .down = reads < 10,
        .keys = reads == 1 ? XIAOTAI_LIVE_KEY_PRESSED :
                reads == 3 ? XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_INPUT_MORE :
                reads < 10 ? XIAOTAI_LIVE_INPUT_MORE : XIAOTAI_LIVE_KEY_PTT_RELEASED};
    return XIAOTAI_OK;
}

static void test_callbacks(xiaotai_live_display_t d, const xiaotai_live_video_source_t *src)
{
    d.poll = input_poll;
    d.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_MAIN;
    xiaotai_key_gesture_init(&gesture, d.declared_keys);
    assert(xiaotai_companion_ui_install(&d, src) == XIAOTAI_OK);
    uint16_t data[4] = {0};
    xiaotai_ui_surface_buffer_t buf = {.pixels = data, .size_bytes = sizeof data, .width = 2, .height = 1,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    xiaotai_ui_surface_rect_t area = {5, 0, 2, 1};
    assert(surface.ops.present(surface.ctx, &area, &buf) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    area.x = 0;
    buf.pixels = (uint8_t *)data + 1;
    assert(surface.ops.present(surface.ctx, &area, &buf) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    buf.pixels = data;
    busy = true;
    assert(surface.ops.present(surface.ctx, &area, &buf) == XIAOTAI_UI_SURFACE_ERR_BUSY);
    busy = false;
    active = true;
    now = 100;
    companion_live_start();
    xiaotai_ui_pointer_sample_t p = {0};
    assert(pointer.read(pointer.ctx, &p) == XIAOTAI_OK && p.pressed);
    now = 850;
    tick(NULL);
    assert(steps == 2 && long_keys == 1);
    assert(pointer.read(pointer.ctx, &p) != XIAOTAI_OK || !p.pressed);
    tick(NULL);
    assert(reads == 10 && steps == 10 && hold_ends == 1); /* release arrives after seven queued moves */
    for (unsigned i = 0; i < 9; ++i) (void)pointer.read(pointer.ctx, &p);
    assert(!p.pressed);
    xiaotai_ui_snapshot_t snap = {.binding.state = XIAOTAI_UI_BOUND,
        .call = {.state = XIAOTAI_UI_CALL_TALKING, .generation = 9, .video = 1}};
    companion_live_sync(&snap);
    snap.call_video_rotation = 1;
    companion_live_sync(&snap);
    assert(video_sets == 2 && video_clears == 1);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    companion_live_sync(&snap);
    assert(video_clears == 2);
    active = false;
    xiaotai_companion_ui_uninstall();
}
#endif

static unsigned borrowed, released;
static bool gap;
static uint8_t pixels[] = {0,1,0,2,0,0,0,3,0,4,0,0};
static bool acquire(void *ctx, uint32_t last, xiaotai_live_video_frame_t *out)
{
    assert(ctx == pixels && borrowed == released);
    if (gap || last == 2) return false;
    *out = (xiaotai_live_video_frame_t){
        .pixels = pixels, .size = last ? 1 : sizeof pixels, .stride_bytes = 6,
        .width = 2, .height = 2, .rotation_deg = 90, .swap_bytes = true,
        .sequence = last + 1, .token = ctx,
    };
    ++borrowed;
    return true;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    assert(frame->token == ctx && borrowed == released + 1);
    memset(pixels, 0xff, sizeof pixels);
    ++released;
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *data)
{
#ifdef COMPANION_WRAP_INPUT
    if (busy) return XIAOTAI_ERR_BUSY;
#endif
    assert(data && w && h && x+w <= 6 && y+h <= 4 && h <= 2 && borrowed == released);
    return XIAOTAI_OK;
}

#ifdef TEST_COMPANION_START
#include "../../status_panel/src/live_screen.h"
#include "xiaotai/esp_app.h"
static xiaotai_live_options_t selection;
static bool reject_options, headless;
static unsigned starts, engine_steps;

xiaotai_err_t __wrap_xiaotai_engine_ui_init(void)
{
    assert(engine_steps++ == 0);
    return XIAOTAI_OK;
}

#ifdef COMPANION_LCD320
enum { PANEL_WIDTH = 320, PANEL_HEIGHT = 240 };
xiaotai_err_t __wrap_xiaotai_engine_theme_lcd320_init(void)
#else
enum { PANEL_WIDTH = 800, PANEL_HEIGHT = 480 };
xiaotai_err_t __wrap_xiaotai_engine_theme_lcd480_init(void)
#endif
{
    assert(engine_steps++ == 1);
    return XIAOTAI_OK;
}

void __wrap_xiaotai_engine_ui_start(void)
{
    assert(engine_steps++ == 2);
}

xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *opts)
{
    if (reject_options) return XIAOTAI_ERR_INVALID_SIZE;
    return xiaotai_live_options_resolve(opts, &selection);
}

void xiaotai_app_start(const char *url, void (*boot)(void))
{
    assert(url && !boot);
    ++starts;
    if (reject_options) {
        assert(!selection.ui_app);
        assert(xiaotai_live_options_resolve(NULL, &selection) == XIAOTAI_OK);
    }
    assert(selection.ui_app(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!companion_live_installed());
    xiaotai_application_t app = {0};
    assert(selection.ui_app(&app) == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        assert(selection.modules[i]->init() == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        if (selection.modules[i]->start) selection.modules[i]->start();
    if (reject_options || reject_surface || headless) {
        assert(strcmp(app.name, "live_ui") == 0 && !companion_live_installed());
        assert(engine_steps == 0);
        return;
    }
    assert(engine_steps == 3);
    assert(selection.module_count == 2 && companion_live_installed());
    assert(strcmp(app.name, "companion_ui") == 0);
    assert(surface.width == PANEL_WIDTH && surface.height == PANEL_HEIGHT && pointer.read);
    assert(surface.pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565);
    xiaotai_ui_snapshot_t snap = {.binding.state = XIAOTAI_UI_BOUND,
        .call = {.state = XIAOTAI_UI_CALL_TALKING, .generation = 9, .video = 1}};
    companion_live_sync(&snap);
    assert(video_sets == 1);
    video_sets = 0;
}
#endif

int main(void)
{
    const xiaotai_live_display_t d = {.width=6, .height=4, .strip_rows=2, .present=present};
    const xiaotai_live_video_source_t src = {.ctx=pixels, .acquire=acquire, .release=release};
#ifdef TEST_COMPANION_START
    xiaotai_live_display_t panel = {.width=PANEL_WIDTH, .height=PANEL_HEIGHT, .strip_rows=16, .present=present, .poll=input_poll};
    reject_options = true;
    xiaotai_esp_app_start("test", NULL);
    assert(starts == 1 && selection.ui_app == xiaotai_live_ui_app);
    reject_options = false;
    headless = true;
    assert(xiaotai_live_ui_install(&(xiaotai_live_display_t){0}) == XIAOTAI_OK);
    xiaotai_esp_app_start("test", NULL);
    assert(starts == 2);
    xiaotai_live_ui_reset();
    headless = false;
    assert(xiaotai_live_ui_install(&panel) == XIAOTAI_OK);
    reject_surface = true;
    xiaotai_esp_app_start("test", NULL);
    assert(starts == 3);
    reject_surface = false;
    assert(xiaotai_live_video_ui_install(&src) == XIAOTAI_OK);
    xiaotai_esp_app_start("test", NULL);
    assert(starts == 4);
    assert(selection.ui_app && xiaotai_companion_ui_install(&d, NULL) == XIAOTAI_OK);
    xiaotai_companion_ui_uninstall();
#endif
    xiaotai_live_ui_app_fn provider = xiaotai_companion_ui_app;
    xiaotai_live_display_t bad = d;
    bad.strip_rows = 5;
    assert(xiaotai_companion_ui_install(&bad, NULL) == XIAOTAI_ERR_INVALID_ARG);
    bad = d;
    bad.declared_keys = XIAOTAI_LIVE_KEY_CAP_MAIN;
    assert(xiaotai_companion_ui_install(&bad, NULL) == XIAOTAI_ERR_INVALID_ARG);
    bad.declared_keys |= XIAOTAI_LIVE_KEY_CAPS_EXPLICIT;
    assert(xiaotai_companion_ui_install(&bad, NULL) == XIAOTAI_ERR_INVALID_ARG);
    bad.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | (1U << 16);
    assert(xiaotai_companion_ui_install(&bad, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_live_video_source_t partial = {.acquire = acquire};
    assert(xiaotai_companion_ui_install(&d, &partial) == XIAOTAI_ERR_INVALID_ARG);
    partial = (xiaotai_live_video_source_t){.release = release};
    assert(xiaotai_companion_ui_install(&d, &partial) == XIAOTAI_ERR_INVALID_ARG);
    for (unsigned i = 0; i < 3; ++i) {
        xiaotai_application_t app;
        assert(xiaotai_companion_ui_install(NULL, &src) == XIAOTAI_ERR_INVALID_ARG);
        assert(xiaotai_companion_ui_install(&d, &src) == XIAOTAI_OK);
        assert(xiaotai_companion_ui_install(&d, NULL) == XIAOTAI_ERR_INVALID_STATE);
        assert(provider(&app) == XIAOTAI_OK && app.start);
        xiaotai_companion_ui_uninstall();
        xiaotai_companion_ui_uninstall();
    }
#ifdef COMPANION_WRAP_INPUT
    test_callbacks(d, &src);
#endif
    uint16_t canvas[24];
    companion_video_t v = {.source = src, .pixels = canvas, .width = 6, .height = 4};
    assert(companion_video_pending(&v));
    assert(borrowed == 1 && released == borrowed);
    uint8_t strip[12] = {0};
    xiaotai_ui_draw_target_t target = {
        .pixels = strip, .x = 3, .y = 2, .width = 2, .height = 2, .stride = 6,
        .pixel = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .swap_bytes = true,
    };
    assert(companion_video_paint(&v, &target, 1, 1, 6, 4));
    const uint8_t expected[] = {0,3,0,1,0,0,0,4,0,2,0,0};
    assert(memcmp(strip, expected, sizeof strip) == 0);
    assert(!companion_video_paint(&v, &target, 5, 2, 1, 1));
    assert(canvas[0] == 0 && canvas[5] == 0);
    gap = true;
    for (unsigned i = 0; i < 7; ++i) {
        assert(!companion_video_pending(&v) && v.valid);
        assert(borrowed == 1 && released == borrowed);
        memset(strip, 0, sizeof strip);
        assert(companion_video_paint(&v, &target, 1, 1, 6, 4));
        assert(memcmp(strip, expected, sizeof strip) == 0);
    }
    gap = false;
    assert(!companion_video_pending(&v)); /* malformed replacement keeps the canvas */
    assert(borrowed == 2 && released == borrowed);
    assert(companion_video_paint(&v, &target, 1, 1, 6, 4));
    assert(memcmp(strip, expected, sizeof strip) == 0);
    assert(!companion_video_pending(&v) && v.valid);
    assert(!companion_video_pending(&v));
    assert(released == borrowed);
    assert(xiaotai_companion_ui_install(&d, NULL) == XIAOTAI_OK);
    assert(xiaotai_companion_ui_configure(NULL) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_companion_ui_uninstall();
    return 0;
}
