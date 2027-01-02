// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ui_internal.h"
#include "lvgl.h"
#include "lvgl/ui_draw_config.h"
#include "lvgl/ui_lvgl_draw.h"
#include "xiaotai/framework.h"
#include "xiaotai_mem_host.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

typedef struct {
    const xiaotai_ui_host_t *host;
    lv_obj_t *screen;
    unsigned frames, refreshes;
    uint16_t pixel;
} panel_t;

static panel_t panels[2];
static uint32_t now;
static unsigned calls;
static int32_t position;
static bool threaded, partial;
static unsigned busy, busy_after;
static bool check_preview;
static bool flush_busy;
static int present_error, fence_error;
static unsigned failures;
static uint8_t previous[64 * 64 * 3];
static lv_obj_t *held;
static atomic_bool armed, released, shown;

static void release_other(lv_timer_t *timer)
{
    if (!atomic_load(&armed) || !ui_driver_context(ui_display_at(1))) return;
    assert(!ui_driver_context(ui_display_at(0)));
    assert(xiaotai_ui_host_defer_refresh(panels[0].host, held, false) == XIAOTAI_OK);
    atomic_store(&released, true);
    lv_timer_delete(timer);
}

static uint32_t clock_ms(void) { return now; }
static void count(lv_timer_t *timer) { (void)timer; ++calls; }
static void move(void *obj, int32_t value) { (void)obj; position = value; }

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    panel_t *p = ctx;
    assert(area->width == 64 && area->height == (partial ? 32 : 64));
    if (check_preview) {
        static uint8_t current[sizeof previous];
        uint16_t width, height;
        assert(xiaotai_ui_host_preview(0, &width, &height, current, sizeof current));
        assert(width == 64 && height == 64 && !memcmp(current, previous, sizeof current));
    }
    if (busy && p->frames >= busy_after) {
        --busy;
        return XIAOTAI_UI_SURFACE_ERR_BUSY;
    }
    if (failures && p->frames >= busy_after) {
        --failures;
        return present_error;
    }
    if (partial) assert(area->x == 0 && area->y == (p->frames % 2U) * 32U);
    if (threaded && p == panels) {
        assert(atomic_load(&released));
        atomic_store(&shown, true);
    }
    memcpy(&p->pixel, src->pixels, sizeof(p->pixel));
    ++p->frames;
    return XIAOTAI_UI_SURFACE_OK;
}

static int match(const xiaotai_ui_surface_t *desc) { (void)desc; return 1; }

static int flush(void *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    (void)timeout_ms;
    return flush_busy ? XIAOTAI_UI_SURFACE_ERR_BUSY : fence_error;
}

static void refresh(lv_event_t *event)
{
    panel_t *panel = lv_event_get_user_data(event);
    ++panel->refreshes;
}

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **state)
{
    panel_t *p = &panels[xiaotai_ui_host_index(host)];
    p->host = host;
    p->screen = lv_display_get_screen_active(xiaotai_ui_host_root(host));
    if (threaded && p == panels) {
        held = lv_obj_create(p->screen);
        assert(xiaotai_ui_host_defer_refresh(host, held, true) == XIAOTAI_OK);
    } else if (threaded) {
        assert(lv_timer_create(release_other, 1, NULL));
    }
    lv_display_add_event_cb(xiaotai_ui_host_root(host), refresh, LV_EVENT_REFR_START, p);
    *state = p;
    return XIAOTAI_OK;
}

static void render(void *state, const xiaotai_ui_scene_t *scene) { (void)state; (void)scene; }
static const xiaotai_theme_t theme = {
    .name = "replay", .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match, .start = start, .render = render,
};

static void step(void)
{
    now += 50;
    ui_driver_step(ui_display_at(0), now);
    ui_driver_step(ui_display_at(1), now);
}

static void color(panel_t *panel, uint32_t rgb)
{
    lv_obj_set_style_bg_color(panel->screen, lv_color_hex(rgb), 0);
}

