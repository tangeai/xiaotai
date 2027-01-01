// SPDX-License-Identifier: MIT
/* Property validation, style conversion, transforms and node content. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "node_internal.h"
#include "cjk_wrap.h"
#include "src/misc/lv_area_private.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/draw/lv_draw_image_private.h"
#include "src/draw/lv_draw_private.h"
#include "src/draw/lv_image_decoder_private.h"
#if !LV_USE_FLOAT
#error "ui.arc and ui.line need LV_USE_FLOAT 1"
#endif
#if LV_GRADIENT_MAX_STOPS < 4
#error "bg gradients take up to 4 colours: LV_GRADIENT_MAX_STOPS 4 or more"
#endif

const char *const lu_node_prop_names[P_N] = {"align", "anim", "bg", "bg_opa", "border", "clip", "color", "d", "dash", "dx", "dy", "fill", "flex",
    "float", "font", "fps", "frame", "frames", "from", "gap", "grow", "h", "hidden", "items", "justify", "letter_gap", "line_gap", "lines", "loop", "margin",
    "max_h", "max_w", "min_h", "min_w", "on_long", "on_press", "on_release", "on_tap", "opa", "overflow", "pad", "page_ms", "pal", "pivot", "play", "points",
    "pressed", "px", "radius", "rotate", "round", "scale", "scale_x", "scale_y", "scroll", "shadow", "size", "start", "stroke", "text",
    "text_align", "thick", "tint", "tint_opa", "to", "track", "value", "view", "w", "x", "y"};
const char *const lu_node_anim_names[AP_N] = {"x", "y", "w", "h", "dx", "dy", "opa", "bg_opa", "rotate", "scale", "scale_x", "scale_y", "radius",
    "border_width", "value", "arc_from", "arc_to", "letter_gap", "frame", "color", "bg"};
static int find_prop(const char *key)
{
    int lo = 0, hi = P_N - 1;
    while (lo <= hi) { const int mid = (lo + hi) / 2, c = strcmp(key, lu_node_prop_names[mid]); if (!c) return mid; if (c < 0) hi = mid - 1; else lo = mid + 1; }
    return -1;
}
bool lu_node_is_image(const lu_node_t *n) { return n->kind >= LU_KIND_ICON && n->kind <= LU_KIND_CLIP; }
/* ---- style helpers. Equal values are skipped so nothing is redrawn. ---- */
void lu_node_put_style(lu_node_t *n, lv_style_prop_t p, lv_style_value_t v, lv_style_selector_t s, bool color)
{
    lv_style_value_t c;
    if (lv_obj_get_local_style_prop(n->obj, p, &c, s) == LV_STYLE_RES_FOUND && (color ? lv_color_eq(c.color, v.color) : c.num == v.num)) return;
    lv_obj_set_local_style_prop(n->obj, p, v, s);
}
void lu_node_set_style(lu_node_t *n, lv_style_prop_t p, int32_t v, lv_style_selector_t s)
{
    if (!n->guarded && (p == LV_STYLE_TRANSFORM_ROTATION || p == LV_STYLE_TRANSFORM_SCALE_X || p == LV_STYLE_TRANSFORM_SCALE_Y || p == LV_STYLE_CLIP_CORNER)) { n->guarded = true; lv_obj_add_event_cb(n->obj, lu_node_on_main, LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS, n); }
    lu_node_put_style(n, p, (lv_style_value_t){.num = v}, s, false);
}
static void stc(lu_node_t *n, lv_style_prop_t p, uint32_t rgb, lv_style_selector_t s) { lu_node_put_style(n, p, (lv_style_value_t){.color = lv_color_hex(rgb)}, s, true); }
static bool has(lu_node_t *n, lv_style_prop_t p, lv_style_selector_t s) { lv_style_value_t c; return lv_obj_get_local_style_prop(n->obj, p, &c, s) == LV_STYLE_RES_FOUND; }

double lu_node_num(lua_State *L, int i, const char *key)
{
    int ok; const lua_Number v = lua_tonumberx(L, i, &ok);
    if (!ok) luaL_error(L, "%s 要给数字，收到 %s", key, luaL_typename(L, i));
    if (!(v >= -1000000 && v <= 1000000)) luaL_error(L, "%s 的数太大，或者不是一个数", key); /* also inf and nan */
    return v;
}
/* Every number that reaches LVGL has a range. LVGL checks none: it wraps, loops
 * for ages, or asserts, and its assert is an endless loop. */
double lu_node_within(lua_State *L, int i, const char *key, int lo, int hi)
{
    const double v = lu_node_num(L, i, key); if (v < lo || v > hi) luaL_error(L, "%s 要在 %d 到 %d 之间", key, lo, hi);
    return v;
}
static int32_t px(lua_State *L, int i, const char *key, int lo, int hi) { return (int32_t)lround(lu_node_within(L, i, key, lo, hi)); }
/* LVGL 9.5 reads past its circle table for some radii from 922 up (circ_calc_aa4).
 * The radius in use never exceeds the style value, so this cap covers fills,
 * borders, shadows and clipping whatever the size becomes. */
static int32_t radius(int32_t v) { return v < 0 ? 0 : v > ROUND ? ROUND : v; }
static int32_t unit(lua_State *L, int i, const char *key, double scale)
{
    const double v = lu_node_num(L, i, key);
    if (v < 0 || v > 1) luaL_error(L, "%s 要在 0 到 1 之间", key);
    return (int32_t)lround(v * scale);
}
static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static uint32_t color(lua_State *L, int i, const char *key)
{
    if (lua_type(L, i) == LUA_TNUMBER) { const lua_Integer v = luaL_checkinteger(L, i); if (v >= 0 && v <= 0xffffff) return (uint32_t)v; }
    else if (lua_type(L, i) == LUA_TSTRING) {
        size_t n; const char *s = lua_tolstring(L, i, &n); uint32_t v = 0; bool ok = s[0] == '#' && (n == 4 || n == 7);
        for (size_t k = 1; ok && k < n; ++k) { const int h = hex(s[k]); if (h < 0) ok = false; else v = n == 4 ? v << 8 | (uint32_t)(h * 17) : v << 4 | (uint32_t)h; }
        if (ok) return v;
    }
    return (uint32_t)luaL_error(L, "%s 不是颜色，写成 \"#rrggbb\"", key);
}
int lu_mix(lua_State *L)
{
    const uint32_t a = color(L, 1, "mix"), b = color(L, 2, "mix"); const double t = lu_node_num(L, 3, "mix"), k = t < 0 ? 0 : t > 1 ? 1 : t; uint32_t v = 0;
    for (int s = 16; s >= 0; s -= 8) { const double x = a >> s & 255, y = b >> s & 255; v = v << 8 | (uint32_t)lround(x + (y - x) * k); }
    lua_pushinteger(L, v); return 1;
}
static int32_t length(lua_State *L, int i, const char *key, bool place, bool fit)
{
    if (lua_type(L, i) == LUA_TNUMBER) return px(L, i, key, place ? -FAR : 0, place ? FAR : WIDE);
    const char *s = lua_tostring(L, i);
    if (s && fit && !strcmp(s, "fit")) return LV_SIZE_CONTENT;
    if (s && !place && !strcmp(s, "fill")) return LV_PCT(100);
    char *end; const long v = s ? strtol(s, &end, 10) : 0;
    if (s && end != s && !strcmp(end, "%")) { if (v < (place ? -200 : 0) || v > 200) luaL_error(L, "%s 的百分比要在 %d 到 200 之间", key, place ? -200 : 0); return LV_PCT(v); }
    return luaL_error(L, place ? "%s 要给数字或 \"50%%\"" : fit ? "%s 要给数字、\"50%%\"、\"fit\" 或 \"fill\"" : "%s 要给数字、\"50%%\" 或 \"fill\"", key);
}
static void resize(lu_node_t *n, lv_style_prop_t p, int32_t v, lv_style_selector_t s);
/* Shares over 100% multiply when nested; keep the result an ordinary size. */
static void size_of(lua_State *L, lu_node_t *n, int i, const char *key, lv_style_prop_t p, lv_style_prop_t max, lv_style_selector_t s)
{
    const int32_t v = length(L, i, key, false, true); resize(n, p, v, s);
    if (LV_COORD_IS_PCT(v) && LV_COORD_GET_PCT(v) > 100 && !has(n, max, 0)) lu_node_set_style(n, max, WIDE, 0);
}
static void limit(lua_State *L, lu_node_t *n, int i, const char *key, lv_style_prop_t p, lv_style_selector_t s)
{
    if (n->kind == LU_KIND_ARC) luaL_error(L, "ui.arc 不能用 %s，直接写 w 和 h", key); /* its size is capped with these, see build() */
    resize(n, p, length(L, i, key, false, false), s);
}
int lu_node_word(lua_State *L, int i, const char *key, const word_t *w)
{
    const char *s = lua_type(L, i) == LUA_TSTRING ? lua_tostring(L, i) : NULL;
    for (const word_t *k = w; s && k->name; ++k) if (!strcmp(k->name, s)) return k->value;
    luaL_Buffer b; luaL_buffinit(L, &b);
    for (const word_t *k = w; k->name; ++k) { luaL_addstring(&b, " "); luaL_addstring(&b, k->name); }
    luaL_pushresult(&b);
    return luaL_error(L, "%s 只能是%s", key, lua_tostring(L, -1));
}
static void four(lua_State *L, int i, const char *key, int32_t v[4], int lo)
{
    if (lua_type(L, i) == LUA_TTABLE) for (int k = 0; k < 4; ++k) { lua_rawgeti(L, i, k + 1); v[k] = px(L, -1, key, lo, 1000); lua_pop(L, 1); }
    else v[0] = v[1] = v[2] = v[3] = px(L, i, key, lo, 1000);
}
bool lu_node_field(lua_State *L, int t, const char *key) { if (lua_getfield(L, t, key) != LUA_TNIL) return true; lua_pop(L, 1); return false; }

