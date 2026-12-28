// SPDX-License-Identifier: MIT
/* The same application descriptor and value-only callbacks as the other
 * front ends. The installing main task is the only LVGL caller. */
#include "render_context.h"
#include "xiaotai/ui_live.h"
#include "companion_modes.h"
#include "companion_terminal.h"
#include <errno.h>
#include <string.h>

/* The single-shot input binding outlives replaceable surfaces. */
static xiaotai_live_display_t input;
static bool input_installed;
static xiaotai_live_video_source_t borrowed;
static struct {
    xiaotai_ui_surface_t surface;
    xiaotai_live_video_generation_fn generation;
    xiaotai_live_video_copy_fn copy;
    uint64_t last_media, last_business;
    uint32_t last_width, last_height;
    uint8_t last_rotation;
    bool surface_ready, prepared, started, last_viewing, dispatching;
} view;

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t keys = XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_VOL_UP |
                          XIAOTAI_LIVE_KEY_CAP_VOL_DOWN | XIAOTAI_LIVE_KEY_CAP_PTT |
                          XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_AUX1 |
                          XIAOTAI_LIVE_KEY_CAP_AUX2;
    const uint32_t caps = display->declared_keys;
    if ((caps & ~(keys | XIAOTAI_LIVE_KEY_CAPS_EXPLICIT)) ||
        (caps && !(caps & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT)) || (!display->poll && (caps & keys)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (display->present) {
        if (!display->width || !display->height || !display->strip_rows || display->strip_rows > display->height)
            return XIAOTAI_ERR_INVALID_ARG;
    } else if (display->width || display->height || display->strip_rows || display->swap_bytes) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_framework_active() || input_installed) return XIAOTAI_ERR_INVALID_STATE;
    if (display->present) return XIAOTAI_ERR_NOT_SUPPORTED;
    input = *display;
    input_installed = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    if (source && (!!source->acquire != !!source->release)) return XIAOTAI_ERR_INVALID_ARG;
    if (source && source->acquire && view.surface_ready) return XIAOTAI_ERR_INVALID_STATE;
    borrowed = source ? *source : (xiaotai_live_video_source_t){0};
    return XIAOTAI_OK;
}

bool xiaotai_live_ui_installed(xiaotai_live_display_t *out)
{
    if (input_installed && out) *out = input;
    return input_installed;
}

bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *out)
{
    if (borrowed.acquire && out) *out = borrowed;
    return borrowed.acquire != NULL;
}

void xiaotai_live_ui_reset(void)
{
    if (view.surface_ready || xiaotai_framework_active()) return;
    input_installed = false;
    input = (xiaotai_live_display_t){0};
    borrowed = (xiaotai_live_video_source_t){0};
}

