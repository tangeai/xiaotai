// SPDX-License-Identifier: MIT
#include "cloud_hw_ctrl_internal.h"
#include "cloud_utf8.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/json.h"
#include <string.h>

static const char *const slots[] = {NULL, "dpad_up", "dpad_right", "dpad_down", "dpad_left", "center",
                                    "k1", "k2", "k3", "k4", "k5", "k6", "k7"};
static const char *const actions[] = {NULL, "click", "hold_start", "hold_ping", "hold_stop"};

const char *cloud_hw_action_name(xiaotai_hw_ctrl_action_t action)
{
    return actions[action]; /* only decoded commands */
}

static xiaotai_hw_ctrl_slot_t slot_for(const char *name)
{
    for (unsigned i = 1; i < sizeof slots / sizeof *slots; ++i)
        if (!strcmp(name, slots[i])) return (xiaotai_hw_ctrl_slot_t)i;
    return XIAOTAI_HW_CTRL_SLOT_UNKNOWN;
}

/* Count leading bytes only after validating the entire decoded string. */
static size_t characters(const char *s)
{
    size_t count = 0;
    for (; *s; ++s)
        if (((unsigned char)*s & 0xc0) != 0x80) ++count;
    return count;
}

static xiaotai_err_t read_string(const xiaotai_json_doc_t *doc, const char *name, char *out, size_t cap)
{
    size_t length;
    xiaotai_err_t e = xiaotai_json_string(doc, xiaotai_json_get(doc, 0, name), out, cap, &length);
    if (e == XIAOTAI_ERR_INVALID_SIZE) return e;
    if (e || length != strlen(out) || !cloud_utf8(out)) return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

/* json_int deliberately stops at 2^53-1. Read the unsigned wire range
 * directly from a validated number token, without a floating-point round trip. */
static bool read_uint(const xiaotai_json_doc_t *doc, const char *key, uint64_t *out)
{
    int index = xiaotai_json_get(doc, 0, key);
    if (index < 0 || doc->tokens[index].type != XIAOTAI_JSON_NUMBER) return false;
    const xiaotai_json_token_t *token = &doc->tokens[index];
    uint64_t n = 0;
    for (uint32_t i = token->start; i < token->end; ++i) {
        unsigned digit = (unsigned)(doc->text[i] - '0');
        if (digit > 9 || n > (UINT64_MAX - digit) / 10) return false;
        n = n * 10 + digit;
    }
    *out = n;
    return true;
}

static xiaotai_err_t decode(const char *json, size_t len, xiaotai_hw_ctrl_cmd_t *cmd)
{
    if (len > XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_json_token_t tokens[15];
    xiaotai_json_doc_t doc;
    size_t count;
    if (xiaotai_json_parse(json, len, tokens, sizeof tokens / sizeof *tokens, &count, &doc) ||
        tokens[0].type != XIAOTAI_JSON_OBJECT)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    int action = xiaotai_json_get(&doc, 0, "action");
    for (unsigned i = 1; i < sizeof actions / sizeof *actions; ++i)
        if (xiaotai_json_equals(&doc, action, actions[i])) cmd->action = (xiaotai_hw_ctrl_action_t)i;

    /* Requiring every named scalar and the exact member count also rejects
     * duplicate (including escaped) keys. Only hold_stop can omit value. */
    bool implicit_stop = cmd->action == XIAOTAI_HW_CTRL_ACTION_HOLD_STOP && xiaotai_json_get(&doc, 0, "value") < 0;
    if (!cmd->action || tokens[0].children != (implicit_stop ? 6 : 7) ||
        !read_uint(&doc, "seq", &cmd->seq) || !read_uint(&doc, "ts", &cmd->ts_ms))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    xiaotai_err_t e = read_string(&doc, "control", cmd->control, sizeof cmd->control);
    if (!e) e = read_string(&doc, "field", cmd->field, sizeof cmd->field);
    if (!e) e = read_string(&doc, "req_id", cmd->req_id, sizeof cmd->req_id);
    if (!e && !implicit_stop) e = read_string(&doc, "value", cmd->value, sizeof cmd->value);
    if (e) return e;
    if (implicit_stop) memcpy(cmd->value, "stop", sizeof "stop");
    cmd->slot = slot_for(cmd->control);
    if (!cmd->slot || !cmd->field[0] || !cmd->req_id[0]) return XIAOTAI_ERR_INVALID_RESPONSE;
    return characters(cmd->field) > XIAOTAI_HW_CTRL_FIELD_CHARS_MAX ? XIAOTAI_ERR_INVALID_SIZE : XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_hw_ctrl_decode(const char *json, size_t len, uint64_t generation,
                                           xiaotai_hw_ctrl_cmd_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!json || !generation) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = decode(json, len, out);
    if (e) memset(out, 0, sizeof *out);
    else out->generation = generation;
    return e;
}

static xiaotai_err_t write_ack(const char *control, const char *id, bool active, bool ok, const char *message,
                               char *buf, size_t cap, size_t *len)
{
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, buf, cap);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "control", control);
    xiaotai_json_put_string(&w, "req_id", id);
    xiaotai_json_put_bool(&w, "active", active);
    xiaotai_json_put_bool(&w, "ok", ok);
    if (message) xiaotai_json_put_string(&w, "message", message);
    xiaotai_json_object_end(&w);
    size_t n;
    xiaotai_err_t e = xiaotai_json_writer_end(&w, &n);
    if (e) return e;
    if (n > XIAOTAI_HW_CTRL_ACK_JSON_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    *len = n;
    return XIAOTAI_OK;
}

xiaotai_err_t cloud_hw_default_ack(const xiaotai_hw_ctrl_cmd_t *cmd, char *buf, size_t cap, size_t *len)
{
    bool active = cmd->action == XIAOTAI_HW_CTRL_ACTION_HOLD_START || cmd->action == XIAOTAI_HW_CTRL_ACTION_HOLD_PING;
    return write_ack(cmd->control, cmd->req_id, active, true, NULL, buf, cap, len);
}

xiaotai_err_t xiaotai_cloud_hw_ctrl_encode_ack(const xiaotai_hw_ctrl_ack_t *ack, char *buf, size_t cap, size_t *len)
{
    if (len) *len = 0;
    if (!ack || !ack->generation || !buf || !len) return XIAOTAI_ERR_INVALID_ARG;
    if (!memchr(ack->control, 0, sizeof ack->control) || !memchr(ack->req_id, 0, sizeof ack->req_id) ||
        !memchr(ack->message, 0, sizeof ack->message)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!slot_for(ack->control) || !ack->req_id[0] || !cloud_utf8(ack->req_id) || !cloud_utf8(ack->message))
        return XIAOTAI_ERR_INVALID_ARG;
    if (characters(ack->message) > XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    return write_ack(ack->control, ack->req_id, ack->active, ack->ok, *ack->message ? ack->message : NULL,
                     buf, cap, len);
}