static void replay_hold(void)
{
    panel_t *a = panels, *b = panels + 1;
    const unsigned before_a = a->refreshes, before_b = b->refreshes;
    lv_obj_t *layer = lv_obj_create(a->screen);
    lv_obj_t *widget = lv_obj_create(layer);
    assert(xiaotai_ui_host_defer_refresh(b->host, widget, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_host_defer_refresh(a->host, widget, true) == XIAOTAI_OK);
    lv_timer_t *timer = lv_timer_create(count, 0, NULL);
    color(a, 0xff0000);
    color(b, 0x00ff00);
    step();
    assert(a->frames == 1 && b->frames == 2);
    assert(calls == 3);
    color(a, 0);
    step();
    assert(a->frames == 1 && b->frames == 2);
    assert(calls == 4);
    assert(a->refreshes == before_a && b->refreshes == before_b + 2);
    lv_timer_delete(timer);
    assert(xiaotai_ui_host_defer_refresh(a->host, widget, false) == XIAOTAI_OK);
    step();
    assert(a->frames == 2 && a->pixel == 0 && b->frames == 2);
    assert(a->refreshes == before_a + 1);

    /* Layer replacement deletes the entire tree. Failed open cleans only
     * the children before drawing the built-in notice in the same layer. */
    assert(xiaotai_ui_host_defer_refresh(a->host, widget, true) == XIAOTAI_OK);
    lv_obj_delete(layer);
    color(a, 0xffffff);
    step();
    assert(a->frames == 3 && a->pixel == 0xffff);
    layer = lv_obj_create(a->screen);
    widget = lv_obj_create(layer);
    assert(xiaotai_ui_host_defer_refresh(a->host, widget, true) == XIAOTAI_OK);
    lv_obj_clean(layer);
    color(a, 0);
    step();
    assert(a->frames == 4 && a->pixel == 0);

    widget = lv_obj_create(layer);
    assert(xiaotai_ui_host_defer_refresh(a->host, widget, true) == XIAOTAI_OK);
    color(a, 0xffffff);
    assert(xiaotai_ui_sleep(0) == XIAOTAI_OK);
    timer = lv_timer_create(count, 0, NULL);
    step();
    assert(a->frames == 4 && calls == 5);
    lv_timer_delete(timer);
    assert(xiaotai_ui_wake(0) == XIAOTAI_OK);
    step();
    assert(a->frames == 5 && a->pixel == 0xffff && b->frames == 2);
}

static void register_panels(unsigned count_panels)
{
    memset(panels, 0, sizeof(panels));
    for (unsigned i = 0; i < count_panels; ++i) {
        xiaotai_ui_surface_t desc = {
            .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(desc),
            .width = 64, .height = 64, .phys_width = 64, .phys_height = 64,
            .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .strip_rows = partial ? 32 : 0,
            .mode = partial ? XIAOTAI_UI_SURFACE_PARTIAL : XIAOTAI_UI_SURFACE_FULL,
            .ops.present = present, .ops.flush = flush, .ctx = &panels[i],
        };
        uint8_t index;
        assert(xiaotai_ui_surface_register(&desc, NULL, &index) == XIAOTAI_OK && index == i);
    }
}

static xiaotai_err_t register_theme(void) { return xiaotai_ui_theme_register(&theme); }

static void framework_replay(void)
{
    threaded = true;
    register_panels(2);
    static const xiaotai_module_t ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "fixture", .init = register_theme};
    static const xiaotai_module_t *const mods[] = {&ui};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);
    assert(ui_display_at(0)->driver.driven && ui_display_at(1)->driver.driven);
    assert(xiaotai_ui_host_defer_refresh(panels[0].host, held, false) == XIAOTAI_ERR_INVALID_STATE);
    atomic_store(&armed, true);
    for (unsigned i = 0; i < 200 && !atomic_load(&shown); ++i) {
        if (!atomic_load(&released)) (void)ui_driver_kick(ui_display_at(1));
        xiaotai_delay_ms(5);
    }
    assert(atomic_load(&shown));
    xiaotai_ui_reset();
    xiaotai_framework_reset();
    threaded = false;
}

static bool fill(void *ctx, const xiaotai_ui_draw_target_t *target, int16_t x, int16_t y)
{
    (void)ctx;
    (void)x;
    (void)y;
    for (unsigned row = 0; row < target->height; ++row)
        memset((uint8_t *)target->pixels + row * target->stride, 0xff, target->width * 2U);
    return true;
}

