// SPDX-License-Identifier: MIT
/* Declarative nodes on LVGL. A node userdata is first a description and,
 * once mounted, the handle of one LVGL object. LVGL owns the object, the
 * registry keeps the userdata alive as long as the object lives. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "internal.h"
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

enum { P_ALIGN, P_ANIM, P_BG, P_BG_OPA, P_BORDER, P_CLIP, P_COLOR, P_D, P_DASH, P_DX, P_DY, P_FILL, P_FLEX, P_FLOAT, P_FONT, P_FPS,
       P_FRAME, P_FRAMES, P_FROM, P_GAP, P_GROW, P_H, P_HIDDEN, P_ITEMS, P_JUSTIFY, P_LETTER, P_LINE_GAP, P_LINES, P_LOOP, P_MARGIN, P_MAX_H,
       P_MAX_W, P_MIN_H, P_MIN_W, P_ON_LONG, P_ON_PRESS, P_ON_RELEASE, P_ON_TAP, P_OPA, P_OVERFLOW, P_PAD, P_PAGE_MS, P_PAL, P_PIVOT, P_PLAY,
       P_POINTS, P_PRESSED, P_PX, P_RADIUS, P_ROTATE, P_ROUND, P_SCALE, P_SCALE_X, P_SCALE_Y, P_SCROLL, P_SHADOW, P_SIZE, P_START,
       P_STROKE, P_TEXT, P_TEXT_ALIGN, P_THICK, P_TINT, P_TINT_OPA, P_TO, P_TRACK, P_VALUE, P_VIEW, P_W, P_X, P_Y, P_N };
static const char *const prop_names[P_N] = {"align", "anim", "bg", "bg_opa", "border", "clip", "color", "d", "dash", "dx", "dy", "fill", "flex",
    "float", "font", "fps", "frame", "frames", "from", "gap", "grow", "h", "hidden", "items", "justify", "letter_gap", "line_gap", "lines", "loop", "margin",
    "max_h", "max_w", "min_h", "min_w", "on_long", "on_press", "on_release", "on_tap", "opa", "overflow", "pad", "page_ms", "pal", "pivot", "play", "points",
    "pressed", "px", "radius", "rotate", "round", "scale", "scale_x", "scale_y", "scroll", "shadow", "size", "start", "stroke", "text",
    "text_align", "thick", "tint", "tint_opa", "to", "track", "value", "view", "w", "x", "y"};
static const char *const anim_names[AP_N] = {"x", "y", "w", "h", "dx", "dy", "opa", "bg_opa", "rotate", "scale", "scale_x", "scale_y", "radius",
    "border_width", "value", "arc_from", "arc_to", "letter_gap", "frame", "color", "bg"};

static int find_prop(const char *key)
{
    int lo = 0, hi = P_N - 1;
    while (lo <= hi) { const int mid = (lo + hi) / 2, c = strcmp(key, prop_names[mid]); if (!c) return mid; if (c < 0) hi = mid - 1; else lo = mid + 1; }
    return -1;
}
static bool is_image(const lu_node_t *n) { return n->kind >= LU_KIND_ICON && n->kind <= LU_KIND_CLIP; }
static lu_node_t *check_node(lua_State *L, int i) { return luaL_checkudata(L, i, LU_NODE_MT); }
static lu_node_t *live_node(lua_State *L, int i)
{
    lu_node_t *n = check_node(L, i);
    if (!n->obj) luaL_error(L, n->built ? "这个节点已经删掉了" : "这个节点还没放到页面上");
    return n;
}

/* ---- style helpers. Equal values are skipped so nothing is redrawn. ---- */
static void put(lu_node_t *n, lv_style_prop_t p, lv_style_value_t v, lv_style_selector_t s, bool color)
{
    lv_style_value_t c;
    if (lv_obj_get_local_style_prop(n->obj, p, &c, s) == LV_STYLE_RES_FOUND && (color ? lv_color_eq(c.color, v.color) : c.num == v.num)) return;
    lv_obj_set_local_style_prop(n->obj, p, v, s);
}
static void on_main(lv_event_t *ev);
static void st(lu_node_t *n, lv_style_prop_t p, int32_t v, lv_style_selector_t s)
{
    if (!n->guarded && (p == LV_STYLE_TRANSFORM_ROTATION || p == LV_STYLE_TRANSFORM_SCALE_X || p == LV_STYLE_TRANSFORM_SCALE_Y || p == LV_STYLE_CLIP_CORNER)) { n->guarded = true; lv_obj_add_event_cb(n->obj, on_main, LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS, n); }
    put(n, p, (lv_style_value_t){.num = v}, s, false);
}
static void stc(lu_node_t *n, lv_style_prop_t p, uint32_t rgb, lv_style_selector_t s) { put(n, p, (lv_style_value_t){.color = lv_color_hex(rgb)}, s, true); }
static bool has(lu_node_t *n, lv_style_prop_t p, lv_style_selector_t s) { lv_style_value_t c; return lv_obj_get_local_style_prop(n->obj, p, &c, s) == LV_STYLE_RES_FOUND; }

static double num(lua_State *L, int i, const char *key)
{
    int ok; const lua_Number v = lua_tonumberx(L, i, &ok);
    if (!ok) luaL_error(L, "%s 要给数字，收到 %s", key, luaL_typename(L, i));
    if (!(v >= -1000000 && v <= 1000000)) luaL_error(L, "%s 的数太大，或者不是一个数", key); /* also inf and nan */
    return v;
}
/* Every number that reaches LVGL has a range. LVGL checks none: it wraps, loops
 * for ages, or asserts, and its assert is an endless loop. */
static double within(lua_State *L, int i, const char *key, int lo, int hi)
{
    const double v = num(L, i, key); if (v < lo || v > hi) luaL_error(L, "%s 要在 %d 到 %d 之间", key, lo, hi);
    return v;
}
static int32_t px(lua_State *L, int i, const char *key, int lo, int hi) { return (int32_t)lround(within(L, i, key, lo, hi)); }
enum { FAR = 8000, WIDE = 4000, TURN = 36000, ROUND = 900, CORNER = 200, DEEP = 20 }; /* px, px, degrees; ROUND: see radius(); CORNER: see on_draw(); DEEP: nodes inside nodes, LVGL lays out and draws recursively */
/* LVGL 9.5 reads past its circle table for some radii from 922 up (circ_calc_aa4).
 * The radius in use never exceeds the style value, so this cap covers fills,
 * borders, shadows and clipping whatever the size becomes. */
static int32_t radius(int32_t v) { return v < 0 ? 0 : v > ROUND ? ROUND : v; }
static int32_t unit(lua_State *L, int i, const char *key, double scale)
{
    const double v = num(L, i, key);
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
    const uint32_t a = color(L, 1, "mix"), b = color(L, 2, "mix"); const double t = num(L, 3, "mix"), k = t < 0 ? 0 : t > 1 ? 1 : t; uint32_t v = 0;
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
    if (LV_COORD_IS_PCT(v) && LV_COORD_GET_PCT(v) > 100 && !has(n, max, 0)) st(n, max, WIDE, 0);
}
static void limit(lua_State *L, lu_node_t *n, int i, const char *key, lv_style_prop_t p, lv_style_selector_t s)
{
    if (n->kind == LU_KIND_ARC) luaL_error(L, "ui.arc 不能用 %s，直接写 w 和 h", key); /* its size is capped with these, see build() */
    resize(n, p, length(L, i, key, false, false), s);
}
typedef struct { const char *name; int value; } word_t;
static int word(lua_State *L, int i, const char *key, const word_t *w)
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
static bool field(lua_State *L, int t, const char *key) { if (lua_getfield(L, t, key) != LUA_TNIL) return true; lua_pop(L, 1); return false; }

/* ---- arc, frame and transforms ---- */
static void arc_refresh(lu_node_t *n)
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
static void move_rig(lu_node_t *n) { if (n->ui->poser) lv_timer_resume(n->ui->poser); }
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
    if (!is_image(n) || (lv_image_get_scale_x(n->obj) <= 256 && lv_image_get_scale_y(n->obj) <= 256)) return false;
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
    if (n->rig) { move_rig(n); return; } /* the rig places it */
    if (is_image(n)) fit_scale(n, n->scale_x, n->scale_y);
    else { st(n, LV_STYLE_TRANSFORM_SCALE_X, n->scale_x, 0); st(n, LV_STYLE_TRANSFORM_SCALE_Y, n->scale_y, 0); }
}
static void show_picture(lu_node_t *n, const void *src) /* of another size maybe */
{
    shrink(n); lv_image_set_src(n->obj, src); rescale(n);
}
static void resize(lu_node_t *n, lv_style_prop_t p, int32_t v, lv_style_selector_t s) { const bool small = shrink(n); st(n, p, v, s); if (small) rescale(n); }
static lv_style_prop_t color_prop(const lu_node_t *n) { return is_image(n) ? LV_STYLE_IMAGE_RECOLOR : n->kind == LU_KIND_LINE ? LV_STYLE_LINE_COLOR : n->kind == LU_KIND_ARC ? LV_STYLE_ARC_COLOR : LV_STYLE_TEXT_COLOR; }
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
    st(n, LV_STYLE_X, whole(ox, AWAY), 0); st(n, LV_STYLE_Y, whole(oy, AWAY), 0);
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
static void pose_rig(lu_node_t *n)
{
    const pose_t id = {1, 0, 0, 1, 0, 0, 0, 1}; const float s = (float)n->scale_x / 256;
    const pose_t p = compose(&id, 0, 0, (float)n->view_w * (float)n->pivot_x / 100, (float)n->view_h * (float)n->pivot_y / 100, (float)n->rrot / 10, s, s);
    pose_children(n, &p);
}
static lv_obj_tree_walk_res_t pose_walk(lv_obj_t *o, void *ctx)
{
    (void)ctx; lu_node_t *n = lv_obj_get_user_data(o); if (!n || n->kind != LU_KIND_RIG) return LV_OBJ_TREE_WALK_NEXT;
    if (n->obj == o) pose_rig(n);
    return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
}
static void on_pose(lv_timer_t *t) { lua_ui_t *ui = lv_timer_get_user_data(t); lv_timer_pause(t); if (ui->holder) lv_obj_tree_walk(ui->holder, pose_walk, NULL); }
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
    move_rig(n); return true;
}
static bool pose_read(const lu_node_t *n, int p, int32_t *v)
{
    if (!posed(n)) return false;
    if (p == AP_ROTATE) { *v = n->rrot; return true; }
    if (!n->rig) return false;
    switch (p) { case AP_X: *v = (int32_t)n->rx; return true; case AP_Y: *v = (int32_t)n->ry; return true; case AP_DX: *v = (int32_t)n->rdx; return true; case AP_DY: *v = (int32_t)n->rdy; return true; default: return false; }
}

static void anim_put(lu_node_t *n, int p, int32_t v)
{
    if (pose_put(n, p, v)) return;
    static const lv_style_prop_t direct[] = {[AP_X] = LV_STYLE_X, [AP_Y] = LV_STYLE_Y, [AP_W] = LV_STYLE_WIDTH, [AP_H] = LV_STYLE_HEIGHT,
        [AP_DX] = LV_STYLE_TRANSLATE_X, [AP_DY] = LV_STYLE_TRANSLATE_Y, [AP_OPA] = LV_STYLE_OPA, [AP_BG_OPA] = LV_STYLE_BG_OPA};
    switch (p) {
    case AP_OPA: case AP_BG_OPA: v = v < 0 ? 0 : v > 255 ? 255 : v; st(n, direct[p], v, 0); break;
    case AP_W: case AP_H: v = v < 0 ? 0 : v > WIDE ? WIDE : v; resize(n, direct[p], v, 0); break;
    case AP_X: case AP_Y: case AP_DX: case AP_DY: st(n, direct[p], v, 0); break;
    case AP_ROTATE: /* rrot keeps the sign and full turns, LVGL folds images into 0..360 */
        if (n->rrot == v) break;
        n->rrot = v; if (is_image(n)) rotate(n, v);
        else if (n->kind == LU_KIND_ARC) lv_arc_set_rotation(n->obj, 270 + v / 10);
        else st(n, LV_STYLE_TRANSFORM_ROTATION, v, 0);
        break;
    case AP_SCALE: v = v < 1 ? 1 : v; if (n->scale_x != v || n->scale_y != v) { n->scale_x = n->scale_y = v; rescale(n); } break;
    case AP_SCALE_X: v = v < 1 ? 1 : v; if (n->scale_x != v) { n->scale_x = v; rescale(n); } break;
    case AP_SCALE_Y: v = v < 1 ? 1 : v; if (n->scale_y != v) { n->scale_y = v; rescale(n); } break;
    case AP_RADIUS: st(n, LV_STYLE_RADIUS, radius(v), 0); break; /* the easing may overshoot */
    case AP_BORDER: st(n, LV_STYLE_BORDER_WIDTH, v < 0 ? 0 : v, 0); break;
    case AP_VALUE: v = v < 0 ? 0 : v > 1000 ? 1000 : v; if (!n->has_value || n->value != v) { n->has_value = true; n->value = v; arc_refresh(n); } break;
    case AP_ARC_FROM: if (n->arc_from != v) { n->arc_from = v; arc_refresh(n); } break;
    case AP_ARC_TO: if (n->arc_to != v) { n->arc_to = v; arc_refresh(n); } break;
    case AP_LETTER: st(n, LV_STYLE_TEXT_LETTER_SPACE, v, 0); break;
    case AP_FRAME: show_frame(n, v); break;
    case AP_COLOR: stc(n, color_prop(n), (uint32_t)v, color_part(n)); break;
    case AP_BG: stc(n, LV_STYLE_BG_COLOR, (uint32_t)v, 0); if (!has(n, LV_STYLE_BG_OPA, 0)) st(n, LV_STYLE_BG_OPA, 255, 0); break;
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
static int32_t anim_read(lu_node_t *n, int p)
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
    case AP_COLOR: return rgb(is_image(n) ? lv_obj_get_style_image_recolor(o, 0) : n->kind == LU_KIND_LINE ? lv_obj_get_style_line_color(o, 0) : n->kind == LU_KIND_ARC ? lv_obj_get_style_arc_color(o, LV_PART_INDICATOR) : lv_obj_get_style_text_color(o, 0));
    default: return rgb(lv_obj_get_style_bg_color(o, 0));
    }
}
static int32_t anim_value(lua_State *L, int i, int p)
{
    const char *key = anim_names[p];
    switch (p) {
    case AP_OPA: case AP_BG_OPA: return unit(L, i, key, 255);
    case AP_VALUE: return unit(L, i, key, 1000);
    case AP_ROTATE: return (int32_t)lround(within(L, i, key, -TURN, TURN) * 10);
    case AP_ARC_FROM: case AP_ARC_TO: return (int32_t)lround(within(L, i, key, -720, 720) * 10);
    case AP_SCALE: case AP_SCALE_X: case AP_SCALE_Y: return (int32_t)lround(within(L, i, key, 0, 16) * 256);
    case AP_COLOR: case AP_BG: return (int32_t)color(L, i, key);
    case AP_W: case AP_H: return px(L, i, key, 0, WIDE);
    case AP_RADIUS: return radius(px(L, i, key, 0, FAR));
    case AP_BORDER: return px(L, i, key, 0, 200);
    case AP_LETTER: return px(L, i, key, -50, 200);
    case AP_FRAME: return px(L, i, key, -10000, 10000);
    default: return px(L, i, key, -FAR, FAR);
    }
}

