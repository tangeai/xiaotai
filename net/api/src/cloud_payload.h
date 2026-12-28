// SPDX-License-Identifier: MIT
#pragma once
#include "cloud_codec.h"

typedef enum {
    PROFILE,
    JOIN,
    CREATE,
    ASSIGN,
    CONNECT,
    PRESENCE,
    LEAVE,
    INFO,
    CALL,
    REJECT_CALL,
    CANCEL,
    HANGUP
} Operation;
typedef struct {
    Operation op;
    const xiaotai_cloud_service_profile_fields *profile;
    const char *code, *password, *room, *peer;
    const xiaotai_cloud_service_link *link;
    const xiaotai_cloud_service_room *assignment;
    xiaotai_cloud_service_state state;
    bool video;
    xiaotai_cloud_service_access *access;
    xiaotai_cloud_service_room *assigned;
    char *out;
    size_t cap;
} Input;

#if CLOUD_DEVICE_CALL || XIAOTAI_FEATURE_ROOM
#if XIAOTAI_FEATURE_ROOM
static xiaotai_err_t decimal_field(const char *p, size_t digits)
{
    xiaotai_err_t e = field(p, digits + 1, true);
    if (e)
        return e;
    return strspn(p, "0123456789") == digits ? 0 : XIAOTAI_ERR_INVALID_ARG;
}
static xiaotai_err_t optional_decimal_field(const char *p, size_t digits)
{
    xiaotai_err_t e = field(p, digits + 1, false);
    if (e)
        return e;
    if (!*p)
        return XIAOTAI_OK;
    return strspn(p, "0123456789") == digits ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}
#endif
static xiaotai_err_t payload(const Input *a, Request *r, size_t *len)
{
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, r->json, sizeof r->json);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_err_t e;
#if XIAOTAI_FEATURE_ROOM
    if (a->op == JOIN) {
        if ((e = decimal_field(a->code, 6)))
            return e;
        xiaotai_json_put_string(&w, "room_code", a->code);
    }
    if (a->op == JOIN || a->op == CREATE) {
        if ((e = optional_decimal_field(a->password, 4)))
            return e;
        xiaotai_json_put_string(&w, "password", a->password);
    }
#endif
#if CLOUD_DEVICE_CALL
    if (a->op == CALL || a->op == INFO) {
        if ((e = field(a->peer, 65, true)))
            return e;
        if (a->op == CALL) {
            xiaotai_json_array_begin(&w, "targets");
            xiaotai_json_put_string(&w, NULL, a->peer);
            xiaotai_json_array_end(&w);
            xiaotai_json_put_string(&w, "call_type", XIAOTAI_FEATURE_VIDEO_CALL && a->video ? "video" : "audio");
        } else {
            xiaotai_json_put_string(&w, "device_id", a->peer);
            xiaotai_json_put_string(&w, "purpose", "call");
        }
    }
#endif
#if XIAOTAI_FEATURE_ROOM
    if (a->op == CONNECT || a->op == PRESENCE || a->op == LEAVE) {
        const xiaotai_cloud_service_room *room = a->op == LEAVE ? a->assignment : a->link ? &a->link->room : NULL;
        if (!room || !room->assigned)
            return XIAOTAI_ERR_INVALID_ARG;
        if ((e = field(room->id, sizeof room->id, true)))
            return e;
        xiaotai_json_put_string(&w, "room_id", room->id);
        xiaotai_json_put_int(&w, "assignment_version", room->version);
        if (a->link) {
            const char *sid = a->link->session_id;
            if ((e = field(sid, 33, true)))
                return e;
            if (strspn(sid, "0123456789abcdefABCDEF") != 32)
                return XIAOTAI_ERR_INVALID_ARG;
            xiaotai_json_put_string(&w, "session_id", sid);
        }
        if (a->op == PRESENCE) {
            if (a->state != XIAOTAI_CLOUD_SERVICE_JOINED && a->state != XIAOTAI_CLOUD_SERVICE_LEFT)
                return XIAOTAI_ERR_INVALID_ARG;
            xiaotai_json_put_string(&w, "state", a->state == XIAOTAI_CLOUD_SERVICE_JOINED ? "joined" : "left");
        }
    }
#endif
#if CLOUD_DEVICE_CALL
    if (a->op == INFO || a->op >= REJECT_CALL) {
        if ((e = field(a->room, 64, true)))
            return e;
        xiaotai_json_put_string(&w, "room_id", a->room);
        if (a->op == HANGUP || a->op == REJECT_CALL)
            xiaotai_json_put_string(&w, "reason", a->op == HANGUP ? "hangup" : "decline");
    }
#endif
    xiaotai_json_object_end(&w);
    return xiaotai_json_writer_end(&w, len);
}

static xiaotai_err_t read_text(Request *r, const char *path, char *out, size_t cap)
{
    r->failed_field = path;
    xiaotai_err_t e = xiaotai_json_string(&r->doc, xiaotai_json_find(&r->doc, 0, path), out, cap, NULL);
    return e || !*out ? XIAOTAI_ERR_INVALID_RESPONSE : 0;
}
#endif

/* Never echo server text, even truncated. Emit only recognized constant phrases. */
static const char *safe_message(Request *r)
{
    size_t count;
    if (!r || !r->result.body_bytes ||
        xiaotai_json_parse(r->body, r->result.body_bytes, r->tokens, 128, &count, &r->doc))
        return "unavailable";
    int msg = xiaotai_json_get(&r->doc, 0, "message");
    if (msg < 0) msg = xiaotai_json_get(&r->doc, 0, "msg");
    static const char *const allowed[] = {"invalid parameter", "bad request", "invalid params", "forbidden",
                                           "参数错误", "请求参数错误", "参数校验失败"};
    for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; ++i)
        if (msg >= 0 && xiaotai_json_equals(&r->doc, msg, allowed[i])) return allowed[i];
    return "redacted";
}

#if CLOUD_CONTACTS || XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t response_error(xiaotai_err_t e, const xiaotai_api_result_t *r)
{
    if (r->transport == XIAOTAI_ERR_NO_MEM)
        return XIAOTAI_ERR_NO_MEM;
    if (e == XIAOTAI_ERR_INVALID_SIZE || e == XIAOTAI_ERR_INVALID_ARG)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return e;
}
#endif
