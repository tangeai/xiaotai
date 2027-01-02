// SPDX-License-Identifier: MIT
#include "ui_lvgl_private.h"
#include "ui_draw_config.h"
#include "ui_lvgl_draw.h"
#include "ui_lvgl_input.h"
#include "xiaotai/port/mem.h"
#include "src/display/lv_display_private.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/misc/lv_area_private.h"
#include "src/core/lv_refr_private.h"

#include <limits.h>
#include <stdatomic.h>
#include <string.h>

typedef struct {
    lv_display_t *root;
    lv_indev_t *pointer;
    ui_lvgl_input_t input;
    lv_obj_t *region;
    xiaotai_ui_video_source_t source;
    /* The owner publishes to staged. Only the display task touches source.
     * Never enter LVGL, call the provider or wait for idle under video_lock. */
    xiaotai_mutex_t video_lock;
    xiaotai_ui_video_source_t staged;
    atomic_bool changed, has_region;
    bool reading, retiring;
    xiaotai_signal_t idle;
    void (*release)(void);
    uint32_t generation, due;
    bool polled, placed, present_busy;
    enum { VIDEO_IDLE, VIDEO_PENDING, VIDEO_ATTEMPTED, VIDEO_PRESENTED } poll;
    bool direct, restoring, received;
    xiaotai_ui_surface_rect_t destination;
    uint8_t draw_deferrals;
    lv_area_t retry;
    lv_area_t picture, around;   /* where the picture stands, and the region it was placed in */
#if XIAOTAI_UI_CAPTURE
    xiaotai_ui_capture_t *capture;
    xiaotai_ui_capture_area_t kept;     /* of a capture through a strip: what of the display it keeps */
    bool strip;
#endif
} ui_lvgl_t;

static xiaotai_mutex_t lvgl_lock;
/* Non-UI callers must be rejected before touching the LVGL object tree. */
static _Atomic(const ui_display_t *) callback_owner;
static bool mutex_ready;
static unsigned open_displays;
static bool stepped;
static uint32_t last_step;

static xiaotai_err_t ensure_mutex(void)
{
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    const xiaotai_err_t err = mutex_ready ? XIAOTAI_OK : xiaotai_mutex_init(&lvgl_lock);
    if (err == XIAOTAI_OK) mutex_ready = true;
    xiaotai_mutex_unlock(&g_ui.lock);
    return err;
}

static void enter(void) { (void)xiaotai_mutex_lock(&lvgl_lock, XIAOTAI_WAIT_FOREVER); }
static void leave(void) { xiaotai_mutex_unlock(&lvgl_lock); }

static void source_state(ui_display_t *display, bool active);
static bool active_lvgl(ui_display_t *display);

static void lock_video(ui_lvgl_t *backend)
{
    (void)xiaotai_mutex_lock(&backend->video_lock, XIAOTAI_WAIT_FOREVER);
}

static void unlock_video(ui_lvgl_t *backend)
{
    xiaotai_mutex_unlock(&backend->video_lock);
}

void ui_lvgl_enter(ui_display_t *display)
{
    if (!display->lvgl) return;
    ui_lvgl_t *backend = display->lvgl;
    if (!display->driver.external) enter();
    if (atomic_load(&backend->changed) && active_lvgl(display)) {
        lock_video(backend);
        backend->source = backend->staged;
        atomic_store(&backend->changed, false);
        unlock_video(backend);
        source_state(display, backend->source.pending != NULL);
    }
    atomic_store(&callback_owner, display);
    lv_display_set_default(display->host.root);
}
void ui_lvgl_leave(const ui_display_t *display)
{
    if (!display->lvgl) return;
    atomic_store(&callback_owner, NULL);
    if (!display->driver.external) leave();
}

void ui_lvgl_shutdown(void)
{
    /* Called after all display tasks have joined. */
    if (mutex_ready) xiaotai_mutex_deinit(&lvgl_lock);
    mutex_ready = false;
}

static void read_pointer(lv_indev_t *indev, lv_indev_data_t *data)
{
    const ui_contact_t *contact = lv_indev_get_user_data(indev);
    data->point.x = contact->x;
    data->point.y = contact->y;
    data->state = contact->down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    /* LVGL times a long press by when the finger was there, not by when the
     * frame that came in between was done. */
    if (contact->at_us) data->timestamp = (uint32_t)(contact->at_us / 1000);
}

/* Widens every area to even starts and odd ends on the axes the panel needs
 * (XIAOTAI_UI_SURFACE_EVEN_COLS columns, XIAOTAI_UI_SURFACE_EVEN_ROWS rows).
 * LVGL also rounds its strip height through this, so strips stay even. */
static void even_areas(lv_event_t *event)
{
    lv_area_t *area = lv_event_get_param(event);
    const uint32_t flags = (uint32_t)(uintptr_t)lv_event_get_user_data(event);
    if (!area) return;
    if (flags & XIAOTAI_UI_SURFACE_EVEN_COLS) {
        area->x1 &= ~1;
        area->x2 |= 1;
    }
    if (flags & XIAOTAI_UI_SURFACE_EVEN_ROWS) {
        area->y1 &= ~1;
        area->y2 |= 1;
    }
}

/* Areas of a buffer that DMA reads where it lies come in whole cache lines:
 * eight columns by as many rows as make one. */
#define DMA_COLUMNS 8
static void dma_blocks(lv_event_t *event)
{
    lv_area_t *area = lv_event_get_param(event);
    const ui_display_t *display = lv_event_get_user_data(event);
    if (!area) return;
    const int32_t rows = display->surface.buffer_align / (DMA_COLUMNS * 2);
    area->x1 &= ~(DMA_COLUMNS - 1);
    area->x2 |= DMA_COLUMNS - 1;
    area->y1 &= ~(rows - 1);
    area->y2 |= rows - 1;
}

