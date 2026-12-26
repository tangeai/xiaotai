/* SPDX-License-Identifier: MIT
 * XiaoTai procedural expressions adapted for LVGL with 32-bit color.
 * Original pose/motion/raster source and MIT notice are recorded in
 * third_party/xiaotai-face-source.json and the repository LICENSE.
 */
#define _POSIX_C_SOURCE 200809L
#include "ui_expression.h"
#include "render_context.h"
#include <stdlib.h>
#include <string.h>

#if LV_COLOR_DEPTH != 32
#error "Companion expressions require the native 32-bit BGRA framebuffer UI"
#endif

#define FACE_CANVAS_W 220
#define FACE_CANVAS_H 108
typedef UiExpressionPhase ui_face_phase_t;
#define UI_FACE_IDLE UI_EXPRESSION_IDLE
#define UI_FACE_LISTENING UI_EXPRESSION_LISTENING
#define UI_FACE_THINKING UI_EXPRESSION_THINKING
#define UI_FACE_SPEAKING UI_EXPRESSION_SPEAKING
#define UI_FACE_RESTING UI_EXPRESSION_RESTING
#define UI_FACE_ERROR UI_EXPRESSION_ERROR
#define UI_FACE_VARIANT_AUTO UI_EXPRESSION_VARIANT_AUTO

static lv_obj_t *s_view, *s_face;
static bool s_face_paused, s_owner_valid;
/* Native LVGL32 is blue, green, red, alpha. This is the only pixel canvas;
 * zooming does not create a second full-resolution mutable image here. */
static lv_color32_t s_face_canvas_buffer[FACE_CANVAS_W * FACE_CANVAS_H];

static bool expression_owned(void)
{ return !s_owner_valid || xt_render_is_current(); }

static int64_t monotonic_ms(void)
{
    static uint32_t previous;
    static uint64_t elapsed;
    uint32_t now = lv_tick_get();
    elapsed += (uint32_t)(now - previous);
    previous = now;
    return (int64_t)elapsed;
}
/* Transparent source pixels do not depend on the page's background or the
 * view's position; clearing previous source bounds removes animation trails. */
static bool ui_face_update_backdrop_position(void) { return false; }
static lv_color32_t ui_face_backdrop_pixel(int x, int y)
{
    (void)x; (void)y;
    lv_color32_t transparent;
    transparent = (lv_color32_t){0};
    return transparent;
}
static void ui_face_present(void);

#include "ui_expression_engine.inc"

static void ui_face_present(void)
{
    /* Image zoom is separate from object-style transforms. The source damage
     * bounds include the geometry erased from the previous frame as well as
     * the newly painted geometry; map those small regions to display pixels.
     * Invalidating the entire image includes its symmetric zoom ext-draw
     * padding and was effectively repainting the complete containing view. */
    lv_area_t coords;
    lv_obj_get_coords(s_face, &coords);
    unsigned zoom = lv_image_get_scale(s_face);
    for (unsigned group = 0; group < 3; ++group) {
        if (!(s3_face.damage_mask & (1U << group))) continue;
        const s3_face_bounds_t *damage = &s3_face.damage[group];
        /* Bilinear interpolation can read one neighbouring source pixel.
         * Expand before scaling, round the outside edges outwards, and retain
         * an extra display-pixel guard. LVGL clips against the view/parents. */
        int x0 = damage->x0 > 0 ? damage->x0 - 1 : 0;
        int y0 = damage->y0 > 0 ? damage->y0 - 1 : 0;
        int x1 = damage->x1 + 2 < FACE_CANVAS_W ? damage->x1 + 2 : FACE_CANVAS_W;
        int y1 = damage->y1 + 2 < FACE_CANVAS_H ? damage->y1 + 2 : FACE_CANVAS_H;
        lv_area_t area = {
            .x1 = (lv_coord_t)(coords.x1 + x0 * (int)zoom / 256 - 1),
            .y1 = (lv_coord_t)(coords.y1 + y0 * (int)zoom / 256 - 1),
            .x2 = (lv_coord_t)(coords.x1 + (x1 * (int)zoom + 255) / 256),
            .y2 = (lv_coord_t)(coords.y1 + (y1 * (int)zoom + 255) / 256)
        };
        lv_obj_invalidate_area(s_face, &area);
    }
}

static const char *const expression_names[] = {
    "平静", "开心", "大笑", "逗趣", "难过", "生气", "哭泣", "爱心",
    "害羞", "惊讶", "震惊", "思考", "眨眼", "酷酷", "放松", "美味",
    "亲亲", "自信", "困倦", "调皮", "困惑", "聆听", "陪伴"
};
typedef char expression_name_count_matches[
    sizeof(expression_names) / sizeof(expression_names[0]) ==
    sizeof(s3_face_poses) / sizeof(s3_face_poses[0]) ? 1 : -1];

