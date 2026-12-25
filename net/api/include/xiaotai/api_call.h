// SPDX-License-Identifier: MIT
#pragma once
/* Call-control wire format shared by the blocking service and queued jobs.
 * No bearer, memory ownership, transport lifetime or business policy here. */
#include "xiaotai/api.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    XIAOTAI_API_CALL_INVALID,
    XIAOTAI_API_CALL_JOIN,
    XIAOTAI_API_CALL_CREATE,
    XIAOTAI_API_CALL_ASSIGN,
    XIAOTAI_API_CALL_CONNECT,
    XIAOTAI_API_CALL_PRESENCE,
    XIAOTAI_API_CALL_LEAVE,
    XIAOTAI_API_CALL_INFO,
    XIAOTAI_API_CALL_REQUEST,
    XIAOTAI_API_CALL_REJECT,
    XIAOTAI_API_CALL_CANCEL,
    XIAOTAI_API_CALL_HANGUP,
} xiaotai_api_call_op_t;

typedef enum {
    XIAOTAI_API_ROOM_NO_STATE,
    XIAOTAI_API_ROOM_CONNECTING,
    XIAOTAI_API_ROOM_JOINED,
    XIAOTAI_API_ROOM_LEFT,
    XIAOTAI_API_ROOM_SUSPENDED,
} xiaotai_api_room_state_t;

typedef struct {
    xiaotai_api_call_op_t op;
    const char *code, *password, *room, *peer, *session, *reason;
    int64_t version;
    xiaotai_api_room_state_t state;
    bool video;
    /* Explicit opt-in for CREATE/JOIN with password="". A missing value is
     * invalid. The blocking service retains its four-digit contract. */
    bool open_room;
} xiaotai_api_call_t;

/* NULL for an invalid operation. The returned path has static lifetime. */
const char *xiaotai_api_call_path(xiaotai_api_call_op_t op);
/* All strings are borrowed until return. A GET has a zero-length body.
 * On error ignore the scratch buffer. The caller owns and clears it. */
xiaotai_err_t xiaotai_api_call_encode(const xiaotai_api_call_t *request,
                                     char *body, size_t capacity, size_t *size);

#ifdef __cplusplus
}
#endif
