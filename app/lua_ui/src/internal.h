// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <string.h>
#include "lauxlib.h"
#include "lua.h"
#include "xiaotai/lua_ui.h"

enum { LU_KIND_BOX, LU_KIND_TEXT, LU_KIND_ICON, LU_KIND_IMAGE, LU_KIND_SPRITE, LU_KIND_SHAPE, LU_KIND_CLIP, LU_KIND_ARC, LU_KIND_LINE, LU_KIND_PAGES, LU_KIND_RIG };
enum { LU_EV_TAP, LU_EV_LONG, LU_EV_PRESS, LU_EV_RELEASE, LU_EV_N };
/* Animatable properties. Colours come last. */
enum { AP_X, AP_Y, AP_W, AP_H, AP_DX, AP_DY, AP_OPA, AP_BG_OPA, AP_ROTATE, AP_SCALE, AP_SCALE_X, AP_SCALE_Y, AP_RADIUS,
       AP_BORDER, AP_VALUE, AP_ARC_FROM, AP_ARC_TO, AP_LETTER, AP_FRAME, AP_COLOR, AP_BG, AP_N };

#define LU_NODE_MT "xiaotai.ui.node"
#define LU_BIND_MT "xiaotai.ui.bind"
#define LU_VIEW_MT "xiaotai.ui.view"
#define LU_TICKET_MT "xiaotai.ui.ticket"

typedef struct {
    uint64_t call, ai, room, view, binding, contacts;
} lu_gens_t;

typedef struct lu_node lu_node_t;
struct lu_node {
    lua_ui_t *ui;
    lv_obj_t *obj;   /* NULL before mount and after removal */
    lv_obj_t *label; /* text: the label, inside obj when paging */
    lu_node_t *page; /* page root that owns this node */
    uint8_t kind, font, deep; /* deep: 1 = the page root */
    bool built, is_page, has_value, halted, sprite_px_set;
    bool guarded, told; /* on_main() watches the draw buffer; it has said so in the log */
    bool taps;       /* the script gave it a callback or a pressed look */
    bool slides;     /* scroll box: takes the finger too, but only to scroll */
    bool going;      /* page root: its successor is being built, it still shows and takes the finger */
    bool leaving;    /* page root: on the way out. pages: the next page is being built */
    uint8_t waits;   /* entries in lua_ui.waits and running callbacks that name this node */
    uint8_t anim_key[AP_N]; /* &anim_key[p] is the LVGL animation var */
    int cb[LU_EV_N];        /* registry refs */
    int16_t lines, page_ms, page_at, sprite_px, size, thick;
    int32_t line;    /* where the script wrote this node, for messages */
    int16_t view_w, view_h, spill; /* spill: children may draw this far outside */
    int32_t arc_from, arc_to, value; /* 0.1 deg, 0.1 deg, 1/1000 */
    int32_t scale_x, scale_y, frame;
    lv_timer_t *pager;
    void *data;      /* points or bitmaps, freed on delete */
    lv_image_dsc_t *images;
    lv_grad_dsc_t *grad[2]; /* as it lies there, pressed */
    lv_image_dsc_t *tile; /* dithered copy of a large gradient */
    char *raw;       /* text before Chinese line breaking */
    bool unwrapped, one_line;
    uint16_t image_count;
    int page_ref;    /* pages: registry ref of the current page name */
    lu_node_t *current;
    uint32_t charge;
    uint32_t fresh;  /* animations started by the callback now running, one bit each */
    void *player;    /* clip */
    /* Pose inside ui.rig. The rig composes it into the image transform. */
    lu_node_t *rig;  /* parent rig */
    float rx, ry, rdx, rdy;
    int32_t rrot;    /* 0.1 deg */
    int16_t pivot_x, pivot_y; /* percent */
    lu_node_t *fresh_next;
};