static void partial_replay(void)
{
    partial = true;
    register_panels(1);
    assert(xiaotai_engine_ui_init() == XIAOTAI_OK);
    assert(register_theme() == XIAOTAI_OK);
    xiaotai_engine_ui_start();
    panel_t *a = panels;
    lv_obj_t *image = lv_image_create(a->screen);
    assert(ui_lvgl_video_painter(ui_display_at(0), NULL, fill) == XIAOTAI_ERR_INVALID_ARG);
    assert(ui_lvgl_video_painter(ui_display_at(0), a->screen, fill) == XIAOTAI_ERR_INVALID_STATE);
    assert(!ui_lvgl_video_painter(ui_display_at(0), image, NULL));
    lv_obj_set_size(image, 64, 64);
    lv_obj_update_layout(image);
    assert(xiaotai_ui_host_painter(a->host, image, fill, NULL) == XIAOTAI_OK);
    const xiaotai_ui_surface_rect_t area = {.width = 64, .height = 64};
    assert(xiaotai_ui_host_defer_refresh(a->host, image, true) == XIAOTAI_OK);
    assert(xiaotai_ui_host_paint(a->host, image, &area, 1) == 0);
    ui_driver_step(ui_display_at(0), ui_now_ms());
    assert(!a->frames);
    assert(xiaotai_ui_host_defer_refresh(a->host, image, false) == XIAOTAI_OK);
    ui_driver_step(ui_display_at(0), ui_now_ms());
    assert(a->frames == 2);
    assert(xiaotai_ui_host_paint(a->host, image, &area, 1) == 1);
    assert(a->frames == 4 && a->pixel == 0xffff);
    lv_obj_invalidate(a->screen);
    busy = 2;
    for (unsigned i = 0; i < 2; ++i) {
        ui_driver_step(ui_display_at(0), ui_now_ms());
        assert(busy == 1 - i && a->frames == 4);
    }
    ui_driver_step(ui_display_at(0), ui_now_ms());
    assert(a->frames == 6);
    /* When the second strip stalls, resume there, even without a new scene. */
    lv_obj_invalidate(a->screen);
    busy_after = 7;
    busy = 1;
    ui_driver_step(ui_display_at(0), ui_now_ms());
    assert(!busy && a->frames == 7);
    ui_driver_step(ui_display_at(0), ui_now_ms());
    assert(a->frames == 8);
    ui_display_t *display = ui_display_at(0);
    assert(!display->frame.errors);

    /* Fail the final strip, including the job collected by settle. */
    busy_after = 9;
    failures = 1;
    present_error = XIAOTAI_UI_SURFACE_ERR_TIMEOUT;
    lv_obj_invalidate(a->screen);
    ui_driver_step(display, ui_now_ms());
    assert(a->frames == 9 && display->frame.errors == 1);
    ui_driver_step(display, ui_now_ms());
    assert(a->frames == 10 && display->frame.errors == 1);

    present_error = XIAOTAI_UI_SURFACE_ERR_FAIL;
    failures = 1;
    assert(!xiaotai_ui_host_paint(a->host, image, &area, 1));
    assert(display->frame.errors == 2);
    xiaotai_ui_reset();
    partial = false;
}

static void partial_error_replay(bool prefix, bool interleave)
{
    partial = true;
    register_panels(1);
    assert(!xiaotai_engine_ui_init() && !register_theme());
    xiaotai_engine_ui_start();
    ui_display_t *display = ui_display_at(0);
    busy_after = prefix ? 1 : 0;
    present_error = XIAOTAI_UI_SURFACE_ERR_FAIL;
    failures = 10;
    ui_driver_step(display, ui_now_ms());
    assert(failures == 9 && display->frame.errors == 1 && ui_lvgl_busy(display));
    if (interleave) {
        /* Retry the whole frame: an accepted prefix and BUSY tail are
         * not a completed frame and must not renew the two redraws. */
        busy_after = 1;
        busy = 1;
        ui_driver_step(display, ui_now_ms());
        assert(!busy && panels->frames == 1 && display->frame.errors == 1 && ui_lvgl_busy(display));
    }
    present_error = XIAOTAI_UI_SURFACE_ERR_TIMEOUT;
    for (unsigned i = 0; i < 5; ++i) ui_driver_step(display, ui_now_ms());
    assert(panels->frames == busy_after && failures == 7);
    assert(display->flushes == 3 + busy_after + (unsigned)interleave);
    assert(display->frame.errors == 3 && !ui_lvgl_busy(display));
    failures = busy_after = 0;
    xiaotai_ui_reset();
    partial = false;
}

