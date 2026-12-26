// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/lua_ui.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Keeps one page set in front on the shared LVGL base: a built-in C face or
 * a Lua script. Switching never touches calls or AI sessions: it unmounts
 * one set, reads one fresh snapshot and mounts the other. The C face is the
 * fallback and must not fail. LVGL task only, except ui_switch_rescue().
 *
 * A script that does not take care of something the user must not miss is
 * covered by the fallback until it is over, then continues where it was:
 *   ringing call   needs the actions answer, and reject or hangup
 *   any other call needs the action hangup
 *   network setup  needs the state setup_name
 *   binding        needs the state binding.code
 * "Needs" means listed in the manifest's uses. */
typedef struct {
    const char *id;
    bool (*mount)(lv_obj_t *root, int w, int h);
    void (*update)(const xiaotai_ui_snapshot_t *now, const xiaotai_ui_snapshot_t *prev);
    void (*unmount)(void);
} ui_face_t;

typedef enum { UI_COVER_NONE, UI_COVER_CALL, UI_COVER_SETUP, UI_COVER_BINDING } ui_cover_t;

typedef struct {
    lua_ui_err_t reason;   /* why the last script was refused or removed, LUA_UI_OK if it was not */
    uint32_t fallbacks, switches;
    uint32_t last_fallback_ms; /* from the failure being visible here to the C face mounted */
    ui_cover_t cover;      /* why the fallback is in front of a paused script now */
    uint32_t covers;
    char message[192];
} ui_switch_report_t;

typedef struct ui_switch ui_switch_t;
/* fallback is borrowed. root is a full-screen container owned by the caller. */
ui_switch_t *ui_switch_create(lv_obj_t *root, int w, int h, const ui_face_t *fallback);
void ui_switch_destroy(ui_switch_t *s);
/* Compile and mount first, remove the old page set only after success, so a
 * bad script never leaves an empty screen. The source is not retained.
 * [callable from a page callback: the change is applied by the next tick] */
lua_ui_err_t ui_switch_to_lua(ui_switch_t *s, const lua_ui_host_t *host, const char *source, size_t length, const char *file);
void ui_switch_to_c(ui_switch_t *s, const ui_face_t *face); /* NULL = fallback */
/* Call once per LVGL loop. Feeds the snapshot, drops a failed script. */
void ui_switch_tick(ui_switch_t *s);
void ui_switch_key(ui_switch_t *s, lua_ui_key_t key, lua_ui_key_event_t event);
/* [any task or ISR-safe input path] Long main key. Interrupts a script that
 * is running right now, the next tick mounts the fallback. */
void ui_switch_rescue(ui_switch_t *s);
bool ui_switch_lua_active(const ui_switch_t *s); /* also while covered */
lua_ui_t *ui_switch_lua(const ui_switch_t *s);
ui_switch_report_t ui_switch_report(const ui_switch_t *s);
#ifdef __cplusplus
}
#endif