typedef struct lu_res lu_res_t; /* timer, watch, property binding or timeline */
struct lu_res {
    lu_res_t *next;
    lua_ui_t *ui;
    lu_node_t *owner;
    union { lu_node_t *node; uint32_t due; }; /* bindings; timers: tick of the next beat of ui.every */
    uint32_t id;
    uint8_t type, prop;
    bool dead, once, born;
    union { lv_style_selector_t selector; uint32_t period; }; /* bindings; timers */
    int ref, last_ref;
    lv_timer_t *timer;
    lv_anim_timeline_t *timeline;
};
enum { RES_TIMER, RES_WATCH, RES_BIND, RES_TIMELINE };

#define LU_BIND_PATHS 4
typedef struct {
    uint8_t n, mode; /* 0 value, 1 table, 2 function */
    uint8_t path[LU_BIND_PATHS];
} lu_bind_t;

/* Calendar time as scripts see it. All zero while it is not known. */
typedef struct { uint8_t valid, hour, minute, weekday; uint32_t day; } lu_clock_t;
_Static_assert(sizeof(lu_clock_t) == 8, "compared as bytes");

/* Something that happened while a callback was half done. The script hears of
 * it afterwards, in the same order. */
enum { LU_WAIT_KEY = LU_EV_N, LU_WAIT_DONE };
typedef struct { uint8_t what, key, event; int fn; lu_node_t *n; } lu_wait_t;
enum { LU_WAITS = 26, LU_WAITS_HANDS = 1 + LUA_UI_KEYS }; /* the last places are for hands only: one release and all the keys always fit */

/* The last name read from ui or a library that is not there. It reads as nil, so
 * that a script can ask first; if the same line fails, the message names it. */
typedef struct { const char *base; int32_t line; uint8_t told; char name[32]; } lu_miss_t;

#define LU_SAVES 16
typedef struct { char key[16]; int32_t value; bool dirty; } lu_save_t;

struct lua_ui {
    /* Callbacks of a script run on co, where a C function may yield half way
     * (see turn()). L is the one running now, main in between. */
    lua_State *L, *main, *co;
    lv_timer_t *worker;    /* goes on with co, then with waits, then with next */
    bool busy;             /* co is half done and waits for its next turn */
    bool split;            /* co is running now */
    bool cells;            /* holds the decoder of ui.sprite */
    bool torn;             /* it changed what is on the screen: show nothing until it is over */
    bool deferred;         /* true while host.defer_refresh(ctx, holder, true) is held */
    bool laid;             /* line breaking is half done, by the layout of its first turn */
    bool quiet;            /* styles of a new node are being set, LVGL refreshes them at the end */
    bool parting;          /* last words before closing: nothing may wait any more */
    bool due;              /* next holds a snapshot the script has not seen */
    uint8_t wait_at, wait_n, pass, nest; /* nest: script functions now called from inside our C functions */
    uint32_t turns, turn_nodes, first_id, last_id;
    uint64_t since;        /* the script has been working without a break from here */
    uint64_t spent;        /* earlier turns of this callback */
    uint64_t native;       /* the runtime is building a node since then, 0 = no */
    struct { lu_node_t *owner; uint32_t steps; int32_t line; bool gesture, pressed, refresh, heard, settle, focus_pending; uint8_t focus_key, focus_event; } job; /* what co needs back; heard: its end is the end of a release; settle: the script is through, layout and line breaking are not */
    lu_wait_t waits[LU_WAITS];
    lu_node_t *fresh;
    xiaotai_ui_snapshot_t next;
    lua_ui_host_t host;
    size_t heap, graphics, peak;
    uint32_t steps, limit, depth, timers, binds, nodes;
    uint64_t started, budget_us;
    atomic_bool abort;
    lua_ui_err_t fault;
    union { char message[192]; lu_miss_t miss; }; /* message once fault is set, miss before */
    lv_obj_t *root, *holder;
    int w, h, px;
    xiaotai_ui_snapshot_t now, old;
    lu_clock_t clock_now, clock_old;
    lv_timer_t *ticker;    /* only when the script lists a clock state */
    uint32_t chime_at[10]; /* when the last tones started, a ring */
    uint32_t chime_n;      /* tones started so far */
    uint8_t chime_kind;    /* the last one */
    bool chiming;          /* a tone of ours may still sound */
    uint32_t unwrapped;
    bool has_now, has_old, closing, gesture, pressed, mounted, paused;
    lu_gens_t press;
    lu_node_t *touch; /* the finger came down on it and has not left it since */
    lu_node_t *held;  /* the script heard of that press and not yet of the release */
    lu_node_t *late;  /* was held, its page left or it was deleted: owes a release */
    lu_node_t *focus; /* current keyboard-focused node on non-touch boards */
    lu_node_t *focus_held; /* focused node held down by the activate key */
    lv_style_t focus_style; /* outline highlight for LV_STATE_FOCUSED */
    uint8_t focus_hold_key;
    bool focus_dirty, focus_style_ready;
    uint8_t keys;     /* physical keys now down, one bit each */
    uint8_t mic;      /* action that closes the microphone opened during this hold, 0 = none */
    bool mic_focus;   /* true when mic was opened by a focused-node press, not an independent key */
    uint64_t mic_generation;
    void *scratch;    /* LU_SCRATCH bytes, lives until the outermost callback ends */
    uint64_t use_states, use_actions;
    lu_node_t *owner;
    lu_res_t *res;
    uint32_t next_id, walking;
    int app_ref, key_ref, hw_ref, ui_ref, nodes_ref, now_ref, old_ref;
    lv_timer_t *saver, *poser; /* poser: one pass over moved rigs per frame */
    lu_save_t saves[LU_SAVES];
    char id[24], name[48], file[32];
    int32_t line;    /* node being built */
    lua_ui_stats_t stats;
    uint32_t mount_tick, random;
};

