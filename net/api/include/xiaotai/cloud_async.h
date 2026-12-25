// SPDX-License-Identifier: MIT
#pragma once
/* Optional asynchronous adapter for cloud_service.h. One framework owner
 * submits jobs and polls each completion queue. The adapter copies admitted
 * jobs, including credentials, and never publishes credentials in events.
 * No transport handles, vendor callbacks or JSON trees cross this interface.
 * Arrays of contacts and participants are read-only loans to the owner,
 * invalidated by the next successful poll of that queue or service shutdown.
 * Copy any retained items before polling again. No cross-thread loans. */
#include "xiaotai/cloud_service.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CLOUD_ASYNC_MAX_PEOPLE 48u
#define XIAOTAI_CLOUD_ASYNC_MAX_MEMBERS 100u
typedef struct {
    /* Device ID for direct calls. For WeChat, id is a session-local
     * display key only. Calls also require the current opaque route. */
    char id[96], name[96];
    xiaotai_cloud_service_wechat_ref ref;
    bool wx, online, online_known, routable;
} xiaotai_cloud_person;

typedef struct {
    bool wx, video, local, sender_known;
    /* Correlation IDs are transient. For WeChat, from is the local
     * directory key when known, otherwise empty. No routing credential. */
    char room[128], call[128], from[96], name[96];
    xiaotai_cloud_service_access_ref access;
} xiaotai_cloud_invite;

typedef enum {
    XIAOTAI_CLOUD_ASYNC_NONE,
    XIAOTAI_CLOUD_ASYNC_LOGIN,
    XIAOTAI_CLOUD_ASYNC_BIND,
    XIAOTAI_CLOUD_ASYNC_LOGOUT = 4,
    XIAOTAI_CLOUD_ASYNC_PROFILE,
    XIAOTAI_CLOUD_ASYNC_CONTACTS,
    XIAOTAI_CLOUD_ASYNC_WX_CONTACTS,
    XIAOTAI_CLOUD_ASYNC_AI,
    XIAOTAI_CLOUD_ASYNC_CALL,
    XIAOTAI_CLOUD_ASYNC_DIAL_WX,
    XIAOTAI_CLOUD_ASYNC_RECOVER,
    XIAOTAI_CLOUD_ASYNC_ANSWER,
    XIAOTAI_CLOUD_ASYNC_REJECT,
    XIAOTAI_CLOUD_ASYNC_CANCEL,
    XIAOTAI_CLOUD_ASYNC_HANGUP,
    XIAOTAI_CLOUD_ASYNC_ASSIGNMENT,
    XIAOTAI_CLOUD_ASYNC_JOIN,
    XIAOTAI_CLOUD_ASYNC_CREATE,
    XIAOTAI_CLOUD_ASYNC_LEAVE,
    XIAOTAI_CLOUD_ASYNC_ROOM_TOKEN,
    XIAOTAI_CLOUD_ASYNC_PRESENCE,
    XIAOTAI_CLOUD_ASYNC_ONLINE,
    XIAOTAI_CLOUD_ASYNC_OFFLINE,
    XIAOTAI_CLOUD_ASYNC_GRANT,
    XIAOTAI_CLOUD_ASYNC_UNBIND,
    XIAOTAI_CLOUD_ASYNC_INCOMING,
    XIAOTAI_CLOUD_ASYNC_CALL_END,
    XIAOTAI_CLOUD_ASYNC_ANSWERED,
    XIAOTAI_CLOUD_ASYNC_REFRESH,
    XIAOTAI_CLOUD_ASYNC_ROOM_CHANGE,
    XIAOTAI_CLOUD_ASYNC_ROOM_CLOSED,
    XIAOTAI_CLOUD_ASYNC_RECOGNITION,
    XIAOTAI_CLOUD_ASYNC_FAULT,
} xiaotai_cloud_async_op;

typedef struct {
    /* Submit LOGIN through PRESENCE only. ONLINE and later values are
     * notifications. LOGIN, BIND and LOGOUT establish the owner epoch.
     * All other jobs must carry that epoch and a caller correlation serial. */
    xiaotai_cloud_async_op op;
    uint32_t epoch, serial;
    /* Only for login and binding. Clear the source immediately after
     * submission, whether or not the job was admitted. */
    xiaotai_cloud_service_login_fields login;
    char room[128], code[7], password[65], session[65], reason[32];
    xiaotai_cloud_service_state presence;
    uint64_t version;
    xiaotai_cloud_person person;
    /* Optional exact local filter for a fresh contact list. Not sent to the server. */
    char contact_query[96];
    bool video;
} xiaotai_cloud_async_job;