static bool reads_in_place(const xiaotai_ui_surface_t *desc)
{
    const uint32_t row = DMA_COLUMNS * 2U;
    return desc->mode == XIAOTAI_UI_SURFACE_PARTIAL && desc->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565 &&
           desc->buffer_align >= row && desc->width % DMA_COLUMNS == 0 &&
           desc->height % (desc->buffer_align / row) == 0;
}

xiaotai_err_t ui_lvgl_open(ui_display_t *display)
{
    const xiaotai_ui_surface_t *desc = &display->surface;
    if (((desc->flags & XIAOTAI_UI_SURFACE_EVEN_COLS) && (desc->width & 1U)) ||
        ((desc->flags & XIAOTAI_UI_SURFACE_EVEN_ROWS) && (desc->height & 1U)))
        return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t err = ensure_mutex();
    if (err != XIAOTAI_OK) return err;
    ui_lvgl_t *backend = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*backend));
    if (!backend) return XIAOTAI_ERR_NO_MEM;
    atomic_init(&backend->changed, false);
    atomic_init(&backend->has_region, false);
    err = xiaotai_mutex_init(&backend->video_lock);
    if (!err) {
        err = xiaotai_signal_init(&backend->idle);
        if (err) xiaotai_mutex_deinit(&backend->video_lock);
    }
    if (err) {
        xiaotai_mem_free(backend);
        return err;
    }

    enter();
    if (!open_displays) {
        stepped = false;
        lv_init();
        lv_tick_set_cb(ui_now_ms);
        err = ui_lvgl_draw_start();
        if (err != XIAOTAI_OK) goto fail;
    }
    err = ui_lvgl_port_open(display, &backend->root);
    if (err != XIAOTAI_OK) goto fail;
    display->host.root = backend->root;
    display->lvgl = backend;
    err = ui_lvgl_draw_init(display);
    if (err != XIAOTAI_OK) goto fail;
    const uint32_t even = display->surface.flags & (XIAOTAI_UI_SURFACE_EVEN_COLS | XIAOTAI_UI_SURFACE_EVEN_ROWS);
    if (even)
        lv_display_add_event_cb(backend->root, even_areas, LV_EVENT_INVALIDATE_AREA, (void *)(uintptr_t)even);
    if (reads_in_place(&display->surface))
        lv_display_add_event_cb(backend->root, dma_blocks, LV_EVENT_INVALIDATE_AREA, display);
    if (ui_surface_has_touch(&display->surface)) {
        backend->pointer = lv_indev_create();
        if (!backend->pointer) {
            err = XIAOTAI_ERR_NO_MEM;
            goto fail;
        }
        lv_indev_set_type(backend->pointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(backend->pointer, backend->root);
        lv_indev_set_mode(backend->pointer, LV_INDEV_MODE_EVENT);
        ui_lvgl_input_open(&backend->input, backend->pointer, display->surface.width, display->surface.height);
        lv_indev_set_user_data(backend->pointer, &backend->input.contact);
        lv_indev_set_read_cb(backend->pointer, read_pointer);
    }
    ++open_displays;
    leave();
    return XIAOTAI_OK;
fail:
    if (display->drawing) ui_lvgl_draw_drop(display);
    if (backend->root) ui_lvgl_port_close(display, backend->root);
    display->host.root = NULL;
    display->lvgl = NULL;
    if (!open_displays) {
        lv_deinit();
        ui_lvgl_draw_reset();
        ui_lvgl_port_reset();
    }
    leave();
    xiaotai_signal_deinit(&backend->idle);
    xiaotai_mutex_deinit(&backend->video_lock);
    xiaotai_mem_free(backend);
    return err;
}

void ui_lvgl_close(ui_display_t *display)
{
    if (!display->lvgl) return;
    if (!display->driver.external) enter();
    ui_lvgl_t *backend = display->lvgl;
    ui_coast_stop(&backend->input.coast);
    if (backend->pointer) lv_indev_delete(backend->pointer);
    backend->direct = false;
    display->video.query = NULL;
    display->closed_video_release = backend->release;
    ui_lvgl_draw_drop(display);
    ui_lvgl_port_close(display, backend->root);
    display->refresh_holder = NULL;
    display->lvgl_delay = 0;
    display->host.root = NULL;
    display->lvgl = NULL;
    xiaotai_signal_deinit(&backend->idle);
    xiaotai_mutex_deinit(&backend->video_lock);
    xiaotai_mem_free(backend);
    if (!--open_displays) {
        lv_deinit();
        ui_lvgl_draw_reset();
        ui_lvgl_port_reset();
    }
    if (!display->driver.external) leave();
}

void ui_lvgl_report(char *words, size_t capacity) { ui_lvgl_port_report(words, capacity); }

void ui_lvgl_memory(char *words, size_t capacity) { ui_lvgl_port_memory(words, capacity); }