static void expression_stop_timer(void)
{
    lv_timer_t *timer = s3_face.timer;
    s3_face.timer = NULL;
    s3_face.attached = false;
    if (timer) lv_timer_del(timer);
}
static void expression_deleted(lv_event_t *event)
{
    lv_obj_t *target = lv_event_get_target(event);
    /* A stale page's DELETE event may not detach a newly created instance. */
    if (target != s_view && target != s_face) return;
    expression_stop_timer();
    if (target == s_view) s_view = NULL;
    s_face = NULL;
    s_face_paused = false;
    s_owner_valid = false;
}
void ui_expression_destroy(void)
{
    if (!expression_owned()) return;
    lv_obj_t *view = s_view;
    s_view = s_face = NULL;
    expression_stop_timer();
    s_face_paused = false;
    s_owner_valid = false;
    if (view) lv_obj_delete(view);
}

lv_obj_t *ui_expression_create(lv_obj_t *parent, int x, int y, int width, int height)
{
    if (!expression_owned() || !parent || width <= 0 || height <= 0 ||
        width > lv_display_get_horizontal_resolution(NULL) || height > lv_display_get_vertical_resolution(NULL)) return NULL;
    unsigned zoom_x = (unsigned)width * 256U / FACE_CANVAS_W;
    unsigned zoom_y = (unsigned)height * 256U / FACE_CANVAS_H;
    unsigned zoom = zoom_x < zoom_y ? zoom_x : zoom_y;
    if (!zoom || zoom > UINT16_MAX) return NULL;
    ui_expression_destroy();
    if (!xt_render_bind()) return NULL;
    s_owner_valid = true;
    memset(&s3_face, 0, sizeof(s3_face));
    memset(s_face_canvas_buffer, 0, sizeof(s_face_canvas_buffer));
    s_view = lv_obj_create(parent);
    if (!s_view) { s_owner_valid = false; return NULL; }
    lv_obj_remove_style_all(s_view);
    lv_obj_set_pos(s_view, (lv_coord_t)x, (lv_coord_t)y);
    lv_obj_set_size(s_view, (lv_coord_t)width, (lv_coord_t)height);
    lv_obj_clear_flag(s_view, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_view, expression_deleted, LV_EVENT_DELETE, NULL);
    s_face = lv_canvas_create(s_view);
    if (!s_face) { ui_expression_destroy(); return NULL; }
    lv_obj_remove_style_all(s_face);
    lv_canvas_set_buffer(s_face, s_face_canvas_buffer, FACE_CANVAS_W, FACE_CANVAS_H,
                         LV_COLOR_FORMAT_ARGB8888);
    lv_image_set_pivot(s_face, 0, 0);
    lv_image_set_scale(s_face, (uint16_t)zoom);
    lv_image_set_antialias(s_face, true);
    int scaled_w = (int)((FACE_CANVAS_W * zoom + 255U) / 256U);
    int scaled_h = (int)((FACE_CANVAS_H * zoom + 255U) / 256U);
    lv_obj_set_pos(s_face, (lv_coord_t)((width-scaled_w)/2),
                          (lv_coord_t)((height-scaled_h)/2));
    lv_obj_clear_flag(s_face, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_face, expression_deleted, LV_EVENT_DELETE, NULL);
    s3_face.timer = lv_timer_create(s3_face_frame, S3_FACE_PERIOD_MS, NULL);
    if (!s3_face.timer) { ui_expression_destroy(); return NULL; }
    lv_timer_pause(s3_face.timer);
    int64_t now = monotonic_ms();
    s3_face.attached = true; s3_face.clear_all = true;
    s3_face.random = (uint32_t)now | 1U;
    s3_face.gaze_at = now; s3_face.gaze_next = now + 6000;
    s3_face.blink_at = now + 2600;
    s3_face_set_target("neutral", UI_EXPRESSION_IDLE, 0, 0);
    s3_face_frame(NULL);
    lv_timer_resume(s3_face.timer); lv_timer_ready(s3_face.timer);
    return s_view;
}
void ui_expression_set(const char *key, UiExpressionPhase phase,
                       uint8_t audio_level, uint8_t variant)
{
    if (!expression_owned() || !s_face || !s3_face.attached) return;
    if ((unsigned)phase > UI_EXPRESSION_ERROR) phase = UI_EXPRESSION_IDLE;
    s3_face_set_target(key, phase, audio_level, variant);
}
void ui_expression_pause(bool paused)
{
    if (!expression_owned()) return;
    s_face_paused = paused;
    if (!s3_face.timer) return;
    if (paused) lv_timer_pause(s3_face.timer);
    else {
        s3_face.last_frame_at = 0;
        lv_timer_resume(s3_face.timer); lv_timer_ready(s3_face.timer);
    }
}
unsigned ui_expression_count(void)
{ return (unsigned)(sizeof(s3_face_poses) / sizeof(s3_face_poses[0])); }
const char *ui_expression_key_at(unsigned index)
{ return index < ui_expression_count() ? s3_face_poses[index].key : NULL; }
const char *ui_expression_name_at(unsigned index)
{ return index < ui_expression_count() ? expression_names[index] : NULL; }
unsigned ui_expression_variant_count(const char *key)
{ return s3_face_variant_count(s3_face_pose_index(key ? key : "neutral")); }
