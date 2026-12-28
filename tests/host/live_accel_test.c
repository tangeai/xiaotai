// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_live.h"
#undef NDEBUG
#include <assert.h>

void check_live_accel_contract(const xiaotai_live_video_source_t *video);
void xiaotai_hal_live_test_stop(void);

#ifndef CONFIG_XIAOTAI_UI_LVGL
/* The no-graphics host never starts a theme. */
xiaotai_err_t xiaotai_engine_theme_lcd320_init(void) { assert(false); return XIAOTAI_FAIL; }
xiaotai_err_t xiaotai_engine_theme_lcd480_init(void) { assert(false); return XIAOTAI_FAIL; }
#endif

static xiaotai_err_t open_display(void *self, xiaotai_display_handles_t *handles)
{
    (void)self; (void)handles;
    return XIAOTAI_OK;
}

static xiaotai_err_t present(void *self, const xiaotai_rect_t *rect, const void *pixels)
{
    (void)self;
    assert(rect && pixels);
    return XIAOTAI_OK;
}

static const xiaotai_display_t *display(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_display_t panel = {
        .desc = {.width = 320, .height = 240, .pixel = XIAOTAI_PIXEL_RGB565, .buffer_align = 4},
        .open = open_display, .present = present,
    };
    return index ? NULL : &panel;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t ops = {.display = display};
    return &ops;
}

static bool acquire(void *ctx, uint32_t last, xiaotai_live_video_frame_t *out)
{
    (void)ctx; (void)last; (void)out;
    assert(false);
    return false;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx; (void)frame;
    assert(false);
}

static int unused_present(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *b)
{
    (void)ctx; (void)r; (void)b;
    assert(false);
    return -1;
}

static void registration_order(void)
{
    xiaotai_live_ui_provider_t ui = {.options.version = 42};
    const xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(surface),
        .width = 320, .height = 240, .strip_rows = 4, .ops.present = unused_present,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
    };
    uint32_t needs;
    xiaotai_live_display_t panel;
    assert(!xiaotai_hal_live_prepare(&needs, &panel));
    assert(!xiaotai_live_ui_install(&panel));
    unsigned count = 0;
    while (!xiaotai_ui_surface_register(&surface, NULL, NULL)) assert(++count < 256);
    assert(count && xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_engine_ui_init());
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_live_ui_reset();
    panel.width = panel.height = UINT16_MAX;
    assert(!xiaotai_live_ui_install(&panel));
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_INVALID_SIZE);
    const xiaotai_companion_ui_config_t secondary = {.display = 1, .full_ui_capable = true};
    assert(!xiaotai_companion_ui_configure(&secondary));
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){0}));
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ui.options.version == 42 && !ui.cleanup);
    xiaotai_ui_reset();
    xiaotai_live_ui_reset();
    xiaotai_companion_ui_reset();
}

int main(void)
{
    const xiaotai_live_video_source_t video = {.acquire = acquire, .release = release};
    check_live_accel_contract(&video);
    registration_order();
    xiaotai_hal_live_test_stop();
    check_live_accel_contract(&video);
    xiaotai_hal_live_test_stop();
    return 0;
}
