// SPDX-License-Identifier: MIT
#include "xiaotai/companion_ui.h"
#include "xiaotai/ui_live.h"
#include <pthread.h>
#include "../src/companion_video.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

#ifdef COMPANION_WRAP_INPUT
#include "../src/companion_ui_internal.h"
static xiaotai_ui_surface_t surface;
static xiaotai_ui_pointer_ops_t pointer;
static xiaotai_ui_video_source_t renderer;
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
    assert(display == 1 && src && src->pending && src->paint && src->placement && gen);
    renderer = *src;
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

static bool repeat_failure;
static xiaotai_err_t input_poll(xiaotai_live_input_t *out)
{
    if (repeat_failure) return XIAOTAI_ERR_BUSY;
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
    assert(pointer.read(pointer.ctx, &p) == XIAOTAI_OK && p.pressed && p.x == 1);
    repeat_failure = true;
    tick(NULL);
    assert(pointer.read(pointer.ctx, &p) != XIAOTAI_OK || !p.pressed);
    repeat_failure = false;
    tick(NULL);
    assert(reads == 10 && steps == 11 && hold_ends == 1); /* release arrives after seven queued moves */
    for (unsigned i = 0; i < 9; ++i) (void)pointer.read(pointer.ctx, &p);
    assert(!p.pressed);
    xiaotai_ui_snapshot_t snap = {.binding.state = XIAOTAI_UI_BOUND,
        .call = {.state = XIAOTAI_UI_CALL_TALKING, .generation = 9, .video = 1},
        .call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY};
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
static unsigned engine_steps;

xiaotai_err_t __wrap_xiaotai_engine_ui_init(void)
{
    assert(engine_steps++ == 0);
    return XIAOTAI_OK;
}

#ifdef TEST_SMALL_DISPLAY
enum { PANEL_WIDTH = 320, PANEL_HEIGHT = 240 };
#else
enum { PANEL_WIDTH = 800, PANEL_HEIGHT = 480 };
#endif

xiaotai_err_t __wrap_xiaotai_engine_theme_lcd320_init(void)
{
    assert(engine_steps++ == 1);
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_engine_theme_lcd480_init(void)
{
    assert(engine_steps++ == 2);
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_engine_theme_compact_init(void)
{
    assert(engine_steps++ == 3);
    return XIAOTAI_OK;
}

void __wrap_xiaotai_engine_ui_start(void)
{
    assert(engine_steps++ == 4);
}

static void test_binding(const xiaotai_live_video_source_t *src, const xiaotai_ui_surface_accel_t *ops,
                         void *ctx)
{
    const xiaotai_live_display_t panel = {
        .width=PANEL_WIDTH, .height=PANEL_HEIGHT, .strip_rows=16, .present=present, .poll=input_poll,
    };
    xiaotai_live_ui_provider_t ui = {0};
    assert(!xiaotai_live_ui_install(&(xiaotai_live_display_t){0}));
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_live_ui_reset();
    assert(!xiaotai_live_ui_install(&panel));
    assert(!xiaotai_live_video_ui_install(src));
    reject_surface = true;
    assert(xiaotai_live_ui_companion_bind(ops, ctx, &ui) == XIAOTAI_ERR_NO_MEM);
    assert(!ui.cleanup && !companion_live_installed() && !engine_steps);
    reject_surface = false;
    xiaotai_ui_surface_accel_t copy = *ops;
    assert(!xiaotai_live_ui_companion_bind(&copy, ctx, &ui));
    copy = (xiaotai_ui_surface_accel_t){0};
    const xiaotai_live_options_t selection = ui.options;
    assert(selection.ui_app(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_application_t app = {.name = "unchanged"};
    active = true;
    ui.cleanup();
    assert(companion_live_installed());
    assert(selection.ui_app(&app) == XIAOTAI_ERR_INVALID_STATE && !strcmp(app.name, "unchanged"));
    assert(xiaotai_live_ui_companion_bind(NULL, ctx, &ui) == XIAOTAI_ERR_INVALID_ARG);
    active = false;
    assert(selection.ui_app(&app) == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        assert(selection.modules[i]->init() == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        if (selection.modules[i]->start) selection.modules[i]->start();
    assert(engine_steps == 5);
    assert(selection.module_count == 2 && companion_live_installed());
    assert(strcmp(app.name, "companion_ui") == 0);
    assert(surface.width == PANEL_WIDTH && surface.height == PANEL_HEIGHT && pointer.read);
    assert(surface.pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565);
    xiaotai_ui_snapshot_t snap = {.binding.state = XIAOTAI_UI_BOUND,
        .call = {.state = XIAOTAI_UI_CALL_TALKING, .generation = 9, .video = 1},
        .call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY};
    companion_live_sync(&snap);
    assert(video_sets == 1 && renderer.pending(renderer.ctx));
    const companion_video_t *canvas = renderer.ctx;
    assert(canvas->accel.fill == ops->fill && canvas->accel.blit == ops->blit && canvas->accel_ctx == ctx);
    ui.cleanup();
    ui.cleanup();
    assert(!companion_live_installed() && !canvas->pixels && !canvas->accel_ctx && !canvas->accel.blit);
    assert(selection.ui_app(&app) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_ui_installed(NULL) && xiaotai_live_video_ui_installed(NULL));
    /* Rebind without a source. The base UI must not start video or keep the old canvas. */
    assert(!xiaotai_live_video_ui_install(NULL));
    assert(!xiaotai_live_ui_companion_bind(ops, ctx, &ui));
    companion_live_sync(&snap);
    assert(video_sets == 1 && !canvas->pixels && !canvas->accel_ctx);
    ui.cleanup();
    xiaotai_live_ui_reset();
    video_sets = 0;
}
#endif

static unsigned mock_fill_calls, mock_blit_calls;
static uint8_t mock_last_rot;
static xiaotai_ui_surface_rect_t mock_last_dst_rect;
static bool mock_blit_fail;
static bool mock_fill_fail;
static uint16_t s_hd_w = 360U, s_hd_h = 640U;

static int mock_accel_fill(void *ctx, const xiaotai_ui_surface_buffer_t *dst,
                           const xiaotai_ui_surface_rect_t *dst_rect, uint32_t color)
{
    assert(!ctx || ctx == &mock_fill_calls);
    (void)color;
    ++mock_fill_calls;
    if (mock_fill_fail) return XIAOTAI_UI_SURFACE_ERR_FAIL;
    memset(dst->pixels, 0, (size_t)dst->width * dst->height * 2U);
    (void)dst_rect;
    return XIAOTAI_UI_SURFACE_OK;
}

static int mock_accel_blit(void *ctx, const xiaotai_ui_surface_buffer_t *src,
                           const xiaotai_ui_surface_rect_t *src_rect,
                           const xiaotai_ui_surface_buffer_t *dst,
                           const xiaotai_ui_surface_rect_t *dst_rect,
                           uint8_t rotation_qturns)
{
    assert(!ctx || ctx == &mock_fill_calls);
    (void)src;
    (void)src_rect;
    ++mock_blit_calls;
    mock_last_rot = rotation_qturns;
    mock_last_dst_rect = *dst_rect;
    if (mock_blit_fail) return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    uint16_t *out = dst->pixels;
    for (uint16_t y = 0U; y < dst_rect->height; ++y) {
        for (uint16_t x = 0U; x < dst_rect->width; ++x) {
            out[(size_t)(dst_rect->y + y) * dst->width + (dst_rect->x + x)] = 0x1234U;
        }
    }
    return XIAOTAI_UI_SURFACE_OK;
}

static uint16_t s_hd_src[800U * 640U];
static uint32_t s_hd_seq;
static bool acquire_hd(void *ctx, uint32_t last, xiaotai_live_video_frame_t *out)
{
    (void)ctx;
    if (s_hd_seq == last) return false;
    *out = (xiaotai_live_video_frame_t){
        .pixels = (const uint8_t *)s_hd_src,
        .size = (size_t)s_hd_w * (size_t)s_hd_h * 2U,
        .width = s_hd_w,
        .height = s_hd_h,
        .stride_bytes = (uint32_t)s_hd_w * 2U,
        .rotation_deg = 0U,
        .swap_bytes = false,
        .sequence = s_hd_seq,
        .token = s_hd_src,
    };
    return true;
}
static void release_hd(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx;
    (void)frame;
}

static void test_video_accel_and_placement(void)
{
    static uint16_t canvas_800x480[800U * 480U];
    const xiaotai_ui_surface_accel_t accel = {.fill = mock_accel_fill, .blit = mock_accel_blit};
    companion_video_t v = {
        .source = {.acquire = acquire_hd, .release = release_hd},
        .accel = accel,
        .pixels = canvas_800x480,
        .pixels_capacity = sizeof(canvas_800x480),
        .width = 800U,
        .height = 480U,
        .call = true,
        .rotation_steps = 0U,
    };
    xiaotai_ui_surface_rect_t pic = {0};
    assert(!companion_video_placement(&v, 0U, 0U, 800U, 480U, &pic));

    /* Frame 1: portrait 360x640 into 800x480 -> 270x480 centered at even x=264, y=0. */
    mock_fill_calls = mock_blit_calls = 0U;
    mock_blit_fail = false;
    s_hd_seq = 1U;
    assert(companion_video_pending(&v));
    assert(mock_fill_calls == 1U && mock_blit_calls == 1U && mock_last_rot == 0U);
    assert(mock_last_dst_rect.x == 264U && mock_last_dst_rect.y == 0U &&
           mock_last_dst_rect.width == 270U && mock_last_dst_rect.height == 480U);
    assert(companion_video_placement(&v, 0U, 0U, 800U, 480U, &pic));
    assert(pic.x == 264U && pic.y == 0U && pic.width == 270U && pic.height == 480U);
    assert((pic.x & 1U) == 0U && (pic.width & 1U) == 0U);

    /* Frame 2 with same geometry: border fill is NOT repeated! */
    s_hd_seq = 2U;
    assert(companion_video_pending(&v));
    assert(mock_fill_calls == 1U && mock_blit_calls == 2U);

    /* Frame 3 with blit returning NOT_SUPPORTED: clean SW fallback succeeds. */
    mock_blit_fail = true;
    s_hd_src[0] = 0x5678U;
    s_hd_seq = 3U;
    assert(companion_video_pending(&v));
    assert(mock_blit_calls == 3U && v.last_used_sw);
    assert(canvas_800x480[264U] == 0x5678U);
    assert(canvas_800x480[0] == 0U);

    /* P0-1: Full-canvas frame (no borders, 480x288 -> 800x480) on fresh canvas MUST
     * still invoke initial clear_canvas via accel.fill once (never rely on CPU calloc). */
    companion_video_t full_v = {
        .source = {.acquire = acquire_hd, .release = release_hd},
        .accel = accel,
        .pixels = canvas_800x480,
        .pixels_capacity = sizeof(canvas_800x480),
        .width = 800U,
        .height = 480U,
        .call = true,
        .rotation_steps = 0U,
    };
    s_hd_w = 480U;
    s_hd_h = 288U;
    mock_fill_calls = mock_blit_calls = 0U;
    mock_blit_fail = false;
    mock_fill_fail = false;
    s_hd_seq = 10U;
    assert(companion_video_pending(&full_v));
    assert(mock_fill_calls == 1U && mock_blit_calls == 1U && !full_v.last_used_sw);
    /* Second full-canvas frame with same geometry does NOT repeat fill. */
    s_hd_seq = 11U;
    assert(companion_video_pending(&full_v));
    assert(mock_fill_calls == 1U && mock_blit_calls == 2U);

    /* P0-1: clear_canvas() return value is NEVER ignored; if accel.fill fails and falls back
     * to CPU memset, borders are still zeroed and blit runs safely with last_used_sw tracked. */
    full_v.borders_cleared = false;
    memset(canvas_800x480, 0xAA, sizeof(canvas_800x480));
    s_hd_w = 360U;
    s_hd_h = 640U;
    mock_fill_fail = true;
    mock_blit_fail = true;
    s_hd_seq = 12U;
    assert(companion_video_pending(&full_v));
    assert(full_v.last_used_sw && canvas_800x480[0] == 0U && canvas_800x480[264U] == 0x5678U);
    mock_fill_fail = false;
    mock_blit_fail = false;

    /* Fill and blit are independent operations. */
    full_v.accel.blit = NULL;
    full_v.borders_cleared = false;
    mock_fill_calls = mock_blit_calls = 0;
    ++s_hd_seq;
    assert(companion_video_pending(&full_v));
    assert(mock_fill_calls == 1 && !mock_blit_calls && full_v.last_used_sw);
    full_v.accel = (xiaotai_ui_surface_accel_t){.blit = mock_accel_blit};
    full_v.borders_cleared = false;
    ++s_hd_seq;
    assert(companion_video_pending(&full_v));
    assert(mock_fill_calls == 1 && mock_blit_calls == 1 && !full_v.last_used_sw);
}

/* Two renderers own separate canvases. Lifecycle calls stay serialized. */
typedef struct {
    uint16_t source, pixel;
    unsigned frames, blits;
    bool held;
} replay_t;

static bool next_frame(void *ctx, uint32_t last, xiaotai_live_video_frame_t *out)
{
    replay_t *r = ctx;
    assert(!r->held && r->frames == last);
    r->held = true;
    *out = (xiaotai_live_video_frame_t){
        .pixels = (const uint8_t *)&r->source, .size = 2, .stride_bytes = 2, .width = 1, .height = 1,
        .sequence = last + 1, .token = r,
    };
    return true;
}

static void finish_frame(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    replay_t *r = ctx;
    assert(r->held && frame->token == r && r->pixel == r->source);
    r->held = false;
    ++r->frames;
}

static int isolated_blit(void *ctx, const xiaotai_ui_surface_buffer_t *src,
                         const xiaotai_ui_surface_rect_t *sr, const xiaotai_ui_surface_buffer_t *dst,
                         const xiaotai_ui_surface_rect_t *dr, uint8_t turns)
{
    replay_t *r = ctx;
    assert(r->held && src->pixels == &r->source && dst->pixels == &r->pixel);
    assert(sr->width == 1 && dr->width == 1 && !turns);
    ++r->blits;
    return XIAOTAI_UI_SURFACE_ERR_BUSY;
}

static void *render_frames(void *ctx)
{
    replay_t *r = ctx;
    companion_video_t v = {
        .source = {.acquire = next_frame, .release = finish_frame, .ctx = r},
        .accel.blit = isolated_blit, .accel_ctx = r,
        .pixels = &r->pixel, .pixels_capacity = 2, .width = 1, .height = 1,
    };
    for (unsigned i = 0; i < 1000; ++i) {
        r->pixel = 0;
        assert(companion_video_pending(&v) && v.last_used_sw && !r->held);
        assert(r->blits == i + 1 && r->frames == i + 1);
    }
    return NULL;
}

static void test_independent_renderers(void)
{
    replay_t a = {.source = 0xaaaa}, b = {.source = 0xbbbb};
    pthread_t other;
    assert(!pthread_create(&other, NULL, render_frames, &a));
    render_frames(&b);
    assert(!pthread_join(other, NULL));
}

int main(void)
{
    test_independent_renderers();
    const xiaotai_live_display_t d = {.width=6, .height=4, .strip_rows=2, .present=present};
    const xiaotai_live_video_source_t src = {.ctx=pixels, .acquire=acquire, .release=release};
#ifdef TEST_COMPANION_START
    const xiaotai_live_video_source_t hd = {.acquire = acquire_hd, .release = release_hd};
    const xiaotai_ui_surface_accel_t accel = {.fill = mock_accel_fill, .blit = mock_accel_blit};
    s_hd_seq = 1;
    test_binding(&hd, &accel, &mock_fill_calls);
    assert(mock_fill_calls == 1 && mock_blit_calls == 1);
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
    assert(!companion_video_pending(NULL));
    companion_video_t incomplete = v;
    incomplete.source.acquire = NULL;
    assert(!companion_video_pending(&incomplete));
    incomplete.source = src;
    incomplete.source.release = NULL;
    assert(!companion_video_pending(&incomplete));
    assert(!borrowed && !released);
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
    test_video_accel_and_placement();
    return 0;
}
