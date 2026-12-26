// SPDX-License-Identifier: MIT
/* xiaotai/ai_wire.h over the common JSON library. */
#include "xiaotai/ai_wire.h"

#include <string.h>

#include "xiaotai/json.h"

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#include "ai_interrupt.h"
static const char CODEC[] = "opus";
#define RATE 16000
#else
static const char CODEC[] = "g711a";
static const char ALIAS[] = "alaw";
#define RATE 8000
#endif

bool xiaotai_ai_wire_is_command(uint32_t word)
{
    return ((word >> 1) & 0x7fffU) == XIAOTAI_AI_WIRE_COMMAND || (word & 0xfffeU) == XIAOTAI_AI_WIRE_COMMAND;
}

static void put_audio(xiaotai_json_writer_t *w, const char *key)
{
    xiaotai_json_object_begin(w, key);
    xiaotai_json_put_string(w, "codec", CODEC);
    xiaotai_json_put_int(w, "sample_rate", RATE);
    xiaotai_json_put_int(w, "channels", 1);
    xiaotai_json_object_end(w);
}

xiaotai_err_t xiaotai_ai_wire_start(char *out, size_t capacity, const char *request_id, const char *device_id,
                                    const char *role, size_t *length)
{
    if (!out || !capacity || !request_id || !request_id[0] || !device_id || !device_id[0] || !role)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, out, capacity);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    xiaotai_json_put_string(&w, "id", request_id);
    xiaotai_json_put_string(&w, "method", "start_session");
    xiaotai_json_object_begin(&w, "params");
    xiaotai_json_put_string(&w, "device_id", device_id);
    xiaotai_json_put_string(&w, "role_id", role);
    put_audio(&w, "input_audio");
    put_audio(&w, "output_audio");
    xiaotai_json_object_end(&w);
    xiaotai_json_object_end(&w);
    const xiaotai_err_t err = xiaotai_json_writer_end(&w, length);
    if (err != XIAOTAI_OK) out[0] = '\0';
    return err;
}

/* G.711 at 8 kHz, mono, in the reply's audio object at index. */
static bool accepted_audio(const xiaotai_json_doc_t *doc, int index)
{
    if (index < 0 || doc->tokens[index].type != XIAOTAI_JSON_OBJECT) return false;
    const int codec = xiaotai_json_get(doc, index, "codec");
    int64_t rate = 0, channels = 0;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    return xiaotai_json_equals(doc, codec, CODEC) &&
#else
    return (xiaotai_json_equals(doc, codec, CODEC) || xiaotai_json_equals(doc, codec, ALIAS)) &&
#endif
           xiaotai_json_int(doc, xiaotai_json_get(doc, index, "sample_rate"), &rate) == XIAOTAI_OK && rate == RATE &&
           xiaotai_json_int(doc, xiaotai_json_get(doc, index, "channels"), &channels) == XIAOTAI_OK && channels == 1;
}

/* Ends out at length, dropping a last character that is not complete. */
static size_t utf8_cut(char *out, size_t length)
{
    size_t end = length;
    while (end && ((unsigned char)out[end - 1U] & 0xc0U) == 0x80U) --end;
    if (end && (unsigned char)out[end - 1U] >= 0xc0U) {
        const unsigned char lead = (unsigned char)out[end - 1U];
        const size_t need = lead >= 0xf0U ? 4U : lead >= 0xe0U ? 3U : 2U;
        if (length - (end - 1U) < need) length = end - 1U;
    }
    out[length] = '\0';
    return length;
}

