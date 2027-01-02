// SPDX-License-Identifier: MIT
/* Replay the companion provider against the real UI surface registry. */
#include "ui_internal.h"
#include "host_check.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/ui_live.h"

static bool active;
bool __wrap_xiaotai_framework_active(void) { return active; }

static int unused(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx; (void)r; (void)src;
    return XIAOTAI_UI_SURFACE_OK;
}

static xiaotai_err_t strip(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x; (void)y; (void)w; (void)h; (void)pixels;
    return XIAOTAI_OK;
}

static xiaotai_err_t present(void *ctx, const xiaotai_live_video_frame_t *src,
                             const xiaotai_ui_surface_rect_t *dst, uint16_t bg)
{
    ASSERT_HOST(ctx && src->pixels && dst->width == 1 && bg == 42);
    ++*(unsigned *)ctx;
    return XIAOTAI_OK;
}

static xiaotai_err_t replaced(void *ctx, const xiaotai_live_video_frame_t *src,
                              const xiaotai_ui_surface_rect_t *dst, uint16_t bg)
{
    (void)ctx; (void)src; (void)dst; (void)bg;
    abort();
}

int main(void)
{
    const xiaotai_ui_surface_t first = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(first),
        .width = 320, .height = 240, .strip_rows = 4, .ops.present = unused,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
    };
    const xiaotai_live_display_t panel = {.width = 320, .height = 240, .strip_rows = 4, .present = strip};
    xiaotai_err_t (*install)(xiaotai_live_video_present_fn_t, void *) =
        xiaotai_live_ui_companion_video_presenter_install;
    unsigned calls = 0;
    ASSERT_HOST(install(NULL, &calls) == XIAOTAI_ERR_INVALID_ARG);
    ASSERT_HOST(install(present, NULL) == XIAOTAI_ERR_INVALID_STATE);
    ASSERT_HOST(!xiaotai_companion_ui_install(&panel, NULL));
    ASSERT_HOST(install(present, NULL) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_companion_ui_uninstall();

    enum { SHOW, RESET, CLEAR, REINSTALL };
    for (unsigned cycle = SHOW; cycle <= REINSTALL; ++cycle) {
        xiaotai_live_ui_provider_t provider = {0};
        ASSERT_HOST(!xiaotai_live_ui_install(&panel));
        ASSERT_HOST(!xiaotai_ui_surface_register(&first, NULL, NULL));
        ASSERT_HOST(!xiaotai_live_ui_companion_bind(NULL, NULL, &provider));
        if (cycle != RESET) {
            ASSERT_HOST(!install(replaced, NULL));
            ASSERT_HOST(!install(present, &calls));
            ASSERT_HOST(install(NULL, &calls) == XIAOTAI_ERR_INVALID_ARG);
            active = true;
            ASSERT_HOST(install(NULL, &calls) == XIAOTAI_ERR_INVALID_ARG);
            ASSERT_HOST(install(NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
            provider.cleanup();
            active = false;
        }
        if (cycle == CLEAR) {
            ASSERT_HOST(!install(NULL, NULL));
            ASSERT_HOST(!install(NULL, NULL));
        }
        ASSERT_HOST(!xiaotai_engine_ui_init());
        ASSERT_HOST(install(NULL, &calls) == XIAOTAI_ERR_INVALID_ARG);
        ASSERT_HOST(install(NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
        ASSERT_HOST(ui_display_at(0) && !ui_display_at(0)->video.present);
        ui_display_t *d = ui_display_at(1);
        ASSERT_HOST(d);
        if (cycle == SHOW || cycle == REINSTALL) {
            ASSERT_HOST(d->video.present == present && d->video.ctx == &calls);
            const uint8_t pixels[2] = {0};
            const xiaotai_live_video_frame_t frame = {
                .pixels = pixels, .size = sizeof(pixels), .width = 1, .height = 1, .stride_bytes = 2,
            };
            const xiaotai_ui_surface_rect_t dst = {.width = 1, .height = 1};
            ASSERT_HOST(!d->video.present(d->video.ctx, &frame, &dst, 42));
        } else {
            ASSERT_HOST(!d->video.present && !d->video.ctx);
        }
        provider.cleanup();
        ASSERT_HOST(!ui_display_at(1));
        ASSERT_HOST(xiaotai_ui_video_presenter_register(1, NULL, NULL) == XIAOTAI_ERR_NOT_FOUND);
        ASSERT_HOST(install(NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
        xiaotai_live_ui_reset();
    }
    ASSERT_HOST(calls == 2);
    return 0;
}
