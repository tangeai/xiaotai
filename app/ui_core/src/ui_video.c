// SPDX-License-Identifier: MIT
#include "ui_internal.h"

xiaotai_err_t xiaotai_ui_video_set(uint8_t display, const xiaotai_ui_video_source_t *source,
                                 uint32_t generation)
{
    if (!ui_access_begin()) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = ui_video_install(display, source, generation, NULL);
    ui_access_end();
    return err;
}

xiaotai_err_t xiaotai_ui_host_exclusive_video_rect(const xiaotai_ui_host_t *host,
                                                   xiaotai_ui_exclusive_video_rect_fn_t query)
{
    if (!host) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_UI_LVGL
    ui_display_t *d = ui_display_at(host->index);
    if (!d || &d->host != host) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->lvgl) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!ui_driver_context(d) || !d->video.starting) return XIAOTAI_ERR_INVALID_STATE;
    d->video.query = query;
    return XIAOTAI_OK;
#else
    (void)query;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_ui_video_try_present(uint8_t display, const xiaotai_live_video_frame_t *src,
                                           uint16_t bg_rgb565)
{
    if (!src || !src->pixels || src->token || !src->sequence || !src->width || !src->height ||
        src->stride_bytes < 2U * src->width || src->size / src->height < src->stride_bytes ||
        src->rotation_deg > 270U || src->rotation_deg % 90U) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_UI_LVGL
    if (!ui_access_begin()) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = ui_lvgl_try_present(display, src, bg_rgb565);
    ui_access_end();
    return err;
#else
    (void)display;
    (void)bg_rgb565;
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}
