// SPDX-License-Identifier: MIT
#pragma once
/* Layer-1 pure C key gesture classifier, debounce filter, combo-key suppressor,
 * and anti-conflict timing engine consuming XIAOTAI_LIVE_KEY_* edge bits.
 * Zero heap allocation, zero OS dependencies, zero hardware/chip symbols. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Timing thresholds aligned with docs/product/PRODUCT_INTERACTION_PROFILES.md. */
#define XIAOTAI_KEY_DEBOUNCE_MS      20U
#define XIAOTAI_KEY_ROOM_PTT_MS      250U
#define XIAOTAI_KEY_DOUBLE_WINDOW_MS 320U
#define XIAOTAI_KEY_LONG_MS          700U
#define XIAOTAI_KEY_REPROVISION_MS   3000U
#define XIAOTAI_KEY_COMBO_RESCUE_MS  5000U
#define XIAOTAI_KEY_RESCUE_MS        10000U

#define XIAOTAI_KEY_EVENTS_MAX       7U

typedef enum {
    XIAOTAI_KEY_ID_MAIN = 0,
    XIAOTAI_KEY_ID_VOL_UP,
    XIAOTAI_KEY_ID_VOL_DOWN,
    XIAOTAI_KEY_ID_PTT,
    XIAOTAI_KEY_ID_CALL,
    XIAOTAI_KEY_ID_AUX1,
    XIAOTAI_KEY_ID_AUX2,
    XIAOTAI_KEY_ID_COUNT
} xiaotai_key_id_t;

/* Read-only interaction context derived from ui_contract.h snapshot. */
typedef enum {
    XIAOTAI_KEY_CTX_IDLE = 0,
    XIAOTAI_KEY_CTX_AI,
    XIAOTAI_KEY_CTX_RINGING,
    XIAOTAI_KEY_CTX_IN_CALL,
    XIAOTAI_KEY_CTX_ROOM_ACTIVE,
    XIAOTAI_KEY_CTX_ROOM_CONNECTING,
    XIAOTAI_KEY_CTX_BIND_CONFIRM,
    XIAOTAI_KEY_CTX_PROVISIONING
} xiaotai_key_ctx_t;

typedef enum {
    XIAOTAI_KEY_GESTURE_NONE = 0,
    XIAOTAI_KEY_GESTURE_SHORT,
    XIAOTAI_KEY_GESTURE_DOUBLE,
    XIAOTAI_KEY_GESTURE_LONG_700,
    XIAOTAI_KEY_GESTURE_HOLD_START,
    XIAOTAI_KEY_GESTURE_HOLD_END,
    XIAOTAI_KEY_GESTURE_REPROVISION,
    XIAOTAI_KEY_GESTURE_FACTORY_RESET
} xiaotai_key_gesture_kind_t;

typedef struct {
    xiaotai_key_id_t key;
    xiaotai_key_gesture_kind_t kind;
} xiaotai_key_gesture_event_t;

typedef struct {
    bool down;
    bool has_released;
    bool suppressed;
    bool hold_active;
    bool long_fired;
    bool reached_3s;
    bool pending_click;
    bool second_click;
    uint32_t pressed_at_ms;
    uint32_t released_at_ms;
} xiaotai_key_slot_t;

typedef struct {
    uint32_t declared_keys;
    xiaotai_key_ctx_t last_ctx;
    bool has_ctx;
    bool combo_active;
    bool combo_fired;
    bool combo_suppress;
    uint32_t combo_started_ms;
    xiaotai_key_slot_t slots[XIAOTAI_KEY_ID_COUNT];
} xiaotai_key_gesture_state_t;

/* Initialize or reset gesture state for the board's declared_keys mask. */
void xiaotai_key_gesture_init(xiaotai_key_gesture_state_t *st, uint32_t declared_keys);

/* Keep only edges for explicitly declared standard keys, including aux1
 * and aux2. Without XIAOTAI_LIVE_KEY_CAPS_EXPLICIT no edges pass. */
uint32_t xiaotai_key_gesture_filter_keys(uint32_t declared_keys, uint32_t raw_keys);

/* True when no key is held, no double-click window is pending, and no combo
 * suppression is active. */
bool xiaotai_key_gesture_idle(const xiaotai_key_gesture_state_t *st);

/* True when a room PTT hold (main >= 250ms or independent ptt) is active. */
bool xiaotai_key_gesture_room_hold_active(const xiaotai_key_gesture_state_t *st);

/* Cancel active room PTT hold state (e.g., on background/screen-off or room
 * generation change) without emitting an extra event. */
void xiaotai_key_gesture_cancel_room_hold(xiaotai_key_gesture_state_t *st);

/* Suppress any active vol_up + vol_down combo rescue timer across UI page or
 * context switches while keeping single-key suppression active until release. */
void xiaotai_key_gesture_suppress_combo_rescue(xiaotai_key_gesture_state_t *st);

/* Consume key press/release edges while snapshot read or action queue is BUSY
 * without emitting actions from a stale context. Presses are tracked as
 * suppressed and releases always clear down state so a short press never
 * slides into a 250ms hold or 10s factory reset. Returns true if an active
 * room PTT hold was released. */
bool xiaotai_key_gesture_consume_busy(xiaotai_key_gesture_state_t *st, uint32_t filtered_keys, uint32_t now_ms);

/* Process one poll tick of key edges at monotonic time now_ms in
 * context ctx. Writes emitted gesture events to out_events (up to capacity) and
 * returns the number of emitted events. */
size_t xiaotai_key_gesture_step(xiaotai_key_gesture_state_t *st, uint32_t raw_keys, uint32_t now_ms,
                                xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t *out_events, size_t capacity);

#ifdef __cplusplus
}
#endif