/* ---- animations: one LVGL animation per property ---- */
static void fresh(lu_node_t *n, int bit) /* AP_N stands for the clip */
{
    lua_ui_t *ui = n->ui; if (!ui->split) return;
    if (!n->fresh) { n->fresh_next = ui->fresh; ui->fresh = n; }
    n->fresh |= UINT32_C(1) << bit;
}
static lu_node_t *anim_node(const void *var, int *p)
{
    *p = *(const uint8_t *)var;
    return (lu_node_t *)((uintptr_t)var - (uintptr_t)*p - offsetof(lu_node_t, anim_key));
}
static void anim_exec(void *var, int32_t v) { int p; lu_node_t *n = anim_node(var, &p); if (n->obj) anim_put(n, p, v); }
static void anim_from_here(lv_anim_t *a) { int p; lu_node_t *n = anim_node(a->var, &p); if (n->obj) a->start_value = anim_read(n, p); }
/* The path of LVGL multiplies in 32 bits, a hundred turns with an overshoot do
 * not fit. Same values: ask it for the step alone and multiply here. */
static int32_t curve(const lv_anim_t *a)
{
    enum { ONE = 1024 }; lv_anim_t b = *a; b.start_value = 0; b.end_value = ONE; return a->start_value + (int32_t)((int64_t)lv_anim_path_custom_bezier3(&b) * (a->end_value - a->start_value) >> 10);
}
static int32_t color_path(const lv_anim_t *a)
{
    lv_anim_t b = *a; b.start_value = 0; b.end_value = 256; int32_t t = lv_anim_path_custom_bezier3(&b); t = t < 0 ? 0 : t > 256 ? 256 : t; int32_t v = 0;
    for (int s = 16; s >= 0; s -= 8) { const int32_t x = a->start_value >> s & 255, y = a->end_value >> s & 255; v = v << 8 | (x + (y - x) * t / 256); }
    return v;
}
/* Who owns what a callback starts. The page may be deleted while the callback
 * runs. The one to go back to stays in memory until then, and if it is gone by
 * that time, what follows belongs to nobody. */
static void drop(lu_node_t *n);
lu_node_t *lu_owner(lua_ui_t *ui, lu_node_t *now) { lu_node_t *was = ui->owner; if (was) ++was->waits; ui->owner = now; return was; }
void lu_owner_back(lua_ui_t *ui, lu_node_t *was) { ui->owner = was && was->obj ? was : NULL; if (was) { --was->waits; drop(was); } }
static void push_node(lua_State *L, lu_node_t *n) { lua_rawgeti(L, LUA_REGISTRYINDEX, n->ui->nodes_ref); lua_rawgetp(L, -1, n); lua_remove(L, -2); }
static bool done_now(lu_node_t *n, int ref)
{
    lua_ui_t *ui = n->ui; if (!lua_checkstack(ui->L, 8)) return true;
    lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ref); lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ui->ui_ref); push_node(ui->L, n);
    lu_node_t *owner = lu_owner(ui, n->page); const bool over = lu_run(ui, 2, false); lu_owner_back(ui, owner); return over;
}
static bool left(const lu_node_t *n) { return !n->obj || (n->page && (n->page->leaving || n->page->going)); } /* its page is on the way out: nothing of its own happens any more */
static void anim_done(lv_anim_t *a)
{
    int p; lu_node_t *n = anim_node(a->var, &p); lua_ui_t *ui = n->ui;
    if (ui->fault || ui->closing || left(n)) return;
    if (!lu_later(ui)) done_now(n, (int)(intptr_t)a->user_data);
    else if (lu_wait(ui, LU_WAIT_DONE, (int)(intptr_t)a->user_data, 0, n)) a->user_data = (void *)(intptr_t)LUA_NOREF; /* the entry owns the function now */
}
static void anim_gone(lv_anim_t *a)
{
    int p; lu_node_t *n = anim_node(a->var, &p);
    if (!n->ui->closing) luaL_unref(n->ui->L, LUA_REGISTRYINDEX, (int)(intptr_t)a->user_data);
}
static void set_ease(lua_State *L, int t, lv_anim_t *a, bool is_color)
{
    static const struct { const char *name; int16_t v[4]; } curves[] = {{"linear", {0, 0, 1024, 1024}}, {"in", {430, 0, 1024, 1024}}, {"out", {0, 0, 594, 1024}},
        {"in_out", {430, 0, 594, 1024}}, {"over", {348, 1597, 655, 1024}}};
    int16_t v[4] = {0, 0, 594, 1024}; bool bounce = false, steps = false, linear = false;
    if (field(L, t, "ease")) {
        if (lua_type(L, -1) == LUA_TTABLE) for (int k = 0; k < 4; ++k) { lua_rawgeti(L, -1, k + 1); v[k] = (int16_t)lround(within(L, -1, k & 1 ? "ease" : "ease 的 x1、x2", k & 1 ? -4 : 0, k & 1 ? 4 : 1) * 1024); lua_pop(L, 1); }
        else {
            const char *s = luaL_checkstring(L, -1); unsigned i = 0;
            if (!strcmp(s, "bounce")) bounce = true; else if (!strcmp(s, "step")) steps = true;
            else { for (; i < 5 && strcmp(s, curves[i].name); ++i) {} if (i == 5) luaL_error(L, "ease 不认识 \"%s\"", s); memcpy(v, curves[i].v, sizeof v); linear = i == 0; }
        }
        lua_pop(L, 1);
    }
    lv_anim_set_bezier3_param(a, v[0], v[1], v[2], v[3]);
    lv_anim_set_path_cb(a, is_color ? color_path : bounce ? lv_anim_path_bounce : steps ? lv_anim_path_step : linear ? lv_anim_path_linear : curve);
}
static uint32_t millis(lua_State *L, int t, const char *key, uint32_t fallback)
{
    if (!field(L, t, key)) return fallback;
    const double v = num(L, -1, key); if (v < 0 || v > 600000) luaL_error(L, "%s 要在 0 到 600000 毫秒之间", key);
    lua_pop(L, 1); return (uint32_t)v;
}
static int find_anim(const char *key) { for (int p = 0; p < AP_N; ++p) if (!strcmp(key, anim_names[p])) return p; return -1; }
static void check_anim(lua_State *L, const lu_node_t *n, int p)
{
    if ((p == AP_VALUE || p == AP_ARC_FROM || p == AP_ARC_TO) && n->kind != LU_KIND_ARC) luaL_error(L, "%s 只有 ui.arc 能用", anim_names[p]);
    if (p == AP_FRAME && !n->image_count) luaL_error(L, "这个节点没有多帧");
}
/* Fill one animation from table t. Returns false when no start value was given. */
static bool describe(lua_State *L, lu_node_t *n, int t, int p, int value, lv_anim_t *a)
{
    check_anim(L, n, p);
    const int32_t to = anim_value(L, value, p); int32_t from = 0; bool given = false;
    if (field(L, t, "from")) {
        luaL_checktype(L, -1, LUA_TTABLE);
        if (lua_getfield(L, -1, anim_names[p]) != LUA_TNIL) { from = anim_value(L, lua_gettop(L), p); given = true; }
        lua_pop(L, 2);
    }
    if (!given) from = anim_read(n, p);
    lv_anim_init(a); lv_anim_set_var(a, &n->anim_key[p]); lv_anim_set_exec_cb(a, anim_exec); lv_anim_set_values(a, from, to);
    const uint32_t ms = millis(L, t, "ms", 250); lv_anim_set_duration(a, ms);
    if (field(L, t, "back")) { if (lua_toboolean(L, -1)) lv_anim_set_reverse_duration(a, ms); lua_pop(L, 1); }
    set_ease(L, t, a, p >= AP_COLOR); return given;
}
static bool option(const char *k) { static const char *const o[] = {"ms", "delay", "ease", "loop", "back", "done", "from", "at", "wait"}; for (unsigned i = 0; i < 9; ++i) if (!strcmp(k, o[i])) return true; return false; }
static void animate(lua_State *L, lu_node_t *n, int t)
{
    luaL_checktype(L, t, LUA_TTABLE); luaL_checkstack(L, 12, NULL);
    const uint32_t delay = millis(L, t, "delay", 0), wait = millis(L, t, "wait", 0); uint32_t repeat = 1; bool first = true;
    if (field(L, t, "loop")) { if (lua_isinteger(L, -1)) { const lua_Integer k = lua_tointeger(L, -1); repeat = k < 1 ? 1 : k > 10000 ? 10000 : (uint32_t)k; } else if (lua_toboolean(L, -1)) repeat = LV_ANIM_REPEAT_INFINITE; lua_pop(L, 1); }
    for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
        if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "动画属性要写成 名字=值");
        const char *key = lua_tostring(L, -2); const int p = find_anim(key);
        if (p < 0) { if (option(key)) continue; luaL_error(L, "\"%s\" 不能做动画", key); }
        lu_charge(L, 60); lv_anim_t a; const bool given = describe(L, n, t, p, lua_gettop(L), &a);
        lv_anim_set_repeat_count(&a, repeat); lv_anim_set_repeat_delay(&a, wait); lv_anim_set_delay(&a, delay);
        if (delay) {
            lv_anim_set_early_apply(&a, false);
            if (!given) lv_anim_set_start_cb(&a, anim_from_here);
            else if (!lv_anim_get(&n->anim_key[p], anim_exec)) anim_put(n, p, a.start_value); /* wait in the start pose */
        }
        if (first && field(L, t, "done")) {
            luaL_checktype(L, -1, LUA_TFUNCTION); lv_anim_set_user_data(&a, (void *)(intptr_t)luaL_ref(L, LUA_REGISTRYINDEX));
            lv_anim_set_completed_cb(&a, anim_done); lv_anim_set_deleted_cb(&a, anim_gone);
        }
        first = false; lv_anim_start(&a); fresh(n, p);
    }
    if (first) luaL_error(L, "这段动画没有写要变的属性");
}
static void stop_anims(lu_node_t *n) { for (int p = 0; p < AP_N; ++p) lv_anim_delete(&n->anim_key[p], NULL); }

/* ---- resources with an owner: timers, watches, bindings, timelines ---- */
static lu_res_t *res_new(lua_State *L, uint8_t type, lu_node_t *owner)
{
    lua_ui_t *ui = lu_get(L); lu_res_t *r = lu_alloc(L, sizeof *r); if (owner && owner->kind == LU_KIND_PAGES) owner = owner->current; /* from key(): the page of this moment */
    *r = (lu_res_t){.ui = ui, .type = type, .owner = owner, .id = ++ui->next_id, .ref = LUA_NOREF, .last_ref = LUA_NOREF};
    lu_res_t **p = &ui->res; while (*p) p = &(*p)->next;
    *p = r; if (type == RES_TIMER) ++ui->timers; else if (type != RES_TIMELINE) ++ui->binds;
    return r;
}
static void res_kill(lu_res_t *r)
{
    if (r->dead) return;
    r->dead = true; if (r->timer) lv_timer_delete(r->timer); if (r->timeline) lv_anim_timeline_delete(r->timeline);
    r->timer = NULL; r->timeline = NULL;
    if (r->type == RES_TIMER) --r->ui->timers; else if (r->type != RES_TIMELINE) --r->ui->binds;
}
void lu_sweep(lua_ui_t *ui)
{
    if (ui->walking) return;
    for (lu_res_t **p = &ui->res; *p;) {
        lu_res_t *r = *p; if (!r->dead) { p = &r->next; continue; }
        *p = r->next; if (!ui->closing) { luaL_unref(ui->L, LUA_REGISTRYINDEX, r->ref); luaL_unref(ui->L, LUA_REGISTRYINDEX, r->last_ref); }
        lu_free(ui, r);
    }
}
void lu_drop_all(lua_ui_t *ui) { for (lu_res_t *r = ui->res; r; r = r->next) res_kill(r); lu_sweep(ui); }
void lu_drop_owned(lua_ui_t *ui, const lu_node_t *o) { for (lu_res_t *r = ui->res; r; r = r->next) if (r->owner == o) res_kill(r); lu_sweep(ui); }
void lu_drop_node(lua_ui_t *ui, const lu_node_t *n) { for (lu_res_t *r = ui->res; r; r = r->next) if (r->type == RES_BIND && r->node == n) res_kill(r); lu_sweep(ui); }

static int push_ticket(lua_State *L, uint32_t id) { uint32_t *t = lua_newuserdatauv(L, sizeof *t, 0); *t = id; luaL_setmetatable(L, LU_TICKET_MT); return 1; }
static lu_res_t *ticket(lua_State *L) { const uint32_t id = *(uint32_t *)luaL_checkudata(L, 1, LU_TICKET_MT); for (lu_res_t *r = lu_get(L)->res; r; r = r->next) if (r->id == id && !r->dead) return r; return NULL; }
static int l_stop(lua_State *L) { lu_res_t *r = ticket(L); if (r) { res_kill(r); lu_sweep(lu_get(L)); } return 0; }
static int l_play(lua_State *L)
{
    lu_res_t *r = ticket(L); if (!r || !r->timeline) return luaL_error(L, "时间线已经停掉了");
    lv_anim_timeline_pause(r->timeline); lv_anim_timeline_set_progress(r->timeline, 0); lv_anim_timeline_start(r->timeline); return 0;
}
/* From now on: a full period first, then beat by beat. */
static void tempo(lu_res_t *r) { r->due = lv_tick_get() + r->period; lv_timer_set_period(r->timer, r->period); lv_timer_reset(r->timer); }
static void on_timer(lv_timer_t *t)
{
    lu_res_t *r = lv_timer_get_user_data(t); lua_ui_t *ui = r->ui;
    if (!ui->holder || ui->fault || ui->closing || !lua_checkstack(ui->L, 6)) return;
    if (lu_later(ui)) { lv_timer_ready(t); return; } /* due as soon as the script is free */
    if (!r->once) { /* the next beat counts from when this one was due, not from when it came: lateness does not add up, missed beats are gone */
        const uint32_t now = lv_tick_get(); const int32_t late = (int32_t)(now - r->due); r->due += ((late > 0 ? (uint32_t)late : 0) / r->period + 1) * r->period;
        lv_timer_set_period(t, r->due - now); lv_timer_reset(t);
    }
    lua_rawgeti(ui->L, LUA_REGISTRYINDEX, r->ref); lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ui->ui_ref);
    lu_node_t *owner = lu_owner(ui, r->owner); if (r->once) res_kill(r);
    lu_run(ui, 1, false); lu_owner_back(ui, owner); lu_sweep(ui);
}
static int add_timer(lua_State *L, bool once)
{
    lua_ui_t *ui = lu_get(L); const double ms = num(L, 1, "毫秒"); luaL_checktype(L, 2, LUA_TFUNCTION);
    if (ui->timers >= 16) return luaL_error(L, "定时器最多 16 个");
    lu_res_t *r = res_new(L, RES_TIMER, ui->owner); r->once = once; lua_pushvalue(L, 2); r->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    r->period = (uint32_t)(ms < 50 ? 50 : ms); r->timer = lv_timer_create(on_timer, r->period, r); if (!r->timer) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够"); tempo(r); return push_ticket(L, r->id);
}
/* The end of a method that may have taken long: if the turn is over, the script
 * goes on after it in the next one. Half of its changes are made, so the screen
 * keeps the last picture until it is through. */
