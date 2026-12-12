#ifndef XIAOTAI_DESKTOP_UI_LOGIC_H
#define XIAOTAI_DESKTOP_UI_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#include "desktop_devices.h"
#include "xiaotai_ai_history.h"
#include "xiaotai_device_binding.h"
#include "xiaotai_runtime.h"

typedef enum { DESKTOP_AWAKE, DESKTOP_RELAXED, DESKTOP_DROWSY, DESKTOP_ASLEEP } desktop_idle_t;
desktop_idle_t desktop_idle_stage(uint64_t quiet_ms, unsigned sleep_index, bool idle_home);

typedef enum {
    DESKTOP_AI_READY = 0,
    DESKTOP_AI_ACTIVE,
    DESKTOP_AI_BLOCKED_OFFLINE,
    DESKTOP_AI_BLOCKED_CONNECTING,
    DESKTOP_AI_BLOCKED_UNBOUND,
    DESKTOP_AI_BLOCKED_SDK_MISSING,
    DESKTOP_AI_BLOCKED_MIC_MUTED,
    DESKTOP_AI_BLOCKED_MIC_PERMISSION,
    DESKTOP_AI_BLOCKED_MIC_MISSING,
    DESKTOP_AI_BLOCKED_CALL_BUSY,
} desktop_ai_gate_t;

typedef enum {
    DESKTOP_WIFI_OFFLINE = 0,
    DESKTOP_WIFI_CONNECTING,
    DESKTOP_WIFI_ONLINE,
} desktop_wifi_indicator_t;

typedef struct {
    bool network_enabled;
    xiaotai_device_binding_state_t binding;
    bool mqtt_ready;
    bool sdk_missing;
    bool network_error;
    xiaotai_session_owner_t owner;
    xiaotai_runtime_state_t call_state;
    bool mic_muted;
    desktop_device_status_t mic_status;
    int mic_count;
} desktop_ui_gate_input_t;

typedef struct {
    int left_x, left_y, left_w, left_h;
    int right_x, right_y, right_w, right_h;
    int mouth_x, mouth_y, mouth_w, mouth_h;
    int eye_radius;    /* >= 100 means pill/circle */
    int mouth_radius;  /* >= 100 means pill/circle */
    int left_angle;    /* 0.1 degree units, matching starter_product.c */
    int right_angle;
    uint32_t color;
    bool dot_mouth;
} desktop_expression_geometry_t;

bool desktop_ui_room_valid(bool joining, const char *code, const char *password);
void desktop_ui_transcript(const xiaotai_ai_history_t *history, char *out, size_t size);
bool desktop_ui_binding_completed(bool *pending, xiaotai_device_binding_state_t state, bool needs_confirmation);
desktop_ai_gate_t desktop_ui_ai_gate(const desktop_ui_gate_input_t *in);
const char *desktop_ui_ai_gate_reason(desktop_ai_gate_t gate);
bool desktop_ui_ai_button_enabled(desktop_ai_gate_t gate);
bool desktop_ui_wechat_quick_enabled(const desktop_ui_gate_input_t *in);
desktop_wifi_indicator_t desktop_ui_wifi_indicator(const desktop_ui_gate_input_t *in);

unsigned desktop_ui_emoji_count(void);
const char *desktop_ui_emoji_name(unsigned index);
const char *desktop_ui_emoji_key(unsigned index);

desktop_expression_geometry_t desktop_ui_expression_geometry(
    const char *emotion,
    xiaotai_ai_ui_phase_t phase,
    uint8_t activity_level,
    bool default_ai_no_tag);

#endif