xiaotai_err_t xiaotai_live_ui_surface_install(const xiaotai_ui_surface_t *surface,
                                              xiaotai_live_video_generation_fn generation,
                                              xiaotai_live_video_copy_fn copy)
{
    if (!surface || (!!generation != !!copy)) return XIAOTAI_ERR_INVALID_ARG;
    if (!input_installed || borrowed.acquire || view.surface_ready || xiaotai_framework_active())
        return XIAOTAI_ERR_INVALID_STATE;
    if (surface->version != XIAOTAI_UI_SURFACE_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (surface->size != sizeof(*surface)) return XIAOTAI_ERR_INVALID_SIZE;
    if (surface->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 || surface->mode != XIAOTAI_UI_SURFACE_PARTIAL ||
        surface->ops.flush)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!surface->width || !surface->height || !surface->phys_width || !surface->phys_height ||
        !surface->strip_rows || surface->strip_rows > surface->height || surface->rotation > 3 ||
        surface->reserved || surface->buffer_count || !surface->ops.present || surface->ops.acquire_buffer ||
        ((surface->flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) && !input.poll))
        return XIAOTAI_ERR_INVALID_ARG;
    if (surface->rotation) return XIAOTAI_ERR_NOT_SUPPORTED;
    if ((uint64_t)surface->width * surface->strip_rows * sizeof(uint32_t) > UINT32_MAX)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (!xt_render_bind()) return XIAOTAI_ERR_INVALID_STATE;
#if COMPANION_VIDEO
    view.generation = generation;
    view.copy = copy;
#endif
    view.surface = *surface;
    view.surface_ready = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    static const char *const required[] = {"live", NULL};
    xiaotai_application_t app = {
        .init = panel_choices_init, .start = panel_choices_start,
        .name = "companion", .modules = required, .needs = XT_TERMINAL_NEEDS};
    if (view.surface_ready) {
        if (view.prepared || !xt_render_is_current()) return XIAOTAI_ERR_INVALID_STATE;
        xiaotai_err_t err = terminal_prepare(&app, &view.surface, &input, view.copy != NULL);
        if (err) return err;
        view.prepared = true;
    }
    *out = app;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_live_ui_begin(void)
{
    if (!view.prepared || view.started || view.dispatching) return XIAOTAI_ERR_INVALID_STATE;
    if (!xt_render_is_current()) return XIAOTAI_ERR_INVALID_STATE;
    view.dispatching = true;
    const xiaotai_err_t err = terminal_start();
    view.dispatching = false;
    if (err) return err;
    view.started = true;
    return XIAOTAI_OK;
}

unsigned xt_live_present(void)
{
    if (!xt_render_is_current() || !view.started || view.dispatching) return 25;
    view.dispatching = true;
    const unsigned delay = terminal_tick();
    view.dispatching = false;
    return delay;
}

void xiaotai_live_ui_surface_uninstall(void)
{
    if (!xt_render_is_current() || !view.surface_ready || view.dispatching) return;
    view.dispatching = true;
    if (view.prepared && !terminal_stop()) {
        view.dispatching = false;
        return;
    }
    memset(&view, 0, sizeof(view));
}

#if COMPANION_VIDEO
int panel_video(const xiaotai_ui_snapshot_t *s, terminal_video_t *frame)
{
    if (!s || !frame) return -EINVAL;
    bool viewing = frame->viewing;
    uint64_t business = viewing ? s->view.generation : s->call.generation;
    uint64_t generation = 0;
    uint8_t rotation = viewing ? 0 : s->call_video_rotation;
    bool current = (viewing ? XIAOTAI_FEATURE_LIVE_VIEW : XIAOTAI_FEATURE_VIDEO_CALL) &&
                   rotation <= 3 && business && frame->generation == business &&
                   (viewing ? s->view.state == XIAOTAI_UI_SESSION_ACTIVE : s->call.state == XIAOTAI_UI_CALL_TALKING);
    int rc = current && view.generation && view.copy ? view.generation(s->revision, viewing, business, &generation)
                                                     : XIAOTAI_ERR_INVALID_STATE;
    bool same = !rc && generation && view.last_media == generation && view.last_rotation == rotation &&
                view.last_width == frame->buffer.width && view.last_height == frame->buffer.height &&
                view.last_business == business && view.last_viewing == viewing;
    uint64_t sequence = same ? frame->sequence : 0;
    bool visible = false;
    if (!rc && generation) rc = view.copy(generation, &frame->buffer, rotation, true, &sequence, &visible);
    if (rc == XIAOTAI_ERR_BUSY && same && frame->sequence) return -EAGAIN;
    if (rc || !generation || !sequence) {
        frame->sequence = 0;
        frame->visible = false;
        view.last_media = view.last_business = 0;
        view.last_width = view.last_height = view.last_rotation = 0;
        return 0;
    }
    view.last_viewing = viewing;
    view.last_media = generation;
    view.last_business = business;
    view.last_width = frame->buffer.width;
    view.last_height = frame->buffer.height;
    view.last_rotation = rotation;
    frame->visible = visible;
    frame->sequence = sequence;
    return 0;
}
#endif