static int rested(lua_State *L, int status, lua_KContext results) { (void)L; (void)status; return (int)results; }
static int rest(lua_State *L, int results)
{
    lua_ui_t *ui = lu_get(L); if (!lua_isyieldable(L) || !lu_turn_over(ui)) return results;
    ui->torn = true; return lua_yieldk(L, 0, results, rested);
}
/* The same after describing a node. A long page is many descriptions in a row
 * before the first object is made. Nothing on the screen has changed by it. */
static int breathe(lua_State *L, int results) { return lua_isyieldable(L) && lu_turn_over(lu_get(L)) ? lua_yieldk(L, 0, results, rested) : results; }
static void hold_anim(void *var, bool paused) { lv_anim_t *a = lv_anim_get(var, NULL); if (a) { if (paused) lv_anim_pause(a); else lv_anim_resume(a); } }
void lu_pause(lua_ui_t *ui, bool paused)
{
    for (lu_res_t *r = ui->res; r; r = r->next) {
        if (r->dead) continue;
        if (r->timer) { if (paused) lv_timer_pause(r->timer); else { tempo(r); lv_timer_resume(r->timer); } } /* a full period again, no burst */
        if (r->timeline) hold_anim(r->timeline, paused); /* its own pause would make a loop restart from here */
    }
    lua_State *L = ui->L; if (!lua_checkstack(L, 4)) return;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->nodes_ref); const int t = lua_gettop(L);
    for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
        lu_node_t *n = lua_touserdata(L, -1); for (int p = 0; p < AP_N; ++p) hold_anim(&n->anim_key[p], paused);
        if (n->player && n->obj && !n->halted) ui->host.clips->pause(n->player, paused);
        if (n->pager) { if (paused) lv_timer_pause(n->pager); else lv_timer_resume(n->pager); }
    }
    lua_settop(L, t - 1); if (!paused && ui->busy) lu_hold_new(ui, true); /* these wait for something else */
}
/* Whatever a callback starts, starts when it is over: things meant to move
 * together do, and nobody misses the beginning. */
void lu_hold_new(lua_ui_t *ui, bool hold)
{
    const bool spread = hold || ui->turns; /* else nothing was held */
    for (lu_node_t *n = ui->fresh, *next; n; n = next) {
        next = n->fresh_next; for (int p = 0; spread && p < AP_N; ++p) if (n->fresh >> p & 1) hold_anim(&n->anim_key[p], hold);
        if (spread && n->fresh >> AP_N & 1 && n->obj && !n->halted) ui->host.clips->pause(n->player, hold);
        if (!hold) { n->fresh = 0; n->fresh_next = NULL; }
    }
    if (!hold) ui->fresh = NULL;
    for (lu_res_t *r = ui->res; spread && r; r = r->next) {
        if (r->dead || r->id <= ui->first_id) continue;
        if (r->timeline) hold_anim(r->timeline, hold);
        if (r->timer && !hold) tempo(r);
    }
}
static void fresh_forget(lu_node_t *n)
{
    if (!n->fresh) return;
    for (lu_node_t **p = &n->ui->fresh; *p; p = &(*p)->fresh_next) if (*p == n) { *p = n->fresh_next; break; }
    n->fresh = 0; n->fresh_next = NULL;
}
int lu_after(lua_State *L) { return add_timer(L, true); }
int lu_every(lua_State *L) { return add_timer(L, false); }
int lu_timeline(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); luaL_checktype(L, 1, LUA_TTABLE); const int n = (int)lua_rawlen(L, 1); luaL_argcheck(L, n >= 1 && n <= 64, 1, "要 1 到 64 段");
    /* LVGL points into the nodes. The script may empty its table at once, so the timeline keeps them itself, in one no script can reach. */
    lu_res_t *r = res_new(L, RES_TIMELINE, ui->owner); lua_settop(L, 1); lua_createtable(L, n, 0); const int keep = lua_gettop(L); lua_pushvalue(L, keep); r->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lv_anim_timeline_t *tl = r->timeline = lv_anim_timeline_create(); if (!tl) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够"); /* r is swept with the rest, it holds no timeline */
    lv_anim_t *seen = lu_scratch(L); int k = 0; _Static_assert(LU_SCRATCH >= sizeof *seen * 96, "a timeline has up to 96 steps");
    for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i); const int t = lua_gettop(L); luaL_checktype(L, t, LUA_TTABLE); lua_rawgeti(L, t, 1); lu_node_t *node = live_node(L, -1); lua_rawseti(L, keep, i); const uint32_t at = millis(L, t, "at", 0);
        for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
            if (lua_type(L, -2) != LUA_TSTRING) continue;
            const char *key = lua_tostring(L, -2); const int p = find_anim(key);
            if (p < 0) { if (option(key)) continue; luaL_error(L, "\"%s\" 不能做动画", key); }
            if (k == 96) luaL_error(L, "时间线太长");
            lu_charge(L, 60); lv_anim_t *a = &seen[k]; const bool given = describe(L, node, t, p, lua_gettop(L), a); bool again = false;
            for (int j = k - 1; j >= 0 && !again; --j) if (seen[j].var == a->var) { again = true; if (!given) a->start_value = seen[j].reverse_duration ? seen[j].start_value : seen[j].end_value; }
            lv_anim_set_early_apply(a, !again); lv_anim_timeline_add(tl, at, a); ++k;
        }
        lua_settop(L, t - 1);
    }
    if (field(L, 1, "loop")) { if (lua_toboolean(L, -1)) lv_anim_timeline_set_repeat_count(tl, LV_ANIM_REPEAT_INFINITE); lua_pop(L, 1); }
    lv_anim_timeline_set_repeat_delay(tl, millis(L, 1, "wait", 0)); lv_anim_timeline_set_delay(tl, millis(L, 1, "delay", 0));
    lv_anim_timeline_start(tl); push_ticket(L, r->id); return rest(L, 1);
}

/* ---- bindings ---- */
int lu_bind(lua_State *L)
{
    lua_settop(L, 2); lu_bind_t *b = lua_newuserdatauv(L, sizeof *b, 1); *b = (lu_bind_t){0}; luaL_setmetatable(L, LU_BIND_MT);
    const bool many = lua_type(L, 1) == LUA_TTABLE; const int n = many ? (int)lua_rawlen(L, 1) : 1;
    luaL_argcheck(L, n >= 1 && n <= LU_BIND_PATHS, 1, "一次绑定 1 到 4 个状态");
    for (int i = 0; i < n; ++i) {
        if (many) lua_rawgeti(L, 1, i + 1); else lua_pushvalue(L, 1);
        const char *s = luaL_checkstring(L, -1); const int k = lu_state_find(s); lu_state_check(L, k, s); b->path[b->n++] = (uint8_t)k; lua_pop(L, 1);
    }
    if (!lua_isnoneornil(L, 2)) {
        b->mode = lua_type(L, 2) == LUA_TTABLE ? 1 : 2; if (b->mode == 2) luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2); lua_setiuservalue(L, -2, 1);
    } else if (n > 1) return luaL_error(L, "绑定多个状态时要给一个函数");
    return 1;
}
static bool bind_changed(const lua_ui_t *ui, const lu_bind_t *b) { for (int i = 0; i < b->n; ++i) if (lu_state_changed(ui, b->path[i])) return true; return false; }
/* A new node gets 5 to 30 styles in a row: LVGL refreshes it once at the end. */
static void quiet(lua_ui_t *ui, bool on) { ui->quiet = on; lv_obj_enable_style_refresh(!on); }
/* Push the bound value; bind userdata at index i (absolute). */
static void bind_eval(lua_State *L, int i)
{
    lua_ui_t *ui = lu_get(L); const lu_bind_t *b = lua_touserdata(L, i); lu_charge(L, 20);
    if (!b->mode) { lu_state_push(L, &ui->now, b->path[0]); return; }
    lua_getiuservalue(L, i, 1);
    if (b->mode == 1) {
        lu_state_push(L, &ui->now, b->path[0]);
        if (lua_rawget(L, -2) == LUA_TNIL) { lua_pop(L, 1); lua_pushliteral(L, "_"); lua_rawget(L, -2); }
        lua_remove(L, -2); return;
    }
    for (int k = 0; k < b->n; ++k) lu_state_push(L, &ui->now, b->path[k]);
    /* The script's own code again: its time counts, and what it sets elsewhere must show. */
    const int32_t line = ui->line; const bool native = ui->native, still = ui->quiet; ui->line = 0; if (native) lu_native(L, false); if (still) quiet(ui, false);
    lu_nest(L); lua_call(L, b->n, 1); --ui->nest; ui->line = line; if (native) lu_native(L, true); if (still) quiet(ui, true);
}
int lu_watch(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); const char *s = luaL_checkstring(L, 1); const int k = lu_state_find(s); lu_state_check(L, k, s); luaL_checktype(L, 2, LUA_TFUNCTION);
    lu_res_t *r = res_new(L, RES_WATCH, ui->owner); r->prop = (uint8_t)k; lua_pushvalue(L, 2); r->ref = luaL_ref(L, LUA_REGISTRYINDEX); return push_ticket(L, r->id);
}
static void apply(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s);
/* Runs as the body of co. Every callback in it may take several turns, so this
 * goes on from resource at (its result is not needed); walking keeps the list. */
int lu_refresh(lua_State *L, int status, lua_KContext at)
{
    enum { UPDATE = RES_BIND + 1 }; (void)status; lua_ui_t *ui = lu_get(L); lu_res_t *r = (lu_res_t *)at; lua_settop(L, 0);
    if (r && ui->pass == UPDATE) return 0;
    if (r) r = r->next; else { luaL_checkstack(L, 10, NULL); ui->last_id = ui->next_id; ui->pass = RES_WATCH; r = ui->res; }
    for (;; r = ui->res) {
        for (; r; r = r->next) {
            if (r->dead || r->type != ui->pass || r->id > ui->last_id) continue;
            if (ui->pass == RES_WATCH) {
                if (!lu_state_changed(ui, r->prop)) continue;
                ui->owner = r->owner; lua_rawgeti(L, LUA_REGISTRYINDEX, r->ref); lu_state_push(L, &ui->now, r->prop);
                if (ui->has_old) lu_state_push(L, &ui->old, r->prop); else lua_pushnil(L);
                lua_callk(L, 2, 0, (lua_KContext)r, lu_refresh); continue;
            }
            lua_rawgeti(L, LUA_REGISTRYINDEX, r->ref); if (!bind_changed(ui, lua_touserdata(L, -1))) { lua_settop(L, 0); continue; }
            ui->owner = r->owner; bind_eval(L, 1);
            if (!r->dead && r->node->obj) {
                const bool is_nil = lua_isnil(L, 2);
                if (is_nil) lua_pushlightuserdata(L, r); else lua_pushvalue(L, 2);
                lua_rawgeti(L, LUA_REGISTRYINDEX, r->last_ref);
                if (!lua_rawequal(L, -1, -2)) {
                    lua_pop(L, 1);
                    lua_rawseti(L, LUA_REGISTRYINDEX, r->last_ref);
                    if (!is_nil) apply(L, r->node, r->prop, 2, r->selector);
                }
            }
            lua_settop(L, 0); if (lua_isyieldable(L) && lu_turn_over(ui)) { ui->torn = true; return lua_yieldk(L, 0, (lua_KContext)r, lu_refresh); }
        }
        if (ui->pass++ == RES_BIND) break;
    }
    ui->owner = NULL; lua_rawgeti(L, LUA_REGISTRYINDEX, ui->app_ref); if (lua_getfield(L, -1, "update") == LUA_TNIL) return 0;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_rawgeti(L, LUA_REGISTRYINDEX, ui->now_ref); if (ui->has_old) lua_rawgeti(L, LUA_REGISTRYINDEX, ui->old_ref); else lua_pushnil(L);
    lua_callk(L, 3, 0, (lua_KContext)ui, lu_refresh); return 0;
}
static void add_binding(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s)
{
    if (p == P_ANIM || p == P_PRESSED || (p >= P_ON_LONG && p <= P_ON_TAP) || p == P_START) luaL_error(L, "%s 不能绑定状态", prop_names[p]);
    for (lu_res_t *o = n->ui->res; o; o = o->next) if (!o->dead && o->type == RES_BIND && o->node == n && o->prop == p && o->selector == s) res_kill(o);
    lu_res_t *r = res_new(L, RES_BIND, n->page); r->node = n; r->prop = (uint8_t)p; r->selector = s; lua_pushvalue(L, v); r->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lu_node_t *owner = lu_owner(n->ui, n->page); bind_eval(L, v); lu_owner_back(n->ui, owner); if (!n->obj) luaL_error(L, "绑定的函数把自己这个节点删掉了");
    lua_pushvalue(L, -1); if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushlightuserdata(L, r); } /* luaL_ref(nil) has no slot */
    r->last_ref = luaL_ref(L, LUA_REGISTRYINDEX); if (!lua_isnil(L, -1)) apply(L, n, p, lua_gettop(L), s); lua_pop(L, 1);
}

