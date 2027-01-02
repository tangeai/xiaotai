// SPDX-License-Identifier: MIT
#include "xiaotai/theme_lcd480.h"
#include "lcd480_background.h"
#include "src/core/lv_obj_draw_private.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/theme_lcd.h"
#include "xiaotai/theme_lcd_config.h"
#include "xiaotai/ui_config.h"

typedef struct {
    xiaotai_theme_lcd_variant_t variant;
    void *kit;
    lv_image_dsc_t background, video;
    lv_obj_t *widget, *waiting;
    bool split, covered, received;
} lcd480_t;

/* Forward lifecycle callbacks with the opaque handle returned by the kit. */
static void *kit_state(void *state)
{
    return state ? ((lcd480_t *)state)->kit : NULL;
}

static void waiting_state(lcd480_t *s)
{
    if (s->waiting) lv_obj_set_flag(s->waiting, LV_OBJ_FLAG_HIDDEN, !s->split || s->received);
}

/* The source is installed before its first frame. The image stays attached
 * while parked, so a replacement source can reset this state off-page. */
static void frame_event(lv_event_t *event)
{
    lcd480_t *s = lv_event_get_user_data(event);
    s->received = lv_event_get_code(event) == LV_EVENT_READY;
    waiting_state(s);
}

static bool covered(lv_obj_t *layer, const lv_area_t *area)
{
    for (uint32_t i = 0; layer && i < lv_obj_get_child_count(layer); ++i) {
        lv_obj_t *obj = lv_obj_get_child(layer, (int32_t)i);
        if (!lv_obj_is_visible(obj)) continue;
        lv_area_t bounds;
        lv_obj_get_coords(obj, &bounds);
        int32_t ext = lv_obj_get_ext_draw_size(obj);
        if (lv_obj_has_flag(obj, LV_OBJ_FLAG_OVERFLOW_VISIBLE) ||
            (bounds.x1 - ext <= area->x2 && bounds.x2 + ext >= area->x1 &&
             bounds.y1 - ext <= area->y2 && bounds.y2 + ext >= area->y1)) return true;
    }
    return false;
}

static bool exclusive(void *state, xiaotai_ui_surface_rect_t *out)
{
    const lcd480_t *s = state;
    if (!s || s->video.header.w != 800 || s->video.header.h != 480 ||
        !s->split || s->covered || !s->received || !lv_obj_is_visible(s->widget) ||
        !lv_obj_has_flag(s->waiting, LV_OBJ_FLAG_HIDDEN)) return false;
    lv_display_t *display = lv_obj_get_display(s->widget);
    lv_area_t bounds;
    lv_obj_get_coords(s->widget, &bounds);
    if (bounds.x1 || bounds.y1 || bounds.x2 + 1 != s->video.header.w - 160 ||
        bounds.y2 + 1 != s->video.header.h || lv_display_get_screen_prev(display) ||
        covered(lv_display_get_layer_top(display), &bounds) ||
        covered(lv_display_get_layer_sys(display), &bounds)) return false;
    *out = (xiaotai_ui_surface_rect_t){0, 0, bounds.x2 + 1, bounds.y2 + 1};
    return true;
}

static void render(void *state, const xiaotai_ui_scene_t *scene)
{
    lcd480_t *s = state;
    if (s && scene && s->waiting) {
        s->split = scene->page.present && scene->page.view.kind == XIAOTAI_VIEW_CALL &&
                   (scene->page.view.flags & XIAOTAI_VIEW_VIDEO);
        s->covered = !scene->video || scene->overlay.present || scene->toast.present;
        waiting_state(s);
    }
    xiaotai_theme_lcd_render(kit_state(state), scene);
}

static uint32_t tick(void *state, uint32_t now_ms)
{
    return xiaotai_theme_lcd_tick(kit_state(state), now_ms);
}

static void set_sleep(void *state, bool asleep)
{
    xiaotai_theme_lcd_sleep(kit_state(state), asleep);
}

static uint32_t sleep_sooner(void *state)
{
    return xiaotai_theme_lcd_sleep_sooner(kit_state(state));
}

static uint32_t farewell(void *state, bool begins, uint32_t *fade_ms)
{
    return xiaotai_theme_lcd_farewell(kit_state(state), begins, fade_ms);
}

static size_t controls(void *state, xiaotai_ui_control_t *out, size_t capacity)
{
    return xiaotai_theme_lcd_controls(kit_state(state), out, capacity);
}

