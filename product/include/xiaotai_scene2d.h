#ifndef XIAOTAI_SCENE2D_H
#define XIAOTAI_SCENE2D_H

#include <stdbool.h>
#include <stdint.h>
#include "xiaotai_lua_app.h"

enum {
    SCENE2D_VERSION          = 1U,
    SCENE2D_MAX_ENTITIES     = 24U,
    SCENE2D_MAX_SPRITES      = 16U,
    SCENE2D_MAX_SPRITE_PARTS = 6U,
    SCENE2D_MAX_BG_LAYERS    = 4U,
    SCENE2D_MAX_HUD_TEXTS    = 4U,
    SCENE2D_MAX_HOOKS        = 4U,
    SCENE2D_MAX_EVENTS       = 16U,
    SCENE2D_MAX_TIMERS       = 4U,
    SCENE2D_IDLE_TICK_MS     = 125U, /* 8 Hz default Lua logic tick (5-10 Hz) */
    SCENE2D_BUSY_TICK_MS     = 250U, /* 4 Hz lower Lua logic tick under call/load */
    SCENE2D_MIN_TICK_MS      = 100U,
    SCENE2D_MAX_TICK_MS      = 250U,
    SCENE2D_EXTRAP_MAX_MS    = 600U,
    SCENE2D_BLEND_MS         = 260U, /* Smooth snapshot reconciliation window (bridges 4Hz call & remote updates) */
    SCENE2D_HOST_MIN_FRAME_US = 25000U, /* Avoid 33ms LVGL timer aliasing skips */
    SCENE2D_LUA_CPU_US       = 15000U, /* Async logic-lane runaway CPU cap */
    SCENE2D_LUA_WALL_US      = 1000000U, /* Async logic-lane wall deadline under audio preemption */
};

typedef enum {
    SCENE2D_MOTION_STATIC = 0,
    SCENE2D_MOTION_LINEAR,
    SCENE2D_MOTION_ACCEL_DRAG,
    SCENE2D_MOTION_SEEK,
    SCENE2D_MOTION_ANGULAR,
} scene2d_motion_t;

typedef enum {
    SCENE2D_BOUNDS_NONE = 0,
    SCENE2D_BOUNDS_CLAMP,
    SCENE2D_BOUNDS_BOUNCE,
    SCENE2D_BOUNDS_WRAP,
} scene2d_bounds_mode_t;

typedef enum {
    SCENE2D_HOOK_NONE = 0,
    SCENE2D_HOOK_SPAWN_AT_TOUCH,
    SCENE2D_HOOK_STEER_TAG,
} scene2d_hook_kind_t;

typedef enum {
    SCENE2D_EV_NONE = 0,
    SCENE2D_EV_TOUCH,
    SCENE2D_EV_REACHED_TARGET,
    SCENE2D_EV_OVERLAP,
    SCENE2D_EV_OUT_OF_BOUNDS,
    SCENE2D_EV_TIMER,
} scene2d_event_kind_t;

typedef struct {
    int16_t dx, dy, w, h;
    uint32_t color;
    bool rounded;
} scene2d_sprite_part_t;

typedef struct {
    uint8_t part_count;
    scene2d_sprite_part_t parts[SCENE2D_MAX_SPRITE_PARTS];
    int8_t anim_dy[4]; /* per-phase vertical/tail wobble offset */
} scene2d_sprite_t;

typedef struct {
    bool active;
    int16_t x, y, w, h;
    uint32_t color, stripe_color;
    int16_t stripe_w, stripe_h, stripe_spacing;
    int32_t scroll_x_q8, scroll_y_q8;
    int32_t scroll_vx_q8, scroll_vy_q8;
} scene2d_bg_layer_t;

typedef struct {
    bool active;
    int16_t x, y;
    uint32_t color;
    char text[24];
} scene2d_hud_text_t;