static void caption(const xiaotai_json_doc_t *doc, int params, xiaotai_ai_wire_message_t *out)
{
    int64_t type = 0, mode = 0;
    if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT ||
        xiaotai_json_int(doc, xiaotai_json_get(doc, params, "caption_type"), &type) != XIAOTAI_OK)
        return;
    const int text = xiaotai_json_get(doc, params, "text");
    if (text < 0 || doc->tokens[text].type != XIAOTAI_JSON_STRING) return;
    size_t length = 0;
    const xiaotai_err_t got = xiaotai_json_string(doc, text, out->text, sizeof out->text, &length);
    if (got == XIAOTAI_ERR_INVALID_SIZE) {
        /* Longer than any subtitle: counted as cut, nothing of it kept. */
        out->text[0] = '\0';
        out->truncated = true;
    } else if (got != XIAOTAI_OK) {
        out->text[0] = '\0';
        return;
    } else {
        (void)utf8_cut(out->text, length);
    }
    out->from_ai = type == 1;
    (void)xiaotai_json_bool(doc, xiaotai_json_get(doc, params, "is_final"), &out->final);
    out->pieces = xiaotai_json_int(doc, xiaotai_json_get(doc, params, "mode"), &mode) == XIAOTAI_OK && mode == 1;
    const int emotion = xiaotai_json_get(doc, params, "emotion");
    size_t emotion_length = 0;
    if (emotion >= 0 && doc->tokens[emotion].type == XIAOTAI_JSON_STRING &&
        xiaotai_json_string(doc, emotion, out->emotion, sizeof out->emotion, &emotion_length) != XIAOTAI_OK)
        out->emotion[0] = '\0';
    out->kind = XIAOTAI_AI_WIRE_CAPTION;
}

static void secure_wipe(void *data, size_t size)
{
    volatile unsigned char *p = (volatile unsigned char *)data;
    if (!p) return;
    while (size--) *p++ = 0U;
}

static char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