/* ---- arc, frame and transforms ---- */
void lu_node_arc_refresh(lu_node_t *n)
{
    const float a = (float)n->arc_from / 10, b = (float)n->arc_to / 10, v = n->has_value ? (float)n->value / 1000 : 1;
    lv_arc_set_bg_angles(n->obj, (lv_value_precise_t)a, (lv_value_precise_t)b);
    lv_arc_set_angles(n->obj, (lv_value_precise_t)a, (lv_value_precise_t)(a + (b - a) * v));
}
static void show_frame(lu_node_t *n, int32_t f)
{
    if (!n->image_count || !n->images) return;
    n->frame = f; f %= n->image_count; if (f < 0) f += n->image_count;
    if (lv_image_get_src(n->obj) != &n->images[f]) lv_image_set_src(n->obj, &n->images[f]);
}
void lu_node_move_rig(lu_node_t *n) { if (n->ui->poser) lv_timer_resume(n->ui->poser); }
/* A turned sprite is drawn to the pixel, LVGL marks its area as dirty rounded
 * to somewhere inside: one more pixel around it, before and after. */
static void mark(lu_node_t *n)
{
    if (n->kind != LU_KIND_SPRITE) return;
    lv_area_t a; lv_point_t p; lv_image_get_pivot(n->obj, &p); lv_image_buf_get_transformed_area(&a, lv_image_get_src_width(n->obj), lv_image_get_src_height(n->obj), lv_image_get_rotation(n->obj), (uint16_t)lv_image_get_scale_x(n->obj), (uint16_t)lv_image_get_scale_y(n->obj), &p);
    lv_area_t o; lv_obj_get_coords(n->obj, &o); lv_area_increase(&a, 1, 1); lv_area_move(&a, o.x1, o.y1); lv_obj_invalidate_area(n->obj, &a);
}
static void rotate(lu_node_t *n, int32_t v) { mark(n); lv_image_set_rotation(n->obj, v); mark(n); }
/* LVGL turns the corners of an image object as (x * scale) * 1024 in 32 bits,
 * from the pivot, and keeps the scale in 16. What does not fit is thousands of
 * pixels wide: the scale stops there. */
static int32_t most(const lu_node_t *n, int32_t x, int32_t y)
{
    lv_obj_t *o = n->obj; lv_obj_update_layout(o); const int32_t w = LV_MAX(lv_image_get_src_width(o), lv_obj_get_width(o)), h = LV_MAX(lv_image_get_src_height(o), lv_obj_get_height(o));
    return LV_CLAMP(1, (1 << 21) / (LV_MAX(LV_ABS(x), LV_ABS(w - x)) + LV_MAX(LV_ABS(y), LV_ABS(h - y)) + 2), UINT16_MAX);
}
static void set_scale(lu_node_t *n, int32_t sx, int32_t sy)
{
    if (lv_image_get_scale_x(n->obj) != sx) lv_image_set_scale_x(n->obj, (uint32_t)sx);
    if (lv_image_get_scale_y(n->obj) != sy) lv_image_set_scale_y(n->obj, (uint32_t)sy);
}
/* Its size is about to change: small first, LVGL multiplies the new size with the old scale. */
static bool shrink(lu_node_t *n)
{
    if (!lu_node_is_image(n) || (lv_image_get_scale_x(n->obj) <= 256 && lv_image_get_scale_y(n->obj) <= 256)) return false;
    set_scale(n, 1, 1); return true;
}
static void fit_scale(lu_node_t *n, int32_t sx, int32_t sy)
{
    if (sx == lv_image_get_scale_x(n->obj) && sy == lv_image_get_scale_y(n->obj) && sx <= 256 && sy <= 256) return;
    lv_point_t p; lv_image_get_pivot(n->obj, &p); const int32_t top = sx == 256 && sy == 256 ? 256 : most(n, p.x, p.y); set_scale(n, LV_MIN(sx, top), LV_MIN(sy, top)); /* the original size is not multiplied */
}
/* Before the pivot moves: the scale in use may be too much for the new one. */
static void set_pivot(lu_node_t *n, int32_t x, int32_t y)
{
    lv_point_t old; lv_image_get_pivot(n->obj, &old); if (old.x == x && old.y == y) return;
    if (LV_MAX(lv_image_get_scale_x(n->obj), lv_image_get_scale_y(n->obj)) > 256 && LV_MAX(lv_image_get_scale_x(n->obj), lv_image_get_scale_y(n->obj)) > most(n, x, y)) set_scale(n, 1, 1);
    lv_image_set_pivot(n->obj, x, y);
}
static void rescale(lu_node_t *n)
{
    if (n->rig) { lu_node_move_rig(n); return; } /* the rig places it */
    if (lu_node_is_image(n)) fit_scale(n, n->scale_x, n->scale_y);
    else { lu_node_set_style(n, LV_STYLE_TRANSFORM_SCALE_X, n->scale_x, 0); lu_node_set_style(n, LV_STYLE_TRANSFORM_SCALE_Y, n->scale_y, 0); }
}
static void show_picture(lu_node_t *n, const void *src) /* of another size maybe */
{
    shrink(n); lv_image_set_src(n->obj, src); rescale(n);
}
static void resize(lu_node_t *n, lv_style_prop_t p, int32_t v, lv_style_selector_t s) { const bool small = shrink(n); lu_node_set_style(n, p, v, s); if (small) rescale(n); }
static lv_style_prop_t color_prop(const lu_node_t *n) { return lu_node_is_image(n) ? LV_STYLE_IMAGE_RECOLOR : n->kind == LU_KIND_LINE ? LV_STYLE_LINE_COLOR : n->kind == LU_KIND_ARC ? LV_STYLE_ARC_COLOR : LV_STYLE_TEXT_COLOR; }
static lv_style_selector_t color_part(const lu_node_t *n) { return n->kind == LU_KIND_ARC ? LV_PART_INDICATOR : 0; }

/* ---- rig: a bone. Children are images or bones. No layer is drawn: every
 * image gets one composed rotation, scale and position per frame. ---- */
typedef struct { float a, b, c, d, x, y, rot, scale; } pose_t; /* point -> (a*u + b*v + x, c*u + d*v + y) */
static bool posed(const lu_node_t *n) { return n->rig || n->kind == LU_KIND_RIG; }
static pose_t compose(const pose_t *m, float x, float y, float px_, float py_, float rot, float sx, float sy)
{
    /* parent * move(x, y) * move(pivot) * rotate * scale * move(-pivot) */
    const float t = rot * 0.017453293f, c = cosf(t), s = sinf(t), a = c * sx, b = -s * sy, e = s * sx, d = c * sy;
    const float ox = x + px_ - (a * px_ + b * py_), oy = y + py_ - (e * px_ + d * py_);
    return (pose_t){m->a * a + m->b * e, m->a * b + m->b * d, m->c * a + m->d * e, m->c * b + m->d * d, m->a * ox + m->b * oy + m->x, m->c * ox + m->d * oy + m->y, m->rot + rot, m->scale * sx};
}
static int32_t whole(float v, int32_t far) { return !(v > (float)-far) ? -far : v < (float)far ? (int32_t)lroundf(v) : far; } /* bones inside bones multiply: 16 to the power of 18 */
/* LVGL draws image point q at M(q - p) + p + o with whole-pixel p and o.
 * Solve p so that the rounded o loses almost nothing: slow turns stay smooth. */
static void place(lu_node_t *n, const pose_t *m)
{
    const int32_t iw = lv_image_get_src_width(n->obj), ih = lv_image_get_src_height(n->obj);
    float p0 = roundf((float)iw * (float)n->pivot_x / 100), p1 = roundf((float)ih * (float)n->pivot_y / 100);
    float ox = m->x - p0 + m->a * p0 + m->b * p1, oy = m->y - p1 + m->c * p0 + m->d * p1;
    const float rx = ox - roundf(ox), ry = oy - roundf(oy), a = 1 - m->a, b = -m->b, c = -m->c, d = 1 - m->d, det = a * d - b * c;
    if (fabsf(det) > 1e-5f) {
        const float u = roundf((d * rx - b * ry) / det), v = roundf((a * ry - c * rx) / det);
        if (fabsf(u) < 400 && fabsf(v) < 400) { p0 += u; p1 += v; ox = m->x - p0 + m->a * p0 + m->b * p1; oy = m->y - p1 + m->c * p0 + m->d * p1; }
    }
    enum { SCALE = UINT16_MAX, AWAY = 1 << 24 }; const float sx = sqrtf(m->a * m->a + m->c * m->c), sy = sqrtf(m->b * m->b + m->d * m->d); lv_obj_t *o = n->obj;
    set_pivot(n, (int32_t)p0, (int32_t)p1);
    int32_t r = (int32_t)lroundf(m->rot * 10) % 3600; if (r < 0) r += 3600;
    if (lv_image_get_rotation(o) != r) rotate(n, r);
    fit_scale(n, LV_MAX(1, whole(sx * 256, SCALE)), LV_MAX(1, whole(sy * 256, SCALE)));
    lu_node_set_style(n, LV_STYLE_X, whole(ox, AWAY), 0); lu_node_set_style(n, LV_STYLE_Y, whole(oy, AWAY), 0);
}
static void pose_children(lu_node_t *rig, const pose_t *m)
{
    for (uint32_t i = 0, c = lv_obj_get_child_count(rig->obj); i < c; ++i) {
        lu_node_t *n = lv_obj_get_user_data(lv_obj_get_child(rig->obj, (int32_t)i)); if (!n || !n->obj) continue;
        const float sx = (float)n->scale_x / 256, sy = (float)n->scale_y / 256; float w, h;
        if (n->kind == LU_KIND_RIG) { w = n->view_w; h = n->view_h; }
        else { w = (float)lv_image_get_src_width(n->obj); h = (float)lv_image_get_src_height(n->obj); }
        pose_t p = compose(m, n->rx + n->rdx, n->ry + n->rdy, w * (float)n->pivot_x / 100, h * (float)n->pivot_y / 100, (float)n->rrot / 10, sx, sy);
        if (n->kind == LU_KIND_RIG) pose_children(n, &p); else place(n, &p);
    }
}
void lu_node_pose_rig(lu_node_t *n)
{
    const pose_t id = {1, 0, 0, 1, 0, 0, 0, 1}; const float s = (float)n->scale_x / 256;
    const pose_t p = compose(&id, 0, 0, (float)n->view_w * (float)n->pivot_x / 100, (float)n->view_h * (float)n->pivot_y / 100, (float)n->rrot / 10, s, s);
    pose_children(n, &p);
}
static lv_obj_tree_walk_res_t pose_walk(lv_obj_t *o, void *ctx)
{
    (void)ctx; lu_node_t *n = lv_obj_get_user_data(o); if (!n || n->kind != LU_KIND_RIG) return LV_OBJ_TREE_WALK_NEXT;
    if (n->obj == o) lu_node_pose_rig(n);
    return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
}
void lu_node_on_pose(lv_timer_t *t) { lua_ui_t *ui = lv_timer_get_user_data(t); lv_timer_pause(t); if (ui->holder) lv_obj_tree_walk(ui->holder, pose_walk, NULL); }
static bool pose_put(lu_node_t *n, int p, int32_t v)
{
    if (!posed(n)) return false;
    switch (p) {
    case AP_X: if (!n->rig) return false; n->rx = (float)v; break;
    case AP_Y: if (!n->rig) return false; n->ry = (float)v; break;
    case AP_DX: if (!n->rig) return false; n->rdx = (float)v; break;
    case AP_DY: if (!n->rig) return false; n->rdy = (float)v; break;
    case AP_ROTATE: if (n->rrot == v) return true; n->rrot = v; break;
    case AP_SCALE: v = v < 1 ? 1 : v; if (n->scale_x == v && n->scale_y == v) return true; n->scale_x = n->scale_y = v; break;
    case AP_SCALE_X: n->scale_x = v < 1 ? 1 : v; break;
    case AP_SCALE_Y: n->scale_y = v < 1 ? 1 : v; break;
    default: return false;
    }
    lu_node_move_rig(n); return true;
}
static bool pose_read(const lu_node_t *n, int p, int32_t *v)
{
    if (!posed(n)) return false;
    if (p == AP_ROTATE) { *v = n->rrot; return true; }
    if (!n->rig) return false;
    switch (p) { case AP_X: *v = (int32_t)n->rx; return true; case AP_Y: *v = (int32_t)n->ry; return true; case AP_DX: *v = (int32_t)n->rdx; return true; case AP_DY: *v = (int32_t)n->rdy; return true; default: return false; }
}

