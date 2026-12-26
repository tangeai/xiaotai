// SPDX-License-Identifier: MIT
#include "xiaotai/companion_ui.h"
#include "xiaotai/live_assembly.h"
#include "../src/companion_video.h"
#include <assert.h>
#include <string.h>

static unsigned borrowed, released;
static uint8_t pixels[] = {0,1,0,2,0,0,0,3,0,4,0,0};
static bool acquire(void *ctx, uint32_t last, xiaotai_live_video_frame_t *out)
{
    assert(ctx == pixels && borrowed == released);
    if (last == 2) return false;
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
    assert(data && w && h && x+w <= 6 && y+h <= 4 && h <= 2 && borrowed == released);
    return XIAOTAI_OK;
}

int main(void)
{
    const xiaotai_live_display_t d = {.width=6, .height=4, .strip_rows=2, .present=present};
    const xiaotai_live_video_source_t src = {.ctx=pixels, .acquire=acquire, .release=release};
    xiaotai_live_ui_app_fn provider = xiaotai_companion_ui_app;
    for (unsigned i = 0; i < 3; ++i) {
        xiaotai_application_t app;
        assert(xiaotai_companion_ui_install(NULL, &src) == XIAOTAI_ERR_INVALID_ARG);
        assert(xiaotai_companion_ui_install(&d, &src) == XIAOTAI_OK);
        assert(xiaotai_companion_ui_install(&d, NULL) == XIAOTAI_ERR_INVALID_STATE);
        assert(provider(&app) == XIAOTAI_OK && app.start);
        xiaotai_companion_ui_uninstall();
        xiaotai_companion_ui_uninstall();
    }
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
    assert(companion_video_pending(&v)); /* truncated frame invalidates the picture */
    assert(borrowed == 2 && released == borrowed);
    assert(!companion_video_paint(&v, &target, 1, 1, 6, 4));
    assert(!companion_video_pending(&v));
    v.valid = true;
    assert(companion_video_pending(&v) && !v.valid); /* no frame clears once */
    assert(!companion_video_pending(&v));
    assert(released == borrowed);
    return 0;
}