static void report(void *state, char *line, size_t capacity)
{
    xiaotai_theme_lcd_report(kit_state(state), line, capacity);
}

static void stop(void *state)
{
    /* The kit calls variant.stop after deleting its widgets. */
    xiaotai_theme_lcd_stop(kit_state(state));
}

static int match(const xiaotai_ui_surface_t *desc)
{
    if (!desc || (desc->flags & XIAOTAI_UI_SURFACE_SLOW_REFRESH)) return 0;
    if (desc->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565) {
        if (desc->width < 480 || desc->height < 320 || desc->width <= desc->height) return 0;
        return desc->width == 480 && desc->height == 320 ? 100 : 60;
    }
    if (desc->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 ||
        desc->width != desc->height || desc->width < XIAOTAI_THEME_LCD480_SQUARE_MIN ||
        desc->width > XIAOTAI_THEME_LCD480_SQUARE_MAX || desc->rotation ||
        desc->mode != XIAOTAI_UI_SURFACE_PARTIAL || desc->ops.flush ||
        (desc->flags & (XIAOTAI_UI_SURFACE_ROUND | XIAOTAI_UI_SURFACE_SWAP_BYTES))) return 0;
    return desc->width == XIAOTAI_THEME_LCD480_SQUARE_DESIGN ? 100 : 60;
}

/* Keep the public landscape and XRGB8888 geometry contract intact. A
 * full-UI RGB565 square can opt into the same renderer ahead of compact. */
static int match_square(const xiaotai_ui_surface_t *d)
{
    if (!d || d->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 ||
        d->width != 480 || d->height != 480 || !(d->flags & XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE) ||
        (d->flags & (XIAOTAI_UI_SURFACE_FULL_UI_LIMITED | XIAOTAI_UI_SURFACE_ROUND |
                     XIAOTAI_UI_SURFACE_SLOW_REFRESH))) return 0;
    return 100;
}

xiaotai_err_t xiaotai_theme_lcd480_video_area(const xiaotai_ui_surface_t *d, xiaotai_ui_surface_rect_t *out)
{
    if (!d || !out || !d->width || !d->height || d->rotation > 3) return XIAOTAI_ERR_INVALID_ARG;
    if (!match(d) && !match_square(d)) return XIAOTAI_ERR_NOT_SUPPORTED;
    uint32_t top = 0, bottom = d->height;
    if (d->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_XRGB8888) {
        top = 82U * d->height / XIAOTAI_THEME_LCD480_SQUARE_DESIGN;
        bottom = 594U * d->height / XIAOTAI_THEME_LCD480_SQUARE_DESIGN;
    }
    *out = (xiaotai_ui_surface_rect_t){0, (uint16_t)top, d->width, (uint16_t)(bottom - top)};
    return XIAOTAI_OK;
}

static void page_built(void *self, const xiaotai_ui_host_t *host, void *page, const xiaotai_ui_layer_t *layer)
{
    if (layer->view.kind != XIAOTAI_VIEW_HOME && layer->view.kind != XIAOTAI_VIEW_CLOCK) return;
    lcd480_t *s = self;
    const xiaotai_ui_surface_t *desc = xiaotai_ui_host_display(host);
    if (lcd480_background(&s->background, desc->width, desc->height)) {
        lv_obj_set_style_bg_image_src(page, &s->background, 0);
        lv_obj_set_style_bg_image_opa(page, LV_OPA_COVER, 0);
    }
}

static bool emotion_background(void *self, const xiaotai_view_t *view, uint32_t *rgb)
{
    const lcd480_t *s = self;
    if (view->kind != XIAOTAI_VIEW_HOME || !s->background.data) return false;
    *rgb = LCD480_BACKGROUND_CENTER;
    return true;
}