void lu_node_anim_put(lu_node_t *n, int p, int32_t v)
{
    if (pose_put(n, p, v)) return;
    static const lv_style_prop_t direct[] = {[AP_X] = LV_STYLE_X, [AP_Y] = LV_STYLE_Y, [AP_W] = LV_STYLE_WIDTH, [AP_H] = LV_STYLE_HEIGHT,
        [AP_DX] = LV_STYLE_TRANSLATE_X, [AP_DY] = LV_STYLE_TRANSLATE_Y, [AP_OPA] = LV_STYLE_OPA, [AP_BG_OPA] = LV_STYLE_BG_OPA};
    switch (p) {
    case AP_OPA: case AP_BG_OPA: v = v < 0 ? 0 : v > 255 ? 255 : v; lu_node_set_style(n, direct[p], v, 0); break;
    case AP_W: case AP_H: v = v < 0 ? 0 : v > WIDE ? WIDE : v; resize(n, direct[p], v, 0); break;
    case AP_X: case AP_Y: case AP_DX: case AP_DY: lu_node_set_style(n, direct[p], v, 0); break;
    case AP_ROTATE: /* rrot keeps the sign and full turns, LVGL folds images into 0..360 */
        if (n->rrot == v) break;
        n->rrot = v; if (lu_node_is_image(n)) rotate(n, v);
        else if (n->kind == LU_KIND_ARC) lv_arc_set_rotation(n->obj, 270 + v / 10);
        else lu_node_set_style(n, LV_STYLE_TRANSFORM_ROTATION, v, 0);
        break;
    case AP_SCALE: v = v < 1 ? 1 : v; if (n->scale_x != v || n->scale_y != v) { n->scale_x = n->scale_y = v; rescale(n); } break;
    case AP_SCALE_X: v = v < 1 ? 1 : v; if (n->scale_x != v) { n->scale_x = v; rescale(n); } break;
    case AP_SCALE_Y: v = v < 1 ? 1 : v; if (n->scale_y != v) { n->scale_y = v; rescale(n); } break;
    case AP_RADIUS: lu_node_set_style(n, LV_STYLE_RADIUS, radius(v), 0); break; /* the easing may overshoot */
    case AP_BORDER: lu_node_set_style(n, LV_STYLE_BORDER_WIDTH, v < 0 ? 0 : v, 0); break;
    case AP_VALUE: v = v < 0 ? 0 : v > 1000 ? 1000 : v; if (!n->has_value || n->value != v) { n->has_value = true; n->value = v; lu_node_arc_refresh(n); } break;
    case AP_ARC_FROM: if (n->arc_from != v) { n->arc_from = v; lu_node_arc_refresh(n); } break;
    case AP_ARC_TO: if (n->arc_to != v) { n->arc_to = v; lu_node_arc_refresh(n); } break;
    case AP_LETTER: lu_node_set_style(n, LV_STYLE_TEXT_LETTER_SPACE, v, 0); break;
    case AP_FRAME: show_frame(n, v); break;
    case AP_COLOR: stc(n, color_prop(n), (uint32_t)v, color_part(n)); break;
    case AP_BG: stc(n, LV_STYLE_BG_COLOR, (uint32_t)v, 0); if (!has(n, LV_STYLE_BG_OPA, 0)) lu_node_set_style(n, LV_STYLE_BG_OPA, 255, 0); break;
    default: break;
    }
}
static int32_t rgb(lv_color_t c) { return (int32_t)((uint32_t)c.red << 16 | (uint32_t)c.green << 8 | c.blue); }
/* A share of the parent has to become pixels before it can be interpolated or handed to the script. */
static int32_t offset(lv_obj_t *o, int32_t v, bool down)
{
    if (!LV_COORD_IS_PCT(v)) return v;
    lv_obj_update_layout(o); lv_obj_t *up = lv_obj_get_parent(o);
    return (down ? lv_obj_get_content_height(up) : lv_obj_get_content_width(up)) * LV_COORD_GET_PCT(v) / 100;
}
int32_t lu_node_anim_read(lu_node_t *n, int p)
{
    lv_obj_t *o = n->obj; int32_t pose; if (pose_read(n, p, &pose)) return pose;
    switch (p) {
    case AP_X: return offset(o, lv_obj_get_style_x(o, 0), false);
    case AP_Y: return offset(o, lv_obj_get_style_y(o, 0), true);
    case AP_W: lv_obj_update_layout(o); return lv_obj_get_width(o);
    case AP_H: lv_obj_update_layout(o); return lv_obj_get_height(o);
    case AP_DX: return lv_obj_get_style_translate_x(o, 0);
    case AP_DY: return lv_obj_get_style_translate_y(o, 0);
    case AP_OPA: return lv_obj_get_style_opa(o, 0);
    case AP_BG_OPA: return lv_obj_get_style_bg_opa(o, 0);
    case AP_ROTATE: return n->rrot;
    case AP_SCALE: case AP_SCALE_X: return n->scale_x;
    case AP_SCALE_Y: return n->scale_y;
    case AP_RADIUS: return lv_obj_get_style_radius(o, 0);
    case AP_BORDER: return lv_obj_get_style_border_width(o, 0);
    case AP_VALUE: return n->has_value ? n->value : 1000;
    case AP_ARC_FROM: return n->arc_from;
    case AP_ARC_TO: return n->arc_to;
    case AP_LETTER: return lv_obj_get_style_text_letter_space(o, 0);
    case AP_FRAME: return n->frame;
    case AP_COLOR: return rgb(lu_node_is_image(n) ? lv_obj_get_style_image_recolor(o, 0) : n->kind == LU_KIND_LINE ? lv_obj_get_style_line_color(o, 0) : n->kind == LU_KIND_ARC ? lv_obj_get_style_arc_color(o, LV_PART_INDICATOR) : lv_obj_get_style_text_color(o, 0));
    default: return rgb(lv_obj_get_style_bg_color(o, 0));
    }
}
int32_t lu_node_anim_value(lua_State *L, int i, int p)
{
    const char *key = lu_node_anim_names[p];
    switch (p) {
    case AP_OPA: case AP_BG_OPA: return unit(L, i, key, 255);
    case AP_VALUE: return unit(L, i, key, 1000);
    case AP_ROTATE: return (int32_t)lround(lu_node_within(L, i, key, -TURN, TURN) * 10);
    case AP_ARC_FROM: case AP_ARC_TO: return (int32_t)lround(lu_node_within(L, i, key, -720, 720) * 10);
    case AP_SCALE: case AP_SCALE_X: case AP_SCALE_Y: return (int32_t)lround(lu_node_within(L, i, key, 0, 16) * 256);
    case AP_COLOR: case AP_BG: return (int32_t)color(L, i, key);
    case AP_W: case AP_H: return px(L, i, key, 0, WIDE);
    case AP_RADIUS: return radius(px(L, i, key, 0, FAR));
    case AP_BORDER: return px(L, i, key, 0, 200);
    case AP_LETTER: return px(L, i, key, -50, 200);
    case AP_FRAME: return px(L, i, key, -10000, 10000);
    default: return px(L, i, key, -FAR, FAR);
    }
}
/* ---- text ---- */
static bool digits_only(const char *s) { return s[strspn(s, "0123456789:.,/%+- ")] == 0; }
static void page_show(lu_node_t *n, int page, int32_t h) { n->page_at = (int16_t)page; lv_obj_set_y(n->label, -page * h); }
static void on_page(lv_timer_t *t)
{
    lu_node_t *n = lv_timer_get_user_data(t); ++n->page_at; lu_node_page_fit(n);
}
void lu_node_page_fit(lu_node_t *n)
{
    const int32_t w = lv_obj_get_content_width(n->obj); if (w <= 0) return;
    const lv_font_t *f = lv_obj_get_style_text_font(n->obj, 0);
    const int32_t fh = lv_font_get_line_height(f), gap = lv_obj_get_style_text_line_space(n->obj, 0), lh = fh + gap;
    if (lh <= 0) {
        lu_node_set_style(n, LV_STYLE_HEIGHT, fh > 0 ? fh : 0, 0);
        page_show(n, 0, 0);
        if (n->pager) { lv_timer_delete(n->pager); n->pager = NULL; }
        return;
    }
    lv_point_t size; lv_text_get_size(&size, lv_label_get_text(n->label), f, lv_obj_get_style_text_letter_space(n->obj, 0), gap, w, LV_TEXT_FLAG_NONE);
    const int32_t span = size.y + gap;
    const int total = span > 0 ? (int)(span / lh) : 1;
    const int lines = n->lines > 0 ? n->lines : 1;
    const int pages = total < 1 ? 1 : (total + lines - 1) / lines;
    const int rows = total < 1 ? 1 : total < lines ? total : lines;
    const int32_t h = rows * lh - gap;
    lu_node_set_style(n, LV_STYLE_HEIGHT, h > 0 ? h : (fh > 0 ? fh : 0), 0);
    if (n->page_at < 0) n->page_at = 0;
    if (n->page_at >= pages) n->page_at = (int16_t)(pages - 1);
    page_show(n, n->page_at, lines * lh);
    if (n->page_at < pages - 1) { if (!n->pager) n->pager = lv_timer_create(on_page, (uint32_t)n->page_ms, n); }
    else if (n->pager) { lv_timer_delete(n->pager); n->pager = NULL; }
}
/* Room for one line of this text once the page is laid out. 0 = unlimited. */
static int32_t line_room(const lu_node_t *n)
{
    if (n->label != n->obj) return lv_obj_get_content_width(n->obj);
    const int32_t inner = lv_obj_get_content_width(lv_obj_get_parent(n->obj)); int32_t w = lv_obj_get_style_width(n->obj, 0);
    if (w != LV_SIZE_CONTENT) return lv_obj_get_content_width(n->obj);
    w = lv_obj_get_style_max_width(n->obj, 0); return LV_COORD_IS_PCT(w) ? inner * LV_COORD_GET_PCT(w) / 100 : w >= LV_COORD_MAX ? 0 : w;
}
void lu_node_wrap_later(lu_node_t *n) { if (!n->unwrapped) { n->unwrapped = true; ++n->ui->unwrapped; } }
static void wrap_text(lu_node_t *n)
{
    n->unwrapped = false; if (!n->raw) return;
    const lv_font_t *f = lv_obj_get_style_text_font(n->obj, 0); const int32_t gap = lv_obj_get_style_text_letter_space(n->obj, 0), room = line_room(n); const size_t len = strlen(n->raw), size = len * 2 + 8;
    char *out = room > 0 && len > 3 && !n->one_line && n->font < LUA_UI_FONT_NUM ? lu_try_alloc(n->ui, size) : NULL; const char *s = n->raw;
    if (out) { const int c = cjk_fill(out, size, n->raw, f, room, gap); if (c > 1 && !(n->lines && !n->page_ms && c > n->lines)) cjk_wrap(out, size, n->raw, f, room, gap); s = out; }
    if (strcmp(lv_label_get_text(n->label), s)) lv_label_set_text(n->label, s);
    lu_free(n->ui, out); if (n->label != n->obj) lu_node_page_fit(n);
}
typedef struct { bool whole, any, more; } wrap_t;
static lv_obj_tree_walk_res_t wrap_walk(lv_obj_t *o, void *ctx)
{
    wrap_t *c = ctx; lu_node_t *n = lv_obj_get_user_data(o); if (!n || n->obj != o || !n->unwrapped) return LV_OBJ_TREE_WALK_NEXT;
    if (!c->whole && c->any && lu_turn_over(n->ui)) { c->more = true; return LV_OBJ_TREE_WALK_END; }
    c->any = true; ++n->ui->turn_nodes; wrap_text(n); return LV_OBJ_TREE_WALK_NEXT;
}
bool lu_settle(lua_ui_t *ui, bool whole)
{
    if (!ui->holder) { ui->unwrapped = 0; ui->laid = false; return true; }
    if (!ui->laid) { ui->unwrapped = 0; ui->laid = true; lv_obj_update_layout(ui->holder); if (!whole && lu_turn_over(ui)) return false; } /* once: every line breaks by the same layout, in one turn or in ten */
    wrap_t c = {.whole = whole}; lv_obj_tree_walk(ui->holder, wrap_walk, &c); if (!c.more) ui->laid = false;
    return !c.more;
}
static void set_text(lua_State *L, lu_node_t *n, int v)
{
    size_t all; const char *s = luaL_tolstring(L, v, &all), *old = n->raw ? n->raw : ""; if (all > 4096) luaL_error(L, "一段文字最多 4096 字节，收到 %d", (int)all);
    if (n->font >= LUA_UI_FONT_NUM && !digits_only(s)) luaL_error(L, "数字字体只能写 0-9 : . , / %% + - 和空格，收到 \"%s\"", s);
    if (strcmp(old, s)) {
        lu_charge(L, (uint32_t)(20 + strlen(s) / 4));
        const bool more = n->lines && n->page_ms && *old && !strncmp(s, old, strlen(old)); const size_t len = strlen(s) + 1; char *raw = lu_alloc(L, len);
        memcpy(raw, s, len); lu_free(n->ui, n->raw); n->raw = raw; lv_label_set_text(n->label, s); lu_node_wrap_later(n);
        if (n->page_ms && n->lines && !more) { n->page_at = 0; if (n->pager) { lv_timer_delete(n->pager); n->pager = NULL; } }
    }
    lua_pop(L, 1);
}
static void set_font(lua_State *L, lu_node_t *n, int v, lv_style_selector_t s)
{
    lua_ui_t *ui = n->ui; int size = ui->px; lua_ui_font_t kind = LUA_UI_FONT_BODY;
    if (lua_type(L, v) == LUA_TTABLE) {
        if (!lu_node_field(L, v, "num")) luaL_error(L, "font 写成 \"body\"、\"bold\" 或 { num=像素 }");
        size = px(L, -1, "font.num", 12, 200); lua_pop(L, 1);
        lua_getfield(L, v, "bold"); kind = lua_toboolean(L, -1) ? LUA_UI_FONT_NUM_BOLD : LUA_UI_FONT_NUM; lua_pop(L, 1);
    } else { static const word_t w[] = {{"body", LUA_UI_FONT_BODY}, {"bold", LUA_UI_FONT_BOLD}, {NULL, 0}}; kind = (lua_ui_font_t)lu_node_word(L, v, "font", w); }
    n->font = (uint8_t)kind; const lv_font_t *f = ui->host.font(ui->host.ctx, kind, size); if (!f) luaL_error(L, "这块固件没有 %d 像素的数字字体", size);
    if (n->label && kind >= LUA_UI_FONT_NUM && n->raw && !digits_only(n->raw)) luaL_error(L, "数字字体只能写数字");
    lu_node_put_style(n, LV_STYLE_TEXT_FONT, (lv_style_value_t){.ptr = f}, s, false); if (n->raw) lu_node_wrap_later(n);
}