static bool ascii_ieq(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (ascii_lower(*a) != ascii_lower(*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool ascii_istarts_with(const char *s, const char *prefix)
{
    if (!s || !prefix) return false;
    while (*prefix) {
        if (!*s || ascii_lower(*s) != ascii_lower(*prefix)) return false;
        ++s;
        ++prefix;
    }
    return true;
}

static bool in_list_ieq(const char *val, const char *const *list, size_t count)
{
    for (size_t i = 0U; i < count; ++i) {
        if (ascii_ieq(val, list[i])) return true;
    }
    return false;
}

static void trim_ascii(char *s)
{
    if (!s || !s[0]) return;
    size_t start = 0U;
    while (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n') ++start;
    size_t len = strlen(s + start);
    while (len > 0U) {
        const char tail = s[start + len - 1U];
        if (tail != ' ' && tail != '\t' && tail != '\r' && tail != '\n') break;
        --len;
    }
    if (start > 0U && len > 0U) memmove(s, s + start, len);
    s[len] = '\0';
}

static bool is_exact_digits(const char *s, size_t digits)
{
    if (!s) return false;
    for (size_t i = 0U; i < digits; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return s[digits] == '\0';
}

static int pick_tool_payload(const xiaotai_json_doc_t *doc, int params)
{
    static const char *const wrappers[] = {"data", "arguments", "args", "input", "payload", "parameters"};
    if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT) return -1;
    for (size_t i = 0U; i < sizeof(wrappers) / sizeof(wrappers[0]); ++i) {
        const int nested = xiaotai_json_get(doc, params, wrappers[i]);
        if (nested >= 0 && doc->tokens[nested].type == XIAOTAI_JSON_OBJECT) return nested;
    }
    return params;
}

/* Reads first matching field from primary object, then fallback object.
 * Returns: 1 found valid non-empty string, 0 absent or empty string, -1 wrong type or overflow. */
static int read_first_string(const xiaotai_json_doc_t *doc, int primary, int fallback,
                             const char *const *keys, size_t key_count, bool skip_fallback_name,
                             char *out, size_t cap)
{
    out[0] = '\0';
    for (size_t i = 0U; i < key_count; ++i) {
        int idx = primary >= 0 ? xiaotai_json_get(doc, primary, keys[i]) : -1;
        if (idx < 0 && fallback >= 0 && fallback != primary &&
            !(skip_fallback_name && strcmp(keys[i], "name") == 0)) {
            idx = xiaotai_json_get(doc, fallback, keys[i]);
        }
        if (idx < 0 || doc->tokens[idx].type == XIAOTAI_JSON_NULL) continue;
        if (doc->tokens[idx].type != XIAOTAI_JSON_STRING) return -1;
        size_t len = 0U;
        if (xiaotai_json_string(doc, idx, out, cap, &len) != XIAOTAI_OK) {
            out[0] = '\0';
            return -1;
        }
        trim_ascii(out);
        if (out[0] != '\0') return 1;
    }
    return 0;
}

static int parse_channel_text(const char *text, xiaotai_ai_wire_channel_t *out)
{
    static const char *const device_aliases[] = {"device", "call", "device_call", "tirtc"};
    static const char *const wechat_aliases[] = {"wx", "wechat", "wechat_voip", "voip"};
    if (!text || !text[0]) {
        *out = XIAOTAI_AI_WIRE_CHANNEL_AUTO;
        return 0;
    }
    if (in_list_ieq(text, device_aliases, sizeof(device_aliases) / sizeof(device_aliases[0])) ||
        strcmp(text, "设备") == 0 || strcmp(text, "设备联系人") == 0) {
        *out = XIAOTAI_AI_WIRE_CHANNEL_DEVICE;
        return 1;
    }
    if (in_list_ieq(text, wechat_aliases, sizeof(wechat_aliases) / sizeof(wechat_aliases[0])) ||
        strcmp(text, "微信") == 0 || strcmp(text, "微信联系人") == 0) {
        *out = XIAOTAI_AI_WIRE_CHANNEL_WECHAT;
        return 1;
    }
    return -1;
}

static bool is_forbidden_action(const char *action)
{
    /* Security redline (PRODUCT_INTERACTION_PROFILES.md):
     * NEVER allow voice hangup, voice room leave, voice room create, PTT,
     * provisioning, or factory reset via AI tool calls, including common
     * suffix/prefix variants. */
    static const char *const forbidden_prefixes[] = {
        "hangup",         "hang_up",            "end_call",          "call_hangup",
        "stop_call",      "disconnect_call",    "terminate_call",    "close_call",
        "voip_hangup",    "wechat_hangup",      "device_hangup",
        "leave_room",     "exit_room",          "room_leave",        "room_exit",
        "quit_room",      "leave_intercom",     "exit_intercom",
        "create_room",    "room_create",        "room_ptt",          "start_ptt",
        "provisioning",   "start_provisioning", "reprovision",
        "factory_reset",  "reset_device",
    };
    if (!action || !action[0]) return false;
    if (ascii_ieq(action, "ptt")) return true;
    for (size_t i = 0U; i < sizeof(forbidden_prefixes) / sizeof(forbidden_prefixes[0]); ++i) {
        if (ascii_istarts_with(action, forbidden_prefixes[i])) return true;
    }
    return false;
}

static bool is_wechat_call_action(const char *action)
{
    static const char *const actions[] = {
        "call_wechat", "wechat_call", "call_wechat_contact", "call_voip_contact",
        "voip_call",   "start_voip_call",
    };
    return in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
}

static bool is_device_call_action(const char *action)
{
    static const char *const actions[] = {
        "call_device", "device_call", "start_device_call",
    };
    return in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
}

static bool is_call_action(const char *action)
{
    static const char *const actions[] = {"call_contact", "call"};
    return is_wechat_call_action(action) || is_device_call_action(action) ||
           in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
}

static bool is_join_room_action(const char *action)
{
    static const char *const actions[] = {
        "join_room", "room_join", "room_join_by_code", "enter_room",
        "join_intercom", "join_intercom_room",
    };
    return in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
}

/* Returns: 1 valid id parsed, 0 id absent (notification), -1 invalid id type/value. */
static int parse_jsonrpc_id(const xiaotai_json_doc_t *doc, xiaotai_ai_wire_message_t *out)
{
    const int id = xiaotai_json_get(doc, 0, "id");
    if (id < 0) return 0;
    if (doc->tokens[id].type == XIAOTAI_JSON_STRING) {
        size_t len = 0U;
        if (xiaotai_json_string(doc, id, out->id_str, sizeof out->id_str, &len) == XIAOTAI_OK && len > 0U) {
            out->id_kind = XIAOTAI_AI_WIRE_ID_STRING;
            return 1;
        }
        out->id_str[0] = '\0';
        return -1;
    }
    if (doc->tokens[id].type == XIAOTAI_JSON_NUMBER) {
        int64_t val = 0;
        if (xiaotai_json_int(doc, id, &val) == XIAOTAI_OK) {
            out->id_kind = XIAOTAI_AI_WIRE_ID_INT;
            out->id_int = val;
            return 1;
        }
        return -1;
    }
    return -1;
}

static bool has_forbidden_action_in_object(const xiaotai_json_doc_t *doc, int obj,
                                           const char *const *keys, size_t key_count)
{
    if (obj < 0 || doc->tokens[obj].type != XIAOTAI_JSON_OBJECT) return false;
    for (size_t i = 0U; i < key_count; ++i) {
        const int idx = xiaotai_json_get(doc, obj, keys[i]);
        if (idx < 0 || doc->tokens[idx].type != XIAOTAI_JSON_STRING) continue;
        char candidate[48];
        size_t len = 0U;
        if (xiaotai_json_string(doc, idx, candidate, sizeof candidate, &len) == XIAOTAI_OK && len > 0U) {
            trim_ascii(candidate);
            if (is_forbidden_action(candidate)) return true;
        }
    }
    return false;
}

static void parse_call_tool(const xiaotai_json_doc_t *doc, int params, int payload,
                            bool envelope, xiaotai_ai_wire_channel_t required_channel,
                            xiaotai_ai_wire_message_t *out)
{
    static const char *const name_keys[] = {
        "target_name", "target", "target_device", "device_name", "device_alias",
        "contact", "contact_name", "name", "alias", "remark", "callee", "peer", "nickname",
    };
    static const char *const id_keys[] = {
        "target_id", "target_device_id", "device_id", "callee_device_id",
        "peer_id", "open_id", "wx_user_openid",
    };
    static const char *const channel_keys[] = {
        "channel", "contact_type", "target_type", "contact_source", "route", "source",
    };
    static const char *const media_keys[] = {"media", "call_type", "type", "mode"};

    const int got_name = read_first_string(doc, payload, params, name_keys,
                                           sizeof(name_keys) / sizeof(name_keys[0]), envelope,
                                           out->target_name, sizeof out->target_name);
    const int got_id = read_first_string(doc, payload, params, id_keys,
                                         sizeof(id_keys) / sizeof(id_keys[0]), false,
                                         out->target_id, sizeof out->target_id);
    char channel_buf[32];
    char media_buf[32];
    const int got_ch = read_first_string(doc, payload, params, channel_keys,
                                         sizeof(channel_keys) / sizeof(channel_keys[0]), false,
                                         channel_buf, sizeof channel_buf);
    const int got_media = read_first_string(doc, payload, params, media_keys,
                                            sizeof(media_keys) / sizeof(media_keys[0]), false,
                                            media_buf, sizeof media_buf);
    if (got_name < 0 || got_id < 0 || got_ch < 0 || got_media < 0 ||
        (got_name == 0 && got_id == 0)) {
        out->target_name[0] = '\0';
        out->target_id[0] = '\0';
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
        return;
    }

    xiaotai_ai_wire_channel_t ch = required_channel;
    if (got_ch > 0) {
        xiaotai_ai_wire_channel_t parsed_ch = XIAOTAI_AI_WIRE_CHANNEL_AUTO;
        if (parse_channel_text(channel_buf, &parsed_ch) < 0 ||
            (required_channel != XIAOTAI_AI_WIRE_CHANNEL_AUTO && parsed_ch != required_channel)) {
            out->target_name[0] = '\0';
            out->target_id[0] = '\0';
            out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
            return;
        }
        ch = parsed_ch;
    }

    xiaotai_ai_wire_media_t media = XIAOTAI_AI_WIRE_MEDIA_DEFAULT;
    if (got_media > 0) {
        if (ascii_ieq(media_buf, "audio") || ascii_ieq(media_buf, "voice") ||
            strcmp(media_buf, "语音") == 0 || strcmp(media_buf, "语音通话") == 0) {
            media = XIAOTAI_AI_WIRE_MEDIA_AUDIO;
        } else if (ascii_ieq(media_buf, "video") || ascii_ieq(media_buf, "video_call") ||
                   strcmp(media_buf, "视频") == 0 || strcmp(media_buf, "视频通话") == 0) {
            media = XIAOTAI_AI_WIRE_MEDIA_VIDEO;
        } else {
            xiaotai_ai_wire_channel_t media_ch = XIAOTAI_AI_WIRE_CHANNEL_AUTO;
            if (parse_channel_text(media_buf, &media_ch) > 0 &&
                (ch == XIAOTAI_AI_WIRE_CHANNEL_AUTO || ch == media_ch)) {
                ch = media_ch;
            } else {
                out->target_name[0] = '\0';
                out->target_id[0] = '\0';
                out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
                return;
            }
        }
    }

    out->channel = ch;
    out->media = media;
    out->tool_kind = XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT;
}

static void parse_join_room_tool(const xiaotai_json_doc_t *doc, int params, int payload,
                                 xiaotai_ai_wire_message_t *out)
{
    static const char *const code_keys[] = {
        "room_code", "code", "room_number", "room_no", "room_id", "room",
    };
    static const char *const pass_keys[] = {"password", "room_password", "passcode", "pin"};

    char code_buf[16];
    char pass_buf[16];
    const int got_code = read_first_string(doc, payload, params, code_keys,
                                           sizeof(code_keys) / sizeof(code_keys[0]), false,
                                           code_buf, sizeof code_buf);
    const int got_pass = read_first_string(doc, payload, params, pass_keys,
                                           sizeof(pass_keys) / sizeof(pass_keys[0]), false,
                                           pass_buf, sizeof pass_buf);
    if (got_code <= 0 || !is_exact_digits(code_buf, XIAOTAI_AI_WIRE_ROOM_CODE_MAX - 1U)) {
        secure_wipe(pass_buf, sizeof pass_buf);
        secure_wipe(out->room_password, sizeof out->room_password);
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
        return;
    }
    if (got_pass < 0 || (got_pass > 0 && !is_exact_digits(pass_buf, XIAOTAI_AI_WIRE_ROOM_PASS_MAX - 1U))) {
        secure_wipe(pass_buf, sizeof pass_buf);
        secure_wipe(out->room_password, sizeof out->room_password);
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
        return;
    }

    memcpy(out->room_code, code_buf, XIAOTAI_AI_WIRE_ROOM_CODE_MAX);
    if (got_pass > 0) {
        memcpy(out->room_password, pass_buf, XIAOTAI_AI_WIRE_ROOM_PASS_MAX);
    } else {
        secure_wipe(out->room_password, sizeof out->room_password);
    }
    secure_wipe(pass_buf, sizeof pass_buf);
    out->tool_kind = XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM;
}

static void parse_method_tool(const xiaotai_json_doc_t *doc, int method, xiaotai_ai_wire_message_t *out)
{
    out->kind = XIAOTAI_AI_WIRE_METHOD;
    out->tool_kind = XIAOTAI_AI_WIRE_TOOL_UNKNOWN;

    char method_name[48];
    size_t method_len = 0U;
    if (xiaotai_json_string(doc, method, method_name, sizeof method_name, &method_len) != XIAOTAI_OK ||
        method_len == 0U) {
        return;
    }

    const bool legacy_call = strcmp(method_name, "call_intent") == 0 ||
                             strcmp(method_name, "ai_call_intent") == 0;
    const bool envelope = strcmp(method_name, "device_action") == 0 ||
                          strcmp(method_name, "tools/call") == 0;

    const int id_rc = parse_jsonrpc_id(doc, out);
    out->reply_required = !legacy_call && id_rc > 0;

    const int params = xiaotai_json_get(doc, 0, "params");
    const int payload = pick_tool_payload(doc, params);

    /* Highest priority: forbidden top-level method or ANY forbidden action key
     * inside params/payload cannot be bypassed by another action field or bad id. */
    if (is_forbidden_action(method_name)) {
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_FORBIDDEN;
        return;
    }
    static const char *const params_action_keys[] = {"action", "name", "tool", "function"};
    static const char *const payload_action_keys[] = {"action", "tool", "function"};
    if (envelope &&
        (has_forbidden_action_in_object(doc, params, params_action_keys,
                                        sizeof(params_action_keys) / sizeof(params_action_keys[0])) ||
         (payload >= 0 && payload != params &&
          has_forbidden_action_in_object(doc, payload, payload_action_keys,
                                         sizeof(payload_action_keys) / sizeof(payload_action_keys[0]))))) {
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_FORBIDDEN;
        return;
    }

    /* Invalid JSON-RPC id MUST be rejected rather than silently downgraded to a notification. */
    if (id_rc < 0) {
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
        return;
    }

    if (legacy_call) {
        if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT) {
            out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
            return;
        }
        parse_call_tool(doc, params, payload, false, XIAOTAI_AI_WIRE_CHANNEL_AUTO, out);
        return;
    }

    char action_buf[48] = {0};
    const char *action = method_name;
    if (envelope) {
        if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT) return;
        int got = read_first_string(doc, params, -1, params_action_keys,
                                    sizeof(params_action_keys) / sizeof(params_action_keys[0]), false,
                                    action_buf, sizeof action_buf);
        if (got == 0 && payload >= 0 && payload != params) {
            got = read_first_string(doc, payload, -1, payload_action_keys,
                                    sizeof(payload_action_keys) / sizeof(payload_action_keys[0]), false,
                                    action_buf, sizeof action_buf);
        }
        if (got <= 0) return;
        action = action_buf;
    }

    if (is_forbidden_action(action)) {
        out->tool_kind = XIAOTAI_AI_WIRE_TOOL_FORBIDDEN;
        return;
    }
    if (is_call_action(action)) {
        if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT) {
            out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
            return;
        }
        const xiaotai_ai_wire_channel_t req_ch =
            is_wechat_call_action(action)   ? XIAOTAI_AI_WIRE_CHANNEL_WECHAT
            : is_device_call_action(action) ? XIAOTAI_AI_WIRE_CHANNEL_DEVICE
                                            : XIAOTAI_AI_WIRE_CHANNEL_AUTO;
        parse_call_tool(doc, params, payload, envelope, req_ch, out);
        return;
    }
    if (is_join_room_action(action)) {
        if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT) {
            out->tool_kind = XIAOTAI_AI_WIRE_TOOL_INVALID;
            return;
        }
        parse_join_room_tool(doc, params, payload, out);
        return;
    }
}

