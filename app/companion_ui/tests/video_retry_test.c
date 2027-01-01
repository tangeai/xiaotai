// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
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
    ++attempts;
    if (reject) return XIAOTAI_ERR_NOT_SUPPORTED;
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
    (void)ctx; (void)last; (void)frame;
    return false;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame) { (void)ctx; (void)frame; }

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

int main(void)
{
    const xiaotai_live_display_t d = {.width = 8, .height = 8, .strip_rows = 2, .present = present};
    const xiaotai_live_video_source_t src = {.acquire = acquire, .release = release};
    CHECK(!xiaotai_companion_ui_install(&d, &src));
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
    active = false;
    xiaotai_companion_ui_uninstall();
    return 0;
}
