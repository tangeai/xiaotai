#include "xiaotai_scene2d.h"
#include <string.h>

enum { SCENE2D_MAX_SPEED_Q8 = 72 * 256 };

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void push_event(scene2d_runtime_t *rt, scene2d_event_t ev)
{
    if (rt->event_count >= SCENE2D_MAX_EVENTS) return;
    const unsigned tail = (rt->event_head + rt->event_count) % SCENE2D_MAX_EVENTS;
    rt->events[tail] = ev;
    ++rt->event_count;
}

static bool aabb_overlap(const scene2d_entity_t *a, const scene2d_entity_t *b)
{
    const int32_t ax = a->x_q8 >> 8, ay = a->y_q8 >> 8;
    const int32_t bx = b->x_q8 >> 8, by = b->y_q8 >> 8;
    const int32_t aw = a->w > 0 ? a->w : 8, ah = a->h > 0 ? a->h : 8;
    const int32_t bw = b->w > 0 ? b->w : 8, bh = b->h > 0 ? b->h : 8;
    return (ax - aw / 2) < (bx + bw / 2) && (ax + aw / 2) > (bx - bw / 2) &&
           (ay - ah / 2) < (by + bh / 2) && (ay + ah / 2) > (by - bh / 2);
}

void scene2d_init(scene2d_runtime_t *rt, uint32_t idle_tick_ms, uint32_t busy_tick_ms)
{
    memset(rt, 0, sizeof(*rt));
    rt->version = SCENE2D_VERSION;
    if (idle_tick_ms < SCENE2D_MIN_TICK_MS || idle_tick_ms > SCENE2D_MAX_TICK_MS)
        idle_tick_ms = SCENE2D_IDLE_TICK_MS;
    if (busy_tick_ms < SCENE2D_MIN_TICK_MS || busy_tick_ms > SCENE2D_MAX_TICK_MS)
        busy_tick_ms = SCENE2D_BUSY_TICK_MS;
    rt->idle_tick_ms = idle_tick_ms;
    rt->busy_tick_ms = busy_tick_ms;
}

bool scene2d_register_sprite(scene2d_runtime_t *rt, uint8_t sprite_id, const scene2d_sprite_t *sprite)
{
    if (!rt || !sprite || sprite_id >= SCENE2D_MAX_SPRITES ||
        sprite->part_count > SCENE2D_MAX_SPRITE_PARTS) return false;
    rt->sprites[sprite_id] = *sprite;
    return true;
}

bool scene2d_set_bg_layer(scene2d_runtime_t *rt, uint8_t layer_idx, const scene2d_bg_layer_t *bg)
{
    if (!rt || !bg || layer_idx >= SCENE2D_MAX_BG_LAYERS) return false;
    rt->bg[layer_idx] = *bg;
    return true;
}

bool scene2d_register_hook(scene2d_runtime_t *rt, const scene2d_feedback_hook_t *hook)
{
    if (!rt || !hook || rt->hook_count >= SCENE2D_MAX_HOOKS) return false;
    rt->hooks[rt->hook_count++] = *hook;
    return true;
}

void scene2d_watch_overlap(scene2d_runtime_t *rt, uint8_t tag_a, uint8_t tag_b)
{
    if (!rt) return;
    rt->overlap_tag_a = tag_a;
    rt->overlap_tag_b = tag_b;
    rt->overlap_enabled = true;
}

bool scene2d_set_timer(scene2d_runtime_t *rt, uint8_t idx, uint16_t id, uint32_t period_ms)
{
    if (!rt || idx >= SCENE2D_MAX_TIMERS || !period_ms) return false;
    rt->timers[idx] = (scene2d_timer_t){.active = true, .id = id, .period_ms = period_ms, .accum_ms = 0};
    return true;
}

bool scene2d_apply_snapshot(scene2d_runtime_t *rt, const scene2d_snapshot_t *snap)
{
    if (!rt || !snap || snap->version != SCENE2D_VERSION ||
        snap->entity_count > SCENE2D_MAX_ENTITIES || snap->hud_count > SCENE2D_MAX_HUD_TEXTS)
        return false;
    rt->prev_snap_ms = rt->curr_snap_ms;
    rt->curr_snap_ms = snap->timestamp_ms;
    rt->snapshot_seq = snap->seq;
    rt->entity_count = snap->entity_count;
    memcpy(rt->entities, snap->entities, snap->entity_count * sizeof(scene2d_entity_t));
    rt->hud_count = snap->hud_count;
    memcpy(rt->hud, snap->hud, snap->hud_count * sizeof(scene2d_hud_text_t));
    rt->initialized = true;
    ++rt->lua_commits;
    return true;
}