/* ---- text ---- */
static bool digits_only(const char *s) { return s[strspn(s, "0123456789:.,/%+- ")] == 0; }
static void page_show(lu_node_t *n, int page, int32_t h) { n->page_at = (int16_t)page; lv_obj_set_y(n->label, -page * h); }
static void page_fit(lu_node_t *n);
static void on_page(lv_timer_t *t)
{
    lu_node_t *n = lv_timer_get_user_data(t); ++n->page_at; page_fit(n);
}
static void page_fit(lu_node_t *n)
{
    const int32_t w = lv_obj_get_content_width(n->obj); if (w <= 0) return;
    const lv_font_t *f = lv_obj_get_style_text_font(n->obj, 0);
    const int32_t fh = lv_font_get_line_height(f), gap = lv_obj_get_style_text_line_space(n->obj, 0), lh = fh + gap;
    if (lh <= 0) {
        st(n, LV_STYLE_HEIGHT, fh > 0 ? fh : 0, 0);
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
    st(n, LV_STYLE_HEIGHT, h > 0 ? h : (fh > 0 ? fh : 0), 0);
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
static void wrap_later(lu_node_t *n) { if (!n->unwrapped) { n->unwrapped = true; ++n->ui->unwrapped; } }
static void wrap_text(lu_node_t *n)
{
    n->unwrapped = false; if (!n->raw) return;
    const lv_font_t *f = lv_obj_get_style_text_font(n->obj, 0); const int32_t gap = lv_obj_get_style_text_letter_space(n->obj, 0), room = line_room(n); const size_t len = strlen(n->raw), size = len * 2 + 8;
    char *out = room > 0 && len > 3 && !n->one_line && n->font < LUA_UI_FONT_NUM ? lu_try_alloc(n->ui, size) : NULL; const char *s = n->raw;
    if (out) { const int c = cjk_fill(out, size, n->raw, f, room, gap); if (c > 1 && !(n->lines && !n->page_ms && c > n->lines)) cjk_wrap(out, size, n->raw, f, room, gap); s = out; }
    if (strcmp(lv_label_get_text(n->label), s)) lv_label_set_text(n->label, s);
    lu_free(n->ui, out); if (n->label != n->obj) page_fit(n);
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
        memcpy(raw, s, len); lu_free(n->ui, n->raw); n->raw = raw; lv_label_set_text(n->label, s); wrap_later(n);
        if (n->page_ms && n->lines && !more) { n->page_at = 0; if (n->pager) { lv_timer_delete(n->pager); n->pager = NULL; } }
    }
    lua_pop(L, 1);
}
static void set_font(lua_State *L, lu_node_t *n, int v, lv_style_selector_t s)
{
    lua_ui_t *ui = n->ui; int size = ui->px; lua_ui_font_t kind = LUA_UI_FONT_BODY;
    if (lua_type(L, v) == LUA_TTABLE) {
        if (!field(L, v, "num")) luaL_error(L, "font 写成 \"body\"、\"bold\" 或 { num=像素 }");
        size = px(L, -1, "font.num", 12, 200); lua_pop(L, 1);
        lua_getfield(L, v, "bold"); kind = lua_toboolean(L, -1) ? LUA_UI_FONT_NUM_BOLD : LUA_UI_FONT_NUM; lua_pop(L, 1);
    } else { static const word_t w[] = {{"body", LUA_UI_FONT_BODY}, {"bold", LUA_UI_FONT_BOLD}, {NULL, 0}}; kind = (lua_ui_font_t)word(L, v, "font", w); }
    n->font = (uint8_t)kind; const lv_font_t *f = ui->host.font(ui->host.ctx, kind, size); if (!f) luaL_error(L, "这块固件没有 %d 像素的数字字体", size);
    if (n->label && kind >= LUA_UI_FONT_NUM && n->raw && !digits_only(n->raw)) luaL_error(L, "数字字体只能写数字");
    put(n, LV_STYLE_TEXT_FONT, (lv_style_value_t){.ptr = f}, s, false); if (n->raw) wrap_later(n);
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
static void cells_turn(lu_node_t *n, lv_draw_task_t *t)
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
    show_picture(n, lv_image_get_src(n->obj) ? lv_image_get_src(n->obj) : n->images); if (!n->rig) { resize(n, LV_STYLE_WIDTH, w, 0); resize(n, LV_STYLE_HEIGHT, h, 0); } else move_rig(n->rig);
}
static void set_sprite(lua_State *L, lu_node_t *n, int t)
{
    if (!field(L, t, "pal")) luaL_error(L, "sprite 要写 pal");
    const int pal = lua_gettop(L); luaL_checktype(L, pal, LUA_TTABLE); uint16_t c565[128]; bool used[128] = {0};
    for (lua_pushnil(L); lua_next(L, pal); lua_pop(L, 1)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : ""; if (!k[0] || k[1] || (unsigned char)k[0] > 127) luaL_error(L, "pal 的键要是一个英文字符");
        c565[(int)k[0]] = lv_color_to_u16(lv_color_hex(color(L, lua_gettop(L), "pal"))); used[(int)k[0]] = true;
    }
    const bool many = field(L, t, "frames"); const int src = many ? lua_gettop(L) : t; luaL_checktype(L, src, LUA_TTABLE); const int frames = many ? (int)lua_rawlen(L, src) : 1; luaL_argcheck(L, frames >= 1 && frames <= 32, 1, "要 1 到 32 帧");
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

static void dither(lu_node_t *n);
/* ---- one property ---- */
static void apply(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s)
{
    const char *key = prop_names[p]; lu_charge(L, 12);
    if (luaL_testudata(L, v, LU_BIND_MT)) { add_binding(L, n, p, v, s); return; }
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
    case P_X: st(n, LV_STYLE_X, length(L, v, key, true, false), s); break;
    case P_Y: st(n, LV_STYLE_Y, length(L, v, key, true, false), s); break;
    case P_W: size_of(L, n, v, key, LV_STYLE_WIDTH, LV_STYLE_MAX_WIDTH, s); break;
    case P_H: size_of(L, n, v, key, LV_STYLE_HEIGHT, LV_STYLE_MAX_HEIGHT, s); break;
    case P_MIN_W: limit(L, n, v, key, LV_STYLE_MIN_WIDTH, s); break;
    case P_MAX_W: limit(L, n, v, key, LV_STYLE_MAX_WIDTH, s); break;
    case P_MIN_H: limit(L, n, v, key, LV_STYLE_MIN_HEIGHT, s); break;
    case P_MAX_H: limit(L, n, v, key, LV_STYLE_MAX_HEIGHT, s); break;
    case P_ALIGN: st(n, LV_STYLE_ALIGN, word(L, v, key, aligns), s); break;
    case P_FLEX: lv_obj_set_flex_flow(o, (lv_flex_flow_t)word(L, v, key, flows)); break;
    case P_JUSTIFY: st(n, LV_STYLE_FLEX_MAIN_PLACE, word(L, v, key, places), s); break;
    case P_ITEMS: { const int k = word(L, v, key, places); st(n, LV_STYLE_FLEX_CROSS_PLACE, k, s); st(n, LV_STYLE_FLEX_TRACK_PLACE, k, s); break; }
    case P_GAP: q[0] = px(L, v, key, -200, 1000); st(n, LV_STYLE_PAD_ROW, q[0], s); st(n, LV_STYLE_PAD_COLUMN, q[0], s); break;
    case P_GROW: st(n, LV_STYLE_FLEX_GROW, px(L, v, key, 0, 100), s); break;
    case P_FLOAT: lv_obj_set_flag(o, LV_OBJ_FLAG_IGNORE_LAYOUT, lua_toboolean(L, v)); break;
    case P_PAD: four(L, v, key, q, 0); st(n, LV_STYLE_PAD_TOP, q[0], s); st(n, LV_STYLE_PAD_RIGHT, q[1], s); st(n, LV_STYLE_PAD_BOTTOM, q[2], s); st(n, LV_STYLE_PAD_LEFT, q[3], s); break;
    case P_MARGIN: four(L, v, key, q, -1000); st(n, LV_STYLE_MARGIN_TOP, q[0], s); st(n, LV_STYLE_MARGIN_RIGHT, q[1], s); st(n, LV_STYLE_MARGIN_BOTTOM, q[2], s); st(n, LV_STYLE_MARGIN_LEFT, q[3], s); break;
    case P_SCROLL:
        if (n->kind == LU_KIND_TEXT) { if (lua_toboolean(L, v)) { n->one_line = true; lv_label_set_long_mode(n->label, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR); } break; }
        { static const word_t d[] = {{"x", LV_DIR_HOR}, {"y", LV_DIR_VER}, {"none", LV_DIR_NONE}, {NULL, 0}}; const int k = word(L, v, key, d); lv_obj_set_scroll_dir(o, (lv_dir_t)k); n->slides = k != LV_DIR_NONE; }
        /* LVGL looks for the scroll box from the object under the finger upwards, so the box itself has to be one. The finger is its until it lifts. */
        lv_obj_set_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK, n->slides); lv_obj_set_flag(o, LV_OBJ_FLAG_CLICKABLE, n->slides || n->taps);
        break;
    case P_CLIP: st(n, LV_STYLE_CLIP_CORNER, lua_toboolean(L, v), s); break;
    case P_OVERFLOW: n->spill = (int16_t)(lua_type(L, v) == LUA_TNUMBER ? px(L, v, key, 0, 400) : lua_toboolean(L, v) ? 24 : 0); lv_obj_set_flag(o, LV_OBJ_FLAG_OVERFLOW_VISIBLE, n->spill > 0); lv_obj_refresh_ext_draw_size(o); break;
    case P_HIDDEN: if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) != (bool)lua_toboolean(L, v)) { lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, lua_toboolean(L, v)); lu_focus_dirty(n->ui); } break;
    case P_BG:
        if (lua_type(L, v) == LUA_TTABLE) {
            const int c = (int)lua_rawlen(L, v); if (c < 2 || c > LV_GRADIENT_MAX_STOPS) luaL_error(L, "渐变要 2 到 %d 个颜色", LV_GRADIENT_MAX_STOPS);
            lv_grad_dsc_t **own = &n->grad[s != 0]; if (!*own) *own = lu_alloc(L, sizeof **own); else st(n, LV_STYLE_BG_GRAD, 0, s);
            lv_grad_dsc_t *g = *own; memset(g, 0, sizeof *g); g->stops_count = (uint8_t)c; g->dir = LV_GRAD_DIR_VER; if (field(L, v, "dir")) { g->dir = (lv_grad_dir_t)word(L, lua_gettop(L), "dir", dirs); lua_pop(L, 1); }
            const bool at = field(L, v, "stops"); if (at) luaL_checktype(L, -1, LUA_TTABLE);
            for (int i = 0; i < c; ++i) { lua_rawgeti(L, v, i + 1); g->stops[i].color = lv_color_hex(color(L, lua_gettop(L), key)); g->stops[i].opa = 255; lua_pop(L, 1); g->stops[i].frac = (uint8_t)(255 * i / (c - 1)); if (at) { lua_rawgeti(L, -1, i + 1); g->stops[i].frac = (uint8_t)unit(L, lua_gettop(L), "stops", 255); lua_pop(L, 1); } }
            if (at) lua_pop(L, 1);
            put(n, LV_STYLE_BG_GRAD, (lv_style_value_t){.ptr = g}, s, false); if (n->tile && !s) { lv_obj_remove_local_style_prop(o, LV_STYLE_BG_IMAGE_SRC, 0); lv_image_cache_drop(n->tile); lu_free(n->ui, n->tile); n->tile = NULL; dither(n); } stc(n, LV_STYLE_BG_COLOR, (uint32_t)rgb(g->stops[0].color), s);
        } else { const uint32_t c = color(L, v, key); if (n->grad[s != 0] && has(n, LV_STYLE_BG_GRAD, s)) { lv_obj_remove_local_style_prop(o, LV_STYLE_BG_GRAD, s); if (!s) lv_obj_remove_local_style_prop(o, LV_STYLE_BG_IMAGE_SRC, 0); }
            stc(n, LV_STYLE_BG_COLOR, c, s); }
        if (!has(n, LV_STYLE_BG_OPA, s) && (!s || !lv_obj_get_style_bg_opa(o, 0))) st(n, LV_STYLE_BG_OPA, 255, s);
        break;
    case P_BG_OPA: st(n, LV_STYLE_BG_OPA, unit(L, v, key, 255), s); break;
    case P_OPA: st(n, LV_STYLE_OPA, unit(L, v, key, 255), s); break;
    case P_RADIUS: st(n, LV_STYLE_RADIUS, lua_type(L, v) == LUA_TSTRING && !strcmp(lua_tostring(L, v), "full") ? ROUND : radius(px(L, v, key, 0, FAR)), s); break;
    case P_BORDER:
        if (lua_type(L, v) != LUA_TTABLE) { st(n, LV_STYLE_BORDER_WIDTH, px(L, v, key, 0, 200), s); break; }
        if (field(L, v, "width")) { st(n, LV_STYLE_BORDER_WIDTH, px(L, -1, key, 0, 200), s); lua_pop(L, 1); } else st(n, LV_STYLE_BORDER_WIDTH, 1, s);
        if (field(L, v, "color")) { stc(n, LV_STYLE_BORDER_COLOR, color(L, lua_gettop(L), key), s); lua_pop(L, 1); }
        if (field(L, v, "opa")) { st(n, LV_STYLE_BORDER_OPA, unit(L, -1, key, 255), s); lua_pop(L, 1); }
        if (field(L, v, "side")) { st(n, LV_STYLE_BORDER_SIDE, word(L, lua_gettop(L), "side", sides), s); lua_pop(L, 1); }
        break;
    case P_SHADOW:
        luaL_checktype(L, v, LUA_TTABLE); st(n, LV_STYLE_SHADOW_OPA, 64, s); lv_obj_add_flag(o, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS); /* on_draw() */
        if (field(L, v, "size")) { st(n, LV_STYLE_SHADOW_WIDTH, px(L, -1, "shadow.size", 0, 100), s); lua_pop(L, 1); }
        if (field(L, v, "color")) { stc(n, LV_STYLE_SHADOW_COLOR, color(L, lua_gettop(L), key), s); lua_pop(L, 1); }
        if (field(L, v, "opa")) { st(n, LV_STYLE_SHADOW_OPA, unit(L, -1, key, 255), s); lua_pop(L, 1); }
        if (field(L, v, "x")) { st(n, LV_STYLE_SHADOW_OFFSET_X, px(L, -1, "shadow.x", -200, 200), s); lua_pop(L, 1); }
        if (field(L, v, "y")) { st(n, LV_STYLE_SHADOW_OFFSET_Y, px(L, -1, "shadow.y", -200, 200), s); lua_pop(L, 1); }
        if (field(L, v, "spread")) { st(n, LV_STYLE_SHADOW_SPREAD, px(L, -1, "shadow.spread", -100, 100), s); lua_pop(L, 1); }
        break;
    case P_DX: st(n, LV_STYLE_TRANSLATE_X, px(L, v, key, -FAR, FAR), s); break;
    case P_DY: st(n, LV_STYLE_TRANSLATE_Y, px(L, v, key, -FAR, FAR), s); break;
    case P_ROTATE: if (s) st(n, LV_STYLE_TRANSFORM_ROTATION, anim_value(L, v, AP_ROTATE), s); else anim_put(n, AP_ROTATE, anim_value(L, v, AP_ROTATE)); break;
    case P_SCALE:
        if (s) { q[0] = anim_value(L, v, AP_SCALE); st(n, LV_STYLE_TRANSFORM_SCALE_X, q[0], s); st(n, LV_STYLE_TRANSFORM_SCALE_Y, q[0], s); st(n, LV_STYLE_TRANSFORM_PIVOT_X, LV_PCT(50), s); st(n, LV_STYLE_TRANSFORM_PIVOT_Y, LV_PCT(50), s); }
        else anim_put(n, AP_SCALE, anim_value(L, v, AP_SCALE));
        break;
    case P_SCALE_X: anim_put(n, AP_SCALE_X, anim_value(L, v, AP_SCALE_X)); break;
    case P_SCALE_Y: anim_put(n, AP_SCALE_Y, anim_value(L, v, AP_SCALE_Y)); break;
    case P_PIVOT:
        luaL_checktype(L, v, LUA_TTABLE); lua_rawgeti(L, v, 1); lua_rawgeti(L, v, 2); n->pivot_x = (int16_t)lround(within(L, -2, key, -10, 10) * 100); n->pivot_y = (int16_t)lround(within(L, -1, key, -10, 10) * 100); q[0] = LV_PCT((int32_t)n->pivot_x); q[1] = LV_PCT((int32_t)n->pivot_y); lua_pop(L, 2); if (posed(n)) { move_rig(n); break; }
        if (is_image(n)) { shrink(n); lv_image_set_pivot(o, q[0], q[1]); rescale(n); } else { st(n, LV_STYLE_TRANSFORM_PIVOT_X, q[0], s); st(n, LV_STYLE_TRANSFORM_PIVOT_Y, q[1], s); }
        break;
    case P_COLOR: stc(n, color_prop(n), color(L, v, key), s | color_part(n)); if (is_image(n)) st(n, LV_STYLE_IMAGE_RECOLOR_OPA, 255, s); break;
    case P_FILL: case P_STROKE: if (n->kind != LU_KIND_SHAPE) luaL_error(L, "%s 只有 ui.shape 能用", key); stc(n, LV_STYLE_IMAGE_RECOLOR, color(L, v, key), s); st(n, LV_STYLE_IMAGE_RECOLOR_OPA, 255, s); break;
    case P_TINT: stc(n, LV_STYLE_IMAGE_RECOLOR, color(L, v, key), s); if (!has(n, LV_STYLE_IMAGE_RECOLOR_OPA, s)) st(n, LV_STYLE_IMAGE_RECOLOR_OPA, 255, s); break;
    case P_TINT_OPA: st(n, LV_STYLE_IMAGE_RECOLOR_OPA, unit(L, v, key, 255), s); break;
    case P_FONT: set_font(L, n, v, s); break;
    case P_TEXT_ALIGN: st(n, LV_STYLE_TEXT_ALIGN, word(L, v, key, text_aligns), s); break;
    case P_LINE_GAP: st(n, LV_STYLE_TEXT_LINE_SPACE, px(L, v, key, -100, 400), s); if (!s && n->label && n->label != n->obj && n->raw) wrap_later(n); break;
    case P_LETTER: st(n, LV_STYLE_TEXT_LETTER_SPACE, px(L, v, key, -50, 200), s); break;
    case P_LINES: n->lines = (int16_t)px(L, v, key, 1, 20); break;
    case P_PAGE_MS: n->page_ms = (int16_t)px(L, v, key, 500, 30000); break;
    case P_SIZE: if (n->kind != LU_KIND_ICON) luaL_error(L, "size 只给 ui.icon 用"); n->size = (int16_t)px(L, v, key, 8, 200); break;
    case P_THICK:
        q[0] = (int32_t)lround(within(L, v, key, 0, 200) * 10); if (q[0] < 1) q[0] = 1;
        if (n->kind == LU_KIND_ARC) { st(n, LV_STYLE_ARC_WIDTH, (q[0] + 5) / 10, 0); st(n, LV_STYLE_ARC_WIDTH, (q[0] + 5) / 10, LV_PART_INDICATOR); }
        else if (n->kind == LU_KIND_LINE) st(n, LV_STYLE_LINE_WIDTH, (q[0] + 5) / 10, 0); else n->thick = (int16_t)q[0];
        break;
    case P_ROUND: q[0] = lua_toboolean(L, v); if (n->kind == LU_KIND_ARC) { st(n, LV_STYLE_ARC_ROUNDED, q[0], 0); st(n, LV_STYLE_ARC_ROUNDED, q[0], LV_PART_INDICATOR); } else st(n, LV_STYLE_LINE_ROUNDED, q[0], 0); break;
    case P_DASH: luaL_checktype(L, v, LUA_TTABLE); lua_rawgeti(L, v, 1); lua_rawgeti(L, v, 2); st(n, LV_STYLE_LINE_DASH_WIDTH, px(L, -2, key, 0, 1000), 0); st(n, LV_STYLE_LINE_DASH_GAP, px(L, -1, key, 0, 1000), 0); lua_pop(L, 2); break;
    case P_TRACK: stc(n, LV_STYLE_ARC_COLOR, color(L, v, key), 0); st(n, LV_STYLE_ARC_OPA, 255, 0); break;
    case P_FROM: case P_TO: case P_VALUE: q[0] = p == P_FROM ? AP_ARC_FROM : p == P_TO ? AP_ARC_TO : AP_VALUE; check_anim(L, n, q[0]); anim_put(n, q[0], anim_value(L, v, q[0])); break;
    case P_VIEW: luaL_checktype(L, v, LUA_TTABLE); lua_rawgeti(L, v, 1); lua_rawgeti(L, v, 2); n->view_w = (int16_t)px(L, -2, key, 1, WIDE); n->view_h = (int16_t)px(L, -1, key, 1, WIDE); lua_pop(L, 2); break;
    case P_PX: if (n->kind != LU_KIND_SPRITE) luaL_error(L, "px 只给 ui.sprite 用"); n->sprite_px = (int16_t)px(L, v, key, 1, 32); size_cells(n); break;
    case P_FRAME: q[0] = px(L, v, key, -10000, 10000); if (n->image_count) show_frame(n, q[0]); else n->frame = q[0]; break;
    case P_FPS: break; /* started in finish() */
    case P_PAL: case P_FRAMES: if (n->kind != LU_KIND_SPRITE) luaL_error(L, "%s 只给 ui.sprite 用", key); break;
    case P_POINTS: {
        if (n->kind != LU_KIND_LINE) luaL_error(L, "points 只给 ui.line 用");
        luaL_checktype(L, v, LUA_TTABLE); const int c = (int)lua_rawlen(L, v) / 2; if (c < 2 || c > 128) luaL_error(L, "points 要 2 到 128 个点");
        for (int i = 0; i < c * 2; ++i) { lua_rawgeti(L, v, i + 1); within(L, -1, key, -FAR, FAR); lua_pop(L, 1); }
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
        for (lua_pushnil(L); lua_next(L, v); lua_pop(L, 1)) { const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?"; const int i = find_prop(k); if (i < 0) luaL_error(L, "不认识的属性 \"%s\"", k); apply(L, n, i, lua_gettop(L), LV_STATE_PRESSED); }
        n->taps = true; lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE); break;
    case P_D: case P_TEXT: content(L, n, v); break;
    case P_ANIM:
        luaL_checktype(L, v, LUA_TTABLE); q[0] = (int32_t)lua_rawlen(L, v); if (!q[0]) { animate(L, n, v); break; }
        for (int i = 1; i <= q[0]; ++i) { lua_rawgeti(L, v, i); animate(L, n, lua_gettop(L)); lua_pop(L, 1); }
        break;
    case P_PLAY: case P_LOOP: if (n->kind != LU_KIND_CLIP) luaL_error(L, "%s 只给 ui.clip 用", key); break; /* read in build() */
    case P_START: break;
    default: luaL_error(L, "属性 \"%s\" 还没实现", key);
    }
}