static void error_replay(void)
{
    register_panels(1);
    assert(!xiaotai_engine_ui_init() && !register_theme());
    xiaotai_engine_ui_start();
    ui_display_t *display = ui_display_at(0);
    busy_after = 0;
    present_error = XIAOTAI_UI_SURFACE_ERR_FAIL;
    failures = 1;
    ui_driver_step(display, ui_now_ms());
    assert(!panels->frames && display->frame.errors == 1);
    ui_driver_step(display, ui_now_ms());
    assert(panels->frames == 1 && display->frame.errors == 1);

    fence_error = XIAOTAI_UI_SURFACE_ERR_TIMEOUT;
    lv_obj_invalidate(panels->screen);
    ui_driver_step(display, ui_now_ms());
    assert(panels->frames == 2 && display->frame.errors == 2);
    fence_error = XIAOTAI_UI_SURFACE_OK;
    ui_driver_step(display, ui_now_ms());
    assert(panels->frames == 3 && display->frame.errors == 2);

    /* One attempt plus two redraws, then idle until a new invalidation. */
    failures = 10;
    lv_obj_invalidate(panels->screen);
    for (unsigned i = 0; i < 8; ++i) ui_driver_step(display, ui_now_ms());
    assert(failures == 7 && display->frame.errors == 5 && !ui_lvgl_busy(display));
    failures = 0;
    lv_obj_invalidate(panels->screen);
    ui_driver_step(display, ui_now_ms());
    assert(panels->frames == 4 && display->frame.errors == 5);

    /* Idle fence polls still report failures but cannot request more draws. */
    fence_error = XIAOTAI_UI_SURFACE_ERR_FAIL;
    lv_obj_invalidate(panels->screen);
    for (unsigned i = 0; i < 5; ++i) ui_driver_step(display, ui_now_ms());
    assert(panels->frames == 7 && display->frame.errors == 10 && !ui_lvgl_busy(display));
    fence_error = XIAOTAI_UI_SURFACE_OK;

    /* LVGL adds the display offset before calling the flush callback. */
    lv_display_set_offset(display->host.root, 1, 0);
    lv_obj_invalidate(panels->screen);
    ui_driver_step(display, ui_now_ms());
    assert(panels->frames == 7 && display->frame.errors == 11 && !ui_lvgl_busy(display));
    xiaotai_ui_reset();
}

static void preview_replay(bool stall_fence)
{
    const int64_t outstanding = xiaotai_mem_host_outstanding();
    partial = true;
    register_panels(1);
    assert(xiaotai_engine_ui_init() == XIAOTAI_OK);
    assert(register_theme() == XIAOTAI_OK);
    xiaotai_engine_ui_start();
    color(panels, 0xff0000);
    flush_busy = true;
    ui_driver_step(ui_display_at(0), ui_now_ms());
    uint16_t w, h;
    assert(!xiaotai_ui_host_preview(0, &w, &h, NULL, 0));
    flush_busy = false;
    ui_driver_step(ui_display_at(0), ui_now_ms());
    assert(xiaotai_ui_host_preview(0, &w, &h, previous, sizeof previous));
    assert(previous[0] == 255 && !previous[1]);

    /* Even a reader in present() must see the last complete refresh. */
    check_preview = true;
    color(panels, 0x00ff00);
    busy_after = 3;
    busy = 1;
    flush_busy = stall_fence;
    ui_driver_step(ui_display_at(0), ui_now_ms());
    flush_busy = false;
    assert(!busy && panels[0].frames == 3);
    uint8_t current[sizeof previous];
    assert(xiaotai_ui_host_preview(0, &w, &h, current, sizeof current));
    assert(!memcmp(current, previous, sizeof current));
    ui_driver_step(ui_display_at(0), ui_now_ms());
    check_preview = false;
    assert(panels[0].frames == 4 && xiaotai_ui_host_preview(0, &w, &h, current, sizeof current));
    for (size_t i = 0; i < sizeof current; i += 3)
        assert(current[i] == 0 && current[i + 1] == 255 && current[i + 2] == 0);
    xiaotai_ui_reset();
    assert(!xiaotai_ui_host_preview(0, &w, &h, NULL, 0));
    assert(xiaotai_mem_host_outstanding() == outstanding);
    partial = false;
}