xiaotai_err_t xiaotai_ai_wire_tool_reply(char *out, size_t capacity, const xiaotai_ai_wire_message_t *msg,
                                         bool ok, int32_t error_code, const char *status, const char *message,
                                         const char *contact_type, const char *target_id,
                                         const char *matched_name, size_t *length)
{
    if (!out || !capacity || !msg) return XIAOTAI_ERR_INVALID_ARG;
    out[0] = '\0';
    if (msg->id_kind != XIAOTAI_AI_WIRE_ID_STRING && msg->id_kind != XIAOTAI_AI_WIRE_ID_INT) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (msg->id_kind == XIAOTAI_AI_WIRE_ID_STRING && !msg->id_str[0]) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, out, capacity);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    if (msg->id_kind == XIAOTAI_AI_WIRE_ID_STRING) {
        xiaotai_json_put_string(&w, "id", msg->id_str);
    } else {
        xiaotai_json_put_int(&w, "id", msg->id_int);
    }
    if (ok) {
        xiaotai_json_object_begin(&w, "result");
        xiaotai_json_put_bool(&w, "ok", true);
        xiaotai_json_put_string(&w, "status", (status && status[0]) ? status : "ok");
        xiaotai_json_put_string(&w, "message", (message && message[0]) ? message : "accepted");
        if (contact_type && contact_type[0]) xiaotai_json_put_string(&w, "contact_type", contact_type);
        if (target_id && target_id[0]) xiaotai_json_put_string(&w, "target_device_id", target_id);
        if (matched_name && matched_name[0]) xiaotai_json_put_string(&w, "matched_name", matched_name);
        xiaotai_json_object_end(&w);
    } else {
        xiaotai_json_object_begin(&w, "error");
        xiaotai_json_put_int(&w, "code", error_code != 0 ? (int64_t)error_code : (int64_t)-32012);
        xiaotai_json_put_string(&w, "message", (message && message[0]) ? message : "rejected");
        xiaotai_json_object_begin(&w, "data");
        xiaotai_json_put_string(&w, "status", (status && status[0]) ? status : "rejected");
        xiaotai_json_put_bool(&w, "ok", false);
        xiaotai_json_object_end(&w);
        xiaotai_json_object_end(&w);
    }
    xiaotai_json_object_end(&w);
    const xiaotai_err_t err = xiaotai_json_writer_end(&w, length);
    if (err != XIAOTAI_OK) out[0] = '\0';
    return err;
}

