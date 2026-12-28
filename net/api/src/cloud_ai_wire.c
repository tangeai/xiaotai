// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_ai_wire.h"
#include "feature_defaults.h"
#include <string.h>

typedef xiaotai_cloud_ai_packet Packet;

#if XIAOTAI_FEATURE_AI_TALK
#include "xiaotai/json_view.h"
#include "cloud_utf8.h"

enum { AI_COMMAND = 0x2100U, AI_VALUES = 96 };
_Static_assert(sizeof(xiaotai_cloud_ai_scratch_t) >= XIAOTAI_CLOUD_AI_REQUEST_MAX, "session storage");
typedef xiaotai_json_view_t View;

static View field(View object, const char *key)
{
    View value;
    xiaotai_json_view_get(&object, key, &value);
    return value;
}

static xiaotai_err_t string(View value, char *out, size_t cap)
{
    size_t n;
    xiaotai_err_t err = xiaotai_json_view_string(&value, out, cap, &n);
    if (!err && (n != strlen(out) || !cloud_utf8(out))) err = XIAOTAI_ERR_INVALID_RESPONSE;
    if (err) out[0] = 0;
    return err;
}

static bool integer(View object, const char *key, int64_t expected)
{
    View value = field(object, key);
    int64_t actual;
    return !xiaotai_json_view_int(&value, &actual) && actual == expected;
}

static bool valid_audio(xiaotai_cloud_ai_audio_t audio)
{
    return audio == XIAOTAI_CLOUD_AI_G711A_8KHZ || audio == XIAOTAI_CLOUD_AI_OPUS_16KHZ;
}

static xiaotai_err_t finish(xiaotai_json_writer_t *w, Packet *out)
{
    xiaotai_err_t err = xiaotai_json_writer_end(w, &out->size);
    if (err) memset(out, 0, sizeof *out);
    else out->word = AI_COMMAND;
    return err;
}

static xiaotai_err_t control(Packet *out, const char *method, const char *session)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, (char *)out->payload, sizeof out->payload);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    xiaotai_json_put_string(&w, "method", method);
    if (session) {
        xiaotai_json_object_begin(&w, "params");
        xiaotai_json_put_string(&w, "session_id", session);
        xiaotai_json_object_end(&w);
    }
    xiaotai_json_object_end(&w);
    return finish(&w, out);
}

xiaotai_err_t xiaotai_cloud_ai_submit(Packet *out) { return control(out, "submit_speech", NULL); }
xiaotai_err_t xiaotai_cloud_ai_end(Packet *out) { return control(out, "end_session", NULL); }

bool xiaotai_cloud_ai_is_command(uint32_t word)
{
    return ((word >> 1) & 0x7fffU) == AI_COMMAND || (word & 0xfffeU) == AI_COMMAND;
}

static void put_audio(xiaotai_json_writer_t *w, const char *key, xiaotai_cloud_ai_audio_t audio)
{
    xiaotai_json_object_begin(w, key);
    xiaotai_json_put_string(w, "codec", audio ? "opus" : "g711a");
    xiaotai_json_put_int(w, "sample_rate", audio ? 16000 : 8000);
    xiaotai_json_put_int(w, "channels", 1);
    xiaotai_json_object_end(w);
}

