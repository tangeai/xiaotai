// SPDX-License-Identifier: MIT
#pragma once
/* All structures are owned values, including notifications and completions.
 * No callback, JSON object or transport handle ever crosses the owner queue. */
#include "xiaotai/cloud_service.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XT_C_MAX_PEOPLE 48u
#define XT_C_ADDRESS 384
typedef xiaotai_cloud_service_access_ref XtAccessRef;
typedef struct {
    char id[96], name[96], app[96], model[96];
    bool wx, online, online_known;
} XtPerson;
typedef struct {
    bool wx, video, local;
    char room[128], call[128], from[96], name[96], sender[96];
    char app[96], model[96];
    XtAccessRef access;
} XtInvite;
typedef enum {
    XT_C_NONE, XT_C_LOGIN, XT_C_BIND, XT_C_LOGOUT=4, XT_C_PROFILE,
    XT_C_CONTACTS, XT_C_WX_CONTACTS, XT_C_AI, XT_C_CALL, XT_C_DIAL_WX,
    XT_C_RECOVER, XT_C_ANSWER, XT_C_REJECT, XT_C_CANCEL, XT_C_HANGUP,
    XT_C_ASSIGNMENT, XT_C_JOIN, XT_C_CREATE, XT_C_LEAVE, XT_C_ROOM_TOKEN, XT_C_PRESENCE,
    XT_C_ONLINE, XT_C_OFFLINE, XT_C_GRANT, XT_C_UNBIND, XT_C_INCOMING, XT_C_CALL_END,
    XT_C_ANSWERED, XT_C_REFRESH, XT_C_ROOM_CHANGE, XT_C_ROOM_CLOSED, XT_C_RECOGNITION,
    XT_C_FAULT
} XtCloudOp;
typedef struct {
    XtCloudOp op;
    uint32_t epoch, serial;
    char device[65], key[257], fingerprint[18];
    char room[128], code[7], password[65], session[65], reason[32];
    xiaotai_cloud_service_state presence;
    uint64_t version;
    XtPerson person;
    /* Optional exact local filter for a fresh contact list. Not sent to the server. */
    char contact_query[96];
    bool video;
} XtCloudJob;
typedef struct {
    XtCloudOp type;
    uint32_t epoch, serial;
    xiaotai_cloud_service_grant_ref grant;
    xiaotai_cloud_service_bind_reason bind_error;
    xiaotai_cloud_service_delivery delivery;
    int error, status, code;
    bool assigned, caller;
    uint64_t version, expires;
    char room_code[7], binding[17], room[128];
    xiaotai_cloud_service_access access;
    XtInvite invite;
    unsigned count, lease_seconds;
    XtPerson people[XT_C_MAX_PEOPLE];
} XtCloudEvent;
typedef enum { XT_W_NONE, XT_W_AI, XT_W_CALL, XT_W_WECHAT, XT_W_ROOM, XT_W_VIEW } XtSessionKind;
typedef struct {
    char id[65], name[96], device[96];
    bool speaking;
    int online;
} XtSessionMember;
typedef enum {
    XT_W_INVALID, XT_W_READY, XT_W_ENDED, XT_W_CAPTION, XT_W_INTERRUPT, XT_W_BEGIN,
    XT_W_END, XT_W_DIAL, XT_W_SNAPSHOT, XT_W_JOINED, XT_W_LEFT, XT_W_TALK, XT_W_CLOSED
} XtSessionMessageKind;
typedef struct {
    XtSessionMessageKind type;
    char session[128], text[512], request[128], target[96], source[32], contact_id[96];
    int speaker;
    bool video, number_id, final, append;
    char utterance[104];
    uint64_t sequence;
    unsigned count, total;
    XtSessionMember members[100];
} XtSessionMessage;
typedef enum {
    XT_WC_START, XT_WC_STOP, XT_WC_TALK, XT_WC_LISTEN, XT_WC_INTERRUPT,
    XT_WC_PING, XT_WC_ACK, XT_WC_DIAL_OK, XT_WC_DIAL_FAILED
} XtSessionAction;
typedef enum {
    XT_LINK_LOGIN, XT_LINK_LOGOUT, XT_LINK_OPEN, XT_LINK_ADOPT, XT_LINK_REFUSE,
    XT_LINK_CONTROL, XT_LINK_CLOSE, XT_LINK_REJECT,
    /* Owner has applied a peer interruption to local playout. No wire I/O. */
    XT_LINK_ROUND_APPLIED
} XtLinkOp;
typedef struct {
    XtLinkOp op;
    XtSessionKind kind;
    uint32_t epoch,generation,ticket;
    bool video,remote;
    /* AI OPEN may dial while the audio device is starting. In that case the
     * owner sends CONTROL/START for this generation once playback is ready.
     * Neither order of dial completion and START may send the request twice. */
    bool defer_ai_start;
    xiaotai_cloud_service_voip_reason reason;
    XtAccessRef access;
    char room[128];
    XtInvite invite;
    XtSessionAction action;
    char request[128],source[32],target[96];
    bool number_id;
    uint32_t round; /* XT_LINK_ROUND_APPLIED echoes the interrupt event. */
} XtLinkJob;
typedef enum {
    XT_LE_ONLINE, XT_LE_OFFLINE, XT_LE_INBOUND, XT_LE_READY, XT_LE_SUBSCRIPTION,
    XT_LE_KEY, XT_LE_MESSAGE, XT_LE_FAILED, XT_LE_RELEASED, XT_LE_SERVICE_ERROR,
    XT_LE_DIAL_REPLY_SENT
} XtLinkEventType;
typedef struct {
    XtLinkEventType type;
    uint32_t epoch,generation,ticket;
    bool audio,video;
    int error;
    XtSessionMessage wire;
    uint32_t round; /* Interrupts observed on this route, initially zero. */
} XtLinkEvent;

/* Single-use handover to the approved identity worker. No credential on
 * the event queue. The opaque pair expires with its connection. Do not
 * tear down the service until the worker has returned this lease. */
typedef struct {
    uint32_t epoch;
    xiaotai_cloud_service_grant_ref ref;
} XtGrantLease;
int xt_cloud_grant_take(const XtGrantLease *lease);
int xt_cloud_grant_check(const XtGrantLease *lease,xiaotai_cloud_service_bind_reason *reason);
int xt_cloud_grant_read(const XtGrantLease *lease,xiaotai_cloud_service_identity *out);
/* First send with retry=NULL. A retry must use the same verified pair. */
int xt_cloud_grant_deliver(const XtGrantLease *lease,const xiaotai_cloud_service_identity *retry,
                           uint32_t timeout_ms,xiaotai_cloud_service_delivery *delivery,
                           xiaotai_cloud_service_bind_reason *reason);
void xt_cloud_grant_return(const XtGrantLease *lease);

/* Nonblocking submissions to independent service workers. On success the
 * worker has taken a private copy. Events are drained on the framework owner. */
int xt_cloud_submit(const XtCloudJob *job);
bool xt_cloud_next(XtCloudEvent *out);
int xt_link_submit(const XtLinkJob *job);
bool xt_link_next(XtLinkEvent *out);

#ifdef __cplusplus
}
#endif