void scene2d_on_touch(scene2d_runtime_t *rt, int16_t x, int16_t y, uint32_t now_ms)
{
    if (!rt || x < 0 || y < 0 || x >= LUA_APP_WIDTH || y >= LUA_APP_HEIGHT) return;

    /* 1) Hit-test topmost visible entity for Lua event delivery. */
    uint16_t hit_id = 0;
    int8_t best_layer = -128;
    for (unsigned i = 0; i < rt->entity_count; ++i) {
        const scene2d_entity_t *e = &rt->entities[i];
        if (!e->visible) continue;
        const int32_t ex = e->x_q8 >> 8, ey = e->y_q8 >> 8;
        const int32_t hw = (e->w > 0 ? e->w : 12) / 2, hh = (e->h > 0 ? e->h : 12) / 2;
        if (x >= ex - hw && x <= ex + hw && y >= ey - hh && y <= ey + hh && e->layer >= best_layer) {
            best_layer = e->layer;
            hit_id = e->id;
        }
    }
    push_event(rt, (scene2d_event_t){.kind = SCENE2D_EV_TOUCH, .entity_a = hit_id, .x = x, .y = y});

    /* 2) Execute pre-registered immediate-feedback hooks (<1 frame latency). */
    for (unsigned i = 0; i < rt->hook_count; ++i) {
        const scene2d_feedback_hook_t *hk = &rt->hooks[i];
        if (hk->kind == SCENE2D_HOOK_SPAWN_AT_TOUCH) {
            if (rt->entity_count < SCENE2D_MAX_ENTITIES) {
                scene2d_entity_t *e = &rt->entities[rt->entity_count++];
                *e = (scene2d_entity_t){
                    .id = 0xF000U + rt->entity_count, .tag = hk->spawn_tag,
                    .layer = hk->spawn_layer, .sprite_id = hk->spawn_sprite_id,
                    .visible = true, .temporary = true, .tint = hk->spawn_tint,
                    .x_q8 = (int32_t)x << 8, .y_q8 = (int32_t)y << 8,
                    .vx_q8 = hk->param_vx_q8, .vy_q8 = hk->param_vy_q8,
                    .scale_q8 = 256, .w = hk->spawn_w, .h = hk->spawn_h,
                    .motion = (hk->param_vx_q8 || hk->param_vy_q8)
                        ? SCENE2D_MOTION_LINEAR : SCENE2D_MOTION_STATIC,
                    .ttl_ms = hk->ttl_ms ? hk->ttl_ms : 400U,
                };
            }
            if (rt->has_word_snapshot) {
                rt->feedback_point_active = true;
                rt->feedback_x = x;
                rt->feedback_y = y;
                rt->feedback_at_ms = now_ms;
            }
        } else if (hk->kind == SCENE2D_HOOK_STEER_TAG) {
            for (unsigned j = 0; j < rt->entity_count; ++j) {
                scene2d_entity_t *e = &rt->entities[j];
                if (!e->visible || e->tag != hk->target_tag) continue;
                e->target_x_q8 = (int32_t)x << 8;
                e->target_y_q8 = e->y_q8; /* horizontal steer or seek */
                e->motion = SCENE2D_MOTION_SEEK;
                if (hk->param_vx_q8 > 0) e->max_speed_q8 = hk->param_vx_q8;
                e->target_notified = false;
            }
        }
    }
}