typedef struct {
    xiaotai_cloud_async_op type;
    uint32_t epoch, serial;
    xiaotai_cloud_service_grant_ref grant;
    xiaotai_cloud_service_bind_reason bind_error;
    xiaotai_cloud_service_delivery delivery;
    xiaotai_err_t error;
    int status, code; /* HTTP status and service code, zero when absent */
    bool assigned, caller;
    uint64_t version, expires;
    char room_code[7], binding[17], room[128];
    xiaotai_cloud_service_access access;
    xiaotai_cloud_invite invite;
    unsigned count, lease_seconds;
    const xiaotai_cloud_person *people; /* count <= XIAOTAI_CLOUD_ASYNC_MAX_PEOPLE */
} xiaotai_cloud_async_event;

typedef enum {
    XIAOTAI_CLOUD_SESSION_NONE,
    XIAOTAI_CLOUD_SESSION_AI,
    XIAOTAI_CLOUD_SESSION_CALL,
    XIAOTAI_CLOUD_SESSION_WECHAT,
    XIAOTAI_CLOUD_SESSION_ROOM,
    XIAOTAI_CLOUD_SESSION_VIEW,
} xiaotai_cloud_session_kind;

typedef struct {
    char id[65], name[96], device[96];
    bool speaking;
    int online;
} xiaotai_cloud_session_member;

typedef enum {
    XIAOTAI_CLOUD_SESSION_INVALID,
    XIAOTAI_CLOUD_SESSION_READY,
    XIAOTAI_CLOUD_SESSION_ENDED,
    XIAOTAI_CLOUD_SESSION_CAPTION,
    XIAOTAI_CLOUD_SESSION_INTERRUPT,
    XIAOTAI_CLOUD_SESSION_BEGIN,
    XIAOTAI_CLOUD_SESSION_END,
    XIAOTAI_CLOUD_SESSION_DIAL,
    XIAOTAI_CLOUD_SESSION_SNAPSHOT,
    XIAOTAI_CLOUD_SESSION_JOINED,
    XIAOTAI_CLOUD_SESSION_LEFT,
    XIAOTAI_CLOUD_SESSION_TALK,
    XIAOTAI_CLOUD_SESSION_CLOSED,
} xiaotai_cloud_session_message_kind;

typedef struct {
    xiaotai_cloud_session_message_kind type;
    char session[128], text[512], request[128], target[96], source[32];
    int speaker;
    bool video, number_id, final, append;
    char utterance[104];
    uint64_t sequence;
    unsigned count, total;
    const xiaotai_cloud_session_member *members; /* count <= XIAOTAI_CLOUD_ASYNC_MAX_MEMBERS, total may be larger */
} xiaotai_cloud_session_message;

typedef enum {
    XIAOTAI_CLOUD_CONTROL_START,
    XIAOTAI_CLOUD_CONTROL_STOP,
    XIAOTAI_CLOUD_CONTROL_TALK,
    XIAOTAI_CLOUD_CONTROL_LISTEN,
    XIAOTAI_CLOUD_CONTROL_INTERRUPT,
    XIAOTAI_CLOUD_CONTROL_PING,
    XIAOTAI_CLOUD_CONTROL_ACK,
    XIAOTAI_CLOUD_CONTROL_DIAL_OK,
    XIAOTAI_CLOUD_CONTROL_DIAL_FAILED,
} xiaotai_cloud_session_action;

typedef enum {
    XIAOTAI_CLOUD_LINK_LOGIN,
    XIAOTAI_CLOUD_LINK_LOGOUT,
    XIAOTAI_CLOUD_LINK_OPEN,
    XIAOTAI_CLOUD_LINK_ADOPT,
    XIAOTAI_CLOUD_LINK_REFUSE,
    XIAOTAI_CLOUD_LINK_CONTROL,
    XIAOTAI_CLOUD_LINK_CLOSE,
    XIAOTAI_CLOUD_LINK_REJECT,
    /* Owner has applied a peer interruption to local playout. No wire I/O. */
    XIAOTAI_CLOUD_LINK_ROUND_APPLIED,
} xiaotai_cloud_link_op;

typedef struct {
    /* An inbound ticket belongs to a single connection. Adopt/refuse it
     * once. Match subsequent commands and completions by epoch and generation.
     * A CLOSE request does not release media until the matching RELEASED. */
    xiaotai_cloud_link_op op;
    xiaotai_cloud_session_kind kind;
    uint32_t epoch, generation, ticket;
    bool video, remote;
    /* AI OPEN may dial while the audio device is starting. In that case the
     * owner sends CONTROL/START for this generation once playback is ready.
     * Neither order of dial completion and START may send the request twice. */
    bool defer_ai_start;
    xiaotai_cloud_service_voip_reason reason;
    xiaotai_cloud_service_access_ref access;
    char room[128];
    xiaotai_cloud_invite invite;
    xiaotai_cloud_session_action action;
    char request[128], source[32], target[96];
    bool number_id;
    uint32_t round; /* XIAOTAI_CLOUD_LINK_ROUND_APPLIED echoes the interrupt event. */
} xiaotai_cloud_link_job;