/* ---- bitmaps ---- */
/* LVGL forgets the pictures before their memory goes. */
void lu_drop_picture(lu_node_t *n)
{
    if (n->images) lv_image_set_src(n->obj, NULL);
    for (int i = 0; i < n->image_count; ++i) lv_image_cache_drop(&n->images[i]);
    n->images = NULL; n->image_count = 0; lu_free(n->ui, n->data); n->data = NULL;
}
static void set_shape(lua_State *L, lu_node_t *n, const char *d, bool fill, float thick, int w, int h, float vw, float vh)
{
    lu_shape(L, n, d, fill, thick, w, h, vw, vh); show_picture(n, n->images); lv_obj_invalidate(n->obj);
}
/* Pixel art. LVGL scales an image with samples half a source pixel off and a
 * shorter last one: the outer cells come out half as wide as the others. So a
 * sprite is an image of its final size that LVGL need not scale or turn. Its
 * decoder makes it row by row while it is drawn, from the cells: no bitmap of
 * that size, and every screen pixel shows the cell its middle lies in. */
typedef struct { uint16_t w, h, px; bool turned; float ox, oy, ax, ay, bx, by; } cells_t; /* turned: pixel (x, y) of the drawn area lies in cell (ox + ax*x + bx*y, oy + ay*x + by*y) */
static const char cells_tag; static lv_image_decoder_t *cells_decoder; static uint32_t cells_users;
static lv_result_t cells_info(lv_image_decoder_t *d, lv_image_decoder_dsc_t *dsc, lv_image_header_t *out)
{
    (void)d; const lv_image_dsc_t *im = dsc->src; if (dsc->src_type != LV_IMAGE_SRC_VARIABLE || im->reserved_2 != &cells_tag) return LV_RESULT_INVALID;
    *out = im->header; return LV_RESULT_OK;
}
static lv_result_t cells_open(lv_image_decoder_t *d, lv_image_decoder_dsc_t *dsc) { (void)d; (void)dsc; return LV_RESULT_OK; } /* nothing decoded yet: LVGL asks for areas */
static void cells_close(lv_image_decoder_t *d, lv_image_decoder_dsc_t *dsc) { (void)d; if (dsc->user_data) lv_draw_buf_destroy(dsc->user_data); }
static lv_result_t cells_row(lv_image_decoder_t *d, lv_image_decoder_dsc_t *dsc, const lv_area_t *all, lv_area_t *part)
{
    (void)d; const lv_image_dsc_t *im = dsc->src; const cells_t *c = im->reserved; lv_draw_buf_t *row = dsc->user_data; const int32_t w = lv_area_get_width(all), last = part->y1;
    if (last == LV_COORD_MIN) { row = lv_draw_buf_create((uint32_t)w, 1, LV_COLOR_FORMAT_RGB565A8, LV_STRIDE_AUTO); if (!row) return LV_RESULT_INVALID; dsc->user_data = row; *part = *all; } else ++part->y1;
    part->y2 = part->y1; if (part->y1 > all->y2) return LV_RESULT_INVALID;
    const uint16_t *from = (const uint16_t *)im->data; const uint8_t *solid = im->data + c->w * c->h * 2; uint16_t *to = (uint16_t *)row->data; uint8_t *alpha = row->data + row->header.stride; dsc->decoded = row;
    if (!c->turned) {
        const int32_t y = part->y1 / c->px; if (last != LV_COORD_MIN && last / c->px == y) return LV_RESULT_OK; /* the same cells as the row before */
        int32_t x = all->x1 / c->px, left = c->px - all->x1 % c->px;
        for (int32_t i = 0; i < w; ++i) { to[i] = from[y * c->w + x]; alpha[i] = solid[y * c->w + x]; if (!--left) { left = c->px; ++x; } }
        return LV_RESULT_OK;
    }
    const float fx = (float)all->x1 + 0.5f, fy = (float)part->y1 + 0.5f; const float one = 4294967296.0f; enum { EDGE = 1 << 20 }; /* 1/4096 of a cell: a middle right on the line between two belongs to the later one, however the compiler rounds */
    int64_t u = llroundf((c->ox + c->ax * fx + c->bx * fy) * one) + EDGE, v = llroundf((c->oy + c->ay * fx + c->by * fy) * one) + EDGE; const int64_t du = llroundf(c->ax * one), dv = llroundf(c->ay * one);
    for (int32_t i = 0; i < w; ++i, u += du, v += dv) {
        const int64_t x = u >> 32, y = v >> 32; if (x < 0 || y < 0 || x >= c->w || y >= c->h) { alpha[i] = 0; continue; }
        to[i] = from[y * c->w + x]; alpha[i] = solid[y * c->w + x];
    }
    return LV_RESULT_OK;
}
/* A turned or scaled sprite: LVGL gets a plain picture of the area it covers,
 * the rows do the turning. */