void scene2d_step_host(scene2d_runtime_t *rt, uint32_t dt_ms)
{
    if (!rt || !dt_ms) return;
    if (dt_ms > 200U) dt_ms = 200U;
    rt->host_ms += dt_ms;

    /* 1) Scroll background layers. */
    for (unsigned i = 0; i < SCENE2D_MAX_BG_LAYERS; ++i) {
        scene2d_bg_layer_t *bg = &rt->bg[i];
        if (!bg->active) continue;
        bg->scroll_x_q8 += (int32_t)(((int64_t)bg->scroll_vx_q8 * dt_ms) / 1000LL);
        bg->scroll_y_q8 += (int32_t)(((int64_t)bg->scroll_vy_q8 * dt_ms) / 1000LL);
    }

    /* 2) Integrate entity motion models and animation clips. */
    unsigned dst = 0;
    for (unsigned i = 0; i < rt->entity_count; ++i) {
        scene2d_entity_t e = rt->entities[i];
        if (e.temporary) {
            if (e.ttl_ms <= dt_ms) continue;
            e.ttl_ms -= dt_ms;
        }
        if (e.anim_speed_q8)
            e.anim_phase_q8 += (int32_t)(((int64_t)e.anim_speed_q8 * dt_ms) / 1000LL);

        switch (e.motion) {
        case SCENE2D_MOTION_STATIC:
            break;
        case SCENE2D_MOTION_LINEAR:
            e.x_q8 += (int32_t)(((int64_t)e.vx_q8 * dt_ms) / 1000LL);
            e.y_q8 += (int32_t)(((int64_t)e.vy_q8 * dt_ms) / 1000LL);
            break;
        case SCENE2D_MOTION_ACCEL_DRAG:
            e.vx_q8 += (int32_t)(((int64_t)e.ax_q8 * dt_ms) / 1000LL);
            e.vy_q8 += (int32_t)(((int64_t)e.ay_q8 * dt_ms) / 1000LL);
            if (e.drag_q8 > 0) {
                const int32_t damp = clamp_i32((e.drag_q8 * (int32_t)dt_ms) / 1000, 0, 256);
                e.vx_q8 -= (e.vx_q8 * damp) / 256;
                e.vy_q8 -= (e.vy_q8 * damp) / 256;
            }
            e.x_q8 += (int32_t)(((int64_t)e.vx_q8 * dt_ms) / 1000LL);
            e.y_q8 += (int32_t)(((int64_t)e.vy_q8 * dt_ms) / 1000LL);
            break;
        case SCENE2D_MOTION_SEEK: {
            const int32_t dx = e.target_x_q8 - e.x_q8;
            const int32_t dy = e.target_y_q8 - e.y_q8;
            const int32_t step = (int32_t)(((int64_t)(e.max_speed_q8 > 0 ? e.max_speed_q8 : 32 * 256) * dt_ms) / 1000LL);
            bool reached = true;
            if (dx > step) { e.x_q8 += step; reached = false; }
            else if (dx < -step) { e.x_q8 -= step; reached = false; }
            else e.x_q8 = e.target_x_q8;
            if (dy > step) { e.y_q8 += step; reached = false; }
            else if (dy < -step) { e.y_q8 -= step; reached = false; }
            else e.y_q8 = e.target_y_q8;
            if (reached && !e.target_notified) {
                e.target_notified = true;
                push_event(rt, (scene2d_event_t){
                    .kind = SCENE2D_EV_REACHED_TARGET, .entity_a = e.id, .tag_a = e.tag,
                    .x = (int16_t)(e.x_q8 >> 8), .y = (int16_t)(e.y_q8 >> 8),
                });
            }
            break;
        }
        case SCENE2D_MOTION_ANGULAR:
            e.rotation_q8 += (int32_t)(((int64_t)e.angular_vel_q8 * dt_ms) / 1000LL);
            break;
        }

        if (e.bounds_mode != SCENE2D_BOUNDS_NONE && e.max_x > e.min_x && e.max_y > e.min_y) {
            const int32_t lo_x = (int32_t)e.min_x << 8, hi_x = (int32_t)e.max_x << 8;
            const int32_t lo_y = (int32_t)e.min_y << 8, hi_y = (int32_t)e.max_y << 8;
            bool oob = false;
            if (e.x_q8 < lo_x || e.x_q8 > hi_x || e.y_q8 < lo_y || e.y_q8 > hi_y) oob = true;
            if (oob) {
                if (e.bounds_mode == SCENE2D_BOUNDS_CLAMP) {
                    e.x_q8 = clamp_i32(e.x_q8, lo_x, hi_x);
                    e.y_q8 = clamp_i32(e.y_q8, lo_y, hi_y);
                } else if (e.bounds_mode == SCENE2D_BOUNDS_BOUNCE) {
                    if (e.x_q8 < lo_x) { e.x_q8 = lo_x; e.vx_q8 = -e.vx_q8; }
                    else if (e.x_q8 > hi_x) { e.x_q8 = hi_x; e.vx_q8 = -e.vx_q8; }
                    if (e.y_q8 < lo_y) { e.y_q8 = lo_y; e.vy_q8 = -e.vy_q8; }
                    else if (e.y_q8 > hi_y) { e.y_q8 = hi_y; e.vy_q8 = -e.vy_q8; }
                } else if (e.bounds_mode == SCENE2D_BOUNDS_WRAP) {
                    if (e.x_q8 < lo_x) e.x_q8 = hi_x;
                    else if (e.x_q8 > hi_x) e.x_q8 = lo_x;
                    if (e.y_q8 < lo_y) e.y_q8 = hi_y;
                    else if (e.y_q8 > hi_y) e.y_q8 = lo_y;
                }
                push_event(rt, (scene2d_event_t){
                    .kind = SCENE2D_EV_OUT_OF_BOUNDS, .entity_a = e.id, .tag_a = e.tag,
                    .x = (int16_t)(e.x_q8 >> 8), .y = (int16_t)(e.y_q8 >> 8),
                });
            }
        }
        rt->entities[dst++] = e;
    }
    rt->entity_count = (uint8_t)dst;

    /* 3) Emit tagged AABB overlap events. */
    if (rt->overlap_enabled) {
        for (unsigned i = 0; i < rt->entity_count; ++i) {
            const scene2d_entity_t *a = &rt->entities[i];
            if (!a->visible || a->tag != rt->overlap_tag_a) continue;
            for (unsigned j = 0; j < rt->entity_count; ++j) {
                if (i == j) continue;
                const scene2d_entity_t *b = &rt->entities[j];
                if (!b->visible || b->tag != rt->overlap_tag_b) continue;
                if (aabb_overlap(a, b)) {
                    push_event(rt, (scene2d_event_t){
                        .kind = SCENE2D_EV_OVERLAP, .entity_a = a->id, .entity_b = b->id,
                        .tag_a = a->tag, .tag_b = b->tag,
                        .x = (int16_t)(a->x_q8 >> 8), .y = (int16_t)(a->y_q8 >> 8),
                    });
                }
            }
        }
    }

    /* 4) Advance host timers. */
    for (unsigned i = 0; i < SCENE2D_MAX_TIMERS; ++i) {
        scene2d_timer_t *tm = &rt->timers[i];
        if (!tm->active || !tm->period_ms) continue;
        tm->accum_ms += dt_ms;
        if (tm->accum_ms >= tm->period_ms) {
            tm->accum_ms -= tm->period_ms;
            push_event(rt, (scene2d_event_t){.kind = SCENE2D_EV_TIMER, .entity_a = tm->id});
        }
    }
}

bool scene2d_pop_event(scene2d_runtime_t *rt, scene2d_event_t *out)
{
    if (!rt || !out || !rt->event_count) return false;
    *out = rt->events[rt->event_head];
    rt->event_head = (uint8_t)((rt->event_head + 1U) % SCENE2D_MAX_EVENTS);
    --rt->event_count;
    return true;
}

static void emit_rect(lua_app_frame_t *out, int32_t x, int32_t y, int32_t w, int32_t h,
                      uint32_t color, bool rounded)
{
    if (out->count >= LUA_APP_SHAPES || w <= 0 || h <= 0) return;
    if (x + w <= 0 || y + h <= 0 || x >= LUA_APP_WIDTH || y >= LUA_APP_HEIGHT) return;
    const int32_t x1 = clamp_i32(x, 0, LUA_APP_WIDTH);
    const int32_t y1 = clamp_i32(y, 0, LUA_APP_HEIGHT);
    const int32_t x2 = clamp_i32(x + w, 0, LUA_APP_WIDTH);
    const int32_t y2 = clamp_i32(y + h, 0, LUA_APP_HEIGHT);
    if (x2 <= x1 || y2 <= y1) return;
    out->scene[out->count++] = (lua_app_shape_t){
        .x = (int16_t)x1, .y = (int16_t)y1, .w = (int16_t)(x2 - x1), .h = (int16_t)(y2 - y1),
        .color = color, .rounded = rounded,
    };
}

