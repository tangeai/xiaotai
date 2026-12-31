// SPDX-License-Identifier: MIT
#pragma once
/* Private internal contract shared exclusively among app/companion_ui/src/companion_lua_*.c.
 * Strictly Layer-1; never installed as a public header. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "xiaotai/lua_ui.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/err.h"
#include "xiaotai/ui_switch.h"
#include "xiaotai/ui_theme.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COMPANION_LUA_SAVE_SLOT_MAX 63U
#define COMPANION_LUA_KEY_QUEUE_CAP 16U
#define COMPANION_LUA_INTENT_EXITED "companion.lua.exited"

typedef struct {
    const char *name;
    const char *file;
    const char *part1;
    const char *part2;
} companion_lua_sample_t;

typedef enum {
    COMPANION_LUA_FAULT_SCRIPT = 0,
    COMPANION_LUA_FAULT_STEPS,
    COMPANION_LUA_FAULT_MEM,
    COMPANION_LUA_FAULT_TIME,
    COMPANION_LUA_FAULT_SIZE,
    COMPANION_LUA_FAULT_COUNT
} companion_lua_fault_kind_t;

typedef enum {
    COMPANION_LUA_CMD_NONE = 0,
    COMPANION_LUA_CMD_LOAD,
    COMPANION_LUA_CMD_FAULT,
    COMPANION_LUA_CMD_STOP,
    COMPANION_LUA_CMD_COVER,
} companion_lua_cmd_kind_t;

typedef struct {
    lua_ui_key_t key;
    lua_ui_key_event_t ev;
} companion_lua_key_item_t;

typedef struct {
    /* [ui]-only fields while template is open */
    const xiaotai_ui_host_t *ui_host;
    lv_obj_t *canvas_root;
    lv_obj_t *sw_root;
    lv_obj_t *manual_cover_obj;
    lv_timer_t *tick_timer;
    bool was_lua_active;
    uint32_t active_load_gen;
    uint32_t awaiting_fault_seq;
    uint32_t awaiting_rescue_seq;
    uint32_t base_switches;
    uint32_t base_fallbacks;
    uint32_t base_switch_covers;

    /* Protected by host lock */
    ui_switch_t *sw;
    uint32_t req_seq;
    uint32_t done_seq;
    uint32_t req_gen;
    companion_lua_cmd_kind_t req_cmd;
    int req_arg;
    bool req_pending;
    bool last_ok;
    uint32_t last_load_ms;

    companion_lua_key_item_t key_q[COMPANION_LUA_KEY_QUEUE_CAP];
    uint8_t key_head;
    uint8_t key_tail;

    /* Telemetry snapshot (updated on [ui], read on [owner]/[console]) */
    bool mounted;
    bool lua_active;
    bool manual_covered;
    ui_cover_t switch_cover;
    lua_ui_err_t fault;
    uint32_t switches;
    uint32_t fallbacks;
    uint32_t switch_covers;
    uint32_t manual_covers;
    uint32_t last_fallback_ms;
    uint32_t ui_stack_free;
    lua_ui_stats_t stats;
    char script_name[24];
    char last_msg[192];
    char last_log[96];
} companion_lua_host_t;

typedef struct {
    bool mounted;
    bool lua_active;
    bool manual_covered;
    bool last_ok;
    ui_cover_t switch_cover;
    lua_ui_err_t fault;
    uint32_t switches;
    uint32_t fallbacks;
    uint32_t switch_covers;
    uint32_t manual_covers;
    uint32_t last_load_ms;
    uint32_t last_fallback_ms;
    uint32_t ui_stack_free;
    lua_ui_stats_t stats;
    char script_name[24];
    char last_msg[192];
    char last_log[96];
} companion_lua_status_t;

/* Built-in sample & fault probe registry (companion_lua_samples.c). */
int companion_lua_find_sample(const char *name);
const companion_lua_sample_t *companion_lua_sample_at(int idx);
int companion_lua_find_fault(const char *name);
const char *companion_lua_fault_name(int kind);
const char *companion_lua_fault_source(int kind);

/* PSRAM-safe RAM cache + async [owner] KV persistence (companion_lua_saves.c). */
bool companion_lua_saves_init_primitives(void);
xiaotai_err_t companion_lua_saves_init(void);
void companion_lua_saves_reset(void);
bool companion_lua_saves_valid_key(const char *key);
bool companion_lua_saves_load(const char *key, int32_t *value);
bool companion_lua_saves_put(const char *key, int32_t value);
void companion_lua_saves_clear(void);
size_t companion_lua_saves_count(void);
void companion_lua_saves_kick_flush(void);
void companion_lua_saves_flush_owner(void);
void companion_lua_saves_read_slots(char *s0, size_t s0_cap, char *s1, size_t s1_cap);

/* AT+LUA verb registration (companion_lua_at.c). */
xiaotai_err_t companion_lua_at_register(void);

/* [ui] LVGL template & runtime callbacks (companion_lua_ui.c). */
const xiaotai_ui_template_t *companion_lua_ui_template(void);
void companion_lua_ui_reset_labels(void);

/* Shared host state & synchronization helpers (companion_lua_host.c). */
companion_lua_host_t *companion_lua_host_state(void);
bool companion_lua_host_lock(void);
void companion_lua_host_unlock(void);
void companion_lua_host_notify_done(void);
void companion_lua_host_schedule_owner_sync(void);
uint32_t companion_lua_host_next_seed(void);
bool companion_lua_host_is_wanted(void);
void companion_lua_host_update_cover_flags(bool covered, bool handles_ring, bool handles_call);
void companion_lua_host_clear_cover_flags(void);
bool companion_lua_host_take_rescue_pending(void);
void companion_lua_host_clear_rescue_pending(void);
uint32_t companion_lua_host_take_rescue_seq(void);

/* Host command & status entry points called by companion_lua_at.c on [owner]/[console]. */
void companion_lua_host_get_status(companion_lua_status_t *out);
xiaotai_err_t companion_lua_host_cmd_load(int sample_idx, uint32_t *out_seq);
xiaotai_err_t companion_lua_host_cmd_fault(int fault_kind, uint32_t *out_seq);
xiaotai_err_t companion_lua_host_cmd_stop(uint32_t *out_seq, bool *out_wait);
xiaotai_err_t companion_lua_host_cmd_rescue(uint32_t *out_seq, bool *out_wait,
                                            uint32_t *out_fallbacks, lua_ui_err_t *out_fault);
xiaotai_err_t companion_lua_host_cmd_cover(bool enable, uint32_t *out_seq);
bool companion_lua_host_wait_seq(uint32_t seq, uint32_t timeout_ms);
bool companion_lua_host_enqueue_key(lua_ui_key_t key, lua_ui_key_event_t ev);

#ifdef __cplusplus
}
#endif