/* RGB565 shows bands in a large gradient. Draw it as a repeated strip with
 * an 8x8 ordered dither: 16 pixels across the gradient, full size along it. */
static void dither(lu_node_t *n)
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
    lv_image_cache_drop(im); put(n, LV_STYLE_BG_IMAGE_SRC, (lv_style_value_t){.ptr = im}, 0, false); st(n, LV_STYLE_BG_IMAGE_TILED, 1, 0);
    st(n, LV_STYLE_BG_IMAGE_OPA, has(n, LV_STYLE_BG_OPA, 0) ? lv_obj_get_style_bg_opa(n->obj, 0) : 255, 0);
    if (n->tile) { lv_image_cache_drop(n->tile); lu_free(n->ui, n->tile); } n->tile = im;
}

/* ---- events ---- */
static void drop(lu_node_t *n);
static void on_delete(lu_node_t *n)
{
    lua_ui_t *ui = n->ui; stop_anims(n); if (n->pager) lv_timer_delete(n->pager);
    n->pager = NULL; n->obj = n->label = NULL; n->current = NULL; lu_drop_node(ui, n); if (n->is_page) lu_drop_owned(ui, n);
    if (n->kind != LU_KIND_LINE && n->kind != LU_KIND_SPRITE) for (int i = 0; n->data && i < n->image_count; ++i) lv_image_cache_drop(&n->images[i]);
    if (n->tile) lv_image_cache_drop(n->tile);
    if (n->unwrapped && ui->unwrapped) --ui->unwrapped;
    lu_free(ui, n->tile); lu_free(ui, n->raw); n->tile = NULL; n->raw = NULL;
    lu_free(ui, n->data); lu_free(ui, n->grad[0]); lu_free(ui, n->grad[1]); n->data = NULL; n->grad[0] = n->grad[1] = NULL; n->images = NULL; n->image_count = 0; ui->graphics -= n->charge; n->charge = 0; --ui->nodes;
    if (ui->touch == n) ui->touch = NULL;
    if (ui->held == n) { ui->held = NULL; ui->late = n; }
    lu_focus_on_delete(ui, n);
    fresh_forget(n); if (ui->owner == n) ui->owner = NULL; if (ui->job.owner == n) ui->job.owner = NULL;
    drop(n);
}
static void forget(lu_node_t *n)
{
    lua_ui_t *ui = n->ui;
    for (int i = 0; i < LU_EV_N; ++i) { luaL_unref(ui->L, LUA_REGISTRYINDEX, n->cb[i]); n->cb[i] = LUA_NOREF; }
    luaL_unref(ui->L, LUA_REGISTRYINDEX, n->page_ref); n->page_ref = LUA_NOREF;
    if (lua_checkstack(ui->L, 3)) { lua_rawgeti(ui->L, LUA_REGISTRYINDEX, ui->nodes_ref); lua_pushnil(ui->L); lua_rawsetp(ui->L, -2, n); lua_pop(ui->L, 1); }
}
/* A removed node goes when nobody has to tell the script about it any more. */
static void drop(lu_node_t *n) { if (!n->obj && !n->waits && n->ui->late != n && !n->ui->closing) forget(n); }
static int post_name(lua_State *L) { return lu_post(L, 1); }
static bool fire(lu_node_t *n, int e)
{
    lua_ui_t *ui = n->ui; lua_State *L = ui->L; if (n->cb[e] == LUA_NOREF || !lua_checkstack(L, 8)) return true;
    const int top = lua_gettop(L); push_node(L, n); /* keeps n alive if the callback removes it */
    lua_rawgeti(L, LUA_REGISTRYINDEX, n->cb[e]); lu_node_t *owner = lu_owner(ui, n->obj ? n->page : NULL); ui->pressed = true; bool over; /* a removed node: that page may be gone too */
    if (lua_type(L, -1) == LUA_TSTRING) { lua_pushcfunction(L, post_name); lua_insert(L, -2); over = lu_run(ui, 1, true); }
    else { lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_pushvalue(L, top + 1); over = lu_run(ui, 2, true); }
    ui->pressed = false; lu_owner_back(ui, owner); lua_settop(L, top); return over;
}
void lu_heard(lua_ui_t *ui) { if (!ui->held && !ui->job.heard && (!ui->keys || ui->mic_focus)) { ui->mic = 0; ui->mic_focus = false; } } /* its choice stands; another release may still be half told */
void lu_late(lua_ui_t *ui)
{
    lu_node_t *n = ui->late; if (!n) return;
    ui->late = NULL; const bool heard = !ui->fault && n->cb[LU_EV_RELEASE] != LUA_NOREF;
    if (heard && !fire(n, LU_EV_RELEASE)) ui->job.heard = true;
    else if (heard) { if (!ui->keys || ui->mic_focus) { ui->mic = 0; ui->mic_focus = false; } }
    else if (!ui->keys || ui->mic_focus) lu_mic_off(ui); /* nobody wrote what a release means: close it */
    drop(n);
}
/* Press, long and release come as a set: who did not hear the first does not hear the others. */
static bool in_set(const lu_node_t *n) { return n->cb[LU_EV_PRESS] != LUA_NOREF || n->cb[LU_EV_RELEASE] != LUA_NOREF; }
static void node_now(lu_node_t *n, int e)
{
    lua_ui_t *ui = n->ui; if (ui->held != n && (e == LU_EV_RELEASE || (e == LU_EV_LONG && in_set(n)))) return;
    if (e == LU_EV_PRESS) { ui->press = lu_gens(&ui->now); ui->held = n; } else if (e == LU_EV_RELEASE) ui->held = NULL;
    const bool heard = n->cb[LU_EV_RELEASE] != LUA_NOREF, over = fire(n, e); if (e != LU_EV_RELEASE) return;
    if (!over) ui->job.heard = true; else if (heard) lu_heard(ui); else if (!ui->held && (!ui->keys || ui->mic_focus)) lu_mic_off(ui); /* nobody wrote what a release means: close it */
}
void lu_node_key_event(lu_node_t *n, int e) { node_now(n, e); }

/* ---- while a callback is half done ---- */
/* Hanging up or letting go of the talk button need not wait when no script code
 * is involved and nothing before it could still post an action. */
