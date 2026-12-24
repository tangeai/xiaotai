// SPDX-License-Identifier: MIT
#include "xiaotai/api_call.h"
#include "xiaotai/json.h"
#include <string.h>

const char *xiaotai_api_call_path(xiaotai_api_call_op_t op)
{
    static const char *const paths[] = {
        [XIAOTAI_API_CALL_JOIN] = "/v1/call/group/device/join",
        [XIAOTAI_API_CALL_CREATE] = "/v1/call/group/device/create",
        [XIAOTAI_API_CALL_ASSIGN] = "/v1/call/group/device/assignment",
        [XIAOTAI_API_CALL_CONNECT] = "/v1/call/group/device/connect-token",
        [XIAOTAI_API_CALL_PRESENCE] = "/v1/call/group/device/presence",
        [XIAOTAI_API_CALL_LEAVE] = "/v1/call/group/device/leave",
        [XIAOTAI_API_CALL_INFO] = "/v1/call/device/info",
        [XIAOTAI_API_CALL_REQUEST] = "/v1/call/request",
        [XIAOTAI_API_CALL_REJECT] = "/v1/call/reject",
        [XIAOTAI_API_CALL_CANCEL] = "/v1/call/cancel",
        [XIAOTAI_API_CALL_HANGUP] = "/v1/call/hangup",
    };
    return (unsigned)op < sizeof paths / sizeof paths[0] ? paths[op] : NULL;
}

static xiaotai_err_t required(const char *text, size_t capacity)
{
    if (!text || !text[0])
        return XIAOTAI_ERR_INVALID_ARG;
    return strnlen(text, capacity) == capacity ? XIAOTAI_ERR_INVALID_SIZE : XIAOTAI_OK;
}

static xiaotai_err_t decimal_field(const char *p, size_t digits)
{
    xiaotai_err_t err = required(p, digits + 1);
    if (err)
        return err;
    return strspn(p, "0123456789") == digits ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t room_fields(const xiaotai_api_call_t *a, xiaotai_json_writer_t *w)
{
    xiaotai_err_t e = required(a->room, 64);
    if (e)
        return e;
    xiaotai_json_put_string(w, "room_id", a->room);
    xiaotai_json_put_int(w, "assignment_version", a->version);
    if (a->op == XIAOTAI_API_CALL_LEAVE)
        return XIAOTAI_OK;
    if ((e = required(a->session, 33)))
        return e;
    if (strspn(a->session, "0123456789abcdefABCDEF") != 32)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_put_string(w, "session_id", a->session);
    if (a->op == XIAOTAI_API_CALL_CONNECT) {
        if (a->state == XIAOTAI_API_ROOM_CONNECTING)
            xiaotai_json_put_string(w, "state", "connecting");
        else if (a->state != XIAOTAI_API_ROOM_NO_STATE)
            return XIAOTAI_ERR_INVALID_ARG;
    } else {
        const char *state = a->state == XIAOTAI_API_ROOM_JOINED ? "joined" :
                            a->state == XIAOTAI_API_ROOM_LEFT ? "left" :
                            a->state == XIAOTAI_API_ROOM_SUSPENDED ? "suspended" : NULL;
        if (!state)
            return XIAOTAI_ERR_INVALID_ARG;
        xiaotai_json_put_string(w, "state", state);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_api_call_encode(const xiaotai_api_call_t *a, char *body, size_t capacity, size_t *size)
{
    if (!size)
        return XIAOTAI_ERR_INVALID_ARG;
    *size = 0;
    if (!a || !body || !capacity || !xiaotai_api_call_path(a->op))
        return XIAOTAI_ERR_INVALID_ARG;
    if (a->op == XIAOTAI_API_CALL_ASSIGN)
        return XIAOTAI_OK;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, body, capacity);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_err_t e;
    if (a->op == XIAOTAI_API_CALL_JOIN) {
        if ((e = decimal_field(a->code, 6)))
            return e;
        xiaotai_json_put_string(&w, "room_code", a->code);
    }
    if (a->op == XIAOTAI_API_CALL_JOIN || a->op == XIAOTAI_API_CALL_CREATE) {
        if (a->open_room) {
            if (!a->password || a->password[0])
                return XIAOTAI_ERR_INVALID_ARG;
        } else if ((e = decimal_field(a->password, 4))) {
            return e;
        }
        xiaotai_json_put_string(&w, "password", a->password);
    }
    if (a->op == XIAOTAI_API_CALL_REQUEST || a->op == XIAOTAI_API_CALL_INFO) {
        if ((e = required(a->peer, 65)))
            return e;
        if (a->op == XIAOTAI_API_CALL_REQUEST) {
            xiaotai_json_array_begin(&w, "targets");
            xiaotai_json_put_string(&w, NULL, a->peer);
            xiaotai_json_array_end(&w);
            xiaotai_json_put_string(&w, "call_type", a->video ? "video" : "audio");
        } else {
            xiaotai_json_put_string(&w, "device_id", a->peer);
            xiaotai_json_put_string(&w, "purpose", "call");
        }
    }
    if (a->op == XIAOTAI_API_CALL_CONNECT || a->op == XIAOTAI_API_CALL_PRESENCE ||
        a->op == XIAOTAI_API_CALL_LEAVE) {
        if ((e = room_fields(a, &w)))
            return e;
    }
    if (a->op == XIAOTAI_API_CALL_INFO || a->op == XIAOTAI_API_CALL_REJECT ||
        a->op == XIAOTAI_API_CALL_CANCEL || a->op == XIAOTAI_API_CALL_HANGUP) {
        if ((e = required(a->room, 64)))
            return e;
        xiaotai_json_put_string(&w, "room_id", a->room);
        if (a->op == XIAOTAI_API_CALL_HANGUP)
            xiaotai_json_put_string(&w, "reason", "hangup");
        if (a->op == XIAOTAI_API_CALL_REJECT) {
            if (a->reason && strnlen(a->reason, 32) == 32)
                return XIAOTAI_ERR_INVALID_SIZE;
            xiaotai_json_put_string(&w, "reason", a->reason && *a->reason ? a->reason : "decline");
        }
    }
    xiaotai_json_object_end(&w);
    return xiaotai_json_writer_end(&w, size);
}