typedef struct {
    uint16_t id;
    uint8_t tag;
    int8_t layer;
    uint8_t sprite_id;
    bool visible;
    bool temporary; /* host-spawned immediate feedback entity */
    uint32_t tint;
    int32_t x_q8, y_q8;
    int32_t vx_q8, vy_q8;
    int32_t ax_q8, ay_q8;
    int32_t drag_q8;        /* 0..256 damping per second */
    int32_t rotation_q8;    /* degrees * 256 */
    int32_t angular_vel_q8;
    int32_t scale_q8;       /* 256 = 1.0x */
    int16_t w, h;           /* hit-test / overlap box */
    uint8_t clip_id;
    int32_t anim_phase_q8;
    int32_t anim_speed_q8;  /* phases per second * 256 */
    scene2d_motion_t motion;
    int32_t target_x_q8, target_y_q8;
    int32_t max_speed_q8;
    int32_t turn_rate_q8;
    scene2d_bounds_mode_t bounds_mode;
    int16_t min_x, min_y, max_x, max_y;
    uint32_t ttl_ms;
    bool target_notified;
} scene2d_entity_t;

typedef struct {
    scene2d_hook_kind_t kind;
    uint8_t target_tag;
    uint8_t spawn_sprite_id;
    uint8_t spawn_tag;
    int8_t spawn_layer;
    uint32_t spawn_tint;
    int32_t param_vx_q8, param_vy_q8;
    uint32_t ttl_ms;
    int16_t spawn_w, spawn_h;
} scene2d_feedback_hook_t;

typedef struct {
    scene2d_event_kind_t kind;
    uint16_t entity_a, entity_b;
    uint8_t tag_a, tag_b;
    int16_t x, y;
} scene2d_event_t;

typedef struct {
    bool active;
    uint16_t id;
    uint32_t period_ms, accum_ms;
} scene2d_timer_t;

typedef struct {
    uint32_t version;
    uint32_t seq;
    uint32_t timestamp_ms;
    uint8_t entity_count;
    scene2d_entity_t entities[SCENE2D_MAX_ENTITIES];
    uint8_t hud_count;
    scene2d_hud_text_t hud[SCENE2D_MAX_HUD_TEXTS];
} scene2d_snapshot_t;

/* Generic word-slot adapter: maps versioned checkpoint words into entity
 * interpolation without embedding any game-specific rules in the C runtime. */
typedef struct {
    bool active;
    uint8_t x_word, y_word, dir_word;
    int16_t min_x, min_y, max_x, max_y;
    int32_t vx_q8, vy_q8;
    int32_t last_x, last_y;
    int32_t err_x_q8, err_y_q8;
} scene2d_word_track_t;

typedef struct {
    uint32_t version;
    bool initialized;
    uint32_t snapshot_seq;
    uint32_t prev_snap_ms, curr_snap_ms;
    uint32_t host_ms;
    uint32_t idle_tick_ms, busy_tick_ms;
    uint64_t last_lua_submit_us;
    uint32_t lua_commits, lua_late_discards;
    uint32_t host_frames, host_commit_gap_max_us;
    uint64_t last_host_frame_us;

    scene2d_sprite_t sprites[SCENE2D_MAX_SPRITES];
    scene2d_bg_layer_t bg[SCENE2D_MAX_BG_LAYERS];
    scene2d_entity_t entities[SCENE2D_MAX_ENTITIES];
    uint8_t entity_count;
    scene2d_hud_text_t hud[SCENE2D_MAX_HUD_TEXTS];
    uint8_t hud_count;
    scene2d_feedback_hook_t hooks[SCENE2D_MAX_HOOKS];
    uint8_t hook_count;
    scene2d_timer_t timers[SCENE2D_MAX_TIMERS];

    /* Overlap pairs to watch: (tag_a, tag_b). */
    uint8_t overlap_tag_a, overlap_tag_b;
    bool overlap_enabled;

    /* Host-to-Lua generic event queue. */
    scene2d_event_t events[SCENE2D_MAX_EVENTS];
    uint8_t event_head, event_count;

    /* Optional versioned checkpoint-word state for SCN1 asset-plan packages. */
    bool has_word_snapshot;
    uint8_t clock_word;
    uint8_t feedback_slot_first, feedback_slot_last;
    lua_app_checkpoint_t curr_words;
    scene2d_word_track_t tracks[2];
    bool feedback_point_active;
    int16_t feedback_x, feedback_y;
    uint32_t feedback_at_ms, feedback_ttl_ms;
} scene2d_runtime_t;