xiaotai_err_t ui_lvgl_accelerate(bool on)
{
    if (ensure_mutex() != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_STATE;
    enter();
    const xiaotai_err_t err = ui_lvgl_port_accelerate(on);
    leave();
    return err;
}

static bool video_scene(const ui_display_t *display)
{
    const xiaotai_ui_scene_t *scene = &display->scene;
    return (scene->page.present && (scene->page.view.flags & XIAOTAI_VIEW_VIDEO)) ||
           (scene->overlay.present && (scene->overlay.view.flags & XIAOTAI_VIEW_VIDEO));
}

static bool area_of(const lv_obj_t *widget, xiaotai_ui_surface_rect_t *area)
{
    if (!widget || lv_obj_has_flag(widget, LV_OBJ_FLAG_HIDDEN)) return false;
    lv_area_t bounds;
    lv_obj_get_coords(widget, &bounds);
    if (bounds.x1 < 0 || bounds.y1 < 0 || bounds.x2 < bounds.x1 || bounds.y2 < bounds.y1 ||
        bounds.x2 >= UINT16_MAX || bounds.y2 >= UINT16_MAX) return false;
    *area = (xiaotai_ui_surface_rect_t){.x = (uint16_t)bounds.x1, .y = (uint16_t)bounds.y1,
                               .width = (uint16_t)lv_area_get_width(&bounds),
                               .height = (uint16_t)lv_area_get_height(&bounds)};
    return true;
}

static bool same_rect(const xiaotai_ui_surface_rect_t *a, const xiaotai_ui_surface_rect_t *b)
{
    return a->x == b->x && a->y == b->y && a->width == b->width && a->height == b->height;
}

/* A pending callback holds the reader fence, never video_lock. The owner
 * can publish a retirement or a new layer while the surface drains. */
static bool eligible(ui_display_t *d, xiaotai_ui_surface_rect_t *area)
{
    ui_lvgl_t *b = d->lvgl;
    if (!d->video.present || !d->video.query || !d->power.awake || d->refresh_holder ||
        d->surface.mode != XIAOTAI_UI_SURFACE_PARTIAL ||
        d->surface.pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 ||
        !d->scene.page.present || !(d->scene.page.view.flags & XIAOTAI_VIEW_VIDEO) ||
        d->scene.overlay.present || d->scene.toast.present || !b->source.pending ||
        b->restoring || b->present_busy || atomic_load(&b->changed) ||
        !area_of(b->region, area) || !lv_obj_is_visible(b->region) ||
        area->x + area->width > d->surface.width || area->y + area->height > d->surface.height ||
        lv_display_get_screen_prev(b->root) || b->root->rendering_in_progress) return false;

    xiaotai_ui_surface_rect_t declared = {0};
    if (!d->video.query(d->theme_state, &declared) || !same_rect(area, &declared)) return false;
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    /* A status or button update for the same page is harmless until the
     * next render, when we check the resulting widget bounds again. */
    const ui_slot_t *page = &d->slots[XIAOTAI_LAYER_PAGE];
    bool current = d->state == UI_DISPLAY_READY && !d->driver.stop && !d->power.request &&
                   !d->power.force_frame && !d->slots[XIAOTAI_LAYER_OVERLAY].pending &&
                   !d->slots[XIAOTAI_LAYER_TOAST].pending &&
                   (!page->pending || (!page->identity_changed && page->staged->present &&
                                       (page->staged->view.flags & XIAOTAI_VIEW_VIDEO)));
#if XIAOTAI_UI_CAPTURE
    current = current && !d->capture_request && !b->capture;
#endif
    xiaotai_mutex_unlock(&g_ui.lock);
    return current && !atomic_load(&b->changed);
}

static void restore(ui_lvgl_t *b)
{
    b->direct = b->placed = false;
    b->restoring = true;
    lv_obj_invalidate(lv_display_get_screen_active(b->root));
}

static void check_direct(ui_display_t *d)
{
    ui_lvgl_t *b = d->lvgl;
    xiaotai_ui_surface_rect_t area;
    if (b->direct && ((d->scene.page.changed & XIAOTAI_CHANGED_IDENTITY) ||
                      !eligible(d, &area) || !same_rect(&b->destination, &area))) restore(b);
}

static bool video_dirty(const lv_display_t *root, const xiaotai_ui_surface_rect_t *area)
{
    const lv_area_t dst = {area->x, area->y, area->x + area->width - 1, area->y + area->height - 1};
    for (uint32_t i = 0; i < root->inv_p; ++i) {
        if (lv_area_is_on(&root->inv_areas[i], &dst)) return true;
    }
    return false;
}

static xiaotai_err_t try_direct(ui_display_t *d, const xiaotai_live_video_frame_t *src, uint16_t bg)
{
    ui_lvgl_t *b = d->lvgl;
    if (b->poll != VIDEO_PENDING || atomic_load(&b->changed)) return XIAOTAI_ERR_INVALID_STATE;
    b->poll = VIDEO_ATTEMPTED; /* Reject recursion from the query, fence and presenter alike. */
    xiaotai_ui_surface_rect_t before, after;
    lv_obj_t *widget = b->region;
    if (!eligible(d, &before)) {
        if (b->direct) restore(b);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    xiaotai_err_t err = ui_lvgl_port_drain(b->root);
    if (!err && (!eligible(d, &after) || widget != b->region || !same_rect(&before, &after) ||
                 b->root->flushing || video_dirty(b->root, &after))) err = XIAOTAI_ERR_BUSY;
    if (!err) err = d->video.present(d->video.ctx, src, &after, bg);
    if (err) {
        restore(b);
    } else {
        b->destination = after;
        b->placed = false;
        b->direct = true;
        b->poll = VIDEO_PRESENTED;
    }
    return err;
}

xiaotai_err_t ui_lvgl_try_present(uint8_t index, const xiaotai_live_video_frame_t *src, uint16_t bg)
{
    ui_display_t *d = ui_display_at(index);
    if (!d || atomic_load(&callback_owner) != d || !ui_driver_context(d) || !d->lvgl)
        return XIAOTAI_ERR_INVALID_STATE;
    return try_direct(d, src, bg);
}

/* A retired source cannot start another callback. The owner waits only
 * for a callback already using it, never for another display iteration. */
static bool video_begin(ui_lvgl_t *backend)
{
    lock_video(backend);
    const bool current = !atomic_load(&backend->changed);
    backend->reading = current;
    unlock_video(backend);
    return current;
}

static void video_end(ui_lvgl_t *backend)
{
    lock_video(backend);
    backend->reading = false;
    if (backend->retiring) {
        backend->retiring = false;
        xiaotai_signal_give(&backend->idle);
    }
    unlock_video(backend);
}

/* The single owner publishes before waiting. Until the display takes the
 * new slot at step entry, changed fences every subsequent callback. */
static void publish_video(ui_lvgl_t *backend, bool change)
{
    const bool wait = change && backend->reading;
    if (change) atomic_store(&backend->changed, true);
    if (wait) backend->retiring = true;
    unlock_video(backend);
    if (wait) (void)xiaotai_signal_take(&backend->idle, XIAOTAI_WAIT_FOREVER);
}

static bool video_paint(void *ctx, const xiaotai_ui_draw_target_t *surface, int16_t x, int16_t y)
{
    (void)x;
    (void)y;
    const ui_display_t *display = ctx;
    ui_lvgl_t *backend = display->lvgl;
    xiaotai_ui_surface_rect_t area;
    if (backend->source.paint && video_scene(display) && area_of(backend->region, &area) && video_begin(backend)) {
        (void)backend->source.paint(backend->source.ctx, surface, area.x, area.y, area.width, area.height);
        video_end(backend);
    }
    /* Beside the picture, or without one, there is nothing to draw: the
     * widget's own image is a clear placeholder, and drawing it would first
     * decode a whole screen of it. */
    return true;
}

static void deleted_region(lv_event_t *event)
{
    ui_lvgl_t *backend = lv_event_get_user_data(event);
    if (backend && lv_event_get_target_obj(event) == backend->region) {
        if (backend->direct) restore(backend);
        backend->region = NULL;
        atomic_store(&backend->has_region, false);
        backend->polled = backend->placed = false;
    }
}

static void video_cover(lv_event_t *event)
{
    /* Where the pinned picture stands it hides what is behind it, which is
     * then not drawn; beside it, also where the picture before it stood, what
     * is behind shows. The presenter writes only the pinned picture. */
    const ui_lvgl_t *backend = lv_event_get_user_data(event);
    const lv_area_t *area = lv_event_get_cover_area(event);
    const lv_area_t *picture = &backend->picture;
    lv_area_t region;
    lv_obj_get_coords(lv_event_get_target_obj(event), &region);
    const bool hidden = backend->placed && backend->source.paint && area && lv_area_is_equal(&region, &backend->around) &&
                        area->x1 >= picture->x1 &&
                        area->y1 >= picture->y1 && area->x2 <= picture->x2 && area->y2 <= picture->y2 &&
                        lv_display_get_color_format(backend->root) == LV_COLOR_FORMAT_RGB565 &&
                        lv_obj_get_style_opa_recursive(backend->region, LV_PART_MAIN) >= LV_OPA_MAX;
    lv_event_set_cover_res(event, hidden ? LV_COVER_RES_COVER : LV_COVER_RES_NOT_COVER);
}

xiaotai_err_t xiaotai_ui_host_video_region(const xiaotai_ui_host_t *host, void *widget)
{
    ui_display_t *display = host ? ui_display_at(host->index) : NULL;
    if (!display || host != &display->host) return XIAOTAI_ERR_INVALID_ARG;
    ui_lvgl_t *backend = display->lvgl;
    if (!backend) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!ui_driver_context(display)) return XIAOTAI_ERR_INVALID_STATE;
    if (widget == backend->region) return XIAOTAI_OK;
    if (widget) {
        const xiaotai_err_t err = ui_lvgl_video_painter(display, widget, video_paint);
        if (err != XIAOTAI_OK) return err;
        if (!lv_obj_add_event_cb(widget, deleted_region, LV_EVENT_DELETE, backend)) {
            (void)xiaotai_ui_host_painter(host, widget, NULL, NULL);
            return XIAOTAI_ERR_NO_MEM;
        }
        if (!lv_obj_add_event_cb(widget, video_cover, LV_EVENT_COVER_CHECK, backend)) {
            lv_obj_remove_event_cb_with_user_data(widget, deleted_region, backend);
            (void)xiaotai_ui_host_painter(host, widget, NULL, NULL);
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    if (backend->region) {
        lv_obj_remove_event_cb_with_user_data(backend->region, deleted_region, backend);
        lv_obj_remove_event_cb_with_user_data(backend->region, video_cover, backend);
        (void)xiaotai_ui_host_painter(host, backend->region, NULL, NULL);
        lv_obj_invalidate(backend->region);
    }
    if (backend->direct) restore(backend);
    backend->region = widget;
    atomic_store(&backend->has_region, widget != NULL);
    backend->polled = backend->placed = false;
    if (widget) lv_obj_invalidate(widget);
    return XIAOTAI_OK;
}

static void mark_stale(ui_display_t *display)
{
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    if (display->video_stale != UINT32_MAX) ++display->video_stale;
    xiaotai_mutex_unlock(&g_ui.lock);
}

static void source_state(ui_display_t *display, bool active)
{
    ui_lvgl_t *backend = display->lvgl;
    backend->polled = backend->placed = false;
    if (backend->direct) restore(backend);
    backend->received = false;
    /* A theme with a region query may show its placeholder until READY. */
    if (backend->region && display->video.query) lv_obj_send_event(backend->region, LV_EVENT_CANCEL, NULL);
    display->scene.video = active;
    if (backend->region) lv_obj_invalidate(backend->region);
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    display->power.redraw = true;
    xiaotai_mutex_unlock(&g_ui.lock);
}

static bool active_lvgl(ui_display_t *display)
{
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    const bool ready = display->state == UI_DISPLAY_READY && !display->driver.stop &&
                       display->theme && display->theme->backend == XIAOTAI_UI_BACKEND_LVGL;
    xiaotai_mutex_unlock(&g_ui.lock);
    return ready;
}

xiaotai_err_t ui_video_install(uint8_t index, const xiaotai_ui_video_source_t *source,
                              uint32_t generation, void (*release)(void))
{
    if (!source || !source->pending || !source->paint || !generation) return XIAOTAI_ERR_INVALID_ARG;
    ui_display_t *display = ui_display_at(index);
    if (!display) return XIAOTAI_ERR_NOT_FOUND;
    if (!active_lvgl(display)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    if (display->driver.driven && ui_driver_context(display)) return XIAOTAI_ERR_INVALID_STATE;

    ui_lvgl_t *backend = display->lvgl;
    if (!backend) return XIAOTAI_ERR_NOT_SUPPORTED;
    lock_video(backend);
    if (backend->generation && (int32_t)(generation - backend->generation) < 0) {
        unlock_video(backend);
        mark_stale(display);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (!atomic_load(&backend->has_region)) {
        unlock_video(backend);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    xiaotai_ui_video_source_t *slot = &backend->staged;
    const bool change = generation != backend->generation || source->pending != slot->pending ||
        source->paint != slot->paint || source->placement != slot->placement || source->ctx != slot->ctx ||
        release != backend->release;
    void (*retire)(void) = change ? backend->release : NULL;
    if (change) {
        backend->generation = generation;
        *slot = *source;
        backend->release = release;
    }
    publish_video(backend, change);
    if (retire) retire();
    (void)ui_driver_kick(display);
    return XIAOTAI_OK;
}

static void clear_video(uint8_t index, uint32_t generation)
{
    ui_display_t *display = ui_display_at(index);
    if (!display || !generation || !active_lvgl(display) ||
        !xiaotai_on_owner() ||
        (display->driver.driven && ui_driver_context(display))) return;
    ui_lvgl_t *backend = display->lvgl;
    if (!backend) return;
    lock_video(backend);
    xiaotai_ui_video_source_t *slot = &backend->staged;
    void (*retire)(void) = NULL;
    bool change = false;
    if (backend->generation && generation != backend->generation) {
        unlock_video(backend);
        mark_stale(display);
        return;
    }
    if (slot->pending) {
        retire = backend->release;
        *slot = (xiaotai_ui_video_source_t){0};
        backend->release = NULL;
        change = true;
    }
    publish_video(backend, change);
    if (retire) retire();
    (void)ui_driver_kick(display);
}

void xiaotai_ui_video_clear(uint8_t index, uint32_t generation)
{
    if (!ui_access_begin()) return;
    clear_video(index, generation);
    ui_access_end();
}

static void poll_video(ui_display_t *display, uint32_t now)
{
    ui_lvgl_t *backend = display->lvgl;
    xiaotai_ui_surface_rect_t area, picture;
    if (!backend->source.pending || !video_scene(display) || !area_of(backend->region, &area)) return;
    if (backend->polled && (int32_t)(now - backend->due) < 0) return;
    backend->polled = true;
    backend->due = now + XIAOTAI_UI_VIDEO_POLL_MS;
    if (!video_begin(backend)) return;
    backend->poll = VIDEO_PENDING;
    const bool pending = backend->source.pending(backend->source.ctx);
    const bool shown = backend->poll == VIDEO_PRESENTED;
    backend->poll = VIDEO_IDLE;
    if (shown || (display->video.present && atomic_load(&backend->changed))) {
        video_end(backend);
        if (backend->direct && (!pending || atomic_load(&backend->changed))) restore(backend);
        return;
    }
    if (pending && backend->direct) restore(backend);
    const bool placed_picture = pending && backend->source.placement &&
        backend->source.placement(backend->source.ctx, area.x, area.y, area.width, area.height, &picture);
    video_end(backend);
    if (!pending || !backend->region) return;
    if (!backend->received && display->video.query) {
        backend->received = true;
        lv_obj_send_event(backend->region, LV_EVENT_READY, NULL);
        if (!backend->region) return;
    }
    if (placed_picture && picture.width && picture.height) {
        const lv_area_t placed = {.x1 = picture.x, .y1 = picture.y,
                                   .x2 = (int32_t)picture.x + picture.width - 1,
                                   .y2 = (int32_t)picture.y + picture.height - 1};
        lv_area_t dirty = placed;
        if (backend->placed) {
            if (backend->picture.x1 < dirty.x1) dirty.x1 = backend->picture.x1;
            if (backend->picture.y1 < dirty.y1) dirty.y1 = backend->picture.y1;
            if (backend->picture.x2 > dirty.x2) dirty.x2 = backend->picture.x2;
            if (backend->picture.y2 > dirty.y2) dirty.y2 = backend->picture.y2;
        }
        lv_obj_invalidate_area(backend->region, &dirty);
        backend->picture = placed;
        lv_obj_get_coords(backend->region, &backend->around);
        backend->placed = true;
    } else {
        lv_obj_invalidate(backend->region);
        backend->placed = false;
    }
}

static void release_holder(ui_display_t *display)
{
    display->refresh_holder = NULL;
    if (!ui_driver_context(display)) (void)ui_driver_kick(display);
}

static void holder_deleted(lv_event_t *event)
{
    ui_display_t *display = lv_event_get_user_data(event);
    if (display->refresh_holder == lv_event_get_target(event)) release_holder(display);
}

xiaotai_err_t xiaotai_ui_host_defer_refresh(const xiaotai_ui_host_t *host, void *widget, bool defer)
{
    ui_display_t *display = host ? ui_display_at(host->index) : NULL;
    if (!display || host != &display->host || !widget) return XIAOTAI_ERR_INVALID_ARG;
    if (!display->lvgl) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* Global timers can run on another panel's task under the same lock. */
    const ui_display_t *owner = atomic_load(&callback_owner);
    if (display->driver.external && !ui_driver_context(display)) return XIAOTAI_ERR_INVALID_STATE;
    if (display->driver.driven && (!owner || !owner->driver.driven || !ui_driver_context(owner)))
        return XIAOTAI_ERR_INVALID_STATE;
    if (!lv_obj_is_valid(widget) || !lv_obj_get_parent(widget) || lv_obj_get_display(widget) != host->root)
        return XIAOTAI_ERR_INVALID_ARG;
    if (display->refresh_holder && display->refresh_holder != widget) return XIAOTAI_ERR_BUSY;
    if (defer && !display->refresh_holder) {
        if (!lv_obj_add_event_cb(widget, holder_deleted, LV_EVENT_DELETE, display)) return XIAOTAI_ERR_NO_MEM;
        display->refresh_holder = widget;
    } else if (!defer && display->refresh_holder) {
        lv_obj_remove_event_cb_with_user_data(widget, holder_deleted, display);
        release_holder(display);
    }
    return XIAOTAI_OK;
}

bool ui_lvgl_defer_if_busy(ui_display_t *display, const lv_area_t *area, bool busy)
{
    ui_lvgl_t *backend = display->lvgl;
    if (!backend) return false; /* Standalone port users have no scene to invalidate. */
    if (backend->present_busy) {
        lv_area_join(&backend->retry, &backend->retry, area);
    } else if (busy) {
        backend->retry = *area;
        backend->present_busy = true;
    }
    return backend->present_busy;
}

enum {
    UI_DRAW_GUARD_MIN_FREE = 16U * 1024U,
    UI_DRAW_GUARD_MIN_LARGEST = 4096U,
    UI_DRAW_FAST_RETRIES = 2,
    UI_DRAW_RETRY_MS = 50, /* Below the driver's 100 ms timer cutoff. */
};

static bool draw_headroom(const lv_display_t *root)
{
    if (!XIAOTAI_UI_DRAW_GUARD || !root->inv_p || xiaotai_mem_has_external()) return true;

    /* A radius-184 software mask alone needs a 2960-byte temporary block.
     * Leave room for the cache, glyphs and draw tasks too. A fragmented
     * heap may have enough free bytes but no usable scratch block.
     * A zero largest_block means the port does not report this metric. */
    xiaotai_mem_stats_t heap = {0};
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &heap);
    return !heap.total || (heap.free >= UI_DRAW_GUARD_MIN_FREE &&
                           (!heap.largest_block || heap.largest_block >= UI_DRAW_GUARD_MIN_LARGEST));
}

void ui_lvgl_step(ui_display_t *display, uint32_t now)
{
    ui_lvgl_t *backend = display->lvgl;
    if (!backend) return;
    if (backend->pointer && display->touch) {
        for (size_t i = 0; i < display->touch->queued; ++i) {
            const ui_contact_t *contact = &display->touch->queue[i];
            /* A whole tap may have queued during one refresh. Cancel after
             * its PRESS has reached the widget, before LVGL can click it. */
            if (contact->cancelled) ui_input_cancel_press(display);
            ui_lvgl_input_feed(&backend->input, contact, now);
        }
    }
    check_direct(display);
    if (!display->power.awake) return;
    ui_coast_step(&backend->input, now);
    poll_video(display, now);
    /* All display tasks hold the same LVGL lock. lv_refr_now would also
     * step global animations once per panel, so invoke only its draw part. */
    /* A competing task may have sampled its clock before waiting for us. */
    if (!stepped || (int32_t)(now - last_step) > 0) {
        stepped = true;
        last_step = now;
        (void)lv_timer_handler();
        lv_display_set_default(backend->root);
    }
    display->lvgl_delay = lv_timer_get_time_until_next();
    check_direct(display);
    if (display->power.awake && !display->refresh_holder && ui_lvgl_port_ready(backend->root)) {
        bool ready = draw_headroom(backend->root);
        if (!ready && !backend->draw_deferrals) {
            /* Reclaim once per pressure episode, not on every wakeup. */
            lv_image_cache_drop(NULL);
            ready = draw_headroom(backend->root);
        }
        if (ready) {
            backend->draw_deferrals = 0;
            lv_display_refr_timer(lv_display_get_refr_timer(backend->root));
        } else if (backend->draw_deferrals <= UI_DRAW_FAST_RETRIES) {
            ++backend->draw_deferrals;
        }
    }
    /* Keep dirty areas and retry on any earlier wake, including LVGL timers. */
    if (!display->refresh_holder && backend->draw_deferrals > UI_DRAW_FAST_RETRIES &&
        display->lvgl_delay > UI_DRAW_RETRY_MS)
        display->lvgl_delay = UI_DRAW_RETRY_MS;
    /* What runs between steps (a direct painter, power, a capture) finds the panel idle,
     * and any async present task reports BUSY before deferred strips are re-invalidated. */
    const xiaotai_err_t settled = ui_lvgl_port_settle(backend->root);
    if (backend->direct && settled) restore(backend);
    if (backend->restoring && !display->refresh_holder && !backend->root->inv_p) {
        if (settled || backend->present_busy) restore(backend);
        else backend->restoring = false;
    }
    /* LVGL clears invalidations during refresh. Requeue only afterwards,
     * coalescing all skipped strips into one redraw of the latest scene. */
    if (backend->present_busy) {
        backend->present_busy = false;
        lv_obj_invalidate_area(lv_display_get_screen_active(backend->root), &backend->retry);
    }
}

bool ui_lvgl_busy(const ui_display_t *display)
{
    const ui_lvgl_t *backend = display->lvgl;
    if (!backend) return false;
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    const bool gesture = display->pointer.mode != UI_POINTER_IDLE;
    xiaotai_mutex_unlock(&g_ui.lock);
    const bool dirty = !display->refresh_holder && backend->root->inv_p;
    return gesture || backend->input.coast.obj || (dirty && backend->draw_deferrals <= UI_DRAW_FAST_RETRIES) ||
           lv_anim_count_running() ||
           (backend->source.pending && video_scene(display));
}

void ui_lvgl_invalidate_screen(const ui_display_t *display)
{
    const ui_lvgl_t *backend = display->lvgl;
    if (backend) lv_obj_invalidate(lv_display_get_screen_active(backend->root));
}

bool ui_lvgl_capture_flush(ui_display_t *display, const lv_area_t *area,
                          const uint8_t *pixels, size_t stride)
{
#if XIAOTAI_UI_CAPTURE
    ui_lvgl_t *backend = display->lvgl;
    xiaotai_ui_capture_t *capture = backend ? backend->capture : NULL;
    if (capture) {
        if (pixels == capture->pixels) return true; /* rendered straight to the screenshot */
        if (backend->strip) {
            /* A strip of the scene: keep what lies in the rectangle, every `step`-th row and pixel. */
            const xiaotai_ui_capture_area_t *k = &backend->kept;
            const int32_t step = k->step, x0 = area->x1 > k->x ? area->x1 : k->x,
                          x1 = area->x2 < k->x + k->width - 1 ? area->x2 : k->x + k->width - 1;
            for (int32_t y = area->y1 > k->y ? area->y1 : k->y; y <= area->y2 && y < k->y + k->height; ++y) {
                if ((y - k->y) % step) continue;
                const uint8_t *in = pixels + (size_t)(y - area->y1) * stride;
                uint8_t *out = capture->pixels + ((size_t)((y - k->y) / step) * capture->width) * 2U;
                for (int32_t x = x0; x <= x1; ++x) {
                    if ((x - k->x) % step) continue;
                    uint16_t c;
                    memcpy(&c, in + (size_t)(x - area->x1) * 2U, 2);
                    if (step == 2 && x < area->x2) {
                        uint16_t d;
                        memcpy(&d, in + (size_t)(x + 1 - area->x1) * 2U, 2);
                        /* The mean of two RGB565 pixels, channel by channel. */
                        c = (uint16_t)(((c & 0xF7DEU) >> 1) + ((d & 0xF7DEU) >> 1) + (c & d & 0x0821U));
                    }
                    memcpy(out + (size_t)((x - k->x) / step) * 2U, &c, 2);
                }
            }
            return true;
        }
        if (area->x1 >= 0 && area->y1 >= 0 && area->x2 >= area->x1 && area->y2 >= area->y1 &&
            area->x2 < capture->width && area->y2 < capture->height) {
            const size_t row = (size_t)lv_area_get_width(area) * 2U;
            for (int32_t y = area->y1; y <= area->y2; ++y) {
                const size_t dst = ((size_t)y * capture->width + (size_t)area->x1) * 2U;
                memcpy(capture->pixels + dst, pixels + (size_t)(y - area->y1) * stride, row);
            }
        }
        return true;
    }
#else
    (void)display;
    (void)area;
    (void)pixels;
    (void)stride;
#endif
    return false;
}

#if XIAOTAI_UI_CAPTURE
/* Rows of the strip a part of the display is drawn through. */
enum { CAPTURE_STRIP_ROWS = 24 };

static xiaotai_err_t capture_part(ui_display_t *display, const xiaotai_ui_capture_area_t *a, xiaotai_ui_capture_t *out)
{
    ui_lvgl_t *backend = display->lvgl;
    const uint16_t width = display->surface.width, height = display->surface.height;
    if ((a->step != 1U && a->step != 2U) || !a->width || !a->height || a->width % a->step || a->height % a->step ||
        (uint32_t)a->x + a->width > width || (uint32_t)a->y + a->height > height) return XIAOTAI_ERR_INVALID_ARG;
    const uint16_t kept_w = (uint16_t)(a->width / a->step), kept_h = (uint16_t)(a->height / a->step);
    if ((uint64_t)kept_w * kept_h * 2U > UINT32_MAX || kept_h > SIZE_MAX / 2U / kept_w ||
        (uint64_t)width * CAPTURE_STRIP_ROWS * 2U > UINT32_MAX ||
        (size_t)CAPTURE_STRIP_ROWS > SIZE_MAX / 2U / width) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t bytes = (size_t)kept_w * kept_h * 2U, strip_bytes = (size_t)width * CAPTURE_STRIP_ROWS * 2U;
    const size_t alignment = LV_DRAW_BUF_ALIGN > sizeof(void *) ? LV_DRAW_BUF_ALIGN : sizeof(void *);
    uint8_t *pixels = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes);
    uint8_t *strip = ui_alloc_aligned(XIAOTAI_MEM_BULK, alignment, strip_bytes);
    lv_draw_buf_t through;
    if (!pixels || !strip || lv_draw_buf_init(&through, width, CAPTURE_STRIP_ROWS, LV_COLOR_FORMAT_RGB565,
                                              (uint32_t)width * 2U, strip, (uint32_t)strip_bytes) != LV_RESULT_OK) {
        xiaotai_mem_free(pixels);
        ui_free_aligned(strip);
        return pixels && strip ? XIAOTAI_ERR_INVALID_SIZE : XIAOTAI_ERR_NO_MEM;
    }
    memset(pixels, 0, bytes);
    *out = (xiaotai_ui_capture_t){.width = kept_w, .height = kept_h, .pixel = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
                                  .pixels = pixels, .size = bytes};
    lv_display_t *root = backend->root;
    ui_lvgl_port_settle(root);
    lv_draw_buf_t *const first = root->buf_1, *const second = root->buf_2, *const active = root->buf_act;
    lv_draw_buf_t *const layer_buffer = root->layer_head->draw_buf;
    const lv_display_render_mode_t mode = root->render_mode;
    const bool auto_stride = root->stride_is_auto;
    const uint32_t invalidated = root->inv_p;
    lv_area_t areas[LV_INV_BUF_SIZE];
    uint8_t joined[LV_INV_BUF_SIZE];
    memcpy(areas, root->inv_areas, invalidated * sizeof(*areas));
    memcpy(joined, root->inv_area_joined, invalidated * sizeof(*joined));
    lv_display_set_draw_buffers(root, &through, NULL);
    lv_display_set_render_mode(root, LV_DISPLAY_RENDER_MODE_PARTIAL);
    backend->capture = out;
    backend->kept = *a;
    backend->strip = true;
    ui_lvgl_draw_capture(display, true);
    root->inv_p = 0;
    const lv_area_t wanted = {a->x, a->y, a->x + a->width - 1, a->y + a->height - 1};
    (void)lv_inv_area(root, &wanted);
    lv_display_refr_timer(lv_display_get_refr_timer(root));
    ui_lvgl_draw_capture(display, false);
    backend->strip = false;
    backend->capture = NULL;
    lv_display_set_draw_buffers(root, first, second);
    root->buf_act = active;
    root->layer_head->draw_buf = layer_buffer;
    root->stride_is_auto = auto_stride;
    lv_display_set_render_mode(root, mode);
    root->inv_p = invalidated;
    memcpy(root->inv_areas, areas, invalidated * sizeof(*areas));
    memcpy(root->inv_area_joined, joined, invalidated * sizeof(*joined));
    ui_free_aligned(strip);
    return XIAOTAI_OK;
}

xiaotai_err_t ui_lvgl_capture(ui_display_t *display, const xiaotai_ui_capture_area_t *area, xiaotai_ui_capture_t *out)
{
    ui_lvgl_t *backend = display->lvgl;
    if (!backend || display->surface.pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (backend->direct) restore(backend);
    if (area) return capture_part(display, area, out);
    const uint16_t width = display->surface.width, height = display->surface.height;
    if (!width || !height || (uint64_t)width * height * 2U > UINT32_MAX ||
        height > SIZE_MAX / 2U / width) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t bytes = (size_t)width * height * 2U;
    uint8_t *pixels = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes);
    if (!pixels) return XIAOTAI_ERR_NO_MEM;
    lv_draw_buf_t frame;
    if (lv_draw_buf_init(&frame, width, height, LV_COLOR_FORMAT_RGB565, (uint32_t)width * 2U,
                         pixels, (uint32_t)bytes) != LV_RESULT_OK) {
        xiaotai_mem_free(pixels);
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    memset(pixels, 0, bytes);
    *out = (xiaotai_ui_capture_t){.width = width, .height = height, .pixel = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
                                  .pixels = pixels, .size = bytes};
    lv_display_t *root = backend->root;
    ui_lvgl_port_settle(root);
    lv_draw_buf_t *const first = root->buf_1, *const second = root->buf_2, *const active = root->buf_act;
    lv_draw_buf_t *const layer_buffer = root->layer_head->draw_buf;
    const lv_display_render_mode_t mode = root->render_mode;
    const bool auto_stride = root->stride_is_auto;
    const uint32_t invalidated = root->inv_p;
    lv_area_t areas[LV_INV_BUF_SIZE];
    uint8_t joined[LV_INV_BUF_SIZE];
    memcpy(areas, root->inv_areas, invalidated * sizeof(*areas));
    memcpy(joined, root->inv_area_joined, invalidated * sizeof(*joined));
    /* Do not draw into, modify or reorder the live borrowed scanout buffers. */
    lv_display_set_draw_buffers(root, &frame, NULL);
    lv_display_set_render_mode(root, LV_DISPLAY_RENDER_MODE_FULL);
    backend->capture = out;
    ui_lvgl_draw_capture(display, true);
    lv_obj_invalidate(lv_display_get_screen_active(root));
    lv_display_refr_timer(lv_display_get_refr_timer(root));
    ui_lvgl_draw_capture(display, false);
    backend->capture = NULL;
    lv_display_set_draw_buffers(root, first, second);
    root->buf_act = active;
    root->layer_head->draw_buf = layer_buffer;
    root->stride_is_auto = auto_stride;
    lv_display_set_render_mode(root, mode);
    /* Pending live updates still draw normally. A snapshot alone must not
     * invalidate the panel or leave it holding the temporary buffer. */
    root->inv_p = invalidated;
    memcpy(root->inv_areas, areas, invalidated * sizeof(*areas));
    memcpy(root->inv_area_joined, joined, invalidated * sizeof(*joined));
    return XIAOTAI_OK;
}
#endif