static bool external_ram, reject_batch;
static unsigned strips;

bool __wrap_xiaotai_mem_has_external(void) { return external_ram; }

static xiaotai_mem_stats_t heap;
#if XIAOTAI_UI_DRAW_GUARD
static unsigned cache_drops;
static bool reclaim;
void __real_lv_image_cache_drop(const void *src);
void __wrap_lv_image_cache_drop(const void *src)
{
    __real_lv_image_cache_drop(src);
    if (!src) {
        ++cache_drops;
        if (reclaim) heap.free = 16384;
    }
}
#endif

void __real_xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats);
void __wrap_xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    if (heap.total && kind == XIAOTAI_MEM_INTERNAL) *stats = heap;
    else __real_xiaotai_mem_stats(kind, stats);
}

void *__real_ui_alloc_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size);
void *__wrap_ui_alloc_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (reject_batch && kind == XIAOTAI_MEM_BULK && size > 320U * 6U * 2U) return NULL;
    return __real_ui_alloc_aligned(kind, alignment, size);
}

static int landscape_present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    assert(area->x == 0 && area->width == 320 && area->height == 6);
    assert(src->stride_bytes == 640 && src->size_bytes == 3840);
    if (busy && strips == 3) {
        --busy;
        return XIAOTAI_UI_SURFACE_ERR_BUSY;
    }
    /* A retry may repaint the start of a partially delivered batch. */
    assert(area->y <= strips * 6U);
    const uint8_t *pixels = src->pixels;
    for (size_t i = 0; i < src->size_bytes; i += 2)
        assert(pixels[i] == 0xf8 && pixels[i + 1] == 0);
    strips = area->y / 6U + 1U;
    return XIAOTAI_UI_SURFACE_OK;
}

static void landscape_replay(bool external, bool fail)
{
    const int64_t outstanding = xiaotai_mem_host_outstanding();
    external_ram = external;
    reject_batch = fail;
    memset(panels, 0, sizeof(panels));
    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(desc),
        .width = 320, .height = 240, .strip_rows = 6, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .flags = XIAOTAI_UI_SURFACE_SWAP_BYTES,
        .ops.present = landscape_present,
    };
    uint8_t index;
    assert(!xiaotai_ui_surface_register(&desc, NULL, &index) && index == 0);
    assert(!xiaotai_engine_ui_init() && !register_theme());
    xiaotai_engine_ui_start();
    ui_display_t *display = ui_display_at(0);
    strips = 0;
    heap = (xiaotai_mem_stats_t){.total = 65536, .free = 24576, .largest_block = 1664};
    color(panels, 0xff0000);
    uint32_t tick = ui_now_ms();
#if XIAOTAI_UI_DRAW_GUARD
    if (!external) {
        cache_drops = 0;
        ui_driver_step(display, tick);
        assert(!strips && ui_lvgl_busy(display));
        heap.free = heap.largest_block = 6144;
        tick += XIAOTAI_UI_VIDEO_POLL_MS;
        ui_driver_step(display, tick);
        assert(!strips && ui_lvgl_busy(display));
        /* Persistent pressure must not keep the driver's fast poll alive. */
        tick += XIAOTAI_UI_VIDEO_POLL_MS;
        ui_driver_step(display, tick);
        assert(!strips && !ui_lvgl_busy(display) && !display->driver.busy);
        assert(display->lvgl_delay > XIAOTAI_UI_VIDEO_POLL_MS && display->lvgl_delay < 100);
        tick += display->lvgl_delay;
        ui_driver_step(display, tick);
        assert(!strips && !ui_lvgl_busy(display) && cache_drops == 1);
        heap.free = 24576;
    }
