// SPDX-License-Identifier: MIT
#pragma once
/* Private internal header bridging app/companion_ui with app/lua_ui when
 * XIAOTAI_ENABLE_LUA_UI is enabled. Strictly Layer-1; never installed as a
 * public header and never compiled into default (Lua-OFF) firmware. */
#include <stdbool.h>
#include "xiaotai/key_gesture.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [init, owner] Register Lua save settings, AT+LUA commands, and exit intent. */
xiaotai_err_t companion_lua_host_init(void);

/* [init] Register the "companion.lua" LVGL custom template with ui_core. */
xiaotai_err_t companion_lua_host_register_template(void);

/* [any] True while a Lua UI session is requested/active on display 0. */
bool companion_lua_host_active(void);

/* [any] True while the active Lua script is covered by a fallback/manual cover. */
bool companion_lua_host_is_covered(void);

/* [owner] Project XIAOTAI_VIEW_CUSTOM("companion.lua") when active.
 * Returns true if Lua UI owns the foreground page projection. */
bool companion_lua_host_project_if_active(void *state);

/* [owner] Forward a physical key gesture to Lua (or trigger rescue on main long-press).
 * Returns true when consumed by the active Lua host. */
bool companion_lua_host_dispatch_key(const xiaotai_key_gesture_event_t *ev);

/* [owner] Track raw physical main-key hold while Lua is active and fire
 * ui_switch_rescue() once held >= 700 ms (works even in IDLE context). */
bool companion_lua_host_poll_rescue(void *state, uint32_t raw_keys, uint32_t now_ms);

/* [any] Atomic rescue: interrupt any running Lua script and return to C UI. */
void companion_lua_host_rescue(void);

/* [host tests] Reset static host state between test runs. */
void companion_lua_host_reset(void);

#ifdef __cplusplus
}
#endif