bool scene2d_render_frame(const scene2d_runtime_t *rt, lua_app_frame_t *out)
{
    if (!rt || !out) return false;
    *out = (lua_app_frame_t){0};

    /* 1) Scrolling background layers. */
    for (unsigned i = 0; i < SCENE2D_MAX_BG_LAYERS; ++i) {
        const scene2d_bg_layer_t *bg = &rt->bg[i];
        if (!bg->active) continue;
        emit_rect(out, bg->x, bg->y, bg->w, bg->h, bg->color, false);
        if (bg->stripe_spacing > 0 && bg->stripe_w > 0 && bg->stripe_h > 0) {
            const int32_t off_y = ((bg->scroll_y_q8 >> 8) % bg->stripe_spacing + bg->stripe_spacing) % bg->stripe_spacing;
            const int32_t cx = bg->x + (bg->w - bg->stripe_w) / 2;
            for (int32_t sy = bg->y - bg->stripe_spacing + off_y; sy < bg->y + bg->h; sy += bg->stripe_spacing)
                emit_rect(out, cx, sy, bg->stripe_w, bg->stripe_h, bg->stripe_color, false);
        }
    }

    /* 2) Entities sorted by layer/z. */
    uint8_t order[SCENE2D_MAX_ENTITIES];
    for (unsigned i = 0; i < rt->entity_count; ++i) order[i] = (uint8_t)i;
    for (unsigned i = 1; i < rt->entity_count; ++i) {
        const uint8_t key = order[i];
        unsigned j = i;
        while (j > 0 && rt->entities[order[j - 1]].layer > rt->entities[key].layer) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = key;
    }
    for (unsigned k = 0; k < rt->entity_count; ++k) {
        const scene2d_entity_t *e = &rt->entities[order[k]];
        if (!e->visible || e->sprite_id >= SCENE2D_MAX_SPRITES) continue;
        const scene2d_sprite_t *sp = &rt->sprites[e->sprite_id];
        const int32_t ex = e->x_q8 >> 8, ey = e->y_q8 >> 8;
        const int32_t scale = e->scale_q8 > 0 ? e->scale_q8 : 256;
        const unsigned phase = (unsigned)((e->anim_phase_q8 >> 8) & 3);
        const int32_t wobble = sp->anim_dy[phase];
        for (unsigned p = 0; p < sp->part_count; ++p) {
            const scene2d_sprite_part_t *pt = &sp->parts[p];
            const int32_t px = ex + ((pt->dx * scale) >> 8);
            const int32_t py = ey + ((pt->dy * scale) >> 8) + wobble;
            const int32_t pw = (pt->w * scale) >> 8;
            const int32_t ph = (pt->h * scale) >> 8;
            emit_rect(out, px, py, pw > 0 ? pw : 1, ph > 0 ? ph : 1,
                      e->tint ? e->tint : pt->color, pt->rounded);
        }
    }

    /* 3) HUD / text primitives. */
    const unsigned max_texts = (unsigned)(sizeof(out->texts) / sizeof(out->texts[0]));
    for (unsigned i = 0; i < rt->hud_count && out->text_count < max_texts; ++i) {
        const scene2d_hud_text_t *h = &rt->hud[i];
        if (!h->active) continue;
        const unsigned idx = out->text_count++;
        out->texts[idx].x = h->x;
        out->texts[idx].y = h->y;
        out->texts[idx].color = h->color;
        strncpy(out->texts[idx].text, h->text, sizeof(out->texts[idx].text) - 1);
        out->texts[idx].text[sizeof(out->texts[idx].text) - 1] = 0;
    }
    return true;
}

bool scene2d_lua_due(const scene2d_runtime_t *rt, uint64_t now_us, bool busy_mode, bool has_urgent_input)
{
    if (!rt || !rt->initialized) return false;
    if (has_urgent_input) return true;
    const uint64_t period_us = (uint64_t)(busy_mode ? rt->busy_tick_ms : rt->idle_tick_ms) * 1000ULL;
    return !rt->last_lua_submit_us || now_us - rt->last_lua_submit_us >= period_us;
}

/* ---------- Generic checkpoint-word interpolation for SCN1 asset packages ---------- */

static int32_t compute_track_vel_q8(int32_t prev_pos, int32_t curr_pos, uint32_t dt_ms)
{
    if (dt_ms < 20U || dt_ms > 2000U) return 0;
    const int64_t v = ((int64_t)(curr_pos - prev_pos) * 1000LL * 256LL) / (int64_t)dt_ms;
    return clamp_i32((int32_t)v, -SCENE2D_MAX_SPEED_Q8, SCENE2D_MAX_SPEED_Q8);
}

static int32_t bounce_track(int32_t pos, int32_t lo, int32_t hi, int32_t *dir)
{
    if (pos < lo) { pos = lo + (lo - pos); if (pos > hi) pos = hi; if (dir) *dir = 1; }
    else if (pos > hi) { pos = hi - (pos - hi); if (pos < lo) pos = lo; if (dir) *dir = -1; }
    return pos;
}

