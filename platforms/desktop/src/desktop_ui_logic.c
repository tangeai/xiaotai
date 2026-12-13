#include "desktop_ui_logic.h"

#include <string.h>
#include <stdio.h>

#include "xiaotai_ai_feedback.h"

/* Keep the latest question and reply inside the four-line transcript card.
 * Walk back by UTF-8 code points, never into a continuation byte. */
static const char *caption_tail(const char *text, unsigned limit)
{
    const char *p = text + strlen(text);
    while (p > text && limit--) {
        --p;
        while (p > text && ((unsigned char)*p & 0xc0U) == 0x80U) --p;
    }
    return p;
}

void desktop_ui_transcript(const xiaotai_ai_history_t *history, char *out, size_t size)
{
    const unsigned count = history->count;
    const char *previous = count > 1 ? history->entries[count - 2].text : "";
    const char *current = count ? history->entries[count - 1].text : "";
    snprintf(out, size, "%s%s%s", caption_tail(previous, 20), *previous ? "\n" : "",
             caption_tail(current, 60));
}

bool desktop_ui_binding_completed(bool *pending, xiaotai_device_binding_state_t state, bool needs_confirmation)
{
    if (needs_confirmation && state==XIAOTAI_BINDING_ONLINE) {
        *pending=true;
        return false;
    }
    const bool completed = *pending && state == XIAOTAI_BINDING_ONLINE;
    if (state == XIAOTAI_BINDING_WAITING_GRANT || state == XIAOTAI_BINDING_WAITING_ACK)
        *pending = true;
    else if (state == XIAOTAI_BINDING_ONLINE || state == XIAOTAI_BINDING_IDLE)
        *pending = false;
    return completed;
}

#define RADIUS_PILL 999

static const char *const k_emoji_names[21] = {
    "中性", "开心", "大笑", "逗趣", "难过", "生气", "哭泣",
    "喜爱", "害羞", "惊讶", "震惊", "思考", "眨眼", "酷",
    "放松", "美味", "亲亲", "自信", "困倦", "搞怪", "困惑",
};

static const char *const k_emoji_keys[21] = {
    "neutral", "happy", "laughing", "funny", "sad", "angry", "crying",
    "loving", "embarrassed", "surprised", "shocked", "thinking",
    "winking", "cool", "relaxed", "delicious", "kissy", "confident",
    "sleepy", "silly", "confused",
};

unsigned desktop_ui_emoji_count(void) { return 21U; }

const char *desktop_ui_emoji_name(unsigned index)
{
    return index < 21U ? k_emoji_names[index] : k_emoji_names[0];
}

const char *desktop_ui_emoji_key(unsigned index)
{
    return index < 21U ? k_emoji_keys[index] : k_emoji_keys[0];
}

desktop_ai_gate_t desktop_ui_ai_gate(const desktop_ui_gate_input_t *in)
{
    if (!in || !in->network_enabled) return DESKTOP_AI_BLOCKED_OFFLINE;
    if (in->owner == XIAOTAI_OWNER_AI) return DESKTOP_AI_ACTIVE;
    if (in->owner == XIAOTAI_OWNER_DEVICE_CALL ||
        in->owner == XIAOTAI_OWNER_WECHAT_VOIP ||
        in->call_state != XIAOTAI_STATE_WAITING) {
        return DESKTOP_AI_BLOCKED_CALL_BUSY;
    }
    if (in->sdk_missing) return DESKTOP_AI_BLOCKED_SDK_MISSING;
    if (in->binding == XIAOTAI_BINDING_WAITING_GRANT ||
        in->binding == XIAOTAI_BINDING_WAITING_ACK) {
        return DESKTOP_AI_BLOCKED_UNBOUND;
    }
    if (in->binding == XIAOTAI_BINDING_FAILED || in->network_error) {
        return DESKTOP_AI_BLOCKED_OFFLINE;
    }
    if (in->binding != XIAOTAI_BINDING_ONLINE || !in->mqtt_ready) {
        return DESKTOP_AI_BLOCKED_CONNECTING;
    }
    if (in->mic_muted) return DESKTOP_AI_BLOCKED_MIC_MUTED;
    if (in->mic_status == DESKTOP_DEVICE_DENIED ||
        in->mic_status == DESKTOP_DEVICE_PENDING) {
        return DESKTOP_AI_BLOCKED_MIC_PERMISSION;
    }
    if (in->mic_count <= 0 || in->mic_status == DESKTOP_DEVICE_MISSING ||
        in->mic_status == DESKTOP_DEVICE_FAILED) {
        return DESKTOP_AI_BLOCKED_MIC_MISSING;
    }
    return DESKTOP_AI_READY;
}