#endif
    ui_driver_step(display, ++tick);
    heap = (xiaotai_mem_stats_t){0};
    assert(strips == 40 && display->flush_pixels == 320U * 240U);
    assert(!ui_lvgl_busy(display));
    if (external && !fail) assert(display->flushes <= 8);
    else assert(display->flushes == 40);
#if XIAOTAI_UI_DRAW_GUARD
    if (!external) {
        /* A port may report total and free bytes without a largest-block metric. */
        heap = (xiaotai_mem_stats_t){.total = 65536, .free = 16383, .largest_block = 0};
        strips = 0;
        lv_obj_invalidate(panels[0].screen);
        ui_driver_step(display, ++tick);
        assert(!strips && ui_lvgl_busy(display));
        heap.free = 16384;
        ui_driver_step(display, ++tick);
        assert(strips == 40 && !ui_lvgl_busy(display));
        assert(cache_drops == 2);
        /* Reclaimed headroom is usable in the same step. */
        heap.free = 16383;
        strips = 0;
        reclaim = true;
        lv_obj_invalidate(panels[0].screen);
        ui_driver_step(display, ++tick);
        reclaim = false;
        assert(cache_drops == 3 && strips == 40 && !ui_lvgl_busy(display));
        heap = (xiaotai_mem_stats_t){0};
    }
#endif
    strips = 0;
    busy = 1;
    lv_obj_invalidate(panels[0].screen);
    ui_driver_step(display, ++tick);
    assert(!busy && strips == 3);
    ui_driver_step(display, ++tick);
    assert(strips == 40 && !display->frame.errors);
    xiaotai_ui_reset();
    external_ram = reject_batch = false;
    assert(xiaotai_mem_host_outstanding() == outstanding);
}

static unsigned direct_paints;
static int invert_axis; /* 0: none, 1: invert x, 2: invert y */

static int direct_paint_present(void *ctx, const xiaotai_ui_surface_rect_t *area,
                                const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    (void)src;
    assert(area && area->width > 0U && area->height > 0U);
    assert(area->x + area->width <= 64U && area->y + area->height <= 64U);
    ++direct_paints;
    return XIAOTAI_UI_SURFACE_OK;
}

static void invert_area_cb(lv_event_t *event)
{
    lv_area_t *area = lv_event_get_param(event);
    if (!area) return;
    if (invert_axis == 1) area->x2 = area->x1 - 1;
    else if (invert_axis == 2) area->y2 = area->y1 - 1;
}