static bool at_once(const lu_node_t *n, int e)
{
    lua_ui_t *ui = n->ui; if (ui->late || (ui->busy && ui->job.gesture)) return false;
    for (int i = 0; i < ui->wait_n; ++i) if (ui->waits[(ui->wait_at + i) % LU_WAITS].what != LU_WAIT_DONE) return false;
    if (n->cb[e] == LUA_NOREF) return true;
    if (!lua_checkstack(ui->L, 2)) return false;
    const bool plain = lua_rawgeti(ui->L, LUA_REGISTRYINDEX, n->cb[e]) == LUA_TSTRING; lua_pop(ui->L, 1); return plain;
}
bool lu_wait(lua_ui_t *ui, int what, int a, int b, lu_node_t *n)
{
    const int room = what == LU_WAIT_DONE ? LU_WAITS - LU_WAITS_HANDS : LU_WAITS; if (n) ++n->waits;
    while (ui->wait_n >= room && !ui->fault) lu_step(ui); /* full: catch up here and now rather than lose one */
    if (ui->fault) { if (n) { --n->waits; drop(n); } return false; }
    lu_wait_t *w = &ui->waits[(ui->wait_at + ui->wait_n++) % LU_WAITS]; *w = (lu_wait_t){.what = (uint8_t)what, .n = n};
    if (what == LU_WAIT_DONE) w->fn = a; else { w->key = (uint8_t)a; w->event = (uint8_t)b; }
    lv_timer_resume(ui->worker); return true;
}
void lu_next(lua_ui_t *ui)
{
    const lu_wait_t w = ui->waits[ui->wait_at]; ui->wait_at = (uint8_t)((ui->wait_at + 1) % LU_WAITS); --ui->wait_n;
    if (w.what == LU_WAIT_KEY) { lu_key(ui, w.key, w.event); return; }
    lu_node_t *n = w.n;
    if (w.what == LU_WAIT_DONE) { if (!left(n)) done_now(n, w.fn); luaL_unref(ui->L, LUA_REGISTRYINDEX, w.fn); }
    else if (left(n) && w.what == LU_EV_PRESS) ui->press = lu_gens(&ui->now); /* the page went before the script heard of the press: no press, no release */
    else node_now(n, w.what); /* a tap counts, the button was there when the finger met it */
    --n->waits; drop(n);
}
void lu_cut(lua_ui_t *ui)
{
    lu_wait_t keep[LU_WAITS]; int k = 0;
    for (int i = 0; i < ui->wait_n; ++i) {
        const lu_wait_t w = ui->waits[(ui->wait_at + i) % LU_WAITS]; if (w.what == LU_WAIT_DONE) { keep[k++] = w; continue; }
        if (!w.n) continue;
        if (w.n->obj) lv_obj_remove_state(w.n->obj, LV_STATE_PRESSED);
        --w.n->waits; drop(w.n);
    }
    memcpy(ui->waits, keep, sizeof keep[0] * (size_t)k); ui->wait_at = 0; ui->wait_n = (uint8_t)k; ui->touch = NULL; lu_focus_release_held(ui);
    if (ui->held) { if (at_once(ui->held, LU_EV_RELEASE)) node_now(ui->held, LU_EV_RELEASE); else lu_wait(ui, LU_EV_RELEASE, 0, 0, ui->held); }
    for (int i = 0; i < LUA_UI_KEYS; ++i) if (ui->keys >> i & 1) lu_wait(ui, LU_WAIT_KEY, i, LUA_UI_KEY_RELEASE, NULL);
}
/* A blurred corner takes (blur + radius)^2 * 2 bytes from LVGL's heap for each
 * draw. LVGL halts when that fails, so a big round thing gets a thinner blur
 * and a huge one gets no shadow. The radius here depends on the final size. */
static void on_draw(lv_event_t *ev)
{
    lv_draw_task_t *t = lv_event_get_draw_task(ev); if (!t) return;
    lu_node_t *n = lv_event_get_user_data(ev); if (n->kind == LU_KIND_SPRITE && n->data && lv_draw_task_get_type(t) == LV_DRAW_TASK_TYPE_IMAGE) cells_turn(n, t);
    if (lv_draw_task_get_type(t) != LV_DRAW_TASK_TYPE_BOX_SHADOW) return;
    lv_draw_box_shadow_dsc_t *d = lv_draw_task_get_draw_dsc(t); lv_area_t a; lv_obj_get_coords(lv_event_get_target_obj(ev), &a);
    const int32_t w = lv_area_get_width(&a), h = lv_area_get_height(&a), side = LV_MAX(0, LV_MIN(w, h) + 2 * d->spread), r = LV_MIN(d->radius, side / 2);
    if (r + d->width <= CORNER) return;
    if (r > CORNER - 8) d->ofs_x = 1 << 24; /* off the clip area: LVGL returns before it allocates */ else d->width = CORNER - r;
}
/* A turned, resized or corner-clipped node is drawn on a buffer of its own that
 * covers the node before the transform: a tall page shown small takes megabytes.
 * LVGL waits for that memory in an endless loop. So ask first, for all buffers
 * this one is nested in as well, and leave the node out when there is none. */
static bool layer_fits(const lv_layer_t *layer, uint64_t bytes)
{
    for (const lv_layer_t *l = layer; l && !l->draw_buf; l = l->parent) bytes += (uint64_t)lv_area_get_height(&l->buf_area) * lv_draw_buf_width_to_stride(lv_area_get_width(&l->buf_area), l->color_format);
    if (!bytes) return true;
    enum { WIDTH = 1024, SPARE = 4 }; /* rows; LVGL also needs a little for the drawing itself */
    const uint64_t rows = bytes / (WIDTH * 4) + SPARE; if (rows > UINT16_MAX) return false;
    lv_draw_buf_t *b = lv_draw_buf_create(WIDTH, (uint32_t)rows, LV_COLOR_FORMAT_ARGB8888, 0); if (!b) return false;
    lv_draw_buf_destroy(b); return true;
}
static void on_main(lv_event_t *ev)
{
    lu_node_t *n = lv_event_get_user_data(ev); lv_obj_t *o = n->obj; lv_layer_t *layer = lv_event_get_layer(ev); if (lv_event_get_target(ev) != o || !layer) return;
    const bool flat = lv_obj_get_style_transform_scale_x(o, 0) <= 1 || lv_obj_get_style_transform_scale_y(o, 0) <= 1; /* 1/256 stands for 0: nothing to see */
    uint64_t corners = 0; lv_area_t a; lv_obj_get_coords(o, &a);
    if (lv_obj_get_style_clip_corner(o, 0)) { const int32_t r = LV_MIN(lv_obj_get_style_radius(o, 0), LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a)) / 2); if (r > 0 && lv_area_intersect(&a, &a, &layer->_clip_area)) corners = (uint64_t)lv_area_get_width(&a) * (uint32_t)LV_MIN(r, lv_area_get_height(&a)) * 4; }
    if (!flat && layer_fits(layer, corners)) return;
    layer->_clip_area = (lv_area_t){0, 0, -1, -1}; lv_event_stop_processing(ev); /* no background, no children: LVGL takes no buffer for a layer nothing was drawn on */
    if (flat || n->told || !n->ui->host.log) return;
    char line[200]; n->told = true; snprintf(line, sizeof line, "%s:%d: 转动、缩放或圆角裁剪要的画面内存放不下，这个节点先不画", n->ui->file, (int)n->line); n->ui->host.log(n->ui->host.ctx, line);
}
static void on_event(lv_event_t *ev)
{
    lu_node_t *n = lv_event_get_user_data(ev); const lv_event_code_t c = lv_event_get_code(ev);
    if (lv_event_get_target(ev) != n->obj) return;
    if (c == LV_EVENT_DELETE) { on_delete(n); return; }
    if (c == LV_EVENT_DRAW_TASK_ADDED) { on_draw(ev); return; }
    if (c == LV_EVENT_REFR_EXT_DRAW_SIZE) { if (n->kind == LU_KIND_SPRITE) lv_event_set_ext_draw_size(ev, *(int32_t *)lv_event_get_param(ev) + 1); /* LVGL rounds the corners of a turned image */ if (n->spill > 0) lv_event_set_ext_draw_size(ev, n->spill); return; }
    lua_ui_t *ui = n->ui; if (ui->fault || ui->closing || (n->page && n->page->leaving)) return;
    if (!ui->host.touch) return;
    /* LVGL also counts a long press for, and releases, whatever the finger slid onto or what came to light under it. Nobody pressed that. */
    const bool ends = c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST;
    if (c == LV_EVENT_PRESSED) ui->touch = n; else if ((ends || c == LV_EVENT_LONG_PRESSED) && ui->touch != n) return;
    if (ends) ui->touch = NULL;
    if (n->slides && !n->taps && (c == LV_EVENT_CLICKED || c == LV_EVENT_SHORT_CLICKED || c == LV_EVENT_LONG_PRESSED)) { /* not a scroll after all: the tap is for what the box lies in, never for what lies behind it */
        lv_obj_t *o = n->obj; while (n && !n->taps) { o = lv_obj_get_parent(o); n = o && o != ui->holder ? lv_obj_get_user_data(o) : NULL; }
        if (!n) return;
    }
    int e;
    switch (c) {
    case LV_EVENT_SIZE_CHANGED:
        if (n->label && n->label != n->obj && !n->unwrapped) { const int32_t w = lv_obj_get_width(n->obj); if (w != n->view_w) { n->view_w = (int16_t)w; wrap_later(n); } page_fit(n); }
        if (n->grad[0]) dither(n);
        if (n->taps) { const int32_t need = ui->h >= 400 ? 64 : 44, w = lv_obj_get_width(n->obj), h = lv_obj_get_height(n->obj), low = w < h ? w : h; lv_obj_set_ext_click_area(n->obj, low < need ? (need - low + 1) / 2 : 0); }
        return;
    case LV_EVENT_PRESSED: e = LU_EV_PRESS; break;
    case LV_EVENT_CLICKED: if (n->cb[LU_EV_LONG] != LUA_NOREF) return; e = LU_EV_TAP; break;
    case LV_EVENT_SHORT_CLICKED: if (n->cb[LU_EV_LONG] == LUA_NOREF) return; e = LU_EV_TAP; break;
    case LV_EVENT_LONG_PRESSED: e = LU_EV_LONG; break;
    case LV_EVENT_RELEASED: case LV_EVENT_PRESS_LOST: e = LU_EV_RELEASE; break;
    default: return;
    }
    if ((e == LU_EV_TAP || e == LU_EV_LONG) && n->cb[e] == LUA_NOREF) return;
    if (lu_later(ui) && !at_once(n, e)) lu_wait(ui, e, 0, 0, n); else node_now(n, e);
}

/* ---- build ---- */
static lu_node_t *new_node(lua_State *L, uint8_t kind)
{
    lu_node_t *n = lua_newuserdatauv(L, sizeof *n, 1); memset(n, 0, sizeof *n); n->ui = lu_get(L); n->kind = kind; n->scale_x = n->scale_y = 256; n->arc_to = 3600; n->pivot_x = n->pivot_y = 50; n->page_ref = LUA_NOREF;
    for (int i = 0; i < AP_N; ++i) n->anim_key[i] = (uint8_t)i;
    for (int i = 0; i < LU_EV_N; ++i) n->cb[i] = LUA_NOREF;
    luaL_setmetatable(L, LU_NODE_MT); return n;
}
static int l_make(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); lua_settop(L, 1); lu_charge(L, 10); lua_Debug d; const bool at = lua_getstack(L, 1, &d) && lua_getinfo(L, "l", &d);
    lu_node_t *n = new_node(L, (uint8_t)lua_tointeger(L, lua_upvalueindex(1))); n->line = at && d.currentline > 0 ? d.currentline : 0;
    lua_pushvalue(L, 1); lua_setiuservalue(L, -2, 1); return breathe(L, 1);
}
static bool has_content(const lu_node_t *n) { return n->kind >= LU_KIND_TEXT && n->kind <= LU_KIND_SHAPE && n->kind != LU_KIND_SPRITE; }
/* Clip finished or was replaced. The callback is kept in the node's own table by clip name. */
static void clip_done(void *user, const char *clip, bool completed)
{
    lu_node_t *n = user; lua_ui_t *ui = n->ui; if (ui->fault || ui->closing || left(n)) return;
    char name[32]; if (lu_later(ui)) { lv_strlcpy(name, clip, sizeof name); clip = name; while (lu_later(ui) && !ui->fault) lu_step(ui); if (ui->fault || left(n)) return; } /* rare, and the function is found by name: catch up first */
    lua_State *L = ui->L; if (!lua_checkstack(L, 10)) return;
    const int top = lua_gettop(L); push_node(L, n); if (lua_getiuservalue(L, -1, 1) != LUA_TTABLE) { lua_settop(L, top); return; }
    for (lua_pushnil(L); lua_next(L, top + 2); lua_pop(L, 1)) if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TFUNCTION && !strcmp(lua_tostring(L, -2), clip)) break;
    if (lua_gettop(L) < top + 4) { lua_settop(L, top); return; }
    lua_pushvalue(L, -2); lua_pushnil(L); lua_rawset(L, top + 2); /* once; clears an existing key, no allocation */
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_pushvalue(L, top + 1); lua_pushboolean(L, completed);
    lu_node_t *owner = lu_owner(ui, n->page); lu_run(ui, 3, false); lu_owner_back(ui, owner); lua_settop(L, top);
}
static int clip_play(lua_State *L, bool queue)
{
    lu_node_t *n = check_node(L, 1); if (n->kind != LU_KIND_CLIP) return luaL_error(L, "只有 ui.clip 能播片段"); const char *clip = luaL_checkstring(L, 2); bool loop = false, now = false; lua_settop(L, 3);
    if (!n->built) return luaL_error(L, "这个节点还没放到页面上");
    if (!n->obj) return 0;
    if (!lua_isnil(L, 3)) { luaL_checktype(L, 3, LUA_TTABLE); if (field(L, 3, "loop")) { loop = lua_toboolean(L, -1); lua_pop(L, 1); } if (field(L, 3, "now")) { now = lua_toboolean(L, -1); lua_pop(L, 1); } }
    lu_charge(L, 100); if (!n->ui->host.clips->play(n->player, clip, loop, now, queue)) return luaL_error(L, "片段 \"%s\" 播不了：没有这个片段，或者排队超过 4 个", clip);
    if (!n->obj) return 0; /* the old clip's callback removed this node */
    fresh(n, AP_N);
    lua_getiuservalue(L, 1, 1); lua_pushvalue(L, 2); if (lua_isnil(L, 3) || !field(L, 3, "done")) lua_pushnil(L); else luaL_checktype(L, -1, LUA_TFUNCTION);
    lua_rawset(L, -3); lua_settop(L, 1); return 1;
}
static int n_play(lua_State *L) { return clip_play(L, false); }
static int n_queue(lua_State *L) { return clip_play(L, true); }
static int n_pause(lua_State *L) { lu_node_t *n = check_node(L, 1); if (n->kind != LU_KIND_CLIP) return luaL_error(L, "只有 ui.clip 能暂停"); n->halted = lua_gettop(L) < 2 || lua_toboolean(L, 2); if (n->obj) n->ui->host.clips->pause(n->player, n->halted); lua_settop(L, 1); return 1; }
static void apply_table(lua_State *L, lu_node_t *n, int t)
{
    if (field(L, t, "stroke")) { if (n->kind == LU_KIND_SHAPE && !n->thick) n->thick = 20; lua_pop(L, 1); }
    for (lua_pushnil(L); lua_next(L, t); lua_pop(L, 1)) {
        if (lua_type(L, -2) != LUA_TSTRING) continue;
        const char *k = lua_tostring(L, -2); const int p = find_prop(k);
        if (p < 0) { if (n->kind == LU_KIND_PAGES && lua_type(L, -1) == LUA_TFUNCTION) continue; luaL_error(L, "不认识的属性 \"%s\"", k); }
        if (p == P_ANIM || p == P_TEXT || p == P_D) continue; /* after everything else */
        apply(L, n, p, lua_gettop(L), 0);
    }
    if (n->kind == LU_KIND_TEXT && n->lines && !n->page_ms && n->label == n->obj) {
        const lv_font_t *f = lv_obj_get_style_text_font(n->obj, 0); const int32_t fh = lv_font_get_line_height(f), gap = lv_obj_get_style_text_line_space(n->obj, 0), lh = fh + gap;
        const int32_t max_h = lh > 0 ? n->lines * lh - gap : fh;
        st(n, LV_STYLE_MAX_HEIGHT, max_h > 0 ? max_h : 0, 0); lv_label_set_long_mode(n->label, LV_LABEL_LONG_MODE_DOTS);
    }
    if (n->kind == LU_KIND_SPRITE) { const int top = lua_gettop(L); lua_rawgeti(L, t, 1); const bool rows = !lua_isnil(L, -1) || field(L, t, "frames"); lua_settop(L, top); if (rows) set_sprite(L, n, t); }
    if (has_content(n)) { lua_rawgeti(L, t, 1); if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_getfield(L, t, n->kind == LU_KIND_SHAPE ? "d" : "text"); } if (!lua_isnil(L, -1)) apply(L, n, P_TEXT, lua_gettop(L), 0); lua_pop(L, 1); }
    if (n->image_count > 1 && field(L, t, "fps")) {
        const double fps = num(L, -1, "fps"); lua_pop(L, 1); if (fps < 0.1 || fps > 30) luaL_error(L, "fps 要在 0.1 到 30 之间");
        lv_anim_t a; lv_anim_init(&a); fresh(n, AP_FRAME); lv_anim_set_var(&a, &n->anim_key[AP_FRAME]); lv_anim_set_exec_cb(&a, anim_exec); lv_anim_set_values(&a, 0, n->image_count); lv_anim_set_duration(&a, (uint32_t)(n->image_count * 1000 / fps)); lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE); lv_anim_start(&a);
    }
}
/* Building is a loop over open frames on the Lua stack, not a recursion, so it
 * can stop after any node and go on in a later turn. A frame has three slots:
 * the node, or false for a list made by a loop; its table; the next index. */