static void *video_region(void *self, const xiaotai_ui_host_t *host, void *parent)
{
    lcd480_t *s = self;
    const xiaotai_ui_surface_t *desc = xiaotai_ui_host_display(host);
    xiaotai_ui_surface_rect_t area;
    if (xiaotai_theme_lcd480_video_area(desc, &area)) return NULL;
    if (!s->video.data) {
        /* A true-size image gives the video painter its complete destination
         * without a scaling transform or a second full-colour frame. */
        const uint32_t stride = lv_draw_buf_width_to_stride(area.width, LV_COLOR_FORMAT_A1);
        const uint64_t bytes = (uint64_t)stride * area.height;
        if (!bytes || stride > UINT16_MAX || bytes > UINT32_MAX || bytes > SIZE_MAX) return NULL;
        const uint8_t *blank = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, (size_t)bytes);
        if (!blank) return NULL;
        s->video = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A1,
            .w = area.width, .h = area.height, .stride = stride}, .data_size = (uint32_t)bytes, .data = blank};
    }
    lv_obj_t *widget = lv_image_create(parent);
    if (!widget) return NULL;
    lv_image_set_src(widget, &s->video);
    lv_image_set_inner_align(widget, LV_IMAGE_ALIGN_TOP_LEFT);
    lv_obj_set_pos(widget, area.x, area.y);
    lv_obj_set_size(widget, area.width, area.height);
    lv_obj_remove_flag(widget, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    if (desc->width >= 800 && desc->height >= 480 && desc->width > desc->height) {
        s->widget = widget;
        s->waiting = lv_label_create(widget);
        if (!s->waiting || !lv_obj_add_event_cb(widget, frame_event, LV_EVENT_READY, s) ||
            !lv_obj_add_event_cb(widget, frame_event, LV_EVENT_CANCEL, s) ||
            xiaotai_ui_host_exclusive_video_rect(host, exclusive)) return NULL;
        lv_label_set_text_static(s->waiting, "正在等待对方画面…");
        lv_obj_set_style_text_color(s->waiting, lv_color_hex(0x9aa5b1), 0);
        lv_obj_set_style_text_font(s->waiting, lv_obj_get_style_text_font(parent, 0), 0);
        lv_obj_center(s->waiting);
        waiting_state(s);
    }
    return widget;
}

static void drop(void *state)
{
    lcd480_t *s = state;
    if (s->background.data) lv_image_cache_drop(&s->background);
    if (s->video.data) lv_image_cache_drop(&s->video);
    xiaotai_mem_free((void *)s->background.data);
    xiaotai_mem_free((void *)s->video.data);
    xiaotai_mem_free(s);
}

static xiaotai_err_t start_renderer(const xiaotai_ui_host_t *host, void **state, bool square)
{
    if (!state) return XIAOTAI_ERR_INVALID_ARG;
    *state = NULL;
    if (!host) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_ui_surface_t *d = xiaotai_ui_host_display(host);
    if (!(square ? match_square(d) : match(d))) return XIAOTAI_ERR_NOT_SUPPORTED;
    lcd480_t *s = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;
    s->variant = (xiaotai_theme_lcd_variant_t){
        .features = XIAOTAI_THEME_LCD_EMOTION |
            (d->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565 ? XIAOTAI_THEME_LCD_DIRECT_EMOTION : 0) |
            (xiaotai_theme_lcd480.clock_on_home ? XIAOTAI_THEME_LCD_HOME_CLOCK : 0),
        .page_built = page_built, .video_region = video_region, .stop = drop, .self = s,
        .emotion_background = emotion_background};
    const xiaotai_err_t err = xiaotai_theme_lcd_start(host, &s->variant, &s->kit);
    if (err != XIAOTAI_OK) drop(s);
    else *state = s;
    return err;
}

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **state)
{
    return start_renderer(host, state, false);
}

static xiaotai_err_t start_square(const xiaotai_ui_host_t *host, void **state)
{
    return start_renderer(host, state, true);
}

const xiaotai_theme_t xiaotai_theme_lcd480 = {
    .name = XIAOTAI_THEME_LCD480_NAME, .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match, .start = start,
    .render = render, .tick = tick, .sleep = set_sleep, .controls = controls, .stop = stop, .report = report,
    .stack_bytes = XIAOTAI_THEME_LCD_STACK_BYTES, .clock_on_home = true, .farewell = farewell,
    .sleep_sooner = sleep_sooner,
};

xiaotai_err_t xiaotai_engine_theme_lcd480_init(void)
{
    const xiaotai_err_t err = xiaotai_ui_theme_register(&xiaotai_theme_lcd480);
    if (err || !XIAOTAI_THEME_LCD_FACE || XIAOTAI_UI_THEMES_MAX < 4) return err;
    static const xiaotai_theme_t square = {
        .name = "lcd480-square", .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match_square, .start = start_square,
        .render = render, .tick = tick, .sleep = set_sleep, .controls = controls, .stop = stop, .report = report,
        .stack_bytes = XIAOTAI_THEME_LCD_STACK_BYTES, .clock_on_home = true, .farewell = farewell,
        .sleep_sooner = sleep_sooner,
    };
    return xiaotai_ui_theme_register(&square);
}