static void direct_paint_guards(uint32_t flags)
{
    const int64_t outstanding = xiaotai_mem_host_outstanding();
    direct_paints = 0;
    invert_axis = 0;
    memset(panels, 0, sizeof(panels));
    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(desc),
        .width = 64, .height = 64, .phys_width = 64, .phys_height = 64,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .strip_rows = 32,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .flags = flags,
        .ops.present = direct_paint_present, .ctx = &panels[0],
    };
    uint8_t index = 0xffU;
    assert(xiaotai_ui_surface_register(&desc, NULL, &index) == XIAOTAI_OK && index == 0U);
    assert(xiaotai_engine_ui_init() == XIAOTAI_OK);
    assert(register_theme() == XIAOTAI_OK);
    xiaotai_engine_ui_start();
    panel_t *a = &panels[0];
    lv_obj_t *image = lv_image_create(a->screen);
    lv_obj_set_size(image, 64, 64);
    lv_obj_update_layout(image);
    assert(xiaotai_ui_host_painter(a->host, image, fill, NULL) == XIAOTAI_OK);
    ui_driver_step(ui_display_at(0), ui_now_ms());
    const unsigned base_paints = direct_paints;

    /* NULL areas with non-zero count must return 0 without dereferencing NULL. */
    assert(xiaotai_ui_host_paint(a->host, image, NULL, 1) == 0U);
    assert(xiaotai_ui_host_paint(a->host, image, NULL, 0) == 0U);
    assert(direct_paints == base_paints);

    /* Zero-width (both even and odd x) and zero-height rects must be skipped without
     * div-by-zero or falsely setting shown bits. */
    const xiaotai_ui_surface_rect_t degenerate[] = {
        {.x = 4, .y = 4, .width = 0, .height = 10},
        {.x = 3, .y = 4, .width = 0, .height = 10},
        {.x = 4, .y = 4, .width = 10, .height = 0},
        {.x = 4, .y = 3, .width = 10, .height = 0},
    };
    assert(xiaotai_ui_host_paint(a->host, image, degenerate, 4) == 0U);
    assert(direct_paints == base_paints);

    /* Mixed batch: valid areas at indices 1 and 3 succeed; empty areas at 0 and 2 stay 0. */
    const xiaotai_ui_surface_rect_t mixed[] = {
        {.x = 4, .y = 4, .width = 0, .height = 8},
        {.x = 4, .y = 4, .width = 8, .height = 8},
        {.x = 20, .y = 20, .width = 8, .height = 0},
        {.x = 20, .y = 20, .width = 8, .height = 8},
    };
    assert(xiaotai_ui_host_paint(a->host, image, mixed, 4) == ((UINT32_C(1) << 1) | (UINT32_C(1) << 3)));
    assert(direct_paints == base_paints + 2U);

    /* An LV_EVENT_INVALIDATE_AREA listener that inverts area bounds must be rejected. */
    const xiaotai_ui_surface_rect_t valid = {.x = 8, .y = 8, .width = 8, .height = 8};
    lv_display_add_event_cb(a->host->root, invert_area_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    invert_axis = 1;
    assert(xiaotai_ui_host_paint(a->host, image, &valid, 1) == 0U);
    invert_axis = 2;
    assert(xiaotai_ui_host_paint(a->host, image, &valid, 1) == 0U);
    invert_axis = 0;
    assert(direct_paints == base_paints + 2U);

    xiaotai_ui_reset();
    assert(xiaotai_mem_host_outstanding() == outstanding);
}

#if XIAOTAI_UI_CAPTURE
static void capture_part_overflow(void)
{
    const int64_t outstanding = xiaotai_mem_host_outstanding();
    register_panels(1);
    assert(xiaotai_engine_ui_init() == XIAOTAI_OK);
    assert(register_theme() == XIAOTAI_OK);
    xiaotai_engine_ui_start();
    ui_display_t *display = ui_display_at(0);
    const uint16_t orig_w = display->surface.width;
    const uint16_t orig_h = display->surface.height;

    /* Overflowing partial capture sizes must fail with INVALID_SIZE before allocating. */
    display->surface.width = UINT16_MAX;
    display->surface.height = UINT16_MAX;
    xiaotai_ui_capture_t cap = {0};
    const xiaotai_ui_capture_area_t overflow_row = {.x = 0, .y = 0, .width = UINT16_MAX, .height = 32769U, .step = 1U};
    xiaotai_mem_host_fail_nth(1);
    assert(ui_lvgl_capture(display, &overflow_row, &cap) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!cap.pixels && xiaotai_mem_host_fail_pending());

    const xiaotai_ui_capture_area_t overflow_sq = {.x = 0, .y = 0, .width = 46342U, .height = 46342U, .step = 1U};
    assert(ui_lvgl_capture(display, &overflow_sq, &cap) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!cap.pixels && xiaotai_mem_host_fail_pending());

    /* Just inside UINT32_MAX passes the overflow check and hits the allocator. */
    const xiaotai_ui_capture_area_t in_range = {.x = 0, .y = 0, .width = UINT16_MAX, .height = 32768U, .step = 1U};
    assert(ui_lvgl_capture(display, &in_range, &cap) == XIAOTAI_ERR_NO_MEM);
    assert(!cap.pixels && !xiaotai_mem_host_fail_pending());

    const xiaotai_ui_capture_area_t step2_ok = {.x = 0, .y = 0, .width = 65534U, .height = 65534U, .step = 2U};
    xiaotai_mem_host_fail_nth(1);
    assert(ui_lvgl_capture(display, &step2_ok, &cap) == XIAOTAI_ERR_NO_MEM);
    assert(!cap.pixels && !xiaotai_mem_host_fail_pending());
    xiaotai_mem_host_fail_nth(0);

    /* Normal partial capture on the real 64x64 surface still succeeds cleanly. */
    display->surface.width = orig_w;
    display->surface.height = orig_h;
    const xiaotai_ui_capture_area_t normal = {.x = 8, .y = 8, .width = 16, .height = 16, .step = 2U};
    assert(ui_lvgl_capture(display, &normal, &cap) == XIAOTAI_OK);
    assert(cap.pixels && cap.width == 8U && cap.height == 8U && cap.size == 8U * 8U * 2U);
    xiaotai_ui_capture_free(&cap);
    xiaotai_ui_reset();
    assert(xiaotai_mem_host_outstanding() == outstanding);
}
#endif