bool desktop_ui_ai_button_enabled(desktop_ai_gate_t gate)
{
    return gate == DESKTOP_AI_READY || gate == DESKTOP_AI_ACTIVE;
}

const char *desktop_ui_ai_gate_reason(desktop_ai_gate_t gate)
{
    switch (gate) {
    case DESKTOP_AI_READY: return "点击表情开始 AI 对讲";
    case DESKTOP_AI_ACTIVE: return "AI 对讲进行中";
    case DESKTOP_AI_BLOCKED_OFFLINE: return "网络未连接，暂不可发起 AI";
    case DESKTOP_AI_BLOCKED_CONNECTING: return "服务连接中，暂不可发起 AI";
    case DESKTOP_AI_BLOCKED_UNBOUND: return "设备未绑定，请先完成绑定";
    case DESKTOP_AI_BLOCKED_SDK_MISSING: return "未检测到 TiRTC 语音库";
    case DESKTOP_AI_BLOCKED_MIC_MUTED: return XIAOTAI_AI_GLOBAL_MUTE_MESSAGE;
    case DESKTOP_AI_BLOCKED_MIC_PERMISSION: return "麦克风权限未授权，请先授权";
    case DESKTOP_AI_BLOCKED_MIC_MISSING: return "未检测到可用麦克风";
    case DESKTOP_AI_BLOCKED_CALL_BUSY: return "通话进行中，请先结束通话";
    }
    return "服务暂不可用";
}

bool desktop_ui_wechat_quick_enabled(const desktop_ui_gate_input_t *in)
{
    if (!in || !in->network_enabled || in->sdk_missing) return false;
    if (in->binding != XIAOTAI_BINDING_ONLINE || !in->mqtt_ready) return false;
    if (in->owner != XIAOTAI_OWNER_NONE || in->call_state != XIAOTAI_STATE_WAITING) return false;
    return true;
}

desktop_wifi_indicator_t desktop_ui_wifi_indicator(const desktop_ui_gate_input_t *in)
{
    if (!in || !in->network_enabled) return DESKTOP_WIFI_OFFLINE;
    if (in->binding == XIAOTAI_BINDING_ONLINE && in->mqtt_ready) return DESKTOP_WIFI_ONLINE;
    if (in->binding == XIAOTAI_BINDING_FAILED || in->network_error) return DESKTOP_WIFI_OFFLINE;
    return DESKTOP_WIFI_CONNECTING;
}

