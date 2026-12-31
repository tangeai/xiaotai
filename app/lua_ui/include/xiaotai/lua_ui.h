// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "xiaotai/hw_ctrl_types.h"
#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One Lua script = one set of pages on the shared LVGL base. The script
 * describes nodes, binds read-only contract state and posts contract
 * actions. It holds no business state. Every function except
 * lua_ui_abort() belongs to the LVGL task. Script format: API.md. */
#define LUA_UI_API 1
#define LUA_UI_SOURCE_MAX (64U * 1024U)
#define LUA_UI_MEMORY_MAX (256U * 1024U)
#define LUA_UI_STEPS_MAX 40000U        /* VM instructions in one callback */
#define LUA_UI_BUILD_STEPS_MAX 400000U /* load and first page */
#define LUA_UI_LOAD_US 1500000U        /* reading the file, and mount with the first page: each in one go, nodes included. An endless loop meets the instruction limit long before */
#define LUA_UI_CALLBACK_US 20000U      /* script work without a break */
/* A callback that builds a lot is spread over several turns by itself: after
 * TURN_US of work it gives the LVGL task back and goes on in the next loop.
 * Other callbacks, keys and snapshots wait meanwhile, in order, none is lost.
 * Without a clock a turn is LUA_UI_TURN_NODES nodes. */
#define LUA_UI_TURN_US 8000U
#define LUA_UI_TURN_NODES 8U
#define LUA_UI_SPREAD_US 1000000U      /* all turns of one callback together, what runs in between included; the screen goes on meanwhile */
#define LUA_UI_NODES_MAX 400U

typedef struct lua_ui lua_ui_t;

typedef enum {
    LUA_UI_OK = 0,
    LUA_UI_BAD_SOURCE,   /* empty, too long, bytecode or syntax error */
    LUA_UI_BAD_MANIFEST, /* wrong api, bad fields, unknown state or action */
    LUA_UI_SCRIPT,       /* error raised while running */
    LUA_UI_MEMORY,
    LUA_UI_STEPS,        /* instruction budget */
    LUA_UI_TIME,         /* 20 ms without a break, 1 s in all turns, 1.5 s for load or first page */
    LUA_UI_NODES,
    LUA_UI_DENIED,       /* undeclared state or action, or no user gesture */
    LUA_UI_SIZE,         /* the script does not support this screen */
    LUA_UI_ABORTED       /* main-key rescue or shutdown */
} lua_ui_err_t;

typedef enum { LUA_UI_FONT_BODY, LUA_UI_FONT_BOLD, LUA_UI_FONT_NUM, LUA_UI_FONT_NUM_BOLD } lua_ui_font_t;

/* Clip player behind ui.clip, supplied by the host so that this module has
 * no codec dependency. create returns an lv_image whose deletion frees the
 * player and reports the bytes it holds. done may arrive inside play. */
typedef void (*lua_ui_clip_done_t)(void *user, const char *clip, bool completed);
typedef struct {
    lv_obj_t *(*create)(void *ctx, lv_obj_t *parent, const char *name, lua_ui_clip_done_t done, void *user, void **player, uint32_t *bytes);
    bool (*play)(void *player, const char *clip, bool loop, bool now, bool queue);
    void (*pause)(void *player, bool paused);
    const char *(*current)(void *player);
} lua_ui_clips_t;

/* Prompt tones behind ui.chime. The runtime decides first (muted, busy, too
 * often), the host decides last: only it knows who holds the speaker. */
typedef enum { LUA_UI_CHIME_TAP, LUA_UI_CHIME_DONE, LUA_UI_CHIME_ALERT } lua_ui_chime_t;
typedef enum {
    LUA_UI_CHIME_OK = 0,
    LUA_UI_CHIME_MUTED,
    LUA_UI_CHIME_BUSY,          /* call, intercom or AI talk, or the speaker is taken */
    LUA_UI_CHIME_NOT_SUPPORTED, /* no speaker or no player */
    LUA_UI_CHIME_TOO_OFTEN,
    LUA_UI_CHIME_RESULTS
} lua_ui_chime_result_t;

/* The seven standard keys, in the order of XIAOTAI_LIVE_KEY_CAP_* in
 * live_types.h. KEY_BIT(k) is that very bit, so a host passes the board's
 * declared_keys on unchanged. */