enum { FRAME = 3, LISTS = 8 };
static void open_page(lua_State *L, int pages, int name, lua_KFunction then, lua_KContext line);
/* Make the object of the node at ni and leave its description on the stack. */
static void begin(lua_State *L, int ni, lu_node_t *page, lv_obj_t *parent)
{
    luaL_checkstack(L, 14, "嵌套太深"); lu_node_t *n = check_node(L, ni); lua_ui_t *ui = n->ui; ui->line = n->line;
    if (n->built) luaL_error(L, "同一个节点只能放一次");
    lu_node_t *up = lv_obj_get_user_data(parent); n->deep = (uint8_t)(up ? up->deep + 1 : 1); if (n->deep > DEEP) luaL_error(L, "节点套节点最多 %d 层", (int)DEEP);
    n->rig = up && up->kind == LU_KIND_RIG ? up : NULL;
    if (ui->nodes >= LUA_UI_NODES_MAX) lu_fail(L, LUA_UI_NODES, "节点超过 %d 个", (int)LUA_UI_NODES_MAX);
    lua_getiuservalue(L, ni, 1); const int t = lua_gettop(L); lu_charge(L, 80); lu_native(L, true); ++ui->turn_nodes;
    static const uint16_t cost[] = {350, 420, 350, 350, 350, 350, 350, 440, 350, 350, 350}; /* LVGL heap per object, see tests */
    void *probe = lu_alloc(L, cost[n->kind]); lu_free(ui, probe); n->charge = cost[n->kind]; ui->graphics += n->charge; ++ui->nodes; if (ui->nodes > ui->stats.nodes_peak) ui->stats.nodes_peak = ui->nodes;
    bool paging = false; if (n->kind == LU_KIND_TEXT) { paging = field(L, t, "page_ms"); if (paging) lua_pop(L, 1); }
    if (n->rig && !is_image(n) && n->kind != LU_KIND_RIG) luaL_error(L, "ui.rig 里只能放图片、图标、像素画、矢量图、片段和 ui.rig");
    uint32_t bytes = 0;
    if (n->kind == LU_KIND_CLIP) {
        if (!ui->host.clips) luaL_error(L, "这块固件没有片段播放器");
        lua_rawgeti(L, t, 1); const char *name = luaL_checkstring(L, -1); n->obj = ui->host.clips->create(ui->host.ctx, parent, name, clip_done, n, &n->player, &bytes);
        if (!n->obj) luaL_error(L, "打不开片段包 \"%s\"", name);
        lua_pop(L, 1);
    }
    lv_obj_t *o = n->obj ? n->obj : n->kind == LU_KIND_TEXT && !paging ? lv_label_create(parent) : is_image(n) ? lv_image_create(parent) : n->kind == LU_KIND_ARC ? lv_arc_create(parent) : n->kind == LU_KIND_LINE ? lv_line_create(parent) : lv_obj_create(parent);
    if (!o) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够");
    lv_obj_remove_style_all(o); quiet(ui, true); lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_GESTURE_BUBBLE); lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    n->obj = o; n->built = true; n->page = page; lv_obj_add_event_cb(o, on_event, LV_EVENT_ALL, n); lv_obj_set_user_data(o, n);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->nodes_ref); lua_pushvalue(L, ni); lua_rawsetp(L, -2, n); lua_pop(L, 1);
    if (bytes) { n->charge += bytes; ui->graphics += bytes; probe = lu_alloc(L, 1); lu_free(ui, probe); } /* raises when the player broke the ceiling */
    switch (n->kind) {
    case LU_KIND_RIG: lv_obj_add_flag(o, LV_OBJ_FLAG_OVERFLOW_VISIBLE); if (!ui->poser) { ui->poser = lv_timer_create(on_pose, 1, ui); } if (n->rig) lv_obj_set_flag(o, LV_OBJ_FLAG_IGNORE_LAYOUT, true); break;
    case LU_KIND_TEXT:
        n->label = paging ? lv_label_create(o) : o; if (!n->label) lu_fail(L, LUA_UI_MEMORY, "LVGL 内存不够"); lv_label_set_text(n->label, "");
        if (paging) { lv_obj_remove_style_all(n->label); lv_obj_set_width(n->label, LV_PCT(100)); st(n, LV_STYLE_WIDTH, LV_PCT(100), 0); if (!n->lines) n->lines = 3; }
        else if (lv_obj_get_style_width(parent, 0) != LV_SIZE_CONTENT) st(n, LV_STYLE_MAX_WIDTH, LV_PCT(100), 0);
        put(n, LV_STYLE_TEXT_FONT, (lv_style_value_t){.ptr = ui->host.font(ui->host.ctx, LUA_UI_FONT_BODY, ui->px)}, 0, false); break;
    case LU_KIND_ARC: st(n, LV_STYLE_MAX_WIDTH, ROUND * 2, 0); st(n, LV_STYLE_MAX_HEIGHT, ROUND * 2, 0); /* its rings are circles as large as the node */ lv_obj_set_size(o, 100, 100); lv_arc_set_rotation(o, 270); st(n, LV_STYLE_ARC_WIDTH, 8, 0); st(n, LV_STYLE_ARC_WIDTH, 8, LV_PART_INDICATOR); st(n, LV_STYLE_ARC_OPA, 0, 0); arc_refresh(n); break;
    case LU_KIND_LINE: st(n, LV_STYLE_LINE_WIDTH, 2, 0); st(n, LV_STYLE_LINE_ROUNDED, 1, 0); break;
    case LU_KIND_BOX: lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT); st(n, LV_STYLE_TRANSFORM_PIVOT_X, LV_PCT(50), 0); st(n, LV_STYLE_TRANSFORM_PIVOT_Y, LV_PCT(50), 0); break;
    case LU_KIND_PAGES: lv_obj_set_size(o, LV_PCT(100), LV_PCT(100)); break;
    default: lv_image_set_pivot(o, LV_PCT(50), LV_PCT(50)); break;
    }
    apply_table(L, n, t); quiet(ui, false); lv_obj_refresh_style(o, LV_PART_ANY, LV_STYLE_PROP_ANY);
    if (n->kind == LU_KIND_RIG) {
        const int32_t w = lv_obj_get_style_width(o, 0), h = lv_obj_get_style_height(o, 0); if (LV_COORD_IS_SPEC(w) || LV_COORD_IS_SPEC(h) || w <= 0 || h <= 0) luaL_error(L, "ui.rig 的 w 和 h 要写像素");
        n->view_w = (int16_t)w; n->view_h = (int16_t)h; /* a nested bone only groups: it covers the outer rig and draws nothing */
        if (n->rig) { n->spill = n->rig->spill; st(n, LV_STYLE_WIDTH, LV_PCT(100), 0); st(n, LV_STYLE_HEIGHT, LV_PCT(100), 0); } else n->spill = (int16_t)(LV_MAX(w, h) * 2 / 5);
        lv_obj_refresh_ext_draw_size(o);
    }
    lu_native(L, false); lua_settop(L, t);
}
/* Its children are in place. The description is at ni + 1. */
static void finish(lua_State *L, int ni)
{
    lu_node_t *n = lua_touserdata(L, ni); const int t = ni + 1; lu_native(L, true);
    if (n->kind == LU_KIND_RIG && !n->rig) pose_rig(n);
    if (n->kind == LU_KIND_CLIP) { lua_pushcfunction(L, n_play); lua_pushvalue(L, ni); if (field(L, t, "play")) { lua_newtable(L); lua_pushvalue(L, -1); lua_setiuservalue(L, ni, 1); if (field(L, t, "loop")) lua_setfield(L, -2, "loop"); lua_call(L, 3, 0); } else { lua_pop(L, 2); lua_newtable(L); lua_setiuservalue(L, ni, 1); } }
    if (field(L, t, "anim")) { apply(L, n, P_ANIM, lua_gettop(L), 0); lua_pop(L, 1); }
    if (n->kind != LU_KIND_PAGES && n->kind != LU_KIND_CLIP) { lua_pushnil(L); lua_setiuservalue(L, ni, 1); } /* the description is garbage now */
    if (n->is_page) { lu_node_t *pages = lv_obj_get_user_data(lv_obj_get_parent(n->obj)); pages->leaving = false; }
    lu_native(L, false);
}
/* The node on top of the stack becomes the last child of parent. One that can
 * have children stays open as a frame. */
static void put_in(lua_State *L, lu_node_t *page, lv_obj_t *parent)
{
    const int ni = lua_gettop(L); begin(L, ni, page, parent); const lu_node_t *n = lua_touserdata(L, ni);
    if (n->kind == LU_KIND_BOX || n->kind == LU_KIND_RIG || n->kind == LU_KIND_PAGES) lua_pushinteger(L, 1); else { finish(L, ni); lua_settop(L, ni - 1); }
}
/* Go on with the frames above base. False: the turn is over, there is more. */
static bool build_on(lua_State *L, int base)
{
    lua_ui_t *ui = lu_get(L); const int32_t line = ui->line;
    while (lua_gettop(L) > base) {
        if (lua_isyieldable(L) && lu_turn_over(ui)) { ui->line = 0; return false; }
        const int f = lua_gettop(L) - FRAME + 1; int k = f; while (!lua_toboolean(L, k)) k -= FRAME;
        lu_node_t *n = lua_touserdata(L, k); ui->line = n->line; if (!n->obj) luaL_error(L, "这个节点还没放完就被删掉了");
        const int i = (int)lua_tointeger(L, f + 2); lua_pushinteger(L, i + 1); lua_replace(L, f + 2);
        if (n->kind == LU_KIND_PAGES) { if (i == 1) { lua_getfield(L, f + 1, "start"); open_page(L, f, lua_gettop(L), NULL, 0); lua_remove(L, f + FRAME); continue; } }
        else if (i <= (int)lua_rawlen(L, f + 1)) {
            luaL_checkstack(L, 12, "嵌套太深"); const int type = lua_rawgeti(L, f + 1, i);
            if (type == LUA_TTABLE) { if ((f - k) / FRAME >= LISTS) luaL_error(L, "列表套列表最多 %d 层", (int)LISTS); lua_pushboolean(L, 0); lua_insert(L, -2); lua_pushinteger(L, 1); }
            else if (type == LUA_TNIL || type == LUA_TBOOLEAN) lua_pop(L, 1);
            else { if (!luaL_testudata(L, -1, LU_NODE_MT)) luaL_error(L, "第 %d 个子节点是 %s，不是 ui.box、ui.text 这类节点", i, luaL_typename(L, -1)); put_in(L, n->page, n->obj); }
            continue;
        }
        if (f == k) finish(L, f);
        lua_settop(L, f - 1);
    }
    ui->line = line; return true;
}
void lu_mount_root(lua_State *L, int ni) { const int base = lua_gettop(L); lua_pushvalue(L, ni); put_in(L, NULL, lu_get(L)->holder); build_on(L, base); }