typedef enum {
    XIAOTAI_CLOUD_LINK_EVENT_ONLINE,
    XIAOTAI_CLOUD_LINK_EVENT_OFFLINE,
    XIAOTAI_CLOUD_LINK_EVENT_INBOUND,
    XIAOTAI_CLOUD_LINK_EVENT_READY,
    XIAOTAI_CLOUD_LINK_EVENT_SUBSCRIPTION,
    XIAOTAI_CLOUD_LINK_EVENT_KEY,
    XIAOTAI_CLOUD_LINK_EVENT_MESSAGE,
    XIAOTAI_CLOUD_LINK_EVENT_FAILED,
    XIAOTAI_CLOUD_LINK_EVENT_RELEASED,
    XIAOTAI_CLOUD_LINK_EVENT_SERVICE_ERROR,
    XIAOTAI_CLOUD_LINK_EVENT_DIAL_REPLY_SENT,
} xiaotai_cloud_link_event_type;

typedef struct {
    xiaotai_cloud_link_event_type type;
    uint32_t epoch, generation, ticket;
    bool audio, video;
    xiaotai_err_t error;
    xiaotai_cloud_session_message wire;
    uint32_t round; /* Interrupts observed on this route, initially zero. */
} xiaotai_cloud_link_event;

/* Session epoch and job serial are assigned by the owner. Access and
 * contact references are valid only in the issuing session. Never persist
 * them or log inputs. A directory refresh retires older references. Exact
 * lookup results have their own lifetime through the next exact lookup. */

/* Single-use handover to the approved identity worker. No credential on
 * the event queue. The opaque pair expires with its connection. Do not
 * tear down the service until the worker has returned this lease.
 * Only the identity worker calls these operations. After a successful take,
 * return the lease exactly once, including after a failed delivery. Delivery
 * is bounded by timeout_ms. The worker must erase the identity after use.
 * Grant operations use XIAOTAI_OK or a port error code. */
typedef struct {
    uint32_t epoch;
    xiaotai_cloud_service_grant_ref ref;
} xiaotai_cloud_grant_lease;
xiaotai_err_t xiaotai_cloud_async_grant_take(const xiaotai_cloud_grant_lease *lease);
xiaotai_err_t xiaotai_cloud_async_grant_check(
    const xiaotai_cloud_grant_lease *lease,
    xiaotai_cloud_service_bind_reason *reason);
xiaotai_err_t xiaotai_cloud_async_grant_read(
    const xiaotai_cloud_grant_lease *lease,
    xiaotai_cloud_service_identity *out);
/* First send with retry=NULL. A retry must use the same verified pair. */
xiaotai_err_t xiaotai_cloud_async_grant_deliver(
    const xiaotai_cloud_grant_lease *lease,
    const xiaotai_cloud_service_identity *retry,
                           uint32_t timeout_ms, xiaotai_cloud_service_delivery *delivery,
                           xiaotai_cloud_service_bind_reason *reason);
void xiaotai_cloud_async_grant_return(const xiaotai_cloud_grant_lease *lease);

/* Nonblocking submissions to independent service workers. On success the
 * worker has taken a private copy. A nonzero result rejects the job and
 * keeps it with the caller. A full queue returns XIAOTAI_ERR_BUSY. Never
 * block callbacks or retry in a tight loop. The owner filters late replies
 * by epoch, serial and link generation, and handles a receive gap as a fault.
 * A false poll leaves the previous loan valid. Other admission failures
 * use XIAOTAI_ERR_INVALID_ARG for malformed input, XIAOTAI_ERR_INVALID_STATE
 * for stale or inactive sessions and XIAOTAI_ERR_NOT_SUPPORTED for a missing
 * media profile. Poll at most a bounded number of events per owner tick.
 * Service lifetime is owned by the enclosing assembly. No RTC operation,
 * blocking wait or service teardown runs on the submitting thread. */
xiaotai_err_t xiaotai_cloud_async_submit(const xiaotai_cloud_async_job *job);
bool xiaotai_cloud_async_next(xiaotai_cloud_async_event *out);
xiaotai_err_t xiaotai_cloud_link_submit(const xiaotai_cloud_link_job *job);
bool xiaotai_cloud_link_next(xiaotai_cloud_link_event *out);

#ifdef __cplusplus
}
#endif
