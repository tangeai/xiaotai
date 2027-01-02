// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
#include "companion_video.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static xiaotai_ui_snapshot_t snap = {
    .revision = 1, .binding.state = XIAOTAI_UI_BOUND,
    .call = {.state = XIAOTAI_UI_CALL_TALKING, .generation = 1, .video = 1},
    .call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY,
};
static xiaotai_timer_fn_t tick;
static unsigned attempts, clears;
static uint32_t installed;
static bool reject = true, active;
static int64_t now;
static xiaotai_ui_video_source_t renderer;
static uint16_t picture[2];
static unsigned released;
static xiaotai_err_t result;
static unsigned canvas_w = 640, canvas_h = 480;

int64_t __wrap_xiaotai_time_us(void) { return now; }
bool __wrap_xiaotai_framework_active(void) { return active; }

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    CHECK(delay && fn && !ctx);
    tick = fn;
    *id = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *s)
{
    *s = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_companion_ui_sync(void)
{
    companion_live_sync(&snap);
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_ui_video_set(uint8_t display, const xiaotai_ui_video_source_t *src, uint32_t gen)
{
    CHECK(!display && src && src->pending && src->paint && gen && !installed);
    const companion_video_t *canvas = src->ctx;
    CHECK(canvas->width == canvas_w && canvas->height == canvas_h);
    CHECK(canvas->pixels_capacity == canvas_w * canvas_h * 2);
    CHECK(canvas->background == (canvas_w == 640 ? 0x10a3 : 0));
    ++attempts;
    if (reject) return XIAOTAI_ERR_NOT_SUPPORTED;
    renderer = *src;
    installed = gen;
    return XIAOTAI_OK;
}

void __wrap_xiaotai_ui_video_clear(uint8_t display, uint32_t gen)
{
    CHECK(!display && gen && gen == installed);
    installed = 0;
    ++clears;
}

static bool acquire(void *ctx, uint32_t last, xiaotai_live_video_frame_t *frame)
{
    (void)ctx;
    picture[0] = 0x1234 + last;
    picture[1] = 0xabcd;
    *frame = (xiaotai_live_video_frame_t){.pixels = (const uint8_t *)picture, .size = sizeof picture,
        .width = 2, .height = 1, .stride_bytes = 4, .sequence = last + 1, .rotation_deg = 270, .token = picture};
    return true;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx;
    CHECK(frame->token == picture && frame->rotation_deg == 270);
    picture[0] = picture[1] = 0;
    ++released;
}

xiaotai_err_t __wrap_xiaotai_ui_video_try_present(uint8_t display, const xiaotai_live_video_frame_t *src,
                                                uint16_t bg)
{
    CHECK(!display && src->pixels == (const uint8_t *)picture && !src->token && bg == 0x10a3);
    CHECK(src->rotation_deg == (snap.call.state == XIAOTAI_UI_CALL_IDLE ? 270 : 90));
    now += 230;
    return result;
}

static void draw(uint16_t expected)
{
    uint16_t pixel = 0;
    const xiaotai_ui_draw_target_t t = {.pixels = (uint8_t *)&pixel, .x = 320, .y = 100,
        .width = 1, .height = 1, .stride = 2, .pixel = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    CHECK(renderer.paint(renderer.ctx, &t, 0, 0, 640, 480));
    CHECK(pixel == expected);
}

static void direct_frames(void)
{
    const companion_video_t *v = renderer.ctx;
    CHECK(renderer.pending(renderer.ctx) && released == 1);
    CHECK(v->stat_frames == 1 && v->stat_direct_frames == 1 && v->stat_direct_us_sum == 230);
    draw(0x1234);
    result = XIAOTAI_ERR_BUSY;
    CHECK(renderer.pending(renderer.ctx) && released == 2);
    CHECK(v->stat_frames == 2 && v->stat_direct_frames == 1 && v->stat_sw_frames == 1);
    draw(0x1235);
    now += 2000000;
    result = XIAOTAI_OK;
    CHECK(renderer.pending(renderer.ctx) && released == 3);
    CHECK(!v->stat_frames && !v->stat_direct_frames && !v->stat_direct_us_sum);
    draw(0x1236);
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *data)
{
    (void)x; (void)y; (void)w; (void)h; (void)data;
    return XIAOTAI_OK;
}

static void advance(unsigned ticks)
{
    while (ticks--) {
        now += 20000;
        tick(NULL);
    }
}

static void full_canvas(const xiaotai_live_video_source_t *src, uint16_t w, uint16_t h)
{
    const xiaotai_live_display_t d = {.width = w, .height = h, .strip_rows = 2, .present = present};
    canvas_w = w;
    canvas_h = h;
    CHECK(!xiaotai_companion_ui_install(&d, src));
    companion_live_sync(&snap);
    CHECK(installed);
    companion_live_foreground(false);
    CHECK(!installed);
    xiaotai_companion_ui_uninstall();
}

int main(void)
{
    const xiaotai_live_display_t d = {.width = 800, .height = 480, .strip_rows = 2, .present = present};
    const xiaotai_live_video_source_t src = {.acquire = acquire, .release = release};
    reject = false;
    full_canvas(&src, 480, 320);
    full_canvas(&src, 320, 240);
    attempts = clears = 0;
    reject = true;
    canvas_w = 640;
    canvas_h = 480;
    CHECK(!xiaotai_companion_ui_install(&d, &src));
    snap.call_video_rotation = 1;
    active = true;
    companion_live_start();
    CHECK(attempts == 1 && !companion_video_available());
    advance(200);
    CHECK(attempts == 4 && !installed);
    for (unsigned i = 0; i < 100; ++i) companion_live_sync(&snap);
    CHECK(attempts == 4);
    /* Exhaustion applies to this snapshot only, even within a session. */
    ++snap.revision;
    advance(1);
    CHECK(attempts == 5 && !installed);
    companion_live_sync(&snap);
    CHECK(attempts == 5);
    reject = false;
    advance(20);
    CHECK(attempts == 6 && installed && companion_video_available());
    direct_frames();
    const uint32_t old = installed;
    ++snap.call.generation;
    ++snap.revision;
    advance(1);
    CHECK(clears == 1 && installed > old);
    reject = true;
    ++snap.call_video_rotation;
    ++snap.revision;
    advance(1);
    CHECK(clears == 2 && attempts == 8 && !installed);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    ++snap.revision;
    reject = false;
    advance(200);
    CHECK(attempts == 8 && !installed && !companion_video_available());
    reject = true;
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    ++snap.revision;
    advance(1);
    CHECK(attempts == 9 && !installed);
    companion_live_foreground(false);
    reject = false;
    advance(200);
    companion_live_foreground(true);
    advance(200);
    CHECK(attempts == 9 && !installed);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.view_video = true;
    snap.view.generation = 9;
    ++snap.revision;
    advance(1);
    CHECK(attempts == 10 && installed);
    CHECK(renderer.pending(renderer.ctx) && released == 4);
    draw(0xabcd);
    active = false;
    xiaotai_companion_ui_uninstall();
    return 0;
}