void scene2d_init(scene2d_runtime_t *rt, uint32_t idle_tick_ms, uint32_t busy_tick_ms);
bool scene2d_register_sprite(scene2d_runtime_t *rt, uint8_t sprite_id, const scene2d_sprite_t *sprite);
bool scene2d_set_bg_layer(scene2d_runtime_t *rt, uint8_t layer_idx, const scene2d_bg_layer_t *bg);
bool scene2d_register_hook(scene2d_runtime_t *rt, const scene2d_feedback_hook_t *hook);
void scene2d_watch_overlap(scene2d_runtime_t *rt, uint8_t tag_a, uint8_t tag_b);
bool scene2d_set_timer(scene2d_runtime_t *rt, uint8_t idx, uint16_t id, uint32_t period_ms);

bool scene2d_apply_snapshot(scene2d_runtime_t *rt, const scene2d_snapshot_t *snap);
void scene2d_on_touch(scene2d_runtime_t *rt, int16_t x, int16_t y, uint32_t now_ms);
void scene2d_step_host(scene2d_runtime_t *rt, uint32_t dt_ms);
bool scene2d_pop_event(scene2d_runtime_t *rt, scene2d_event_t *out);
bool scene2d_render_frame(const scene2d_runtime_t *rt, lua_app_frame_t *out);
bool scene2d_lua_due(const scene2d_runtime_t *rt, uint64_t now_us, bool busy_mode, bool has_urgent_input);

/* Generic checkpoint-word interpolation for SCN1 asset-plan packages. */
void scene2d_bind_word_track(scene2d_runtime_t *rt, uint8_t idx, uint8_t x_word, uint8_t y_word,
                             uint8_t dir_word, int16_t min_x, int16_t min_y, int16_t max_x, int16_t max_y);
void scene2d_bind_word_clock(scene2d_runtime_t *rt, uint8_t clock_word,
                             uint8_t feedback_first, uint8_t feedback_last, uint32_t feedback_ttl_ms);
void scene2d_commit_words(scene2d_runtime_t *rt, const lua_app_checkpoint_t *committed, uint32_t now_ms);
void scene2d_synthesize_words(const scene2d_runtime_t *rt, uint32_t now_ms, lua_app_checkpoint_t *out);

/* Generic dirty-rect partial redraw + static background cache (RGB565).
 * Caller supplies pixel buffers (PSRAM on ESP32-S3, heap in offline tests). */
enum { SCENE2D_MAX_DIRTY_RECTS = 12U };

typedef struct {
    int16_t x1, y1, x2, y2; /* Inclusive pixel bounds */
} scene2d_rect_t;

typedef struct {
    scene2d_rect_t rects[SCENE2D_MAX_DIRTY_RECTS];
    uint8_t count;
    bool full_redraw;
    uint32_t dirty_pixels;
} scene2d_dirty_list_t;

typedef struct {
    uint16_t *pixels;
    uint16_t *bg_cache;
    int16_t width, height;
    bool rgb565_swap;
    bool bg_valid;
    uint16_t static_prefix;
    uint32_t static_hash;
    uint32_t last_dirty_pixels;
    uint32_t max_dirty_pixels;
    uint64_t total_dirty_pixels;
    uint32_t fb_frames;
    uint32_t full_fallbacks;
} scene2d_fb_t;

uint16_t scene2d_rgb888_to_565(uint32_t rgb888, bool swap);
void scene2d_fb_init(scene2d_fb_t *fb, uint16_t *pixels, uint16_t *bg_cache,
                     int16_t width, int16_t height, bool rgb565_swap);
void scene2d_fb_invalidate(scene2d_fb_t *fb);
void scene2d_dirty_add(scene2d_dirty_list_t *list, scene2d_rect_t r, int16_t w, int16_t h);
void scene2d_fb_render_full(scene2d_fb_t *fb, const lua_app_frame_t *frame);
void scene2d_fb_render_dirty(scene2d_fb_t *fb, const lua_app_frame_t *prev,
                             const lua_app_frame_t *next, scene2d_dirty_list_t *dirty_out);

/* Generic 4-bit indexed-palette sprite primitive & data-driven SPK1 pack.
 * Index 0 is transparent. Pixel nibbles stay in caller/Flash/PSRAM memory. */