void scene2d_bind_word_track(scene2d_runtime_t *rt, uint8_t idx, uint8_t x_word, uint8_t y_word,
                             uint8_t dir_word, int16_t min_x, int16_t min_y, int16_t max_x, int16_t max_y)
{
    if (!rt || idx >= 2U || x_word >= LUA_APP_CHECKPOINT_WORDS ||
        y_word >= LUA_APP_CHECKPOINT_WORDS || dir_word >= LUA_APP_CHECKPOINT_WORDS) return;
    rt->tracks[idx] = (scene2d_word_track_t){
        .active = true, .x_word = x_word, .y_word = y_word, .dir_word = dir_word,
        .min_x = min_x, .min_y = min_y, .max_x = max_x, .max_y = max_y,
    };
}

void scene2d_bind_word_clock(scene2d_runtime_t *rt, uint8_t clock_word,
                             uint8_t feedback_first, uint8_t feedback_last, uint32_t feedback_ttl_ms)
{
    if (!rt || clock_word >= LUA_APP_CHECKPOINT_WORDS) return;
    rt->clock_word = clock_word;
    rt->feedback_slot_first = feedback_first;
    rt->feedback_slot_last = feedback_last;
    rt->feedback_ttl_ms = feedback_ttl_ms ? feedback_ttl_ms : 450U;
}

void scene2d_commit_words(scene2d_runtime_t *rt, const lua_app_checkpoint_t *committed, uint32_t now_ms)
{
    if (!rt || !committed) return;
    const uint32_t dt_ms = rt->has_word_snapshot && now_ms >= rt->curr_snap_ms ? now_ms - rt->curr_snap_ms : 0;
    const uint32_t prev_extrap = dt_ms > SCENE2D_EXTRAP_MAX_MS ? SCENE2D_EXTRAP_MAX_MS : dt_ms;
    for (unsigned i = 0; i < 2U; ++i) {
        scene2d_word_track_t *tr = &rt->tracks[i];
        if (!tr->active) continue;
        const int32_t nx = committed->words[tr->x_word], ny = committed->words[tr->y_word];
        if (rt->has_word_snapshot && tr->last_x > 0 && nx > 0) {
            /* Compute where the C host was currently displaying this track so
             * the new Lua snapshot blends smoothly without snapping backwards. */
            const int32_t rem_blend = dt_ms < SCENE2D_BLEND_MS ? (int32_t)(SCENE2D_BLEND_MS - dt_ms) : 0;
            const int32_t old_err_x = (int32_t)(((int64_t)tr->err_x_q8 * rem_blend) / SCENE2D_BLEND_MS);
            const int32_t old_err_y = (int32_t)(((int64_t)tr->err_y_q8 * rem_blend) / SCENE2D_BLEND_MS);
            const int32_t disp_x_q8 = (tr->last_x << 8) +
                (int32_t)(((int64_t)tr->vx_q8 * prev_extrap) / 1000LL) + old_err_x;
            const int32_t disp_y_q8 = (tr->last_y << 8) +
                (int32_t)(((int64_t)tr->vy_q8 * prev_extrap) / 1000LL) + old_err_y;
            const int32_t ex = disp_x_q8 - (nx << 8);
            const int32_t ey = disp_y_q8 - (ny << 8);
            const int32_t max_err = 32 << 8;
            tr->err_x_q8 = (ex > max_err || ex < -max_err) ? 0 : ex;
            tr->err_y_q8 = (ey > max_err || ey < -max_err) ? 0 : ey;

            const int32_t mvx = compute_track_vel_q8(tr->last_x, nx, dt_ms);
            const int32_t mvy = compute_track_vel_q8(tr->last_y, ny, dt_ms);
            tr->vx_q8 = tr->vx_q8 ? ((tr->vx_q8 * 3 + mvx) / 4) : mvx;
            tr->vy_q8 = tr->vy_q8 ? ((tr->vy_q8 * 3 + mvy) / 4) : mvy;
        } else {
            tr->vx_q8 = tr->vy_q8 = 0;
            tr->err_x_q8 = tr->err_y_q8 = 0;
        }
        tr->last_x = nx;
        tr->last_y = ny;
    }
    rt->curr_words = *committed;
    rt->prev_snap_ms = rt->curr_snap_ms;
    rt->curr_snap_ms = now_ms;
    rt->has_word_snapshot = true;
    rt->initialized = true;
    ++rt->snapshot_seq;
    ++rt->lua_commits;

    if (rt->feedback_point_active) {
        bool reconciled = false;
        for (unsigned w = rt->feedback_slot_first; w <= rt->feedback_slot_last && w < LUA_APP_CHECKPOINT_WORDS; ++w)
            if (committed->words[w] != 0) { reconciled = true; break; }
        if (reconciled || (now_ms >= rt->feedback_at_ms && now_ms - rt->feedback_at_ms >= rt->feedback_ttl_ms))
            rt->feedback_point_active = false;
    }
}

