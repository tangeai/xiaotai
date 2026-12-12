#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "desktop_ui_logic.h"

static desktop_ui_gate_input_t make_ready_input(void)
{
    desktop_ui_gate_input_t in = {
        .network_enabled = true,
        .binding = XIAOTAI_BINDING_ONLINE,
        .mqtt_ready = true,
        .sdk_missing = false,
        .network_error = false,
        .owner = XIAOTAI_OWNER_NONE,
        .call_state = XIAOTAI_STATE_WAITING,
        .mic_muted = false,
        .mic_status = DESKTOP_DEVICE_DETECTED,
        .mic_count = 1,
    };
    return in;
}

int main(void)
{
    assert(desktop_idle_stage(44999,0,true)==DESKTOP_AWAKE);
    assert(desktop_idle_stage(45000,0,true)==DESKTOP_RELAXED);
    assert(desktop_idle_stage(60000,0,true)==DESKTOP_ASLEEP);
    assert(desktop_idle_stage(180000,1,true)==DESKTOP_DROWSY);
    assert(desktop_idle_stage(300000,1,true)==DESKTOP_ASLEEP);
    assert(desktop_idle_stage(600000,2,true)==DESKTOP_ASLEEP);
    assert(desktop_idle_stage(1800000,3,true)==DESKTOP_ASLEEP);
    assert(desktop_idle_stage(1800000,4,true)==DESKTOP_DROWSY);
    assert(desktop_idle_stage(1800000,0,false)==DESKTOP_AWAKE);
    assert(desktop_ui_room_valid(true, "001234", ""));
    assert(desktop_ui_room_valid(true, "001234", "0123"));
    assert(!desktop_ui_room_valid(true, "1234", "0123"));
    assert(!desktop_ui_room_valid(true, "001234", "012"));
    assert(!desktop_ui_room_valid(false, NULL, "01a4"));
    assert(desktop_ui_room_valid(false, NULL, "0123"));
    xiaotai_ai_history_t history = {0};
    xiaotai_ai_view_t caption = {.caption_type = 0, .caption = "旧问题"};
    xiaotai_ai_history_update(&history, &caption, 1);
    caption.caption_type = 1;
    strcpy(caption.caption, "旧答案");
    xiaotai_ai_history_update(&history, &caption, 1);
    caption.caption_type = 0;
    strcpy(caption.caption, "七加九等于几");
    xiaotai_ai_history_update(&history, &caption, 1);
    caption.caption_type = 1;
    strcpy(caption.caption, "十");
    xiaotai_ai_history_update(&history, &caption, 1);
    strcpy(caption.caption, "十六");
    xiaotai_ai_history_update(&history, &caption, 1);
    char display[512];
    desktop_ui_transcript(&history, display, sizeof(display));
    assert(strcmp(display, "七加九等于几\n十六") == 0);
    bool pending = false;
    assert(!desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_WAITING_GRANT, false));
    assert(!desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_WAITING_ACK, false));
    assert(!desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_CONNECTING, false));
    assert(!desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_CONNECTING, false));
    assert(!desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_ONLINE, true));
    assert(pending);
    assert(desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_ONLINE, false));
    /* Opening the manual confirmation page while already online must stay there. */
    assert(!desktop_ui_binding_completed(&pending, XIAOTAI_BINDING_ONLINE, false));
    desktop_ui_gate_input_t in = make_ready_input();

    /* Fully ready: AI and WeChat quick-call enabled, Wi-Fi online. */
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_READY);
    assert(desktop_ui_ai_button_enabled(DESKTOP_AI_READY));
    assert(desktop_ui_wechat_quick_enabled(&in));
    assert(desktop_ui_wifi_indicator(&in) == DESKTOP_WIFI_ONLINE);

    /* Connecting / reporting / MQTT not ready: AI & WeChat MUST be disabled! */
    in = make_ready_input();
    in.binding = XIAOTAI_BINDING_REPORTING;
    in.mqtt_ready = false;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_CONNECTING);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));
    assert(!desktop_ui_wechat_quick_enabled(&in));
    assert(desktop_ui_wifi_indicator(&in) == DESKTOP_WIFI_CONNECTING);

    in = make_ready_input();
    in.mqtt_ready = false;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_CONNECTING);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));
    assert(!desktop_ui_wechat_quick_enabled(&in));

    /* Unbound: AI & WeChat MUST be disabled. */
    in = make_ready_input();
    in.binding = XIAOTAI_BINDING_WAITING_GRANT;
    in.mqtt_ready = false;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_UNBOUND);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));
    assert(!desktop_ui_wechat_quick_enabled(&in));

    /* Offline / error: AI & WeChat disabled, Wi-Fi offline. */
    in = make_ready_input();
    in.binding = XIAOTAI_BINDING_FAILED;
    in.network_error = true;
    in.mqtt_ready = false;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_OFFLINE);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));
    assert(desktop_ui_wifi_indicator(&in) == DESKTOP_WIFI_OFFLINE);

    /* Global mic mute blocks AI start with exact product copy, does not disable WeChat quick-call. */
    in = make_ready_input();
    in.mic_muted = true;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_MIC_MUTED);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));
    assert(strstr(desktop_ui_ai_gate_reason(DESKTOP_AI_BLOCKED_MIC_MUTED), "麦克风已关闭") != NULL);
    assert(desktop_ui_wechat_quick_enabled(&in));

    /* Mic permission denied or pending blocks AI start. */
    in = make_ready_input();
    in.mic_status = DESKTOP_DEVICE_DENIED;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_MIC_PERMISSION);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));
    in.mic_status = DESKTOP_DEVICE_PENDING;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_MIC_PERMISSION);

    /* Missing mic blocks AI start. */
    in = make_ready_input();
    in.mic_count = 0;
    in.mic_status = DESKTOP_DEVICE_MISSING;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_MIC_MISSING);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));

    /* Missing TiRTC SDK blocks both AI and WeChat quick call. */
    in = make_ready_input();
    in.sdk_missing = true;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_SDK_MISSING);
    assert(!desktop_ui_wechat_quick_enabled(&in));

    /* Active AI remains enabled (for stopping) even if mic is later muted. */
    in = make_ready_input();
    in.owner = XIAOTAI_OWNER_AI;
    in.mic_muted = true;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_ACTIVE);
    assert(desktop_ui_ai_button_enabled(DESKTOP_AI_ACTIVE));
    assert(!desktop_ui_wechat_quick_enabled(&in));

    /* Active call blocks AI. */
    in = make_ready_input();
    in.owner = XIAOTAI_OWNER_DEVICE_CALL;
    in.call_state = XIAOTAI_STATE_CALL_ACTIVE;
    assert(desktop_ui_ai_gate(&in) == DESKTOP_AI_BLOCKED_CALL_BUSY);
    assert(!desktop_ui_ai_button_enabled(desktop_ui_ai_gate(&in)));

    /* 21 expressions catalog and S3 tag-vs-default-dot-mouth rule. */
    assert(desktop_ui_emoji_count() == 21U);
    assert(strcmp(desktop_ui_emoji_name(0), "中性") == 0);
    assert(strcmp(desktop_ui_emoji_key(0), "neutral") == 0);
    assert(strcmp(desktop_ui_emoji_name(20), "困惑") == 0);
    assert(strcmp(desktop_ui_emoji_key(20), "confused") == 0);

    /* Explicit server tag -> full expression, NO dot mouth. */
    desktop_expression_geometry_t happy = desktop_ui_expression_geometry(
        "happy", XIAOTAI_AI_UI_SPEAKING, 2, false);
    assert(!happy.dot_mouth);
    assert(happy.color == 0x91F2C8);
    assert(happy.left_h == 22 && happy.right_h == 22);

    /* Default AI without explicit tag -> fixed squinting eyes + 7-col dot mouth. */
    desktop_expression_geometry_t def_ai = desktop_ui_expression_geometry(
        "happy", XIAOTAI_AI_UI_SPEAKING, 2, true);
    assert(def_ai.dot_mouth);
    assert(def_ai.left_h == 6 && def_ai.right_h == 6 && def_ai.eye_radius == 3);
    assert(def_ai.mouth_w == 66 && def_ai.mouth_h == 36);
    assert(def_ai.color == 0xF4FCFF);

    return 0;
}