static inline lua_ui_t *lu_get(lua_State *L) { return *(lua_ui_t **)lua_getextraspace(L); }
#if defined(__GNUC__)
#define LU_NORETURN __attribute__((noreturn))
#else
#define LU_NORETURN
#endif
/* Around every way a script function runs inside another one: called with
 * lua_call, the function of a page, and a callback that comes at once (invoke()
 * counts those itself). Each takes up to 1 KB of C stack, and the LVGL task on
 * a board has a few dozen. An error leaves nest as it is; whoever caught it
 * puts it back, and the script is over then anyway. */
enum { LU_NEST = 8 };
#define LU_TOO_DEEP "函数里套函数最多 %d 层"
void lu_nest(lua_State *L);
int lu_fail(lua_State *L, lua_ui_err_t err, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void lu_charge(lua_State *L, uint32_t steps); /* count C work as instructions */
void *lu_alloc(lua_State *L, size_t size);    /* graphics memory, zeroed, raises on limit */
void *lu_try_alloc(lua_ui_t *ui, size_t size); /* NULL instead of raising */
void lu_free(lua_ui_t *ui, void *ptr);
bool lu_turn_over(const lua_ui_t *ui);        /* time to give the LVGL task back */
void lu_native(lua_State *L, bool on);        /* building a node is not the script's own time */
bool lu_later(const lua_ui_t *ui);            /* the script cannot be told now, use lu_wait() */
void lu_step(lua_ui_t *ui);                   /* one more turn, or the next thing waiting */
void lu_key(lua_ui_t *ui, int key, int event);
/* One work area shared by everything that rasterises or sorts, so that a page
 * with many shapes does not leave a trail of garbage. Not nested. */
enum { LU_SCRATCH = 1200 * 16 + 802 * 4 };
void *lu_scratch(lua_State *L);
void lu_missing(lua_State *L, const char *base); /* the key is at 2 */
void lu_fit(char *out, const char *text, size_t size); /* what fits, never half a character */
/* Function and args on the stack; no results. False when it is not over yet. */
bool lu_run(lua_ui_t *ui, int args, bool gesture);
bool lu_protect(lua_ui_t *ui, lua_CFunction fn, void *arg, bool gesture, uint32_t limit, uint32_t us);

/* contract.c */
int lu_state_find(const char *name);
bool lu_seconds_changed(const lua_ui_t *ui, const xiaotai_ui_snapshot_t *now); /* only those the script lists */
int lu_action_find(const char *name);
void lu_state_push(lua_State *L, const xiaotai_ui_snapshot_t *s, int state);
bool lu_state_changed(const lua_ui_t *ui, int state);
bool lu_uses_clock(const lua_ui_t *ui);
void lu_state_check(lua_State *L, int state, const char *name);
int lu_post(lua_State *L, int arg);     /* action name or string at arg, payload after it */
int lu_can(lua_State *L);
int lu_contacts(lua_State *L);
int lu_members(lua_State *L);
lu_gens_t lu_gens(const xiaotai_ui_snapshot_t *s);
void lu_mic_off(lua_ui_t *ui); /* no VM involved, also after a fault */
void lu_views(lua_State *L); /* create the now and old views */
int lu_state_fn(lua_State *L);

/* lib.c */
void lu_open_libs(lua_State *L);
void lu_strict(lua_State *L); /* from now on an unknown global raises */

/* node.c */
void lu_metatable(lua_State *L, const char *name); /* a new one on the stack, out of a script's reach */
void lu_open_nodes(lua_State *L, int ui_table);
int32_t lu_defined_at(lua_State *L); /* first line of the function on top of the stack */
void lu_mount_root(lua_State *L, int node);
int lu_refresh(lua_State *L, int status, lua_KContext at); /* watches, bindings, then update() */
void lu_drop_owned(lua_ui_t *ui, const lu_node_t *owner);
void lu_drop_all(lua_ui_t *ui);
void lu_drop_node(lua_ui_t *ui, const lu_node_t *node);
lu_node_t *lu_owner(lua_ui_t *ui, lu_node_t *now); /* returns the one before, for lu_owner_back() */
void lu_owner_back(lua_ui_t *ui, lu_node_t *was);
void lu_drop_picture(lu_node_t *n);
void lu_sweep(lua_ui_t *ui);
bool lu_settle(lua_ui_t *ui, bool whole); /* layout, then line breaking, after the script is through. Not whole: stops when the turn is over, false = more to do */
void lu_late(lua_ui_t *ui);   /* deliver an owed release */
void lu_heard(lua_ui_t *ui);  /* the script has dealt with a release */
bool lu_wait(lua_ui_t *ui, int what, int a, int b, lu_node_t *n);
void lu_next(lua_ui_t *ui);
void lu_cut(lua_ui_t *ui);    /* forget waiting hands, but keep the releases the script is owed */
bool lu_cells_use(bool on); /* false: LVGL is out of memory, nothing to give back */
void lu_hold_new(lua_ui_t *ui, bool hold); /* animations and timers a half done callback started */
void lu_pause(lua_ui_t *ui, bool paused); /* timers, timelines and animations */
void lu_node_key_event(lu_node_t *n, int e);

/* focus.c */
bool lu_focus_enabled(const lua_ui_t *ui);
void lu_focus_init(lua_ui_t *ui);
void lu_focus_close(lua_ui_t *ui);
void lu_focus_on_delete(lua_ui_t *ui, const lu_node_t *n);
void lu_focus_dirty(lua_ui_t *ui);
void lu_focus_reset(lua_ui_t *ui);
void lu_focus_sync(lua_ui_t *ui);
void lu_focus_release_held(lua_ui_t *ui);
void lu_focus_release_key(lua_ui_t *ui, int k);
void lu_focus_key(lua_ui_t *ui, int k, int e);

/* keys.c */
const char *lu_key_name(int k);
bool lu_has_key(const lua_ui_t *ui, int k); /* explicitly declared by the board */
void lu_push_keys(lua_State *L);            /* the table ui.keys */
const char *lu_old_key(const char *source, size_t length, int *line, const char **now); /* first old key name in the text, NULL = none */

/* shape.c */
void lu_shape(lua_State *L, lu_node_t *n, const char *d, bool fill, float stroke, int w, int h, float vw, float vh);
const char *lu_icon_path(const char *name, bool *fill);