desktop_expression_geometry_t desktop_ui_expression_geometry(
    const char *emotion,
    xiaotai_ai_ui_phase_t phase,
    uint8_t activity_level,
    bool default_ai_no_tag)
{
    /* Exact lckfb-esp32s3 (2.1.6+build.180) apply_expression() geometry on 220x108 face canvas. */
    const char *effective = (emotion == NULL || emotion[0] == '\0') ? "neutral" : emotion;
    if (strcmp(effective, "calm") == 0) effective = "neutral";
    else if (strcmp(effective, "excited") == 0) effective = "laughing";
    else if (strcmp(effective, "curious") == 0) effective = "confused";
    else if (strcmp(effective, "proud") == 0) effective = "confident";
    else if (strcmp(effective, "moved") == 0) effective = "loving";
    if (activity_level > 3U) activity_level = 3U;

    desktop_expression_geometry_t g = {
        .left_x = 18, .left_y = 23, .left_w = 64, .left_h = 42,
        .right_x = 138, .right_y = 23, .right_w = 64, .right_h = 42,
        .mouth_x = 84, .mouth_y = 88, .mouth_w = 52, .mouth_h = 7,
        .eye_radius = RADIUS_PILL, .mouth_radius = 8,
        .left_angle = 0, .right_angle = 0,
        .color = 0xF4FCFF, .dot_mouth = false,
    };

    if (strcmp(effective, "neutral") == 0) {
        g.color = 0xF4FCFF;
    } else if (strcmp(effective, "happy") == 0) {
        g.left_y = 35; g.left_h = 22;
        g.right_y = 35; g.right_h = 22;
        g.mouth_x = 72; g.mouth_y = 80; g.mouth_w = 76; g.mouth_h = 13;
        g.color = 0x91F2C8;
    } else if (strcmp(effective, "laughing") == 0) {
        g.left_x = 12; g.left_y = 38; g.left_w = 72; g.left_h = 12;
        g.right_x = 136; g.right_y = 38; g.right_w = 72; g.right_h = 12;
        g.mouth_x = 66; g.mouth_y = 70; g.mouth_w = 88; g.mouth_h = 25;
        g.mouth_radius = RADIUS_PILL; g.color = 0x70F0BE;
    } else if (strcmp(effective, "funny") == 0) {
        g.left_x = 24; g.left_y = 20; g.left_w = 50; g.left_h = 48;
        g.right_x = 142; g.right_y = 39; g.right_w = 62; g.right_h = 12;
        g.mouth_x = 78; g.mouth_y = 84; g.mouth_w = 68; g.mouth_h = 9;
        g.left_angle = -80; g.right_angle = 80; g.color = 0xFFD67A;
    } else if (strcmp(effective, "sad") == 0) {
        g.left_x = 25; g.left_y = 37; g.left_w = 55; g.left_h = 14;
        g.right_x = 140; g.right_y = 37; g.right_w = 55; g.right_h = 14;
        g.mouth_x = 88; g.mouth_y = 90; g.mouth_w = 44; g.mouth_h = 5;
        g.left_angle = -100; g.right_angle = 100; g.color = 0x9FB2E8;
    } else if (strcmp(effective, "angry") == 0) {
        g.left_x = 18; g.left_y = 32; g.left_w = 66; g.left_h = 14;
        g.right_x = 136; g.right_y = 32; g.right_w = 66; g.right_h = 14;
        g.mouth_x = 78; g.mouth_y = 88; g.mouth_w = 64; g.mouth_h = 6;
        g.left_angle = 120; g.right_angle = -120; g.eye_radius = 5; g.color = 0xF28A8A;
    } else if (strcmp(effective, "crying") == 0) {
        g.left_x = 28; g.left_y = 32; g.left_w = 48; g.left_h = 22;
        g.right_x = 144; g.right_y = 32; g.right_w = 48; g.right_h = 22;
        g.mouth_x = 92; g.mouth_y = 90; g.mouth_w = 36; g.mouth_h = 9;
        g.left_angle = -130; g.right_angle = 130; g.color = 0x6DC9F2;
    } else if (strcmp(effective, "loving") == 0) {
        g.left_x = 31; g.left_y = 19; g.left_w = 46; g.left_h = 50;
        g.right_x = 143; g.right_y = 19; g.right_w = 46; g.right_h = 50;
        g.mouth_x = 74; g.mouth_y = 82; g.mouth_w = 72; g.mouth_h = 12;
        g.eye_radius = 12; g.color = 0xFF8EBB;
    } else if (strcmp(effective, "embarrassed") == 0) {
        g.left_x = 29; g.left_y = 42; g.left_w = 50; g.left_h = 9;
        g.right_x = 141; g.right_y = 42; g.right_w = 50; g.right_h = 9;
        g.mouth_x = 94; g.mouth_y = 84; g.mouth_w = 32; g.mouth_h = 7;
        g.left_angle = 70; g.right_angle = -70; g.color = 0xF4A3C2;
    } else if (strcmp(effective, "surprised") == 0) {
        g.left_x = 26; g.left_y = 16; g.left_w = 54; g.left_h = 56;
        g.right_x = 140; g.right_y = 16; g.right_w = 54; g.right_h = 56;
        g.mouth_x = 96; g.mouth_y = 78; g.mouth_w = 28; g.mouth_h = 28;
        g.mouth_radius = RADIUS_PILL; g.color = 0xFFF2A8;
    } else if (strcmp(effective, "shocked") == 0) {
        g.left_x = 15; g.left_y = 11; g.left_w = 72; g.left_h = 64;
        g.right_x = 133; g.right_y = 11; g.right_w = 72; g.right_h = 64;
        g.mouth_x = 90; g.mouth_y = 73; g.mouth_w = 40; g.mouth_h = 34;
        g.mouth_radius = RADIUS_PILL; g.color = 0xFFC779;
    } else if (strcmp(effective, "thinking") == 0) {
        g.left_x = 22; g.left_y = 26; g.left_w = 60; g.left_h = 24;
        g.right_x = 150; g.right_y = 39; g.right_w = 42; g.right_h = 17;
        g.mouth_x = 110; g.mouth_y = 87; g.mouth_w = 38; g.mouth_h = 6;
        g.left_angle = -70; g.color = 0xC4A7F2;
    } else if (strcmp(effective, "winking") == 0) {
        g.left_x = 20; g.left_y = 28; g.left_w = 62; g.left_h = 38;
        g.right_x = 138; g.right_y = 44; g.right_w = 64; g.right_h = 6;
        g.mouth_x = 72; g.mouth_y = 82; g.mouth_w = 76; g.mouth_h = 12;
        g.color = 0x91F2C8;
    } else if (strcmp(effective, "cool") == 0) {
        g.left_x = 10; g.left_y = 32; g.left_w = 78; g.left_h = 19;
        g.right_x = 132; g.right_y = 32; g.right_w = 78; g.right_h = 19;
        g.mouth_x = 87; g.mouth_y = 88; g.mouth_w = 46; g.mouth_h = 6;
        g.eye_radius = 3; g.color = 0x72DEF8;
    } else if (strcmp(effective, "relaxed") == 0) {
        g.left_x = 24; g.left_y = 42; g.left_w = 58; g.left_h = 8;
        g.right_x = 138; g.right_y = 42; g.right_w = 58; g.right_h = 8;
        g.mouth_x = 82; g.mouth_y = 83; g.mouth_w = 56; g.mouth_h = 8;
        g.color = 0xB9E9DB;
    } else if (strcmp(effective, "delicious") == 0) {
        g.left_x = 24; g.left_y = 37; g.left_w = 56; g.left_h = 16;
        g.right_x = 140; g.right_y = 37; g.right_w = 56; g.right_h = 16;
        g.mouth_x = 70; g.mouth_y = 78; g.mouth_w = 80; g.mouth_h = 18;
        g.mouth_radius = RADIUS_PILL; g.color = 0xFFB86B;
    } else if (strcmp(effective, "kissy") == 0) {
        g.left_x = 25; g.left_y = 40; g.left_w = 55; g.left_h = 10;
        g.right_x = 140; g.right_y = 40; g.right_w = 55; g.right_h = 10;
        g.mouth_x = 99; g.mouth_y = 78; g.mouth_w = 22; g.mouth_h = 22;
        g.mouth_radius = RADIUS_PILL; g.color = 0xFF91B8;
    } else if (strcmp(effective, "confident") == 0) {
        g.left_x = 18; g.left_y = 34; g.left_w = 66; g.left_h = 18;
        g.right_x = 136; g.right_y = 34; g.right_w = 66; g.right_h = 18;
        g.mouth_x = 78; g.mouth_y = 84; g.mouth_w = 64; g.mouth_h = 8;
        g.left_angle = -80; g.right_angle = 80; g.color = 0x7DE7D0;
    } else if (strcmp(effective, "sleepy") == 0) {
        g.left_x = 20; g.left_y = 47; g.left_w = 64; g.left_h = 6;
        g.right_x = 136; g.right_y = 47; g.right_w = 64; g.right_h = 6;
        g.mouth_x = 95; g.mouth_y = 88; g.mouth_w = 30; g.mouth_h = 4;
        g.color = 0xB7C7D0;
    } else if (strcmp(effective, "silly") == 0) {
        g.left_x = 21; g.left_y = 20; g.left_w = 58; g.left_h = 48;
        g.right_x = 143; g.right_y = 37; g.right_w = 55; g.right_h = 15;
        g.mouth_x = 80; g.mouth_y = 82; g.mouth_w = 70; g.mouth_h = 10;
        g.left_angle = 90; g.right_angle = -120; g.color = 0xFFE17C;
    } else if (strcmp(effective, "confused") == 0) {
        g.left_x = 18; g.left_y = 25; g.left_w = 65; g.left_h = 28;
        g.right_x = 144; g.right_y = 39; g.right_w = 50; g.right_h = 18;
        g.mouth_x = 91; g.mouth_y = 88; g.mouth_w = 38; g.mouth_h = 6;
        g.left_angle = -100; g.right_angle = -60; g.color = 0xC8B8F6;
    } else if (strcmp(effective, "listening") == 0) {
        g.left_x = 19; g.left_y = 20; g.left_w = 64; g.left_h = 42 + (int)activity_level * 3;
        g.right_x = 137; g.right_y = 20; g.right_w = 64; g.right_h = g.left_h;
        g.mouth_x = 88; g.mouth_y = 86; g.mouth_w = 44; g.mouth_h = 6 + (int)activity_level * 2;
        g.color = 0x72DEF8;
    } else if (strcmp(effective, "ambient") == 0) {
        g.left_x = 26; g.left_y = 29; g.left_w = 56; g.left_h = 28 + (int)activity_level * 2;
        g.right_x = 138; g.right_y = 29; g.right_w = 56; g.right_h = g.left_h;
        g.mouth_x = 98; g.mouth_y = 88; g.mouth_w = 24; g.mouth_h = 4 + (int)activity_level;
        g.color = 0x91B9C9;
    } else if (strcmp(effective, "speech") == 0) {
        g.left_x = 19; g.left_y = 34; g.left_w = 64; g.left_h = 22;
        g.right_x = 137; g.right_y = 34; g.right_w = 64; g.right_h = 22;
        g.mouth_x = 76; g.mouth_y = 78; g.mouth_w = 68; g.mouth_h = 10 + (int)activity_level * 4;
        g.mouth_radius = RADIUS_PILL; g.color = 0x78F0CF;
    } else {
        g.left_y = 35; g.left_h = 22;
        g.right_y = 35; g.right_h = 22;
        g.mouth_x = 72; g.mouth_y = 80; g.mouth_w = 76; g.mouth_h = 13;
        g.color = 0x91F2C8;
    }

    if (default_ai_no_tag) {
        g.left_x = 18; g.left_y = 43; g.left_w = 64; g.left_h = 6;
        g.right_x = 138; g.right_y = 43; g.right_w = 64; g.right_h = 6;
        g.eye_radius = 3;
        g.left_angle = 0; g.right_angle = 0;
        g.color = 0xF4FCFF;
        g.mouth_x = 77; g.mouth_y = 70; g.mouth_w = 66; g.mouth_h = 36;
        g.mouth_radius = 0;
        g.dot_mouth = true;
    } else if (phase == XIAOTAI_AI_UI_SPEAKING && strcmp(effective, "speech") != 0) {
        g.mouth_h += (int)activity_level * 2;
    }
    return g;
}

bool desktop_ui_room_valid(bool joining, const char *code, const char *password)
{
    if (joining && (!code || strlen(code) != 6 || strspn(code, "0123456789") != 6)) return false;
    return !password || !*password || (strlen(password) == 4 && strspn(password, "0123456789") == 4);
}

desktop_idle_t desktop_idle_stage(uint64_t quiet_ms, unsigned sleep_index, bool idle_home)
{
    static const unsigned minutes[] = {1, 5, 10, 30, 0};
    if (!idle_home) return DESKTOP_AWAKE;
    if (sleep_index < sizeof(minutes)/sizeof(minutes[0]) && minutes[sleep_index] &&
        quiet_ms >= minutes[sleep_index]*60000U) return DESKTOP_ASLEEP;
    if (quiet_ms >= 180000U) return DESKTOP_DROWSY;
    return quiet_ms >= 45000U ? DESKTOP_RELAXED : DESKTOP_AWAKE;
}