void scene2d_synthesize_words(const scene2d_runtime_t *rt, uint32_t now_ms, lua_app_checkpoint_t *out)
{
    if (!rt || !out) return;
    *out = rt->curr_words;
    if (!rt->has_word_snapshot || out->version != LUA_APP_CHECKPOINT_VERSION) return;

    const uint32_t elapsed_ms = now_ms >= rt->curr_snap_ms ? now_ms - rt->curr_snap_ms : 0;
    const uint32_t extrap_ms = elapsed_ms > SCENE2D_EXTRAP_MAX_MS ? SCENE2D_EXTRAP_MAX_MS : elapsed_ms;
    const int32_t rem_blend = elapsed_ms < SCENE2D_BLEND_MS ? (int32_t)(SCENE2D_BLEND_MS - elapsed_ms) : 0;
    out->words[rt->clock_word] = (int32_t)now_ms;

    for (unsigned i = 0; i < 2U; ++i) {
        const scene2d_word_track_t *tr = &rt->tracks[i];
        if (!tr->active || out->words[tr->x_word] <= 0) continue;
        int32_t dir = out->words[tr->dir_word] >= 0 ? 1 : -1;
        int32_t vx = tr->vx_q8;
        if (!vx && i == 0 && elapsed_ms > 200U) vx = dir * (18 * 256);
        const int32_t blend_x_q8 = (int32_t)(((int64_t)tr->err_x_q8 * rem_blend) / SCENE2D_BLEND_MS);
        const int32_t blend_y_q8 = (int32_t)(((int64_t)tr->err_y_q8 * rem_blend) / SCENE2D_BLEND_MS);
        const int32_t dx_q8 = (int32_t)(((int64_t)vx * extrap_ms) / 1000LL) + blend_x_q8;
        const int32_t dy_q8 = (int32_t)(((int64_t)tr->vy_q8 * extrap_ms) / 1000LL) + blend_y_q8;
        const int32_t dx = (dx_q8 >= 0 ? (dx_q8 + 128) : (dx_q8 - 128)) / 256;
        const int32_t dy = (dy_q8 >= 0 ? (dy_q8 + 128) : (dy_q8 - 128)) / 256;
        out->words[tr->x_word] = bounce_track(out->words[tr->x_word] + dx, tr->min_x, tr->max_x, &dir);
        out->words[tr->y_word] = clamp_i32(out->words[tr->y_word] + dy, tr->min_y, tr->max_y);
        out->words[tr->dir_word] = dir;
    }

    if (rt->feedback_point_active && now_ms >= rt->feedback_at_ms &&
        now_ms - rt->feedback_at_ms < rt->feedback_ttl_ms) {
        const uint32_t age = now_ms - rt->feedback_at_ms;
        const int32_t py = clamp_i32((int32_t)rt->feedback_y + (int32_t)(age / 35U), 12, 154);
        const int32_t packed = ((int32_t)rt->feedback_x & 511) | (py << 9);
        for (unsigned w = rt->feedback_slot_first; w <= rt->feedback_slot_last && w < LUA_APP_CHECKPOINT_WORDS; ++w) {
            if (out->words[w] == 0) { out->words[w] = packed; break; }
        }
    }
}

/* --- Generic Dirty-Rect Partial Redraw + Static Background Cache --- */

uint16_t scene2d_rgb888_to_565(uint32_t rgb888, bool swap)
{
    const uint16_t r = (uint16_t)((rgb888 >> 16) & 0xFFU);
    const uint16_t g = (uint16_t)((rgb888 >> 8) & 0xFFU);
    const uint16_t b = (uint16_t)(rgb888 & 0xFFU);
    const uint16_t c = (uint16_t)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
    return swap ? (uint16_t)((c >> 8) | (c << 8)) : c;
}

void scene2d_fb_init(scene2d_fb_t *fb, uint16_t *pixels, uint16_t *bg_cache,
                     int16_t width, int16_t height, bool rgb565_swap)
{
    if (!fb) return;
    memset(fb, 0, sizeof(*fb));
    fb->pixels = pixels;
    fb->bg_cache = bg_cache;
    fb->width = width;
    fb->height = height;
    fb->rgb565_swap = rgb565_swap;
}

void scene2d_fb_invalidate(scene2d_fb_t *fb)
{
    if (!fb) return;
    fb->bg_valid = false;
    fb->static_prefix = 0;
    fb->static_hash = 0;
}

static uint32_t rect_area(scene2d_rect_t r)
{
    if (r.x2 < r.x1 || r.y2 < r.y1) return 0;
    return (uint32_t)(r.x2 - r.x1 + 1) * (uint32_t)(r.y2 - r.y1 + 1);
}

static scene2d_rect_t rect_union(scene2d_rect_t a, scene2d_rect_t b)
{
    return (scene2d_rect_t){
        .x1 = a.x1 < b.x1 ? a.x1 : b.x1,
        .y1 = a.y1 < b.y1 ? a.y1 : b.y1,
        .x2 = a.x2 > b.x2 ? a.x2 : b.x2,
        .y2 = a.y2 > b.y2 ? a.y2 : b.y2,
    };
}

void scene2d_dirty_add(scene2d_dirty_list_t *list, scene2d_rect_t r, int16_t w, int16_t h)
{
    if (!list || w <= 0 || h <= 0) return;
    if (r.x1 < 0) r.x1 = 0;
    if (r.y1 < 0) r.y1 = 0;
    if (r.x2 >= w) r.x2 = (int16_t)(w - 1);
    if (r.y2 >= h) r.y2 = (int16_t)(h - 1);
    if (r.x2 < r.x1 || r.y2 < r.y1) return;

    for (;;) {
        unsigned best = 0;
        uint32_t best_growth = UINT32_MAX;
        bool economical = false;
        const uint32_t area = rect_area(r);
        scene2d_rect_t best_u = r;
        for (unsigned i = 0; i < list->count; ++i) {
            const scene2d_rect_t u = rect_union(r, list->rects[i]);
            const uint32_t extra = rect_area(u) - rect_area(list->rects[i]);
            if (extra >= best_growth) continue;
            best_growth = extra;
            best = i;
            best_u = u;
            economical = extra <= area;
        }
        if (!economical && list->count < SCENE2D_MAX_DIRTY_RECTS) {
            list->rects[list->count++] = r;
            return;
        }
        r = best_u;
        list->rects[best] = list->rects[--list->count];
    }
}

static bool shapes_equal(const lua_app_shape_t *a, const lua_app_shape_t *b)
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h &&
           a->color == b->color && a->rounded == b->rounded;
}

