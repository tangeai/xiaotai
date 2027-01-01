// SPDX-License-Identifier: MIT
#pragma once
#include "internal.h"

/* Shared only by the node implementation units. */
enum { P_ALIGN, P_ANIM, P_BG, P_BG_OPA, P_BORDER, P_CLIP, P_COLOR, P_D, P_DASH, P_DX, P_DY, P_FILL, P_FLEX, P_FLOAT, P_FONT, P_FPS,
       P_FRAME, P_FRAMES, P_FROM, P_GAP, P_GROW, P_H, P_HIDDEN, P_ITEMS, P_JUSTIFY, P_LETTER, P_LINE_GAP, P_LINES, P_LOOP, P_MARGIN, P_MAX_H,
       P_MAX_W, P_MIN_H, P_MIN_W, P_ON_LONG, P_ON_PRESS, P_ON_RELEASE, P_ON_TAP, P_OPA, P_OVERFLOW, P_PAD, P_PAGE_MS, P_PAL, P_PIVOT, P_PLAY,
       P_POINTS, P_PRESSED, P_PX, P_RADIUS, P_ROTATE, P_ROUND, P_SCALE, P_SCALE_X, P_SCALE_Y, P_SCROLL, P_SHADOW, P_SIZE, P_START,
       P_STROKE, P_TEXT, P_TEXT_ALIGN, P_THICK, P_TINT, P_TINT_OPA, P_TO, P_TRACK, P_VALUE, P_VIEW, P_W, P_X, P_Y, P_N };
enum { FAR = 8000, WIDE = 4000, TURN = 36000, ROUND = 900, CORNER = 200, DEEP = 20 }; /* px, px, degrees; ROUND: see radius(); CORNER: see on_draw(); DEEP: nodes inside nodes, LVGL lays out and draws recursively */
typedef struct { const char *name; int value; } word_t;

#if defined(__GNUC__)
#pragma GCC visibility push(hidden)
#endif

extern const char *const lu_node_prop_names[P_N];
extern const char *const lu_node_anim_names[AP_N];

/* node.c */
lu_node_t *lu_node_check(lua_State *L, int i);
lu_node_t *lu_node_live(lua_State *L, int i);
bool lu_node_done_now(lu_node_t *n, int ref);
bool lu_node_left(const lu_node_t *n);
lu_res_t *lu_node_res_new(lua_State *L, uint8_t type, lu_node_t *owner);
int lu_node_push_ticket(lua_State *L, uint32_t id);
int lu_node_rest(lua_State *L, int results);
void lu_node_add_binding(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s);
void lu_node_on_main(lv_event_t *ev);

/* node_style.c */
bool lu_node_is_image(const lu_node_t *n);
void lu_node_put_style(lu_node_t *n, lv_style_prop_t p, lv_style_value_t v, lv_style_selector_t s, bool color);
void lu_node_set_style(lu_node_t *n, lv_style_prop_t p, int32_t v, lv_style_selector_t s);
double lu_node_num(lua_State *L, int i, const char *key);
double lu_node_within(lua_State *L, int i, const char *key, int lo, int hi);
int lu_node_word(lua_State *L, int i, const char *key, const word_t *w);
bool lu_node_field(lua_State *L, int t, const char *key);
void lu_node_arc_refresh(lu_node_t *n);
void lu_node_move_rig(lu_node_t *n);
void lu_node_pose_rig(lu_node_t *n);
void lu_node_on_pose(lv_timer_t *t);
void lu_node_anim_put(lu_node_t *n, int p, int32_t v);
int32_t lu_node_anim_read(lu_node_t *n, int p);
int32_t lu_node_anim_value(lua_State *L, int i, int p);
void lu_node_page_fit(lu_node_t *n);
void lu_node_wrap_later(lu_node_t *n);
void lu_node_cells_turn(lu_node_t *n, lv_draw_task_t *t);
void lu_node_dither(lu_node_t *n);
void lu_node_apply(lua_State *L, lu_node_t *n, int p, int v, lv_style_selector_t s);
void lu_node_apply_table(lua_State *L, lu_node_t *n, int t);

/* node_anim.c */
void lu_node_fresh(lu_node_t *n, int bit);
void lu_node_anim_exec(void *var, int32_t v);
void lu_node_check_anim(lua_State *L, const lu_node_t *n, int p);
void lu_node_animate(lua_State *L, lu_node_t *n, int t);
void lu_node_stop_anims(lu_node_t *n);
void lu_node_slide(lu_node_t *n, int p, int32_t from, int32_t to, uint32_t ms, bool leave);
int lu_node_to(lua_State *L);
int lu_node_stop(lua_State *L);
int lu_node_at(lua_State *L);

#if defined(__GNUC__)
#pragma GCC visibility pop
#endif