void lu_node_cells_turn(lu_node_t *n, lv_draw_task_t *t)
{
    cells_t *to = n->data, now = *to, *c = &now; lv_draw_image_dsc_t *d = lv_draw_task_get_draw_dsc(t); c->turned = d->rotation || d->scale_x != LV_SCALE_NONE || d->scale_y != LV_SCALE_NONE; if (!c->turned) { if (to->turned) to->turned = false; return; }
    const float r = (float)d->rotation * 0.0017453293f, cs = cosf(r), sn = sinf(r), sx = (float)d->scale_x / 256, sy = (float)d->scale_y / 256, px_ = (float)d->pivot.x, py = (float)d->pivot.y, w = (float)(c->w * c->px), h = (float)(c->h * c->px);
    float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f;
    for (int i = 0; i < 4; ++i) { const float u = ((i & 1 ? w : 0) - px_) * sx, v = ((i & 2 ? h : 0) - py) * sy, x = cs * u - sn * v + px_, y = sn * u + cs * v + py; x1 = LV_MIN(x1, x); x2 = LV_MAX(x2, x); y1 = LV_MIN(y1, y); y2 = LV_MAX(y2, y); }
    const lv_area_t a = {(int32_t)floorf(x1), (int32_t)floorf(y1), (int32_t)ceilf(x2) - 1, (int32_t)ceilf(y2) - 1}; const float kx = 1 / (sx * (float)c->px), ky = 1 / (sy * (float)c->px), dx = (float)a.x1 - px_, dy = (float)a.y1 - py;
    c->ax = cs * kx; c->bx = sn * kx; c->ay = -sn * ky; c->by = cs * ky; c->ox = c->ax * dx + c->bx * dy + px_ / (float)c->px; c->oy = c->ay * dx + c->by * dy + py / (float)c->px;
    if (memcmp(to, c, sizeof *c)) *to = *c; /* drawing by several threads: the same sprite in the next strip has the same values, and a row may be read right now */
    const int32_t ox = t->area.x1, oy = t->area.y1; t->area = (lv_area_t){ox + a.x1, oy + a.y1, ox + a.x2, oy + a.y2}; t->_real_area = d->image_area = t->area;
    d->rotation = 0; d->scale_x = d->scale_y = LV_SCALE_NONE; d->header.w = (uint32_t)lv_area_get_width(&a); d->header.h = (uint32_t)lv_area_get_height(&a);
}
bool lu_cells_use(bool on)
{
    if (!on) { if (!--cells_users) { lv_image_decoder_delete(cells_decoder); cells_decoder = NULL; } return true; }
    if (cells_users) { ++cells_users; return true; }
    cells_decoder = lv_image_decoder_create(); if (!cells_decoder) return false;
    ++cells_users; lv_image_decoder_set_info_cb(cells_decoder, cells_info); lv_image_decoder_set_open_cb(cells_decoder, cells_open); lv_image_decoder_set_get_area_cb(cells_decoder, cells_row); lv_image_decoder_set_close_cb(cells_decoder, cells_close); return true;
}
static void size_cells(lu_node_t *n)
{
    cells_t *c = n->data; if (!c) return;
    c->px = (uint16_t)LV_MAX(1, n->sprite_px); const int32_t w = c->w * c->px, h = c->h * c->px;
    for (int f = 0; f < n->image_count; ++f) { n->images[f].header.w = (uint32_t)w; n->images[f].header.h = (uint32_t)h; n->images[f].header.stride = (uint32_t)w * 2; }
    show_picture(n, lv_image_get_src(n->obj) ? lv_image_get_src(n->obj) : n->images); if (!n->rig) { resize(n, LV_STYLE_WIDTH, w, 0); resize(n, LV_STYLE_HEIGHT, h, 0); } else lu_node_move_rig(n->rig);
}
static void set_sprite(lua_State *L, lu_node_t *n, int t)
{
    if (!lu_node_field(L, t, "pal")) luaL_error(L, "sprite 要写 pal");
    const int pal = lua_gettop(L); luaL_checktype(L, pal, LUA_TTABLE); uint16_t c565[128]; bool used[128] = {0};
    for (lua_pushnil(L); lua_next(L, pal); lua_pop(L, 1)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : ""; if (!k[0] || k[1] || (unsigned char)k[0] > 127) luaL_error(L, "pal 的键要是一个英文字符");
        c565[(int)k[0]] = lv_color_to_u16(lv_color_hex(color(L, lua_gettop(L), "pal"))); used[(int)k[0]] = true;
    }
    const bool many = lu_node_field(L, t, "frames"); const int src = many ? lua_gettop(L) : t; luaL_checktype(L, src, LUA_TTABLE); const int frames = many ? (int)lua_rawlen(L, src) : 1; luaL_argcheck(L, frames >= 1 && frames <= 32, 1, "要 1 到 32 帧");
    int w = 0, h = 0;
    for (int f = 0; f < frames; ++f) { /* look at every row first: once the old picture is gone nothing may be wrong any more */
        if (many) { lua_rawgeti(L, src, f + 1); luaL_checktype(L, -1, LUA_TTABLE); } else lua_pushvalue(L, t);
        const int rows = (int)lua_rawlen(L, -1); if (rows > h) h = rows;
        for (int y = 0; y < rows; ++y) {
            size_t k; lua_rawgeti(L, -1, y + 1); const char *s = lua_tolstring(L, -1, &k); if (!s) luaL_error(L, "sprite 的每一行要是字符串");
            if (k > 128 || rows > 128) luaL_error(L, "sprite 要在 1x1 到 128x128 之间");
            lu_charge(L, (uint32_t)k / 8);
            if ((int)k > w) w = (int)k;
            for (size_t x = 0; x < k; ++x) { const unsigned char c = (unsigned char)s[x]; if (c != '.' && c != ' ' && (c > 127 || !used[c])) { char what[5] = {s[x]}; if (c > 127) lu_fit(what, s + x, sizeof what); luaL_error(L, "pal 里没有 \"%s\"", what); } }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    if (w < 1 || h < 1 || w > 128 || h > 128) luaL_error(L, "sprite 要在 1x1 到 128x128 之间");
    const size_t one = ((size_t)w * (size_t)h * 3 + 1) & ~(size_t)1; /* the next frame starts even */ lu_charge(L, (uint32_t)(w * h * frames / 8));
    lu_drop_picture(n); cells_t *c = lu_alloc(L, sizeof *c + (sizeof(lv_image_dsc_t) + one) * (size_t)frames); n->data = c; *c = (cells_t){.w = (uint16_t)w, .h = (uint16_t)h}; lv_image_dsc_t *im = (lv_image_dsc_t *)(c + 1);
    for (int f = 0; f < frames; ++f) {
        uint8_t *data = (uint8_t *)(im + frames) + one * (size_t)f, *alpha = data + w * h * 2; if (many) lua_rawgeti(L, src, f + 1); else lua_pushvalue(L, t);
        for (int y = 0, rows = (int)lua_rawlen(L, -1); y < rows; ++y) {
            size_t k; lua_rawgeti(L, -1, y + 1); const char *s = lua_tolstring(L, -1, &k);
            for (int x = 0; x < (int)k; ++x) { const unsigned char c = (unsigned char)s[x]; if (c == '.' || c == ' ') continue; memcpy(data + (y * w + x) * 2, &c565[c], 2); alpha[y * w + x] = 255; }
            lua_pop(L, 1);
        }
        im[f].header = (lv_image_header_t){.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8}; im[f].data = data; im[f].data_size = (uint32_t)one; im[f].reserved = c; im[f].reserved_2 = &cells_tag; lua_pop(L, 1);
    }
    n->images = im; n->image_count = (uint16_t)frames; size_cells(n); lv_obj_add_flag(n->obj, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS); /* on_draw() */
    lua_settop(L, pal - 1);
}
/* The main value of a node: words, an icon name, an image name or a path. */
static void content(lua_State *L, lu_node_t *n, int v)
{
    switch (n->kind) {
    case LU_KIND_TEXT: set_text(L, n, v); break;
    case LU_KIND_ICON: {
        bool fill; const char *s = luaL_checkstring(L, v), *d = lu_icon_path(s, &fill); if (!d) luaL_error(L, "没有图标 \"%s\"", s);
        const int size = n->size ? n->size : n->ui->px + n->ui->px / 2; set_shape(L, n, d, fill, n->thick ? (float)n->thick / 10 : 2, size, size, 24, 24); break;
    }
    case LU_KIND_IMAGE: {
        const char *s = luaL_checkstring(L, v); const lv_image_dsc_t *im = n->ui->host.image ? n->ui->host.image(n->ui->host.ctx, s) : NULL; if (!im) luaL_error(L, "没有图片 \"%s\"", s);
        if (lv_image_get_src(n->obj) != im) show_picture(n, im);
        break;
    }
    case LU_KIND_SHAPE: {
        const int32_t w = lv_obj_get_style_width(n->obj, 0), h = lv_obj_get_style_height(n->obj, 0); const bool auto_size = LV_COORD_IS_SPEC(w) || LV_COORD_IS_SPEC(h);
        const float vw = n->view_w ? n->view_w : auto_size ? 24 : (float)w, vh = n->view_h ? n->view_h : auto_size ? 24 : (float)h;
        set_shape(L, n, luaL_checkstring(L, v), !n->thick, (float)n->thick / 10, auto_size ? (int)vw : w, auto_size ? (int)vh : h, vw, vh); break;
    }
    default: luaL_error(L, "这种节点没有文字内容");
    }
}

/* ---- one property ---- */
void lu_node_apply(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s)
{
    const char *key = lu_node_prop_names[p]; lu_charge(L, 12);
    if (luaL_testudata(L, v, LU_BIND_MT)) { lu_node_add_binding(L, n, p, v, s); return; }
    static const word_t aligns[] = {{"center", LV_ALIGN_CENTER}, {"top", LV_ALIGN_TOP_MID}, {"bottom", LV_ALIGN_BOTTOM_MID}, {"left", LV_ALIGN_LEFT_MID}, {"right", LV_ALIGN_RIGHT_MID},
        {"top_left", LV_ALIGN_TOP_LEFT}, {"top_right", LV_ALIGN_TOP_RIGHT}, {"bottom_left", LV_ALIGN_BOTTOM_LEFT}, {"bottom_right", LV_ALIGN_BOTTOM_RIGHT}, {NULL, 0}};
    static const word_t flows[] = {{"row", LV_FLEX_FLOW_ROW}, {"column", LV_FLEX_FLOW_COLUMN}, {"row_wrap", LV_FLEX_FLOW_ROW_WRAP}, {"column_wrap", LV_FLEX_FLOW_COLUMN_WRAP}, {NULL, 0}};
    static const word_t places[] = {{"start", LV_FLEX_ALIGN_START}, {"end", LV_FLEX_ALIGN_END}, {"center", LV_FLEX_ALIGN_CENTER}, {"between", LV_FLEX_ALIGN_SPACE_BETWEEN},
        {"around", LV_FLEX_ALIGN_SPACE_AROUND}, {"evenly", LV_FLEX_ALIGN_SPACE_EVENLY}, {NULL, 0}};
    static const word_t text_aligns[] = {{"left", LV_TEXT_ALIGN_LEFT}, {"center", LV_TEXT_ALIGN_CENTER}, {"right", LV_TEXT_ALIGN_RIGHT}, {NULL, 0}};
    static const word_t dirs[] = {{"v", LV_GRAD_DIR_VER}, {"h", LV_GRAD_DIR_HOR}, {NULL, 0}};
    static const word_t sides[] = {{"all", LV_BORDER_SIDE_FULL}, {"top", LV_BORDER_SIDE_TOP}, {"bottom", LV_BORDER_SIDE_BOTTOM}, {"left", LV_BORDER_SIDE_LEFT}, {"right", LV_BORDER_SIDE_RIGHT}, {NULL, 0}};
    lv_obj_t *o = n->obj; int32_t q[4];
    if (n->rig && !s && (p == P_X || p == P_Y || p == P_DX || p == P_DY)) { q[0] = p == P_X ? AP_X : p == P_Y ? AP_Y : p == P_DX ? AP_DX : AP_DY; pose_put(n, q[0], px(L, v, key, -FAR, FAR)); return; }
    if (posed(n) && (p == P_ALIGN || (n->kind == LU_KIND_RIG && (p == P_FLEX || p == P_SCALE_X || p == P_SCALE_Y))) && (n->rig || p != P_ALIGN)) luaL_error(L, "ui.rig 里不能用 %s，用 x y pivot scale", key);
    switch (p) {
    case P_X: lu_node_set_style(n, LV_STYLE_X, length(L, v, key, true, false), s); break;
    case P_Y: lu_node_set_style(n, LV_STYLE_Y, length(L, v, key, true, false), s); break;
    case P_W: size_of(L, n, v, key, LV_STYLE_WIDTH, LV_STYLE_MAX_WIDTH, s); break;
    case P_H: size_of(L, n, v, key, LV_STYLE_HEIGHT, LV_STYLE_MAX_HEIGHT, s); break;
    case P_MIN_W: limit(L, n, v, key, LV_STYLE_MIN_WIDTH, s); break;
    case P_MAX_W: limit(L, n, v, key, LV_STYLE_MAX_WIDTH, s); break;
    case P_MIN_H: limit(L, n, v, key, LV_STYLE_MIN_HEIGHT, s); break;
    case P_MAX_H: limit(L, n, v, key, LV_STYLE_MAX_HEIGHT, s); break;
    case P_ALIGN: lu_node_set_style(n, LV_STYLE_ALIGN, lu_node_word(L, v, key, aligns), s); break;
    case P_FLEX: lv_obj_set_flex_flow(o, (lv_flex_flow_t)lu_node_word(L, v, key, flows)); break;
    case P_JUSTIFY: lu_node_set_style(n, LV_STYLE_FLEX_MAIN_PLACE, lu_node_word(L, v, key, places), s); break;
    case P_ITEMS: { const int k = lu_node_word(L, v, key, places); lu_node_set_style(n, LV_STYLE_FLEX_CROSS_PLACE, k, s); lu_node_set_style(n, LV_STYLE_FLEX_TRACK_PLACE, k, s); break; }
    case P_GAP: q[0] = px(L, v, key, -200, 1000); lu_node_set_style(n, LV_STYLE_PAD_ROW, q[0], s); lu_node_set_style(n, LV_STYLE_PAD_COLUMN, q[0], s); break;
    case P_GROW: lu_node_set_style(n, LV_STYLE_FLEX_GROW, px(L, v, key, 0, 100), s); break;
    case P_FLOAT: lv_obj_set_flag(o, LV_OBJ_FLAG_IGNORE_LAYOUT, lua_toboolean(L, v)); break;
    case P_PAD: four(L, v, key, q, 0); lu_node_set_style(n, LV_STYLE_PAD_TOP, q[0], s); lu_node_set_style(n, LV_STYLE_PAD_RIGHT, q[1], s); lu_node_set_style(n, LV_STYLE_PAD_BOTTOM, q[2], s); lu_node_set_style(n, LV_STYLE_PAD_LEFT, q[3], s); break;
    case P_MARGIN: four(L, v, key, q, -1000); lu_node_set_style(n, LV_STYLE_MARGIN_TOP, q[0], s); lu_node_set_style(n, LV_STYLE_MARGIN_RIGHT, q[1], s); lu_node_set_style(n, LV_STYLE_MARGIN_BOTTOM, q[2], s); lu_node_set_style(n, LV_STYLE_MARGIN_LEFT, q[3], s); break;
    case P_SCROLL:
        if (n->kind == LU_KIND_TEXT) { if (lua_toboolean(L, v)) { n->one_line = true; lv_label_set_long_mode(n->label, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR); } break; }
        { static const word_t d[] = {{"x", LV_DIR_HOR}, {"y", LV_DIR_VER}, {"none", LV_DIR_NONE}, {NULL, 0}}; const int k = lu_node_word(L, v, key, d); lv_obj_set_scroll_dir(o, (lv_dir_t)k); n->slides = k != LV_DIR_NONE; }
        /* LVGL looks for the scroll box from the object under the finger upwards, so the box itself has to be one. The finger is its until it lifts. */
        lv_obj_set_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK, n->slides); lv_obj_set_flag(o, LV_OBJ_FLAG_CLICKABLE, n->slides || n->taps);
        break;
    case P_CLIP: lu_node_set_style(n, LV_STYLE_CLIP_CORNER, lua_toboolean(L, v), s); break;
    case P_OVERFLOW: n->spill = (int16_t)(lua_type(L, v) == LUA_TNUMBER ? px(L, v, key, 0, 400) : lua_toboolean(L, v) ? 24 : 0); lv_obj_set_flag(o, LV_OBJ_FLAG_OVERFLOW_VISIBLE, n->spill > 0); lv_obj_refresh_ext_draw_size(o); break;
    case P_HIDDEN: if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) != (bool)lua_toboolean(L, v)) { lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, lua_toboolean(L, v)); lu_focus_dirty(n->ui); } break;
    case P_BG:
        if (lua_type(L, v) == LUA_TTABLE) {
            const int c = (int)lua_rawlen(L, v); if (c < 2 || c > LV_GRADIENT_MAX_STOPS) luaL_error(L, "渐变要 2 到 %d 个颜色", LV_GRADIENT_MAX_STOPS);
            lv_grad_dsc_t **own = &n->grad[s != 0]; if (!*own) *own = lu_alloc(L, sizeof **own); else lu_node_set_style(n, LV_STYLE_BG_GRAD, 0, s);
            lv_grad_dsc_t *g = *own; memset(g, 0, sizeof *g); g->stops_count = (uint8_t)c; g->dir = LV_GRAD_DIR_VER; if (lu_node_field(L, v, "dir")) { g->dir = (lv_grad_dir_t)lu_node_word(L, lua_gettop(L), "dir", dirs); lua_pop(L, 1); }
            const bool at = lu_node_field(L, v, "stops"); if (at) luaL_checktype(L, -1, LUA_TTABLE);
            for (int i = 0; i < c; ++i) { lua_rawgeti(L, v, i + 1); g->stops[i].color = lv_color_hex(color(L, lua_gettop(L), key)); g->stops[i].opa = 255; lua_pop(L, 1); g->stops[i].frac = (uint8_t)(255 * i / (c - 1)); if (at) { lua_rawgeti(L, -1, i + 1); g->stops[i].frac = (uint8_t)unit(L, lua_gettop(L), "stops", 255); lua_pop(L, 1); } }
            if (at) lua_pop(L, 1);
            lu_node_put_style(n, LV_STYLE_BG_GRAD, (lv_style_value_t){.ptr = g}, s, false); if (n->tile && !s) { lv_obj_remove_local_style_prop(o, LV_STYLE_BG_IMAGE_SRC, 0); lv_image_cache_drop(n->tile); lu_free(n->ui, n->tile); n->tile = NULL; lu_node_dither(n); } stc(n, LV_STYLE_BG_COLOR, (uint32_t)rgb(g->stops[0].color), s);
        } else { const uint32_t c = color(L, v, key); if (n->grad[s != 0] && has(n, LV_STYLE_BG_GRAD, s)) { lv_obj_remove_local_style_prop(o, LV_STYLE_BG_GRAD, s); if (!s) lv_obj_remove_local_style_prop(o, LV_STYLE_BG_IMAGE_SRC, 0); }
            stc(n, LV_STYLE_BG_COLOR, c, s); }
        if (!has(n, LV_STYLE_BG_OPA, s) && (!s || !lv_obj_get_style_bg_opa(o, 0))) lu_node_set_style(n, LV_STYLE_BG_OPA, 255, s);
        break;
    case P_BG_OPA: lu_node_set_style(n, LV_STYLE_BG_OPA, unit(L, v, key, 255), s); break;
    case P_OPA: lu_node_set_style(n, LV_STYLE_OPA, unit(L, v, key, 255), s); break;
    case P_RADIUS: lu_node_set_style(n, LV_STYLE_RADIUS, lua_type(L, v) == LUA_TSTRING && !strcmp(lua_tostring(L, v), "full") ? ROUND : radius(px(L, v, key, 0, FAR)), s); break;
    case P_BORDER:
        if (lua_type(L, v) != LUA_TTABLE) { lu_node_set_style(n, LV_STYLE_BORDER_WIDTH, px(L, v, key, 0, 200), s); break; }
        if (lu_node_field(L, v, "width")) { lu_node_set_style(n, LV_STYLE_BORDER_WIDTH, px(L, -1, key, 0, 200), s); lua_pop(L, 1); } else lu_node_set_style(n, LV_STYLE_BORDER_WIDTH, 1, s);
        if (lu_node_field(L, v, "color")) { stc(n, LV_STYLE_BORDER_COLOR, color(L, lua_gettop(L), key), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "opa")) { lu_node_set_style(n, LV_STYLE_BORDER_OPA, unit(L, -1, key, 255), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "side")) { lu_node_set_style(n, LV_STYLE_BORDER_SIDE, lu_node_word(L, lua_gettop(L), "side", sides), s); lua_pop(L, 1); }
        break;
    case P_SHADOW:
        luaL_checktype(L, v, LUA_TTABLE); lu_node_set_style(n, LV_STYLE_SHADOW_OPA, 64, s); lv_obj_add_flag(o, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS); /* on_draw() */
        if (lu_node_field(L, v, "size")) { lu_node_set_style(n, LV_STYLE_SHADOW_WIDTH, px(L, -1, "shadow.size", 0, 100), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "color")) { stc(n, LV_STYLE_SHADOW_COLOR, color(L, lua_gettop(L), key), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "opa")) { lu_node_set_style(n, LV_STYLE_SHADOW_OPA, unit(L, -1, key, 255), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "x")) { lu_node_set_style(n, LV_STYLE_SHADOW_OFFSET_X, px(L, -1, "shadow.x", -200, 200), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "y")) { lu_node_set_style(n, LV_STYLE_SHADOW_OFFSET_Y, px(L, -1, "shadow.y", -200, 200), s); lua_pop(L, 1); }
        if (lu_node_field(L, v, "spread")) { lu_node_set_style(n, LV_STYLE_SHADOW_SPREAD, px(L, -1, "shadow.spread", -100, 100), s); lua_pop(L, 1); }
        break;
    case P_DX: lu_node_set_style(n, LV_STYLE_TRANSLATE_X, px(L, v, key, -FAR, FAR), s); break;
    case P_DY: lu_node_set_style(n, LV_STYLE_TRANSLATE_Y, px(L, v, key, -FAR, FAR), s); break;
    case P_ROTATE: if (s) lu_node_set_style(n, LV_STYLE_TRANSFORM_ROTATION, lu_node_anim_value(L, v, AP_ROTATE), s); else lu_node_anim_put(n, AP_ROTATE, lu_node_anim_value(L, v, AP_ROTATE)); break;
    case P_SCALE:
        if (s) { q[0] = lu_node_anim_value(L, v, AP_SCALE); lu_node_set_style(n, LV_STYLE_TRANSFORM_SCALE_X, q[0], s); lu_node_set_style(n, LV_STYLE_TRANSFORM_SCALE_Y, q[0], s); lu_node_set_style(n, LV_STYLE_TRANSFORM_PIVOT_X, LV_PCT(50), s); lu_node_set_style(n, LV_STYLE_TRANSFORM_PIVOT_Y, LV_PCT(50), s); }
        else lu_node_anim_put(n, AP_SCALE, lu_node_anim_value(L, v, AP_SCALE));
        break;
    case P_SCALE_X: lu_node_anim_put(n, AP_SCALE_X, lu_node_anim_value(L, v, AP_SCALE_X)); break;
    case P_SCALE_Y: lu_node_anim_put(n, AP_SCALE_Y, lu_node_anim_value(L, v, AP_SCALE_Y)); break;
    case P_PIVOT:
        luaL_checktype(L, v, LUA_TTABLE); lua_rawgeti(L, v, 1); lua_rawgeti(L, v, 2); n->pivot_x = (int16_t)lround(lu_node_within(L, -2, key, -10, 10) * 100); n->pivot_y = (int16_t)lround(lu_node_within(L, -1, key, -10, 10) * 100); q[0] = LV_PCT((int32_t)n->pivot_x); q[1] = LV_PCT((int32_t)n->pivot_y); lua_pop(L, 2); if (posed(n)) { lu_node_move_rig(n); break; }
        if (lu_node_is_image(n)) { shrink(n); lv_image_set_pivot(o, q[0], q[1]); rescale(n); } else { lu_node_set_style(n, LV_STYLE_TRANSFORM_PIVOT_X, q[0], s); lu_node_set_style(n, LV_STYLE_TRANSFORM_PIVOT_Y, q[1], s); }
        break;
    case P_COLOR: stc(n, color_prop(n), color(L, v, key), s | color_part(n)); if (lu_node_is_image(n)) lu_node_set_style(n, LV_STYLE_IMAGE_RECOLOR_OPA, 255, s); break;
    case P_FILL: case P_STROKE: if (n->kind != LU_KIND_SHAPE) luaL_error(L, "%s 只有 ui.shape 能用", key); stc(n, LV_STYLE_IMAGE_RECOLOR, color(L, v, key), s); lu_node_set_style(n, LV_STYLE_IMAGE_RECOLOR_OPA, 255, s); break;
    case P_TINT: stc(n, LV_STYLE_IMAGE_RECOLOR, color(L, v, key), s); if (!has(n, LV_STYLE_IMAGE_RECOLOR_OPA, s)) lu_node_set_style(n, LV_STYLE_IMAGE_RECOLOR_OPA, 255, s); break;
    case P_TINT_OPA: lu_node_set_style(n, LV_STYLE_IMAGE_RECOLOR_OPA, unit(L, v, key, 255), s); break;
    case P_FONT: set_font(L, n, v, s); break;
    case P_TEXT_ALIGN: lu_node_set_style(n, LV_STYLE_TEXT_ALIGN, lu_node_word(L, v, key, text_aligns), s); break;
    case P_LINE_GAP: lu_node_set_style(n, LV_STYLE_TEXT_LINE_SPACE, px(L, v, key, -100, 400), s); if (!s && n->label && n->label != n->obj && n->raw) lu_node_wrap_later(n); break;
    case P_LETTER: lu_node_set_style(n, LV_STYLE_TEXT_LETTER_SPACE, px(L, v, key, -50, 200), s); break;
    case P_LINES: n->lines = (int16_t)px(L, v, key, 1, 20); break;
    case P_PAGE_MS: n->page_ms = (int16_t)px(L, v, key, 500, 30000); break;
    case P_SIZE: if (n->kind != LU_KIND_ICON) luaL_error(L, "size 只给 ui.icon 用"); n->size = (int16_t)px(L, v, key, 8, 200); break;
    case P_THICK:
        q[0] = (int32_t)lround(lu_node_within(L, v, key, 0, 200) * 10); if (q[0] < 1) q[0] = 1;
        if (n->kind == LU_KIND_ARC) { lu_node_set_style(n, LV_STYLE_ARC_WIDTH, (q[0] + 5) / 10, 0); lu_node_set_style(n, LV_STYLE_ARC_WIDTH, (q[0] + 5) / 10, LV_PART_INDICATOR); }
        else if (n->kind == LU_KIND_LINE) lu_node_set_style(n, LV_STYLE_LINE_WIDTH, (q[0] + 5) / 10, 0); else n->thick = (int16_t)q[0];
        break;
    case P_ROUND: q[0] = lua_toboolean(L, v); if (n->kind == LU_KIND_ARC) { lu_node_set_style(n, LV_STYLE_ARC_ROUNDED, q[0], 0); lu_node_set_style(n, LV_STYLE_ARC_ROUNDED, q[0], LV_PART_INDICATOR); } else lu_node_set_style(n, LV_STYLE_LINE_ROUNDED, q[0], 0); break;
    case P_DASH: luaL_checktype(L, v, LUA_TTABLE); lua_rawgeti(L, v, 1); lua_rawgeti(L, v, 2); lu_node_set_style(n, LV_STYLE_LINE_DASH_WIDTH, px(L, -2, key, 0, 1000), 0); lu_node_set_style(n, LV_STYLE_LINE_DASH_GAP, px(L, -1, key, 0, 1000), 0); lua_pop(L, 2); break;
    case P_TRACK: stc(n, LV_STYLE_ARC_COLOR, color(L, v, key), 0); lu_node_set_style(n, LV_STYLE_ARC_OPA, 255, 0); break;
    case P_FROM: case P_TO: case P_VALUE: q[0] = p == P_FROM ? AP_ARC_FROM : p == P_TO ? AP_ARC_TO : AP_VALUE; lu_node_check_anim(L, n, q[0]); lu_node_anim_put(n, q[0], lu_node_anim_value(L, v, q[0])); break;
    case P_VIEW: luaL_checktype(L, v, LUA_TTABLE); lua_rawgeti(L, v, 1); lua_rawgeti(L, v, 2); n->view_w = (int16_t)px(L, -2, key, 1, WIDE); n->view_h = (int16_t)px(L, -1, key, 1, WIDE); lua_pop(L, 2); break;
    case P_PX: if (n->kind != LU_KIND_SPRITE) luaL_error(L, "px 只给 ui.sprite 用"); n->sprite_px = (int16_t)px(L, v, key, 1, 32); size_cells(n); break;
    case P_FRAME: q[0] = px(L, v, key, -10000, 10000); if (n->image_count) show_frame(n, q[0]); else n->frame = q[0]; break;
    case P_FPS: break; /* started in finish() */
    case P_PAL: case P_FRAMES: if (n->kind != LU_KIND_SPRITE) luaL_error(L, "%s 只给 ui.sprite 用", key); break;
    case P_POINTS: {
        if (n->kind != LU_KIND_LINE) luaL_error(L, "points 只给 ui.line 用");
        luaL_checktype(L, v, LUA_TTABLE); const int c = (int)lua_rawlen(L, v) / 2; if (c < 2 || c > 128) luaL_error(L, "points 要 2 到 128 个点");
        for (int i = 0; i < c * 2; ++i) { lua_rawgeti(L, v, i + 1); lu_node_within(L, -1, key, -FAR, FAR); lua_pop(L, 1); }
        lv_point_precise_t *pt = lu_alloc(L, sizeof *pt * (size_t)c); void *old = n->data; n->data = pt;
        for (int i = 0; i < c * 2; ++i) { lua_rawgeti(L, v, i + 1); const double k = lua_tonumber(L, -1); if (i % 2) pt[i / 2].y = (lv_value_precise_t)k; else pt[i / 2].x = (lv_value_precise_t)k; lua_pop(L, 1); }
        lv_line_set_points(o, pt, (uint32_t)c); lu_free(n->ui, old); break;
    }
    case P_ON_TAP: case P_ON_LONG: case P_ON_PRESS: case P_ON_RELEASE: {
        const int e = p == P_ON_TAP ? LU_EV_TAP : p == P_ON_LONG ? LU_EV_LONG : p == P_ON_PRESS ? LU_EV_PRESS : LU_EV_RELEASE;
        if (lua_type(L, v) == LUA_TSTRING) { lua_pushcfunction(L, lu_can); lua_pushvalue(L, v); lua_call(L, 1, 0); } /* name must be declared */
        else if (lua_toboolean(L, v)) luaL_checktype(L, v, LUA_TFUNCTION);
        luaL_unref(L, LUA_REGISTRYINDEX, n->cb[e]); n->cb[e] = LUA_NOREF; if (lua_toboolean(L, v)) { lua_pushvalue(L, v); n->cb[e] = luaL_ref(L, LUA_REGISTRYINDEX); n->taps = true; lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE); } lu_focus_dirty(n->ui);
        break;
    }
    case P_PRESSED:
        luaL_checktype(L, v, LUA_TTABLE); if (s) luaL_error(L, "pressed 里不能再写 pressed");
        for (lua_pushnil(L); lua_next(L, v); lua_pop(L, 1)) { const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?"; const int i = find_prop(k); if (i < 0) luaL_error(L, "不认识的属性 \"%s\"", k); lu_node_apply(L, n, i, lua_gettop(L), LV_STATE_PRESSED); }
        n->taps = true; lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE); break;
    case P_D: case P_TEXT: content(L, n, v); break;
    case P_ANIM:
        luaL_checktype(L, v, LUA_TTABLE); q[0] = (int32_t)lua_rawlen(L, v); if (!q[0]) { lu_node_animate(L, n, v); break; }
        for (int i = 1; i <= q[0]; ++i) { lua_rawgeti(L, v, i); lu_node_animate(L, n, lua_gettop(L)); lua_pop(L, 1); }
        break;
    case P_PLAY: case P_LOOP: if (n->kind != LU_KIND_CLIP) luaL_error(L, "%s 只给 ui.clip 用", key); break; /* read in build() */
    case P_START: break;
    default: luaL_error(L, "属性 \"%s\" 还没实现", key);
    }
}