static uint32_t hash_shapes(const lua_app_shape_t *shapes, unsigned count)
{
    uint32_t h = 2166136261U;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t v[4] = {
            ((uint32_t)(uint16_t)shapes[i].x << 16) | (uint16_t)shapes[i].y,
            ((uint32_t)(uint16_t)shapes[i].w << 16) | (uint16_t)shapes[i].h,
            shapes[i].color,
            shapes[i].rounded ? 1U : 0U,
        };
        for (unsigned k = 0; k < 4U; ++k) {
            h ^= v[k];
            h *= 16777619U;
        }
    }
    return h;
}

static void fill_span(uint16_t *row, int32_t x1, int32_t x2, uint16_t color)
{
    for (int32_t x = x1; x <= x2; ++x) row[x] = color;
}

static void raster_shape_clipped(uint16_t *buf, int16_t w, int16_t h, bool swap,
                                 const lua_app_shape_t *s, scene2d_rect_t clip)
{
    if (s->w <= 0 || s->h <= 0) return;
    const int32_t sx1 = s->x, sy1 = s->y;
    const int32_t sx2 = (int32_t)s->x + s->w - 1, sy2 = (int32_t)s->y + s->h - 1;
    int32_t x1 = sx1 > clip.x1 ? sx1 : clip.x1;
    int32_t y1 = sy1 > clip.y1 ? sy1 : clip.y1;
    int32_t x2 = sx2 < clip.x2 ? sx2 : clip.x2;
    int32_t y2 = sy2 < clip.y2 ? sy2 : clip.y2;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 >= w) x2 = w - 1;
    if (y2 >= h) y2 = h - 1;
    if (x2 < x1 || y2 < y1) return;

    const uint16_t color = scene2d_rgb888_to_565(s->color, swap);
    if (!s->rounded || s->w <= 2 || s->h <= 2) {
        for (int32_t y = y1; y <= y2; ++y) fill_span(buf + y * w, x1, x2, color);
        return;
    }

    /* Pill / circle shape (matches LV_RADIUS_CIRCLE). */
    const int32_t min_dim = s->w < s->h ? s->w : s->h;
    const int32_t r2 = min_dim; /* diameter = 2*radius */
    const int32_t r_sq = r2 * r2; /* (2*r)^2 */
    const int32_t left_cx2 = 2 * sx1 + min_dim;
    const int32_t right_cx2 = 2 * (sx2 + 1) - min_dim;
    const int32_t top_cy2 = 2 * sy1 + min_dim;
    const int32_t bot_cy2 = 2 * (sy2 + 1) - min_dim;

    for (int32_t y = y1; y <= y2; ++y) {
        const int32_t py2 = 2 * y + 1;
        int32_t dy2 = 0;
        if (py2 < top_cy2) dy2 = top_cy2 - py2;
        else if (py2 > bot_cy2) dy2 = py2 - bot_cy2;

        if (dy2 == 0) {
            fill_span(buf + y * w, x1, x2, color);
            continue;
        }
        const int32_t rem = r_sq - dy2 * dy2;
        if (rem < 0) continue;
        /* Integer floor(sqrt(rem)) for exact symmetric horizontal span. */
        int32_t dx2 = 0;
        int32_t step = r2;
        while (step > 0) {
            while ((dx2 + step) * (dx2 + step) <= rem) dx2 += step;
            step >>= 1;
        }
        int32_t rx1 = (left_cx2 - dx2) / 2;
        int32_t rx2 = (right_cx2 + dx2 - 1) / 2;
        if (rx1 < x1) rx1 = x1;
        if (rx2 > x2) rx2 = x2;
        if (rx1 <= rx2) fill_span(buf + y * w, rx1, rx2, color);
    }
}

void scene2d_fb_render_full(scene2d_fb_t *fb, const lua_app_frame_t *frame)
{
    if (!fb || !fb->pixels || !frame || fb->width <= 0 || fb->height <= 0) return;
    memset(fb->pixels, 0, (size_t)fb->width * (size_t)fb->height * sizeof(uint16_t));
    const scene2d_rect_t full = {0, 0, (int16_t)(fb->width - 1), (int16_t)(fb->height - 1)};
    for (unsigned i = 0; i < frame->count; ++i)
        raster_shape_clipped(fb->pixels, fb->width, fb->height, fb->rgb565_swap, &frame->scene[i], full);
}