static void arguments(void)
{
    const xiaotai_ui_host_t *host = panels[0].host;
    lv_obj_t *root = panels[0].screen, *one = lv_obj_create(root), *two = lv_obj_create(root);
    assert(xiaotai_ui_host_defer_refresh(NULL, one, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_host_defer_refresh(host, NULL, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_host_defer_refresh(host, root, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_host_defer_refresh(host, &now, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_host_defer_refresh(host, one, true) == XIAOTAI_OK);
    assert(xiaotai_ui_host_defer_refresh(host, one, true) == XIAOTAI_OK);
    assert(xiaotai_ui_host_defer_refresh(host, two, true) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_ui_host_defer_refresh(host, two, false) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_ui_host_defer_refresh(host, one, false) == XIAOTAI_OK);
    assert(xiaotai_ui_host_defer_refresh(host, one, false) == XIAOTAI_OK);
    lv_obj_delete(one);
    assert(xiaotai_ui_host_defer_refresh(host, one, true) == XIAOTAI_ERR_INVALID_ARG);
    lv_obj_delete(two);
}

int main(void)
{
    framework_replay();
    partial_replay();
    direct_paint_guards(0U);
    direct_paint_guards(XIAOTAI_UI_SURFACE_EVEN_COLS | XIAOTAI_UI_SURFACE_EVEN_ROWS);
#if XIAOTAI_UI_CAPTURE
    capture_part_overflow();
#endif
    error_replay();
    partial_error_replay(false, true);
    partial_error_replay(false, false);
    partial_error_replay(true, false);
    preview_replay(false);
    preview_replay(true);
    landscape_replay(false, false);
    landscape_replay(true, false);
    landscape_replay(true, true);
    register_panels(2);
    assert(xiaotai_engine_ui_init() == XIAOTAI_OK);
    assert(xiaotai_ui_theme_register(&theme) == XIAOTAI_OK);
    xiaotai_engine_ui_start();
    assert(panels[0].screen && panels[1].screen);
    now = UINT32_MAX - 125U; /* Cross the tick wrap during the animation. */
    lv_tick_set_cb(clock_ms);
    step();
    assert(panels[0].frames == 1 && panels[1].frames == 1);

    /* A zero-period timer exposes even two handler calls at the same timestamp. */
    lv_timer_t *timer = lv_timer_create(count, 0, NULL);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, &position);
    lv_anim_set_exec_cb(&anim, move);
    lv_anim_set_values(&anim, 0, 100);
    lv_anim_set_duration(&anim, 100);
    lv_anim_start(&anim);
    step();
    assert(calls == 1);
    assert(position > 0 && position < 100);
    step();
    assert(calls == 2 && position == 100);
    lv_timer_delete(timer);
    assert(panels[0].frames == 1 && panels[1].frames == 1);
    replay_hold();
    arguments();
    timer = lv_timer_create(count, 0, NULL);
    ui_driver_step(ui_display_at(1), now - 1);
    ui_driver_step(ui_display_at(0), now);
    assert(calls == 5);
    assert(ui_display_at(0)->lvgl_delay == 0); /* New timer, no second handler call. */
    step();
    assert(calls == 6);
    lv_timer_delete(timer);
    xiaotai_ui_reset();
    return 0;
}