enum {
    SCENE2D_MAX_ATLAS_SPRITES = 24U,
    SCENE2D_MAX_BG_BANDS      = 12U,
    SCENE2D_MAX_STATIC_PLACES = 48U,
    SCENE2D_MAX_DYN_RULES     = 16U,
    SCENE2D_MAX_DYN_SPRITES   = 24U,
    SCENE2D_MAX_PALETTE       = 16U,
};

typedef struct {
    uint8_t width, height, frames, pal_count;
    uint16_t palette[SCENE2D_MAX_PALETTE];
    const uint8_t *pixels; /* 4-bit packed nibbles, row stride = (width + 1) / 2 */
} scene2d_atlas_sprite_t;

typedef struct {
    int16_t y, h;
    uint32_t color;
} scene2d_bg_band_t;

typedef struct {
    uint8_t variant_mask;
    uint8_t sprite_id;
    int16_t x, y;
    uint8_t frame;
    uint8_t scale;
    uint8_t flip_x;
} scene2d_static_place_t;

typedef enum {
    SCENE2D_RULE_WORD_TRACK = 1, /* Bind to checkpoint word slots (x, y, dir, vis) */
    SCENE2D_RULE_WANDER     = 2, /* Autonomous patrol with pause + walk animation */
    SCENE2D_RULE_RISE       = 3, /* Autonomous rising/swaying particle */
    SCENE2D_RULE_PACKED_POS = 4, /* Packed (x | (y << 9)) word slots */
    SCENE2D_RULE_WORD_VARIANT = 5, /* WORD_TRACK with a one-based sprite selector */
    SCENE2D_RULE_SPRITE_ANCHOR = 6, /* Attach at a parent sprite pixel while an input is active */
} scene2d_dyn_rule_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t variant_mask;
    uint8_t sprite_id;
    uint8_t species_count; /* >1 selects sprite_id + ((seed + species_bias) % species_count) */
    uint8_t species_bias; /* Selector word index for WORD_VARIANT, seed offset otherwise */
    uint8_t scale;
    uint8_t word_a, word_b, word_c, word_d;
    int16_t p0, p1, p2, p3; /* Generic numeric params (bounds/speed/pause/phase) */
    uint16_t frame_ms;
} scene2d_dyn_rule_t;

typedef struct {
    uint8_t sprite_id;
    int16_t x, y;
    uint8_t frame;
    uint8_t scale;
    bool flip_x;
} scene2d_sprite_inst_t;

typedef struct {
    bool valid;
    bool bg_baked;
    uint32_t seed;
    uint8_t environment_word; /* Optional one-based word index. Zero uses the local seed. */
    uint8_t baked_variant;
    uint8_t variant_count;
    uint8_t sprite_count;
    uint8_t bg_band_count;
    uint8_t static_place_count;
    uint8_t dyn_rule_count;
    scene2d_atlas_sprite_t sprites[SCENE2D_MAX_ATLAS_SPRITES];
    scene2d_bg_band_t bg_bands[SCENE2D_MAX_BG_BANDS];
    scene2d_static_place_t static_places[SCENE2D_MAX_STATIC_PLACES];
    scene2d_dyn_rule_t dyn_rules[SCENE2D_MAX_DYN_RULES];
    scene2d_sprite_inst_t prev_sprites[SCENE2D_MAX_DYN_SPRITES];
    uint8_t prev_sprite_count;
    bool has_prev;
} scene2d_pack_t;

bool scene2d_pack_load(scene2d_pack_t *pack, const uint8_t *data, size_t len, bool rgb565_swap);
void scene2d_pack_set_seed(scene2d_pack_t *pack, uint32_t seed);
void scene2d_fb_blit_sprite(uint16_t *buf, int16_t w, int16_t h, const scene2d_atlas_sprite_t *sp,
                            int16_t x, int16_t y, uint8_t frame, uint8_t scale, bool flip_x,
                            scene2d_rect_t clip);
void scene2d_fb_render_pack_full(scene2d_fb_t *fb, const scene2d_pack_t *pack,
                                 const lua_app_checkpoint_t *words, uint32_t now_ms);
void scene2d_fb_render_pack_dirty(scene2d_fb_t *fb, scene2d_pack_t *pack,
                                  const lua_app_checkpoint_t *words, uint32_t now_ms,
                                  scene2d_dirty_list_t *dirty_out);

#endif