static void read_message(const char *text, size_t size, const char *request_id, xiaotai_ai_wire_message_t *out,
                         xiaotai_json_token_t *tokens, void *workspace)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!text) return;
    while (size && (unsigned char)text[0] <= 0x20U) {
        ++text;
        --size;
    }
    while (size && (unsigned char)text[size - 1U] <= 0x20U) --size;
    (void)workspace;
    size_t count = 0;
    xiaotai_json_doc_t doc;
    if (xiaotai_json_parse(text, size, tokens, XIAOTAI_AI_WIRE_TOKENS, &count, &doc) != XIAOTAI_OK ||
        tokens[0].type != XIAOTAI_JSON_OBJECT)
        return;
    const int method = xiaotai_json_get(&doc, 0, "method");
    if (method < 0) {
        /* A reply. */
        const int id = xiaotai_json_get(&doc, 0, "id");
        if (!request_id || !request_id[0] || !xiaotai_json_equals(&doc, id, request_id)) {
            out->kind = XIAOTAI_AI_WIRE_OTHER_REPLY;
        } else if (xiaotai_json_get(&doc, 0, "error") >= 0) {
            out->kind = XIAOTAI_AI_WIRE_REFUSED;
        } else {
            const int result = xiaotai_json_get(&doc, 0, "result");
            const int session = result >= 0 ? xiaotai_json_get(&doc, result, "session_id") : -1;
            const bool named = session >= 0 && doc.tokens[session].type == XIAOTAI_JSON_STRING &&
                               doc.tokens[session].end > doc.tokens[session].start + 2U;
            out->kind = named && accepted_audio(&doc, xiaotai_json_get(&doc, result, "input_audio")) &&
                                accepted_audio(&doc, xiaotai_json_get(&doc, result, "output_audio"))
                            ? XIAOTAI_AI_WIRE_ACCEPTED
                            : XIAOTAI_AI_WIRE_UNSUPPORTED;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
            if (workspace && out->kind == XIAOTAI_AI_WIRE_ACCEPTED) {
                ai_turn_workspace_t *turn = workspace;
                turn->size = ai_wire_interrupt(&doc, session, turn->id, turn->packet, sizeof turn->packet);
            }
#endif
        }
        return;
    }
    if (doc.tokens[method].type != XIAOTAI_JSON_STRING) return;
    if (xiaotai_json_equals(&doc, method, "caption")) caption(&doc, xiaotai_json_get(&doc, 0, "params"), out);
    else if (xiaotai_json_equals(&doc, method, "round_start")) out->kind = XIAOTAI_AI_WIRE_ROUND_START;
    else if (xiaotai_json_equals(&doc, method, "round_end")) out->kind = XIAOTAI_AI_WIRE_ROUND_END;
    else if (xiaotai_json_equals(&doc, method, "interrupt")) out->kind = XIAOTAI_AI_WIRE_INTERRUPT;
    else if (xiaotai_json_equals(&doc, method, "end_session")) out->kind = XIAOTAI_AI_WIRE_END;
    else parse_method_tool(&doc, method, out);
}

void xiaotai_ai_wire_read(const char *text, size_t size, const char *request_id, xiaotai_ai_wire_message_t *out)
{
    xiaotai_json_token_t tokens[XIAOTAI_AI_WIRE_TOKENS];
    read_message(text, size, request_id, out, tokens, NULL);
}

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
void ai_wire_read_turn(const char *text, size_t size, const char *request_id,
                       xiaotai_ai_wire_message_t *out, ai_turn_workspace_t *turn)
{
    turn->size = 0;
    read_message(text, size, request_id, out, turn->tokens, turn);
}
#endif