typedef enum { LUA_UI_KEY_MAIN, LUA_UI_KEY_VOL_UP, LUA_UI_KEY_VOL_DOWN, LUA_UI_KEY_PTT, LUA_UI_KEY_CALL, LUA_UI_KEY_AUX1, LUA_UI_KEY_AUX2, LUA_UI_KEYS } lua_ui_key_t;
#define LUA_UI_KEYS_TOLD (1U << 0)
#define LUA_UI_KEY_BIT(k) (2U << (unsigned)(k))
/* full_ui_capable of the board. */
typedef enum { LUA_UI_FULL_UNTOLD, LUA_UI_FULL_YES, LUA_UI_FULL_NO } lua_ui_full_t;

/* Services supplied by the composition root. ctx is passed back unchanged.
 * NULL entries disable the feature. */
typedef struct {
    void *ctx;
    const lv_font_t *(*font)(void *ctx, lua_ui_font_t kind, int px); /* required */
    /* Borrow a decoded image that outlives the page set. */
    const lv_image_dsc_t *(*image)(void *ctx, const char *name);
    bool (*load)(void *ctx, const char *key, int32_t *value);
    void (*save)(void *ctx, const char *key, int32_t value); /* already coalesced */
    void (*log)(void *ctx, const char *text);
    /* realloc-like, size 0 frees. PSRAM on boards. NULL uses xiaotai/port/mem.h (bulk). */
    void *(*alloc)(void *ctx, void *ptr, size_t size);
    /* NULL limits by instruction count only (repeatable on a host). */
    uint64_t (*now_us)(void *ctx);
    const lua_ui_clips_t *clips;
    /* Local wall clock: seconds since 1970-01-01 00:00 in the user's time zone,
     * zone and daylight saving already applied. Return false until the time has
     * been set. Called about once a second on the LVGL task: no I/O, no wait.
     * NULL or false makes clock.valid false. */
    bool (*clock)(void *ctx, int64_t *local_s);
    /* Start one short tone and return at once, nothing is queued. OK means it
     * was handed to the player. NULL answers not_supported. */
    lua_ui_chime_result_t (*chime)(void *ctx, lua_ui_chime_t kind);
    /* Silence a tone started through chime(), never anybody else's sound.
     * Harmless when nothing plays. Required together with chime. */
    void (*chime_stop)(void *ctx);
    /* Optional stop flag that outlives the script. Another task stores a
     * nonzero value atomically and the running script ends within 250
     * instructions. No lock, so it is safe from any priority. */
    const uint32_t *stop;
    uint32_t memory_max, steps_max; /* 0 = defaults above, never larger */
    /* For ui.random. Boards pass a fresh hardware random number at each open;
     * 0 gives the same sequence every time, so pictures can be repeated. */
    uint32_t seed;
    bool touch;
    /* What the board says about itself, read by scripts as ui.keys and ui.full.
     * keys: KEYS_TOLD plus one KEY_BIT for each key the board has; KEYS_TOLD
     * alone = it has none. A key not listed is never delivered. Without
     * KEYS_TOLD, no keys are delivered. */
    uint32_t keys;
    lua_ui_full_t full; /* UNTOLD counts as YES, as before */
    /* [ui] Optional best-effort display-commit deferral hook for the LVGL host
     * (for example, forwarding to xiaotai_ui_host_defer_refresh()). Called
     * only on the LVGL/UI task; must return at once without blocking, doing
     * I/O, deleting holder, or re-entering lua_ui_* / ui_switch_*.
     *
     * Semantics (single-holder, boolean, not reference-counted):
     * - While defer is true, the host suspends automatic commits for the
     *   display/container owning holder so half-built or mid-transition pages
     *   are not flushed, while keeping input and LVGL timers running so
     *   multi-turn script work can finish.
     * - Passing defer == false releases the hold so the next tick presents
     *   the completed frame.
     * - Idempotent: repeating defer == true for the same holder, or calling
     *   defer == false when not held or already released externally, must be
     *   a harmless no-op.
     * - holder is always a non-NULL live runtime-owned lv_obj_t below the
     *   mount root, and release passes the same holder as hold. If the caller
     *   destroys root first (deleting holder via LV_EVENT_DELETE) or display
     *   sleep/wake cancels the hold early, the host must release it
     *   automatically.
     * - The runtime releases the hold (defer == false) when page building
     *   finishes, on pause, on fault/fallback, or before unmount/close.
     * - Best-effort: returns void; if the host cannot defer (unsupported,
     *   busy, or OOM) or if defer_refresh is NULL, it falls back to the
     *   existing default refresh path without faulting the script. */
    void (*defer_refresh)(void *ctx, lv_obj_t *holder, bool defer);
} lua_ui_host_t;