xiaotai_err_t xiaotai_cloud_ai_start(const char *request_id, const char *device_id, const char *role,
                                     xiaotai_cloud_ai_audio_t audio, Packet *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!request_id || !*request_id || !device_id || !*device_id || !valid_audio(audio) ||
        !cloud_utf8(request_id) || !cloud_utf8(device_id) || (role && !cloud_utf8(role)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (strlen(request_id) >= XIAOTAI_CLOUD_AI_REQUEST_ID_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, (char *)out->payload, sizeof out->payload);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    xiaotai_json_put_string(&w, "id", request_id);
    xiaotai_json_put_string(&w, "method", "start_session");
    xiaotai_json_object_begin(&w, "params");
    xiaotai_json_put_string(&w, "device_id", device_id);
    xiaotai_json_put_string(&w, "role_id", role ? role : "");
    put_audio(&w, "input_audio", audio);
    put_audio(&w, "output_audio", audio);
    xiaotai_json_object_end(&w);
    xiaotai_json_object_end(&w);
    return finish(&w, out);
}

static bool accepted_audio(View object, xiaotai_cloud_ai_audio_t audio)
{
    View codec = field(object, "codec");
    return (xiaotai_json_view_equals(&codec, audio ? "opus" : "g711a") ||
            (!audio && xiaotai_json_view_equals(&codec, "alaw"))) &&
           integer(object, "sample_rate", audio ? 16000 : 8000) && integer(object, "channels", 1);
}

static bool caption(View params, xiaotai_cloud_ai_caption *out)
{
    out->from_ai = integer(params, "caption_type", 1);
    if (!out->from_ai && !integer(params, "caption_type", 0)) return false;
    xiaotai_err_t err = string(field(params, "text"), out->text, sizeof out->text);
    out->truncated = err == XIAOTAI_ERR_INVALID_SIZE;
    if (err && !out->truncated) return false;
    View final = field(params, "is_final");
    if (final.type && xiaotai_json_view_bool(&final, &out->final)) return false;
    out->pieces = integer(params, "mode", 1);
    (void)string(field(params, "emotion"), out->emotion, sizeof out->emotion);
    return true;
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

#if CLOUD_CONTACTS || XIAOTAI_FEATURE_ROOM
static bool in_list_ieq(const char *val, const char *const *list, size_t count)
{
    for (size_t i = 0U; i < count; ++i) {
        if (ascii_ieq(val, list[i])) return true;
    }
    return false;
}
#endif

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

#if XIAOTAI_FEATURE_ROOM
static bool is_exact_digits(const char *s, size_t digits)
{
    if (!s) return false;
    for (size_t i = 0U; i < digits; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return s[digits] == '\0';
}
#endif

static View pick_tool_payload(View params)
{
    static const char *const wrappers[] = {"data", "arguments", "args", "input", "payload", "parameters"};
    if (params.type != XIAOTAI_JSON_OBJECT) return (View){0};
    for (size_t i = 0U; i < sizeof(wrappers) / sizeof(wrappers[0]); ++i) {
        const View nested = field(params, wrappers[i]);
        if (nested.type == XIAOTAI_JSON_OBJECT) return nested;
    }
    return params;
}

/* Reads first matching field from primary object, then fallback object.
 * Returns: 1 found valid non-empty string, 0 absent or empty string, -1 wrong type or overflow. */
static int read_first_string(View primary, View fallback,
                             const char *const *keys, size_t key_count, bool skip_fallback_name,
                             char *out, size_t cap)
{
    out[0] = '\0';
    for (size_t i = 0U; i < key_count; ++i) {
        View idx = field(primary, keys[i]);
        if (!idx.type && fallback.type && fallback.text != primary.text &&
            !(skip_fallback_name && strcmp(keys[i], "name") == 0)) {
            idx = field(fallback, keys[i]);
        }
        if (!idx.type || idx.type == XIAOTAI_JSON_NULL) continue;
        if (idx.type != XIAOTAI_JSON_STRING) return -1;
        if (string(idx, out, cap) != XIAOTAI_OK) {
            out[0] = '\0';
            return -1;
        }
        trim_ascii(out);
        if (out[0] != '\0') return 1;
    }
    return 0;
}

#if CLOUD_CONTACTS
static int parse_channel_text(const char *text, xiaotai_cloud_ai_channel *out)
{
#if CLOUD_DEVICE_CALL
    static const char *const device_aliases[] = {"device", "call", "device_call", "tirtc"};
#endif
#if XIAOTAI_FEATURE_WECHAT
    static const char *const wechat_aliases[] = {"wx", "wechat", "wechat_voip", "voip"};
#endif
    if (!text || !text[0]) {
        *out = XIAOTAI_CLOUD_AI_CHANNEL_AUTO;
        return 0;
    }
#if CLOUD_DEVICE_CALL
    if (in_list_ieq(text, device_aliases, sizeof(device_aliases) / sizeof(device_aliases[0])) ||
        strcmp(text, "设备") == 0 || strcmp(text, "设备联系人") == 0) {
        *out = XIAOTAI_CLOUD_AI_CHANNEL_DEVICE;
        return 1;
    }
#endif
#if XIAOTAI_FEATURE_WECHAT
    if (in_list_ieq(text, wechat_aliases, sizeof(wechat_aliases) / sizeof(wechat_aliases[0])) ||
        strcmp(text, "微信") == 0 || strcmp(text, "微信联系人") == 0) {
        *out = XIAOTAI_CLOUD_AI_CHANNEL_WECHAT;
        return 1;
    }
#endif
    return -1;
}
#endif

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

#if CLOUD_CONTACTS
static bool is_wechat_call_action(const char *action)
{
#if XIAOTAI_FEATURE_WECHAT
    static const char *const actions[] = {
        "call_wechat", "wechat_call", "call_wechat_contact", "call_voip_contact",
        "voip_call",   "start_voip_call",
    };
    return in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
#else
    (void)action;
    return false;
#endif
}

static bool is_device_call_action(const char *action)
{
#if CLOUD_DEVICE_CALL
    static const char *const actions[] = {
        "call_device", "device_call", "start_device_call",
    };
    return in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
#else
    (void)action;
    return false;
#endif
}

static bool is_call_action(const char *action)
{
    static const char *const actions[] = {"call_contact", "call"};
    return is_wechat_call_action(action) || is_device_call_action(action) ||
           in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
}
#endif

#if XIAOTAI_FEATURE_ROOM
static bool is_join_room_action(const char *action)
{
    static const char *const actions[] = {
        "join_room", "room_join", "room_join_by_code", "enter_room",
        "join_intercom", "join_intercom_room",
    };
    return in_list_ieq(action, actions, sizeof(actions) / sizeof(actions[0]));
}
#endif

/* Returns: 1 valid id parsed, 0 id absent (notification), -1 invalid id type/value. */
static int parse_jsonrpc_id(View root, xiaotai_cloud_ai_method *out)
{
    const View id = field(root, "id");
    if (!id.type) return 0;
    if (id.type == XIAOTAI_JSON_STRING) {
        if (string(id, out->id_str, sizeof out->id_str) == XIAOTAI_OK && out->id_str[0]) {
            out->id_kind = XIAOTAI_CLOUD_AI_ID_STRING;
            return 1;
        }
        out->id_str[0] = '\0';
        return -1;
    }
    if (id.type == XIAOTAI_JSON_NUMBER) {
        int64_t val = 0;
        if (xiaotai_json_view_int(&id, &val) == XIAOTAI_OK) {
            out->id_kind = XIAOTAI_CLOUD_AI_ID_INT;
            out->id_int = val;
            return 1;
        }
        return -1;
    }
    return -1;
}

static bool has_forbidden_action_in_object(View obj,
                                           const char *const *keys, size_t key_count)
{
    if (obj.type != XIAOTAI_JSON_OBJECT) return false;
    for (size_t i = 0U; i < key_count; ++i) {
        const View idx = field(obj, keys[i]);
        if (idx.type != XIAOTAI_JSON_STRING) continue;
        char candidate[48];
        if (string(idx, candidate, sizeof candidate) == XIAOTAI_OK && candidate[0]) {
            trim_ascii(candidate);
            if (is_forbidden_action(candidate)) return true;
        }
    }
    return false;
}

#if CLOUD_CONTACTS
static void parse_call_tool(View params, View payload,
                            bool envelope, xiaotai_cloud_ai_channel required_channel,
                            xiaotai_cloud_ai_method *out)
{
    static const char *const name_keys[] = {
        "target_name", "target", "target_device", "device_name", "device_alias",
        "contact", "contact_name", "name", "alias", "remark", "callee", "peer", "nickname",
    };
    static const char *const id_keys[] = {
        "target_id", "target_device_id", "device_id", "callee_device_id",
        "peer_id",
#if XIAOTAI_FEATURE_WECHAT
        "open_id", "wx_user_openid",
#endif
    };
    static const char *const channel_keys[] = {
        "channel", "contact_type", "target_type", "contact_source", "route", "source",
    };
    static const char *const media_keys[] = {"media", "call_type", "type", "mode"};

    const int got_name = read_first_string(payload, params, name_keys,
                                           sizeof(name_keys) / sizeof(name_keys[0]), envelope,
                                           out->target_name, sizeof out->target_name);
    const int got_id = read_first_string(payload, params, id_keys,
                                         sizeof(id_keys) / sizeof(id_keys[0]), false,
                                         out->target_id, sizeof out->target_id);
    char channel_buf[32];
    char media_buf[32];
    const int got_ch = read_first_string(payload, params, channel_keys,
                                         sizeof(channel_keys) / sizeof(channel_keys[0]), false,
                                         channel_buf, sizeof channel_buf);
    const int got_media = read_first_string(payload, params, media_keys,
                                            sizeof(media_keys) / sizeof(media_keys[0]), false,
                                            media_buf, sizeof media_buf);
    if (got_name < 0 || got_id < 0 || got_ch < 0 || got_media < 0 ||
        (got_name == 0 && got_id == 0)) {
        out->target_name[0] = '\0';
        out->target_id[0] = '\0';
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
        return;
    }

    xiaotai_cloud_ai_channel ch = required_channel;
    if (got_ch > 0) {
        xiaotai_cloud_ai_channel parsed_ch = XIAOTAI_CLOUD_AI_CHANNEL_AUTO;
        if (parse_channel_text(channel_buf, &parsed_ch) < 0 ||
            (required_channel != XIAOTAI_CLOUD_AI_CHANNEL_AUTO && parsed_ch != required_channel)) {
            out->target_name[0] = '\0';
            out->target_id[0] = '\0';
            out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
            return;
        }
        ch = parsed_ch;
    }

    xiaotai_cloud_ai_media media = XIAOTAI_CLOUD_AI_MEDIA_DEFAULT;
    if (got_media > 0) {
        if (ascii_ieq(media_buf, "audio") || ascii_ieq(media_buf, "voice") ||
            strcmp(media_buf, "语音") == 0 || strcmp(media_buf, "语音通话") == 0) {
            media = XIAOTAI_CLOUD_AI_MEDIA_AUDIO;
        } else if (ascii_ieq(media_buf, "video") || ascii_ieq(media_buf, "video_call") ||
                   strcmp(media_buf, "视频") == 0 || strcmp(media_buf, "视频通话") == 0) {
            media = XIAOTAI_CLOUD_AI_MEDIA_VIDEO;
        } else {
            xiaotai_cloud_ai_channel media_ch = XIAOTAI_CLOUD_AI_CHANNEL_AUTO;
            if (parse_channel_text(media_buf, &media_ch) > 0 &&
                (ch == XIAOTAI_CLOUD_AI_CHANNEL_AUTO || ch == media_ch)) {
                ch = media_ch;
            } else {
                out->target_name[0] = '\0';
                out->target_id[0] = '\0';
                out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
                return;
            }
        }
    }

    out->channel = ch;
    out->media = media;
    out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT;
}
#endif

#if XIAOTAI_FEATURE_ROOM
static void parse_join_room_tool(View params, View payload,
                                 xiaotai_cloud_ai_method *out)
{
    static const char *const code_keys[] = {
        "room_code", "code", "room_number", "room_no", "room_id", "room",
    };
    static const char *const pass_keys[] = {"password", "room_password", "passcode", "pin"};

    char code_buf[16];
    char pass_buf[16];
    const int got_code = read_first_string(payload, params, code_keys,
                                           sizeof(code_keys) / sizeof(code_keys[0]), false,
                                           code_buf, sizeof code_buf);
    const int got_pass = read_first_string(payload, params, pass_keys,
                                           sizeof(pass_keys) / sizeof(pass_keys[0]), false,
                                           pass_buf, sizeof pass_buf);
    if (got_code <= 0 || !is_exact_digits(code_buf, XIAOTAI_CLOUD_AI_ROOM_CODE_MAX - 1U)) {
        secure_wipe(pass_buf, sizeof pass_buf);
        secure_wipe(out->room_password, sizeof out->room_password);
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
        return;
    }
    if (got_pass < 0 || (got_pass > 0 && !is_exact_digits(pass_buf, XIAOTAI_CLOUD_AI_ROOM_PASS_MAX - 1U))) {
        secure_wipe(pass_buf, sizeof pass_buf);
        secure_wipe(out->room_password, sizeof out->room_password);
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
        return;
    }

    memcpy(out->room_code, code_buf, XIAOTAI_CLOUD_AI_ROOM_CODE_MAX);
    if (got_pass > 0) {
        memcpy(out->room_password, pass_buf, XIAOTAI_CLOUD_AI_ROOM_PASS_MAX);
    } else {
        secure_wipe(out->room_password, sizeof out->room_password);
    }
    secure_wipe(pass_buf, sizeof pass_buf);
    out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM;
}
#endif

static void parse_method_tool(View root, View method, xiaotai_cloud_ai_method *out)
{
    out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_UNKNOWN;
    const int id_rc = parse_jsonrpc_id(root, out);
    out->reply_required = id_rc > 0;

    char method_name[48];
    if (string(method, method_name, sizeof method_name) || !method_name[0]) return;

#if CLOUD_CONTACTS
    const bool legacy_call = strcmp(method_name, "call_intent") == 0 ||
                             strcmp(method_name, "ai_call_intent") == 0;
#endif
    const bool envelope = strcmp(method_name, "device_action") == 0 ||
                          strcmp(method_name, "tools/call") == 0;


    const View params = field(root, "params");
    const View payload = pick_tool_payload(params);

    /* Highest priority: forbidden top-level method or ANY forbidden action key
     * inside params/payload cannot be bypassed by another action field or bad id. */
    if (is_forbidden_action(method_name)) {
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN;
        return;
    }
    static const char *const params_action_keys[] = {"action", "name", "tool", "function"};
    static const char *const payload_action_keys[] = {"action", "tool", "function"};
    if (envelope &&
        (has_forbidden_action_in_object(params, params_action_keys,
                                        sizeof(params_action_keys) / sizeof(params_action_keys[0])) ||
         (payload.type && payload.text != params.text &&
          has_forbidden_action_in_object(payload, payload_action_keys,
                                         sizeof(payload_action_keys) / sizeof(payload_action_keys[0]))))) {
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN;
        return;
    }

    /* Invalid JSON-RPC id MUST be rejected rather than silently downgraded to a notification. */
    if (id_rc < 0) {
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
        return;
    }

#if CLOUD_CONTACTS
    if (legacy_call) {
        if (params.type != XIAOTAI_JSON_OBJECT) {
            out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
            return;
        }
        parse_call_tool(params, payload, false, XIAOTAI_CLOUD_AI_CHANNEL_AUTO, out);
        return;
    }
#endif

    char action_buf[48] = {0};
    const char *action = method_name;
    if (envelope) {
        if (params.type != XIAOTAI_JSON_OBJECT) return;
        int got = read_first_string(params, (View){0}, params_action_keys,
                                    sizeof(params_action_keys) / sizeof(params_action_keys[0]), false,
                                    action_buf, sizeof action_buf);
        if (got == 0 && payload.type && payload.text != params.text) {
            got = read_first_string(payload, (View){0}, payload_action_keys,
                                    sizeof(payload_action_keys) / sizeof(payload_action_keys[0]), false,
                                    action_buf, sizeof action_buf);
        }
        if (got <= 0) return;
        action = action_buf;
    }

    if (is_forbidden_action(action)) {
        out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN;
        return;
    }
#if CLOUD_CONTACTS
    if (is_call_action(action)) {
        if (params.type != XIAOTAI_JSON_OBJECT) {
            out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
            return;
        }
        const xiaotai_cloud_ai_channel req_ch =
            is_wechat_call_action(action)   ? XIAOTAI_CLOUD_AI_CHANNEL_WECHAT
            : is_device_call_action(action) ? XIAOTAI_CLOUD_AI_CHANNEL_DEVICE
                                            : XIAOTAI_CLOUD_AI_CHANNEL_AUTO;
        parse_call_tool(params, payload, envelope, req_ch, out);
        return;
    }
#endif
#if XIAOTAI_FEATURE_ROOM
    if (is_join_room_action(action)) {
        if (params.type != XIAOTAI_JSON_OBJECT) {
            out->tool_kind = XIAOTAI_CLOUD_AI_TOOL_INVALID;
            return;
        }
        parse_join_room_tool(params, payload, out);
        return;
    }
#endif
}

xiaotai_err_t xiaotai_cloud_ai_tool_reply(const xiaotai_cloud_ai_message *request, bool ok,
                                          int32_t error_code, const char *status, const char *message,
                                          xiaotai_cloud_ai_channel channel, const char *target_id,
                                          const char *matched_name, Packet *out)
{
    if (out) memset(out, 0, sizeof *out);
#if !CLOUD_DEVICE_CALL
    if (channel == XIAOTAI_CLOUD_AI_CHANNEL_DEVICE) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
#if !XIAOTAI_FEATURE_WECHAT
    if (channel == XIAOTAI_CLOUD_AI_CHANNEL_WECHAT) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!request || request->kind != XIAOTAI_CLOUD_AI_METHOD || !request->u.method.reply_required ||
        !status || !*status || !message || !*message || !cloud_utf8(status) || !cloud_utf8(message) ||
        (unsigned)channel > XIAOTAI_CLOUD_AI_CHANNEL_WECHAT ||
        (ok && ((target_id && !cloud_utf8(target_id)) || (matched_name && !cloud_utf8(matched_name)))))
        return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_cloud_ai_method *msg = &request->u.method;
    if (msg->id_kind == XIAOTAI_CLOUD_AI_ID_STRING) {
        if (!msg->id_str[0] || !memchr(msg->id_str, 0, sizeof msg->id_str) || !cloud_utf8(msg->id_str))
            return XIAOTAI_ERR_INVALID_ARG;
    } else if (msg->id_kind != XIAOTAI_CLOUD_AI_ID_INT ||
               msg->id_int < -XIAOTAI_JSON_INT_MAX || msg->id_int > XIAOTAI_JSON_INT_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    const char *contact_type = NULL;
#if CLOUD_DEVICE_CALL
    if (channel == XIAOTAI_CLOUD_AI_CHANNEL_DEVICE) contact_type = "device_call";
#endif
#if XIAOTAI_FEATURE_WECHAT
    if (channel == XIAOTAI_CLOUD_AI_CHANNEL_WECHAT) contact_type = "wechat_voip";
#endif
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, (char *)out->payload, XIAOTAI_CLOUD_AI_RESPONSE_MAX);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    if (msg->id_kind == XIAOTAI_CLOUD_AI_ID_STRING) {
        xiaotai_json_put_string(&w, "id", msg->id_str);
    } else {
        xiaotai_json_put_int(&w, "id", msg->id_int);
    }
    if (ok) {
        xiaotai_json_object_begin(&w, "result");
        xiaotai_json_put_bool(&w, "ok", true);
        xiaotai_json_put_string(&w, "status", status);
        xiaotai_json_put_string(&w, "message", message);
        if (contact_type && contact_type[0]) xiaotai_json_put_string(&w, "contact_type", contact_type);
        if (target_id && target_id[0]) xiaotai_json_put_string(&w, "target_device_id", target_id);
        if (matched_name && matched_name[0]) xiaotai_json_put_string(&w, "matched_name", matched_name);
        xiaotai_json_object_end(&w);
    } else {
        xiaotai_json_object_begin(&w, "error");
        xiaotai_json_put_int(&w, "code", error_code);
        xiaotai_json_put_string(&w, "message", message);
        xiaotai_json_object_begin(&w, "data");
        xiaotai_json_put_string(&w, "status", status);
        xiaotai_json_put_bool(&w, "ok", false);
        xiaotai_json_object_end(&w);
        xiaotai_json_object_end(&w);
    }
    xiaotai_json_object_end(&w);
    return finish(&w, out);
}

static xiaotai_cloud_ai_kind reply(View root, const char *request_id, xiaotai_cloud_ai_audio_t audio,
                                   xiaotai_cloud_ai_scratch_t *scratch, Packet *interrupt)
{
    View id = field(root, "id");
    if (!request_id || !*request_id || !xiaotai_json_view_equals(&id, request_id))
        return XIAOTAI_CLOUD_AI_OTHER_REPLY;
    if (field(root, "error").type) return XIAOTAI_CLOUD_AI_REFUSED;
    View result = field(root, "result");
    View session = field(result, "session_id");
    if (session.type != XIAOTAI_JSON_STRING || session.length <= 2 ||
        !accepted_audio(field(result, "input_audio"), audio) ||
        !accepted_audio(field(result, "output_audio"), audio))
        return XIAOTAI_CLOUD_AI_UNSUPPORTED;

    /* An oversized session still negotiates audio. It cannot be interrupted. */
    if (interrupt) {
        char *temporary = (char *)scratch;
        if (!string(session, temporary, XIAOTAI_CLOUD_AI_REQUEST_MAX))
            (void)control(interrupt, "interrupt", temporary);
        secure_wipe(temporary, XIAOTAI_CLOUD_AI_REQUEST_MAX);
    }
    return XIAOTAI_CLOUD_AI_ACCEPTED;
}

xiaotai_err_t xiaotai_cloud_ai_read(const char *text, size_t size, const char *request_id,
                                    xiaotai_cloud_ai_audio_t audio, xiaotai_cloud_ai_scratch_t *scratch,
                                    xiaotai_cloud_ai_message *out, Packet *interrupt)
{
    if (interrupt) memset(interrupt, 0, sizeof *interrupt);
    if (out) memset(out, 0, sizeof *out);
    if (!text || !scratch || !out || !valid_audio(audio)) return XIAOTAI_ERR_INVALID_ARG;
    View root;
    size_t count = 0;
    xiaotai_err_t err = xiaotai_json_view_parse(text, size, &count, &root);
    if (err == XIAOTAI_ERR_INVALID_SIZE || count > AI_VALUES) return XIAOTAI_ERR_INVALID_SIZE;
    if (err || root.type != XIAOTAI_JSON_OBJECT) return XIAOTAI_ERR_INVALID_RESPONSE;
    View method = field(root, "method");
    if (!method.type) out->kind = reply(root, request_id, audio, scratch, interrupt);
    else if (method.type != XIAOTAI_JSON_STRING) return XIAOTAI_ERR_INVALID_RESPONSE;
    else if (xiaotai_json_view_equals(&method, "caption")) {
        if (!caption(field(root, "params"), &out->u.caption)) {
            memset(out, 0, sizeof *out);
            return XIAOTAI_ERR_INVALID_RESPONSE;
        }
        out->kind = XIAOTAI_CLOUD_AI_CAPTION;
    } else if (xiaotai_json_view_equals(&method, "round_start")) out->kind = XIAOTAI_CLOUD_AI_ROUND_START;
    else if (xiaotai_json_view_equals(&method, "round_end")) out->kind = XIAOTAI_CLOUD_AI_ROUND_END;
    else if (xiaotai_json_view_equals(&method, "interrupt")) out->kind = XIAOTAI_CLOUD_AI_INTERRUPT;
    else if (xiaotai_json_view_equals(&method, "end_session")) out->kind = XIAOTAI_CLOUD_AI_END;
    else {
        out->kind = XIAOTAI_CLOUD_AI_METHOD;
        parse_method_tool(root, method, &out->u.method);
    }
    return XIAOTAI_OK;
}
#else
bool xiaotai_cloud_ai_is_command(uint32_t word)
{
    (void)word;
    return false;
}

xiaotai_err_t xiaotai_cloud_ai_submit(Packet *out)
{
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_cloud_ai_end(Packet *out)
{
    return xiaotai_cloud_ai_submit(out);
}

xiaotai_err_t xiaotai_cloud_ai_start(const char *request_id, const char *device_id, const char *role,
                                     xiaotai_cloud_ai_audio_t audio, Packet *out)
{
    (void)request_id;
    (void)device_id;
    (void)role;
    (void)audio;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_cloud_ai_tool_reply(const xiaotai_cloud_ai_message *request, bool ok,
                                          int32_t error_code, const char *status, const char *message,
                                          xiaotai_cloud_ai_channel channel, const char *target_id,
                                          const char *matched_name, Packet *out)
{
    (void)request;
    (void)ok;
    (void)error_code;
    (void)status;
    (void)message;
    (void)channel;
    (void)target_id;
    (void)matched_name;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_cloud_ai_read(const char *text, size_t size, const char *request_id,
                                    xiaotai_cloud_ai_audio_t audio, xiaotai_cloud_ai_scratch_t *scratch,
                                    xiaotai_cloud_ai_message *out, Packet *interrupt)
{
    (void)text;
    (void)size;
    (void)request_id;
    (void)audio;
    (void)scratch;
    if (out) memset(out, 0, sizeof *out);
    if (interrupt) memset(interrupt, 0, sizeof *interrupt);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
#endif