/* RGB565 shows bands in a large gradient. Draw it as a repeated strip with
 * an 8x8 ordered dither: 16 pixels across the gradient, full size along it. */
void lu_node_dither(lu_node_t *n)
{
    const int32_t w = lv_obj_get_width(n->obj), h = lv_obj_get_height(n->obj); const lv_grad_dsc_t *g = n->grad[0]; const bool ver = g->dir == LV_GRAD_DIR_VER; const int tw = ver ? 16 : w, th = ver ? h : 16, len = ver ? h : w;
    if (w * h < 12000 || !has(n, LV_STYLE_BG_GRAD, 0)) { if (n->tile) lv_obj_remove_local_style_prop(n->obj, LV_STYLE_BG_IMAGE_SRC, 0); return; }
    if (n->tile && (int)n->tile->header.w == tw && (int)n->tile->header.h == th) return;
    lv_image_dsc_t *im = lu_try_alloc(n->ui, sizeof *im + (size_t)(tw * th) * 2); if (!im) return; /* keep the plain gradient */
    static const uint8_t bayer[8][8] = {{0, 32, 8, 40, 2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26}, {12, 44, 4, 36, 14, 46, 6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
        {3, 35, 11, 43, 1, 33, 9, 41}, {51, 19, 59, 27, 49, 17, 57, 25}, {15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21}};
    uint16_t *px16 = (uint16_t *)(im + 1);
    for (int i = 0; i < len; ++i) {
        const float at = 255.f * (float)i / (float)(len > 1 ? len - 1 : 1); int k = 0; while (k < g->stops_count - 2 && at > g->stops[k + 1].frac) ++k;
        const float span = (float)(g->stops[k + 1].frac - g->stops[k].frac); float t = span > 0 ? (at - (float)g->stops[k].frac) / span : 1; t = t < 0 ? 0 : t > 1 ? 1 : t;
        const lv_color_t a = g->stops[k].color, b = g->stops[k + 1].color; const float c[3] = {(float)a.red + (float)(b.red - a.red) * t, (float)a.green + (float)(b.green - a.green) * t, (float)a.blue + (float)(b.blue - a.blue) * t};
        for (int j = 0; j < 16; ++j) {
            const float d = ((float)bayer[i & 7][j & 7] + 0.5f) / 64; int r = (int)(c[0] * 31 / 255 + d), q = (int)(c[1] * 63 / 255 + d), u = (int)(c[2] * 31 / 255 + d);
            r = r > 31 ? 31 : r; q = q > 63 ? 63 : q; u = u > 31 ? 31 : u; px16[ver ? i * 16 + j : j * w + i] = (uint16_t)(r << 11 | q << 5 | u);
        }
    }
    im->header = (lv_image_header_t){.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = (uint32_t)tw, .h = (uint32_t)th, .stride = (uint32_t)tw * 2}; im->data = (const uint8_t *)px16; im->data_size = (uint32_t)(tw * th) * 2;
    lv_image_cache_drop(im); lu_node_put_style(n, LV_STYLE_BG_IMAGE_SRC, (lv_style_value_t){.ptr = im}, 0, false); lu_node_set_style(n, LV_STYLE_BG_IMAGE_TILED, 1, 0);
    lu_node_set_style(n, LV_STYLE_BG_IMAGE_OPA, has(n, LV_STYLE_BG_OPA, 0) ? lv_obj_get_style_bg_opa(n->obj, 0) : 255, 0);
    if (n->tile) { lv_image_cache_drop(n->tile); lu_free(n->ui, n->tile); } n->tile = im;
}
static bool has_content(const lu_node_t *n) { return n->kind >= LU_KIND_TEXT && n->kind <= LU_KIND_SHAPE && n->kind != LU_KIND_SPRITE; }
void lu_node_apply_table(lua_State *L, lu_node_t *n, int t)
{
    if (lu_node_field(L, t, "stroke")) { if (n->kind == LU_KIND_SHAPE && !n->thick) n->thick = 20; lua_pop(L, 1); }
    for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
        if (lua_type(L, -2) != LUA_TSTRING) continue;
        const char *k = lua_tostring(L, -2); const int p = find_prop(k);
        if (p < 0) { if (n->kind == LU_KIND_PAGES && lua_type(L, -1) == LUA_TFUNCTION) continue; luaL_error(L, "不认识的属性 \"%s\"", k); }
        if (p == P_ANIM || p == P_TEXT || p == P_D) continue; /* after everything else */
        lu_node_apply(L, n, p, lua_gettop(L), 0);
    }
    if (n->kind == LU_KIND_TEXT && n->lines && !n->page_ms && n->label == n->obj) {
        const lv_font_t *f = lv_obj_get_style_text_font(n->obj, 0); const int32_t fh = lv_font_get_line_height(f), gap = lv_obj_get_style_text_line_space(n->obj, 0), lh = fh + gap;
        const int32_t max_h = lh > 0 ? n->lines * lh - gap : fh;
        lu_node_set_style(n, LV_STYLE_MAX_HEIGHT, max_h > 0 ? max_h : 0, 0); lv_label_set_long_mode(n->label, LV_LABEL_LONG_MODE_DOTS);
    }
    if (n->kind == LU_KIND_SPRITE) { const int top = lua_gettop(L); lua_rawgeti(L, t, 1); const bool rows = !lua_isnil(L, -1) || lu_node_field(L, t, "frames"); lua_settop(L, top); if (rows) set_sprite(L, n, t); }
    if (has_content(n)) { lua_rawgeti(L, t, 1); if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_getfield(L, t, n->kind == LU_KIND_SHAPE ? "d" : "text"); } if (!lua_isnil(L, -1)) lu_node_apply(L, n, P_TEXT, lua_gettop(L), 0); lua_pop(L, 1); }
    if (n->image_count > 1 && lu_node_field(L, t, "fps")) {
        const double fps = lu_node_num(L, -1, "fps"); lua_pop(L, 1); if (fps < 0.1 || fps > 30) luaL_error(L, "fps 要在 0.1 到 30 之间");
        lv_anim_t a; lv_anim_init(&a); lu_node_fresh(n, AP_FRAME); lv_anim_set_var(&a, &n->anim_key[AP_FRAME]); lv_anim_set_exec_cb(&a, lu_node_anim_exec); lv_anim_set_values(&a, 0, n->image_count); lv_anim_set_duration(&a, (uint32_t)(n->image_count * 1000 / fps)); lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE); lv_anim_start(&a);
    }
}
