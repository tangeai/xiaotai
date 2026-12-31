// SPDX-License-Identifier: MIT
/* Keyboard focus ring navigation for non-touch boards with explicitly declared
 * keys. Active only when !host.touch and at least one standard key is declared
 * via LUA_UI_KEYS_TOLD | LUA_UI_KEY_BIT(k). Never steals main-key long-press
 * rescue and never alters touch-board behaviour. */
#include "internal.h"

typedef struct {
    const lu_node_t *cur;
    lu_node_t *first, *last, *prev, *next;
    bool seen;
} ring_scan_t;

bool lu_focus_enabled(const lua_ui_t *ui)
{
    if (!ui || ui->host.touch) return false;
    const uint32_t keys = ui->host.keys;
    if (!(keys & LUA_UI_KEYS_TOLD)) return false;
    for (int k = 0; k < LUA_UI_KEYS; ++k)
        if (keys & LUA_UI_KEY_BIT(k)) return true;
    return false;
}

void lu_focus_init(lua_ui_t *ui)
{
    if (!lu_focus_enabled(ui) || ui->focus_style_ready) return;
    lv_style_init(&ui->focus_style);
    lv_style_set_outline_width(&ui->focus_style, ui->px >= 24 ? 3 : 2);
    lv_style_set_outline_color(&ui->focus_style, lv_color_hex(0x0ea5e9));
    lv_style_set_outline_opa(&ui->focus_style, LV_OPA_COVER);
    lv_style_set_outline_pad(&ui->focus_style, ui->px >= 24 ? 2 : 1);
    ui->focus_style_ready = true;
}

void lu_focus_close(lua_ui_t *ui)
{
    if (!ui) return;
    ui->focus = NULL;
    ui->focus_held = NULL;
    ui->focus_dirty = false;
    ui->mic_focus = false;
    if (ui->focus_style_ready) {
        lv_style_reset(&ui->focus_style);
        ui->focus_style_ready = false;
    }
}

static bool node_interactive(const lu_node_t *n)
{
    if (!n || !n->obj) return false;
    if ((n->is_page && n->leaving) || (n->page && n->page->leaving)) return false;
    bool has_cb = false;
    for (int i = 0; i < LU_EV_N; ++i)
        if (n->cb[i] != LUA_NOREF) { has_cb = true; break; }
    if (!has_cb) return false;
    if (!lv_obj_has_flag(n->obj, LV_OBJ_FLAG_CLICKABLE)) return false;
    if (lv_obj_has_state(n->obj, LV_STATE_DISABLED)) return false;
    return true;
}

static bool node_visible_and_enabled(const lua_ui_t *ui, const lu_node_t *n)
{
    if (!ui || !ui->holder || !node_interactive(n)) return false;
    lv_obj_t *o = n->obj;
    for (; o && o != ui->holder; o = lv_obj_get_parent(o)) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_state(o, LV_STATE_DISABLED)) return false;
        const lu_node_t *an = lv_obj_get_user_data(o);
        if (an && an->obj == o && ((an->is_page && an->leaving) || (an->page && an->page->leaving))) return false;
    }
    return o == ui->holder;
}

static void scan_tree(lv_obj_t *o, ring_scan_t *s)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_state(o, LV_STATE_DISABLED)) return;
    lu_node_t *n = lv_obj_get_user_data(o);
    if (n && n->obj == o) {
        if ((n->is_page && n->leaving) || (n->page && n->page->leaving)) return;
        if (node_interactive(n)) {
            if (!s->first) s->first = n;
            if (s->seen && !s->next) s->next = n;
            if (n == s->cur) {
                s->prev = s->last;
                s->seen = true;
            }
            s->last = n;
        }
    }
    const uint32_t count = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < count; ++i)
        scan_tree(lv_obj_get_child(o, (int32_t)i), s);
}

static bool in_scroll_box(const lua_ui_t *ui, const lu_node_t *n)
{
    for (lv_obj_t *o = lv_obj_get_parent(n->obj); o && o != ui->holder; o = lv_obj_get_parent(o))
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE)) return true;
    return false;
}

static void blur_focus(lua_ui_t *ui)
{
    lu_node_t *old = ui->focus;
    ui->focus = NULL;
    if (old && old->obj) {
        lv_obj_remove_state(old->obj, LV_STATE_FOCUSED);
        if (ui->focus_style_ready)
            lv_obj_remove_style(old->obj, &ui->focus_style, LV_STATE_FOCUSED);
    }
}

static void set_focus(lua_ui_t *ui, lu_node_t *n)
{
    if (ui->focus == n) return;
    blur_focus(ui);
    if (!n || !n->obj || !lu_focus_enabled(ui)) return;
    lu_focus_init(ui);
    ui->focus = n;
    lv_obj_add_style(n->obj, &ui->focus_style, LV_STATE_FOCUSED);
    lv_obj_add_state(n->obj, LV_STATE_FOCUSED);
    if (in_scroll_box(ui, n))
        lv_obj_scroll_to_view_recursive(n->obj, LV_ANIM_OFF);
}

void lu_focus_on_delete(lua_ui_t *ui, const lu_node_t *n)
{
    if (!ui || !n) return;
    if (ui->focus == n) {
        ui->focus = NULL;
        ui->focus_dirty = true;
    }
    if (ui->focus_held == n) ui->focus_held = NULL;
}

void lu_focus_dirty(lua_ui_t *ui)
{
    if (ui && !ui->closing && lu_focus_enabled(ui)) ui->focus_dirty = true;
}

void lu_focus_reset(lua_ui_t *ui)
{
    if (!ui || ui->closing || !lu_focus_enabled(ui)) return;
    blur_focus(ui);
    ui->focus_dirty = true;
}