void scene2d_fb_render_dirty(scene2d_fb_t *fb, const lua_app_frame_t *prev,
                             const lua_app_frame_t *next, scene2d_dirty_list_t *dirty_out)
{
    if (!fb || !fb->pixels || !next || fb->width <= 0 || fb->height <= 0) return;
    scene2d_dirty_list_t local_dirty = {0};
    scene2d_dirty_list_t *dirty = dirty_out ? dirty_out : &local_dirty;
    memset(dirty, 0, sizeof(*dirty));

    const scene2d_rect_t full = {0, 0, (int16_t)(fb->width - 1), (int16_t)(fb->height - 1)};
    const uint32_t full_pixels = (uint32_t)fb->width * (uint32_t)fb->height;

    /* Determine identical leading static background prefix. */
    unsigned prefix = 0;
    if (prev) {
        const unsigned common = prev->count < next->count ? prev->count : next->count;
        while (prefix < common && shapes_equal(&prev->scene[prefix], &next->scene[prefix])) ++prefix;
    }

    if (!prev || !fb->bg_cache || prefix == 0) {
        /* First frame, no cache buffer, or scrolling/changed background -> full fallback. */
        scene2d_fb_render_full(fb, next);
        fb->bg_valid = false;
        fb->static_prefix = 0;
        fb->static_hash = 0;
        dirty->rects[0] = full;
        dirty->count = 1;
        dirty->full_redraw = true;
        dirty->dirty_pixels = full_pixels;
        ++fb->full_fallbacks;
        fb->last_dirty_pixels = full_pixels;
        if (full_pixels > fb->max_dirty_pixels) fb->max_dirty_pixels = full_pixels;
        fb->total_dirty_pixels += full_pixels;
        ++fb->fb_frames;
        return;
    }

    const uint32_t prefix_hash = hash_shapes(next->scene, prefix);
    if (!fb->bg_valid || prefix < fb->static_prefix || prefix_hash != fb->static_hash) {
        /* Rebuild static background cache once for the discovered static prefix.
         * Note: if prefix > fb->static_prefix on a later frame when a dynamic
         * shape momentarily stood still, keep the smaller cached static_prefix
         * so we do not thrash the cache! */
        if (!fb->bg_valid || prefix < fb->static_prefix ||
            hash_shapes(next->scene, fb->static_prefix) != fb->static_hash) {
            memset(fb->bg_cache, 0, (size_t)full_pixels * sizeof(uint16_t));
            for (unsigned i = 0; i < prefix; ++i)
                raster_shape_clipped(fb->bg_cache, fb->width, fb->height, fb->rgb565_swap,
                                     &next->scene[i], full);
            fb->static_prefix = (uint16_t)prefix;
            fb->static_hash = prefix_hash;
            fb->bg_valid = true;

            memcpy(fb->pixels, fb->bg_cache, (size_t)full_pixels * sizeof(uint16_t));
            for (unsigned i = prefix; i < next->count; ++i)
                raster_shape_clipped(fb->pixels, fb->width, fb->height, fb->rgb565_swap,
                                     &next->scene[i], full);
            dirty->rects[0] = full;
            dirty->count = 1;
            dirty->full_redraw = true;
            dirty->dirty_pixels = full_pixels;
            ++fb->full_fallbacks;
            fb->last_dirty_pixels = full_pixels;
            if (full_pixels > fb->max_dirty_pixels) fb->max_dirty_pixels = full_pixels;
            fb->total_dirty_pixels += full_pixels;
            ++fb->fb_frames;
            return;
        }
    }

    /* Steady-state partial dirty-rect path: static_prefix is cached in bg_cache. */
    const unsigned dyn_start = fb->static_prefix;
    const unsigned max_count = prev->count > next->count ? prev->count : next->count;
    for (unsigned i = dyn_start; i < max_count; ++i) {
        if (i < prev->count && i < next->count && shapes_equal(&prev->scene[i], &next->scene[i]))
            continue;
        if (i < prev->count && prev->scene[i].w > 0 && prev->scene[i].h > 0) {
            const lua_app_shape_t *s = &prev->scene[i];
            scene2d_dirty_add(dirty, (scene2d_rect_t){
                s->x, s->y, (int16_t)(s->x + s->w - 1), (int16_t)(s->y + s->h - 1)
            }, fb->width, fb->height);
        }
        if (i < next->count && next->scene[i].w > 0 && next->scene[i].h > 0) {
            const lua_app_shape_t *s = &next->scene[i];
            scene2d_dirty_add(dirty, (scene2d_rect_t){
                s->x, s->y, (int16_t)(s->x + s->w - 1), (int16_t)(s->y + s->h - 1)
            }, fb->width, fb->height);
        }
    }

    /* Partial text damage: only invalidate changed text bands instead of full screen. */
    const unsigned max_texts = prev->text_count > next->text_count ? prev->text_count : next->text_count;
    for (unsigned i = 0; i < max_texts; ++i) {
        const bool same = i < prev->text_count && i < next->text_count &&
            prev->texts[i].x == next->texts[i].x && prev->texts[i].y == next->texts[i].y &&
            prev->texts[i].color == next->texts[i].color &&
            strcmp(prev->texts[i].text, next->texts[i].text) == 0;
        if (same) continue;
        if (i < prev->text_count) {
            scene2d_dirty_add(dirty, (scene2d_rect_t){
                prev->texts[i].x, prev->texts[i].y,
                (int16_t)(fb->width - 1), (int16_t)(prev->texts[i].y + 24)
            }, fb->width, fb->height);
        }
        if (i < next->text_count) {
            scene2d_dirty_add(dirty, (scene2d_rect_t){
                next->texts[i].x, next->texts[i].y,
                (int16_t)(fb->width - 1), (int16_t)(next->texts[i].y + 24)
            }, fb->width, fb->height);
        }
    }

    uint32_t total_px = 0;
    for (unsigned d = 0; d < dirty->count; ++d) {
        const scene2d_rect_t r = dirty->rects[d];
        const size_t row_bytes = (size_t)(r.x2 - r.x1 + 1) * sizeof(uint16_t);
        for (int16_t y = r.y1; y <= r.y2; ++y) {
            const size_t off = (size_t)y * (size_t)fb->width + (size_t)r.x1;
            memcpy(fb->pixels + off, fb->bg_cache + off, row_bytes);
        }
        for (unsigned i = dyn_start; i < next->count; ++i)
            raster_shape_clipped(fb->pixels, fb->width, fb->height, fb->rgb565_swap, &next->scene[i], r);
        total_px += rect_area(r);
    }

    dirty->dirty_pixels = total_px;
    fb->last_dirty_pixels = total_px;
    if (total_px > fb->max_dirty_pixels) fb->max_dirty_pixels = total_px;
    fb->total_dirty_pixels += total_px;
    ++fb->fb_frames;
}
