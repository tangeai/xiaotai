// SPDX-License-Identifier: MIT
/* The same application descriptor and value-only callbacks as the other
 * front ends. The installing main task is the only LVGL caller. */
#include "companion_ui.h"
#include "panel_private.h"
#include <errno.h>
#include "xiaotai_product_config.h"
#include <string.h>

static struct {
    xiaotai_live_display_t input;
    xiaotai_ui_surface_t surface;
    xiaotai_live_video_generation_fn generation;
    xiaotai_live_video_copy_fn copy;
    uint64_t last_media, last_business;
    uint32_t last_width, last_height;
    uint8_t last_rotation;
    bool installed, surface_ready, started;
} view;

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active() || view.installed) return XIAOTAI_ERR_INVALID_STATE;
    if (display->present) return XIAOTAI_ERR_NOT_SUPPORTED;
    view.input = *display;
    view.installed = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    if (source && (!!source->acquire != !!source->release)) return XIAOTAI_ERR_INVALID_ARG;
    if (source && source->acquire) return view.surface_ready ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_surface_install(const xiaotai_ui_surface_t *surface,
                                              xiaotai_live_video_generation_fn generation,
                                              xiaotai_live_video_copy_fn copy)
{
    if (!surface || (!!generation != !!copy)) return XIAOTAI_ERR_INVALID_ARG;
    if (!view.installed || view.surface_ready || xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    if (surface->version != XIAOTAI_UI_SURFACE_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (surface->size < sizeof(*surface)) return XIAOTAI_ERR_INVALID_SIZE;
    if (surface->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 || surface->mode != XIAOTAI_UI_SURFACE_PARTIAL ||
        surface->ops.flush)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!surface->width || !surface->height || !surface->phys_width || !surface->phys_height ||
        !surface->strip_rows || surface->strip_rows > surface->height || surface->rotation > 3 ||
        surface->reserved || surface->buffer_count || !surface->ops.present || surface->ops.acquire_buffer)
        return XIAOTAI_ERR_INVALID_ARG;
    view.generation = generation;
    view.copy = copy;
    view.surface = *surface;
    view.surface_ready = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    static const char *const required[] = {"live", NULL};
    *out = (xiaotai_application_t){
        .init = panel_choices_init, .start = panel_choices_start,
        .name = XIAOTAI_PRODUCT_HOME, .modules = required, .needs = XIAOTAI_PRODUCT_NEEDS_MASK};
    return XIAOTAI_OK;
}

xiaotai_err_t xt_live_ui_begin(void)
{
    if (!view.surface_ready || view.started) return XIAOTAI_ERR_INVALID_STATE;
    if (app_ui_start(&view.surface, &view.input)) return XIAOTAI_FAIL;
    view.started = true;
    return XIAOTAI_OK;
}

unsigned xt_live_present(void)
{
    return view.started ? app_ui_tick() : 25;
}

void xiaotai_live_ui_surface_uninstall(void)
{
    if (!view.surface_ready) return;
    if (view.started) app_ui_stop();
    view.started = false;
    view.surface_ready = false;
    view.surface = (xiaotai_ui_surface_t){0};
    view.generation = NULL;
    view.copy = NULL;
    view.last_media = view.last_business = 0;
    view.last_width = view.last_height = view.last_rotation = 0;
}

void xt_live_ui_release(void)
{
    xiaotai_live_ui_surface_uninstall();
    memset(&view, 0, sizeof(view));
}

int panel_video(const xiaotai_ui_snapshot_t *s, AppUiVideo *frame)
{
    if (!s || !frame) return -EINVAL;
    bool viewing = frame->session == APP_UI_STREAM;
    uint64_t business = viewing ? s->view.generation : s->call.generation;
    uint64_t generation = 0;
    uint8_t rotation = viewing ? 0 : s->call_video_rotation;
    bool current = business && frame->generation == business &&
                   (viewing ? s->view.state == XIAOTAI_UI_SESSION_ACTIVE : s->call.state == XIAOTAI_UI_CALL_TALKING);
    int rc = current && view.generation && view.copy ? view.generation(s->revision, viewing, business, &generation)
                                                     : XIAOTAI_ERR_INVALID_STATE;
    if (rc == XIAOTAI_ERR_BUSY) return -EAGAIN;
    bool same = !rc && generation && view.last_media == generation && view.last_rotation == rotation &&
                view.last_width == frame->buffer.width && view.last_height == frame->buffer.height &&
                view.last_business == business;
    uint64_t sequence = same ? frame->sequence : 0;
    bool visible = false;
    if (!rc && generation) rc = view.copy(generation, &frame->buffer, rotation, true, &sequence, &visible);
    if (rc == XIAOTAI_ERR_BUSY && same && frame->sequence) return -EAGAIN;
    if (rc || !generation || !sequence) {
        frame->sequence = 0;
        frame->visible = false;
        view.last_media = 0;
        return 0;
    }
    view.last_media = generation;
    view.last_business = business;
    view.last_width = frame->buffer.width;
    view.last_height = frame->buffer.height;
    view.last_rotation = rotation;
    frame->visible = visible;
    frame->sequence = sequence;
    return 0;
}