void lu_focus_release_held(lua_ui_t *ui)
{
    if (!ui || !ui->focus_held) return;
    lu_node_t *held = ui->focus_held;
    ui->focus_held = NULL;
    if (held->obj) lv_obj_remove_state(held->obj, LV_STATE_PRESSED);
}

void lu_focus_release_key(lua_ui_t *ui, int k)
{
    if (!ui || !ui->focus_held || ui->focus_hold_key != (uint8_t)k) return;
    lu_node_t *held = ui->focus_held;
    ui->focus_held = NULL;
    if (held->obj) lv_obj_remove_state(held->obj, LV_STATE_PRESSED);
    lu_node_key_event(held, LU_EV_RELEASE);
    lu_focus_sync(ui);
}

void lu_focus_sync(lua_ui_t *ui)
{
    if (!ui || ui->closing || ui->fault || ui->busy || ui->depth || !ui->holder || !lu_focus_enabled(ui)) return;
    if (ui->focus_held && !node_visible_and_enabled(ui, ui->focus_held)) {
        lu_node_t *held = ui->focus_held;
        ui->focus_held = NULL;
        if (held->obj) lv_obj_remove_state(held->obj, LV_STATE_PRESSED);
        if (ui->held == held) lu_node_key_event(held, LU_EV_RELEASE);
        else if (ui->mic_focus && !ui->held && !ui->late && !ui->job.heard) lu_mic_off(ui);
        if (ui->busy || ui->fault || ui->closing || !ui->holder) return;
    }
    if (ui->focus && !node_visible_and_enabled(ui, ui->focus)) {
        blur_focus(ui);
        ui->focus_dirty = true;
    }
    if (!ui->focus_dirty && ui->focus) return;
    ui->focus_dirty = false;
    if (ui->focus) return;
    ring_scan_t s = {0};
    scan_tree(ui->holder, &s);
    set_focus(ui, s.first);
}

static bool has_nav_keys(const lua_ui_t *ui)
{
    return lu_has_key(ui, LUA_UI_KEY_VOL_UP) || lu_has_key(ui, LUA_UI_KEY_VOL_DOWN) ||
           lu_has_key(ui, LUA_UI_KEY_AUX1) || lu_has_key(ui, LUA_UI_KEY_AUX2);
}

static int activate_key(const lua_ui_t *ui)
{
    if (lu_has_key(ui, LUA_UI_KEY_MAIN)) return LUA_UI_KEY_MAIN;
    if (lu_has_key(ui, LUA_UI_KEY_CALL)) return LUA_UI_KEY_CALL;
    if (lu_has_key(ui, LUA_UI_KEY_PTT)) return LUA_UI_KEY_PTT;
    return -1;
}

void lu_focus_key(lua_ui_t *ui, int k, int e)
{
    if (!ui || !ui->holder || ui->fault || ui->closing || ui->parting || !lu_focus_enabled(ui)) return;
    if (!lu_has_key(ui, k)) return;
    if (k == LUA_UI_KEY_MAIN && e == LUA_UI_KEY_LONG) return;

    if (e == LUA_UI_KEY_RELEASE && ui->focus_held && ui->focus_hold_key == (uint8_t)k) {
        lu_focus_release_key(ui, k);
        return;
    }

    lu_focus_sync(ui);
    if (!ui->focus) return;

    int dir = 0;
    if (e == LUA_UI_KEY_TAP) {
        if (k == LUA_UI_KEY_VOL_UP) dir = -1;
        else if (k == LUA_UI_KEY_VOL_DOWN) dir = 1;
        else if (k == LUA_UI_KEY_AUX1) dir = lu_has_key(ui, LUA_UI_KEY_AUX2) ? -1 : 1;
        else if (k == LUA_UI_KEY_AUX2) dir = 1;
    } else if (e == LUA_UI_KEY_DOUBLE && k == LUA_UI_KEY_MAIN && !has_nav_keys(ui)) {
        dir = 1;
    }
    if (dir != 0) {
        ring_scan_t s = {.cur = ui->focus};
        scan_tree(ui->holder, &s);
        lu_node_t *target = dir > 0 ? (s.next ? s.next : s.first) : (s.prev ? s.prev : s.last);
        set_focus(ui, target);
        return;
    }

    if (k != activate_key(ui)) return;
    lu_node_t *n = ui->focus;
    if (e == LUA_UI_KEY_PRESS) {
        if (ui->focus_held) {
            lu_focus_release_key(ui, ui->focus_hold_key);
            if (ui->fault || ui->closing || ui->parting || !ui->holder || ui->busy) return;
            n = ui->focus;
            if (!n || !n->obj) return;
        }
        if (n->obj) lv_obj_add_state(n->obj, LV_STATE_PRESSED);
        ui->focus_held = n;
        ui->focus_hold_key = (uint8_t)k;
        lu_node_key_event(n, LU_EV_PRESS);
        lu_focus_sync(ui);
    } else if (e == LUA_UI_KEY_LONG) {
        if (ui->focus_held ? (ui->focus_held != n || ui->focus_hold_key != (uint8_t)k) : ((ui->keys >> k) & 1U) != 0)
            return;
        if (n->cb[LU_EV_LONG] != LUA_NOREF) {
            if (!ui->held && !ui->keys) ui->press = lu_gens(&ui->now);
            lu_node_key_event(n, LU_EV_LONG);
            lu_focus_sync(ui);
        }
    } else if (e == LUA_UI_KEY_TAP) {
        if (n->cb[LU_EV_TAP] != LUA_NOREF) {
            if (!ui->held && !ui->keys) ui->press = lu_gens(&ui->now);
            lu_node_key_event(n, LU_EV_TAP);
            lu_focus_sync(ui);
        }
    }
}