typedef struct {
    uint32_t memory, memory_peak;   /* VM heap plus nodes and bitmaps */
    uint32_t graphics;              /* share charged for nodes and bitmaps */
    uint32_t steps_last, steps_peak;
    uint32_t callbacks, nodes, nodes_peak, timers, binds;
    uint32_t turns_peak;            /* turns the longest callback was spread over, 1 = none was */
    uint32_t allocs;
    uint32_t chimes[LUA_UI_CHIME_RESULTS]; /* ui.chime answers, by result */
} lua_ui_stats_t;

/* Compile and check the manifest. No LVGL call, nothing on screen yet.
 * host is copied. On failure *out is NULL and message (may be NULL) holds
 * a readable reason with the line number. */
lua_ui_err_t lua_ui_open(lua_ui_t **out, const lua_ui_host_t *host, const char *source, size_t length,
                         const char *file, char *message, size_t message_size);
/* Build the first page on root. On failure the caller closes it. */
lua_ui_err_t lua_ui_mount(lua_ui_t *ui, lv_obj_t *root, int w, int h);
/* now is copied. While a callback is spread over several turns the newest
 * snapshot is kept and told as soon as that callback is over. */
void lua_ui_update(lua_ui_t *ui, const xiaotai_ui_snapshot_t *now);
/* Has anything changed? A new revision, or only one of the four running seconds
 * (call.talking_s, ai/room/view.elapsed_s): the contract counts those at every
 * read and gives them no revision of their own. */
bool lua_ui_is_news(const xiaotai_ui_snapshot_t *then, const xiaotai_ui_snapshot_t *now);

typedef enum { LUA_UI_KEY_TAP, LUA_UI_KEY_DOUBLE, LUA_UI_KEY_LONG, LUA_UI_KEY_PRESS, LUA_UI_KEY_RELEASE } lua_ui_key_event_t;
/* Physical key by the local user. A long main key is never delivered. */
void lua_ui_key(lua_ui_t *ui, lua_ui_key_t key, lua_ui_key_event_t event);

/* LVGL task only. Query the mounted script before opting into delivery.
 * The injected callback takes a lua_ui_t as ctx and borrows a validated
 * current event for one synchronous call under the callback budget.
 * Remote input never grants a local gesture. True only for an explicit,
 * valid hw_control(ui, cmd) reply, correlated with the original command.
 * Otherwise (including paused, busy, absent or failed script) zero a
 * non-NULL reply and let the host acknowledge receipt. The host rechecks
 * generation and sends once on a worker. */
bool lua_ui_has_hw_control(const lua_ui_t *ui);
bool lua_ui_hw_control(void *ctx, const xiaotai_hw_ctrl_cmd_t *cmd, xiaotai_hw_ctrl_ack_t *reply);

/* Freeze timers and animations and end a press in progress. Pages stay as they
 * are, also one that is half built: it is finished after resuming. An open
 * microphone is closed at once. While paused, updates and keys are ignored:
 * call lua_ui_update() with a fresh snapshot after resuming. Timers start a
 * full period again. */
void lua_ui_pause(lua_ui_t *ui, bool paused);
/* True if the manifest lists this state or action. */
bool lua_ui_uses(const lua_ui_t *ui, const char *name);

/* First failure since open. Once set the script never runs again. */
lua_ui_err_t lua_ui_fault(const lua_ui_t *ui, const char **message);
const char *lua_ui_err_name(lua_ui_err_t err);
/* [any task] Stop the script now running and refuse all later callbacks. */
void lua_ui_abort(lua_ui_t *ui);
lua_ui_stats_t lua_ui_stats(const lua_ui_t *ui);
const char *lua_ui_id(const lua_ui_t *ui);
const char *lua_ui_name(const lua_ui_t *ui);
/* Remove pages, animations, timers and the VM. Not from inside a callback
 * of the same script (returns false and aborts it instead). */
bool lua_ui_close(lua_ui_t *ui);

/* Contract names for packers and checkers. NULL past the end. */
const char *lua_ui_state_name(unsigned index);
const char *lua_ui_action_name(unsigned index);

#ifdef __cplusplus
}
#endif