/* ---- pages ---- */
enum { T_NONE, T_FADE, T_LEFT, T_RIGHT, T_UP, T_DOWN };
static void slide(lu_node_t *n, int p, int32_t from, int32_t to, uint32_t ms, bool leave);
static void page_gone(lv_anim_t *a)
{
    int p; lu_node_t *n = anim_node(a->var, &p); lua_ui_t *ui = n->ui;
    if (ui->busy && !ui->fault && !ui->closing) { slide(n, p, a->end_value, a->end_value, 16, true); return; } /* the half done callback may still use it: a little later */
    if (n->obj) lv_obj_delete(n->obj);
    lu_late(ui);
}
static void slide(lu_node_t *n, int p, int32_t from, int32_t to, uint32_t ms, bool leave)
{
    lv_anim_t a; lv_anim_init(&a); lv_anim_set_var(&a, &n->anim_key[p]); lv_anim_set_exec_cb(&a, anim_exec); lv_anim_set_values(&a, from, to); lv_anim_set_duration(&a, ms);
    lv_anim_set_bezier3_param(&a, 225, 1024, 369, 1024); lv_anim_set_path_cb(&a, p == AP_OPA ? lv_anim_path_linear : curve); if (leave) lv_anim_set_completed_cb(&a, page_gone); lv_anim_start(&a); fresh(n, p);
}
/* Call the function of the page named at index name and leave its root as an
 * open frame. While there is an old page the new one stays hidden, and the old
 * one goes on as if nothing had happened, except that its timers are gone.
 * The function may give way in the middle, then is where the work goes on;
 * without it the function runs in one go. Either way page_made() comes next and
 * takes back what lu_nest() counted. */
static void page_made(lua_State *L) /* fn, page, its table, the owner before, line of the function, name, what it returned */
{
    enum { FN = 6, TABLE = 4, OWNER = 3, LINE = 2, NAME = 1 }; const int r = lua_gettop(L); lua_ui_t *ui = lu_get(L); --ui->nest; ui->line = (int32_t)lua_tointeger(L, r - LINE);
    if (!luaL_testudata(L, r, LU_NODE_MT)) luaL_error(L, "页面 \"%s\" 的函数要返回一个节点", lua_tostring(L, r - NAME));
    lu_owner_back(ui, lua_touserdata(L, r - OWNER)); lua_rawseti(L, r - TABLE, 1); lua_settop(L, r - TABLE); lua_remove(L, r - FN); lua_pushinteger(L, 1);
}
static void open_page(lua_State *L, int pi, int name, lua_KFunction then, lua_KContext line)
{
    lu_node_t *n = check_node(L, pi); lua_ui_t *ui = n->ui; const char *s = luaL_checkstring(L, name); const int fn = lua_gettop(L) + 1, wi = fn + 1; luaL_checkstack(L, 18, "嵌套太深");
    if (n->leaving) luaL_error(L, "搭页面的函数里不能再换页");
    lua_getiuservalue(L, pi, 1); if (lua_getfield(L, -1, s) != LUA_TFUNCTION) luaL_error(L, "没有页面 \"%s\"", s);
    lua_remove(L, fn); lu_node_t *old = n->current;
    if (old) { old->going = true; for (lu_res_t *r = ui->res; r; r = r->next) if (r->owner == old && r->type != RES_TIMELINE) res_kill(r); lu_sweep(ui); }
    n->leaving = true; lu_node_t *w = new_node(L, LU_KIND_BOX); lua_newtable(L); lua_setiuservalue(L, wi, 1);
    begin(L, wi, w, n->obj); w->is_page = true; st(w, LV_STYLE_WIDTH, LV_PCT(100), 0); st(w, LV_STYLE_HEIGHT, LV_PCT(100), 0);
    if (old) lv_obj_add_flag(w->obj, LV_OBJ_FLAG_HIDDEN); else ui->torn = true;
    n->current = w; lua_pushvalue(L, name); if (n->page_ref == LUA_NOREF) n->page_ref = luaL_ref(L, LUA_REGISTRYINDEX); else lua_rawseti(L, LUA_REGISTRYINDEX, n->page_ref);
    lua_pushlightuserdata(L, lu_owner(ui, w)); lua_pushvalue(L, fn); const int32_t at = lu_defined_at(L); lua_pop(L, 1); lua_pushinteger(L, at); lua_pushvalue(L, name);
    lu_nest(L); ui->line = 0; lua_pushvalue(L, fn); lua_rawgeti(L, LUA_REGISTRYINDEX, ui->ui_ref); lua_callk(L, 1, 1, line, then); page_made(L);
}

/* ---- methods ---- */
static int n_set(lua_State *L)
{
    lu_node_t *n = check_node(L, 1); luaL_checktype(L, 2, LUA_TTABLE); lua_settop(L, 2);
    if (!n->built) return luaL_error(L, "这个节点还没放到页面上");
    if (!n->obj) return 0; /* page already left */
    lu_native(L, true); apply_table(L, n, 2); if (n->obj && field(L, 2, "anim")) apply(L, n, P_ANIM, lua_gettop(L), 0);
    lu_native(L, false); lua_settop(L, 1); return rest(L, 1);
}
static int add_on(lua_State *L, int status, lua_KContext again)
{
    (void)status; (void)again; lu_node_t *n = lua_touserdata(L, 1); if (!build_on(L, 2)) return lua_yieldk(L, 0, 0, add_on);
    if (n->kind == LU_KIND_RIG && n->obj) move_rig(n);
    lu_focus_dirty(n->ui); return rest(L, 1);
}
static int n_add(lua_State *L)
{
    lu_node_t *n = live_node(L, 1); if (n->kind != LU_KIND_BOX && n->kind != LU_KIND_RIG) return luaL_error(L, "只有 ui.box 和 ui.rig 能加子节点");
    check_node(L, 2); lua_settop(L, 2); lua_pushvalue(L, 2); lu_get(L)->torn = true; const int32_t line = n->ui->line; put_in(L, n->page, n->obj); n->ui->line = line; return add_on(L, LUA_OK, 0);
}
static int n_clear(lua_State *L) { lu_node_t *n = live_node(L, 1); if (n->kind != LU_KIND_BOX) return luaL_error(L, "只有 ui.box 能清空"); n->ui->torn = true; lu_native(L, true); lv_obj_clean(n->obj); lu_native(L, false); lu_focus_dirty(n->ui); lua_settop(L, 1); return rest(L, 1); }
static int n_remove(lua_State *L) { lu_node_t *n = check_node(L, 1); if (n->obj) { n->ui->torn = true; lu_native(L, true); lv_obj_delete(n->obj); lu_native(L, false); lu_focus_dirty(n->ui); } return rest(L, 0); }
static int n_show(lua_State *L) { lu_node_t *n = check_node(L, 1); const bool hide = lua_gettop(L) > 1 && !lua_toboolean(L, 2); if (n->obj && lv_obj_has_flag(n->obj, LV_OBJ_FLAG_HIDDEN) != hide) { n->ui->torn = true; lv_obj_set_flag(n->obj, LV_OBJ_FLAG_HIDDEN, hide); lu_focus_dirty(n->ui); } lua_settop(L, 1); return rest(L, 1); }
static int n_size(lua_State *L) { lu_node_t *n = live_node(L, 1); lu_charge(L, 200); lv_obj_update_layout(n->obj); lua_pushinteger(L, lv_obj_get_width(n->obj)); lua_pushinteger(L, lv_obj_get_height(n->obj)); return 2; }
static int n_to(lua_State *L) { lu_node_t *n = check_node(L, 1); lua_settop(L, 2); if (!n->built) return luaL_error(L, "这个节点还没放到页面上"); if (n->obj) animate(L, n, 2); lua_settop(L, 1); return rest(L, 1); }
static int n_stop(lua_State *L)
{
    lu_node_t *n = check_node(L, 1); if (lua_isnoneornil(L, 2)) stop_anims(n);
    else { const char *k = luaL_checkstring(L, 2); const int p = find_anim(k); if (p < 0) return luaL_error(L, "\"%s\" 不能做动画", k); lv_anim_delete(&n->anim_key[p], NULL); }
    lua_settop(L, 1); return 1;
}
static int n_at(lua_State *L)
{
    lu_node_t *n = live_node(L, 1); const char *k = luaL_checkstring(L, 2); const int p = find_anim(k); if (p < 0) return luaL_error(L, "\"%s\" 不是能动的属性", k);
    check_anim(L, n, p); lu_charge(L, 20); const int32_t v = anim_read(n, p);
    switch (p) {
    case AP_OPA: case AP_BG_OPA: lua_pushnumber(L, v / 255.0); break;
    case AP_ROTATE: case AP_ARC_FROM: case AP_ARC_TO: lua_pushnumber(L, v / 10.0); break;
    case AP_SCALE: case AP_SCALE_X: case AP_SCALE_Y: lua_pushnumber(L, v / 256.0); break;
    case AP_VALUE: lua_pushnumber(L, v / 1000.0); break;
    default: lua_pushinteger(L, v); break;
    }
    return 1;
}
/* The new page is ready: swap. Line breaking waits for the end of the callback,
 * the script may still change the frame around the pages. */
static int go_on(lua_State *L, int status, lua_KContext again)
{
    enum { TRANS = 3, MS, OLD }; (void)status; (void)again; if (!build_on(L, OLD)) return lua_yieldk(L, 0, 0, go_on);
    lu_node_t *n = lua_touserdata(L, 1), *old = lua_touserdata(L, OLD); lua_ui_t *ui = n->ui;
    lu_node_t *w = n->current; if (!n->obj || !w || !old || !old->obj) return rest(L, 0);
    lu_native(L, true); ui->torn = true; if (ui->held && ui->held->page == old) { ui->late = ui->held; ui->held = NULL; }
    old->leaving = true; lu_drop_owned(ui, old); lv_obj_remove_flag(w->obj, LV_OBJ_FLAG_HIDDEN); lu_focus_reset(ui);
    const int32_t W = ui->w, H = ui->h; const uint32_t ms = (uint32_t)lua_tointeger(L, MS);
    switch (ms ? (int)lua_tointeger(L, TRANS) : T_NONE) {
    case T_FADE: slide(w, AP_OPA, 0, 255, ms, false); slide(old, AP_OPA, 255, 0, ms * 3 / 5, true); break;
    case T_LEFT: slide(w, AP_DX, W, 0, ms, false); slide(old, AP_DX, 0, -W, ms, true); break;
    case T_RIGHT: slide(w, AP_DX, -W, 0, ms, false); slide(old, AP_DX, 0, W, ms, true); break;
    case T_UP: slide(w, AP_DY, H, 0, ms, false); slide(old, AP_DY, 0, -H, ms, true); break;
    case T_DOWN: slide(w, AP_DY, -H, 0, ms, false); slide(old, AP_DY, 0, H, ms, true); break;
    default: lv_obj_delete(old->obj); break;
    }
    lu_native(L, false); return rest(L, 0);
}
static int page_opened(lua_State *L, int status, lua_KContext line) { (void)status; page_made(L); lu_get(L)->line = (int32_t)line; return go_on(L, LUA_OK, 0); }
static int n_go(lua_State *L)
{
    static const word_t w[] = {{"none", T_NONE}, {"fade", T_FADE}, {"left", T_LEFT}, {"right", T_RIGHT}, {"up", T_UP}, {"down", T_DOWN}, {NULL, 0}};
    lu_node_t *n = check_node(L, 1); if (n->kind != LU_KIND_PAGES) return luaL_error(L, "只有 ui.pages 能换页"); const char *name = luaL_checkstring(L, 2);
    if (!n->built) return luaL_error(L, "ui.pages 还没放到页面上");
    if (!n->obj) return 0;
    if (n->page_ref != LUA_NOREF) { lua_rawgeti(L, LUA_REGISTRYINDEX, n->page_ref); const bool same = lua_isstring(L, -1) && !strcmp(lua_tostring(L, -1), name); lua_pop(L, 1); if (same) return 0; }
    const int trans = lua_isnoneornil(L, 3) ? T_FADE : word(L, 3, "转场", w); const double ms = luaL_optnumber(L, 4, 200); if (ms != ms) return luaL_error(L, "换页的毫秒不是一个数");
    lua_settop(L, 2); lua_pushinteger(L, trans); lua_pushinteger(L, ms < 0 ? 0 : ms > 1000 ? 1000 : (lua_Integer)ms); if (n->current) push_node(L, n->current); else lua_pushnil(L);
    const int32_t line = n->ui->line; open_page(L, 1, 2, page_opened, line); n->ui->line = line; return go_on(L, LUA_OK, 0);
}
static int node_index(lua_State *L)
{
    const lu_node_t *n = check_node(L, 1); const char *k = luaL_checkstring(L, 2);
    if (n->kind == LU_KIND_CLIP && !strcmp(k, "now")) { lua_pushstring(L, n->obj ? n->ui->host.clips->current(n->player) : NULL); return 1; }
    if (n->kind == LU_KIND_PAGES && !strcmp(k, "now")) { if (n->page_ref == LUA_NOREF) lua_pushnil(L); else lua_rawgeti(L, LUA_REGISTRYINDEX, n->page_ref); return 1; }
    lua_pushvalue(L, 2); if (lua_rawget(L, lua_upvalueindex(1)) == LUA_TNIL) return luaL_error(L, "节点没有 \"%s\"，改属性用 :set{}", k);
    return 1;
}
static int node_write(lua_State *L) { return luaL_error(L, "改属性用 :set{ %s=... }", luaL_tolstring(L, 2, NULL)); }
void lu_metatable(lua_State *L, const char *name) { luaL_newmetatable(L, name); lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable"); }
void lu_open_nodes(lua_State *L, int ui_table)
{
    static const luaL_Reg methods[] = {{"set", n_set}, {"add", n_add}, {"clear", n_clear}, {"remove", n_remove}, {"show", n_show}, {"size", n_size}, {"to", n_to}, {"stop", n_stop}, {"go", n_go}, {"at", n_at}, {"play", n_play}, {"queue", n_queue}, {"pause", n_pause}, {NULL, NULL}};
    static const char *const kinds[] = {"box", "text", "icon", "image", "sprite", "shape", "clip", "arc", "line", "pages", "rig"};
    lu_metatable(L, LU_NODE_MT); luaL_newlib(L, methods); lua_pushcclosure(L, node_index, 1); lua_setfield(L, -2, "__index"); lua_pushcfunction(L, node_write); lua_setfield(L, -2, "__newindex"); lua_pop(L, 1);
    lu_metatable(L, LU_BIND_MT); lua_pop(L, 1);
    lu_metatable(L, LU_TICKET_MT); lua_createtable(L, 0, 2); lua_pushcfunction(L, l_stop); lua_setfield(L, -2, "stop"); lua_pushcfunction(L, l_play); lua_setfield(L, -2, "play"); lua_setfield(L, -2, "__index"); lua_pop(L, 1);
    for (int i = 0; i < 11; ++i) { lua_pushinteger(L, i); lua_pushcclosure(L, l_make, 1); lua_setfield(L, ui_table, kinds[i]); }
}
