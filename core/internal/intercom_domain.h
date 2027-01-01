// SPDX-License-Identifier: MIT
#pragma once
/* Room state is borrowed only in synchronous owner transactions. Service
 * snapshots and commands last until return. The owner alone guards generations,
 * holds leases, controls timers and commits the public projection. */
#include "room_sm.h"
#include "../live/feature_defaults.h"
#include "../live/include/xiaotai/live_provider.h"
#include "xiaotai/resource_lease.h"

#define LIVE_ROOM_CLOSED_TRACK_CAP 4U
#define ROOM_JOIN_REQUEST 1U
#define LIVE_AUDIO_STREAM_ROOM 1U

typedef enum {
    LIVE_ROOM_START_ASSIGNED_OR_CREATE = 0,
    LIVE_ROOM_START_ASSIGNED_ONLY,
    LIVE_ROOM_START_RESUME,
    LIVE_ROOM_START_INVITE,
    LIVE_ROOM_START_CREATE_OPEN,
    LIVE_ROOM_START_CREATE_PROTECTED,
} live_room_start_mode_t;

typedef enum { ROOM_RELEASE_ASSIGNMENT, ROOM_KEEP_ASSIGNMENT } live_room_exit_t;

/* Queue ownership and reply ownership can overlap during a busy retry. */
enum { ROOM_MIC_QUEUED = 1U, ROOM_MIC_PENDING = 2U };
enum { ROOM_DRAIN_LEFT = 1U, ROOM_DRAIN_LEAVE = 2U };

/* Guarded by live_lock. Only the public projection goes into the snapshot. */
typedef struct {
    live_room_phase_t phase;
    live_room_exit_t exit_policy;
    uint64_t online;
    int64_t assignment_version;
    int64_t start_us;
    uint32_t mic_request;
    uint8_t mic;
    xiaotai_cloud_service_room active;
    char session_id[33];
    char local_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
    xiaotai_ui_room_member_t *members;
    uint16_t member_count;
    char closed_during_join[LIVE_ROOM_CLOSED_TRACK_CAP][65];
    uint8_t closed_during_join_count;
    uint64_t closed_during_join_gen;
    /* Both cleanup operations can outlive the foreground session. */
    uint8_t drain;
    xiaotai_cloud_service_link drain_link;
} live_room_domain_t;

/* Take only room operations from the service binding, by value. A later
 * provider replacement cannot redirect an in-flight request. */
typedef struct {
    xiaotai_err_t (*room_join)(xiaotai_cloud_service_session *s, const char *code, const char *password);
    xiaotai_err_t (*room_assignment)(xiaotai_cloud_service_session *s, xiaotai_cloud_service_room *out);
    xiaotai_err_t (*room_create)(xiaotai_cloud_service_session *s, const char *password);
    xiaotai_err_t (*room_connect)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_link *link,
                                  xiaotai_cloud_service_access *out);
    xiaotai_err_t (*room_presence)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_link *link,
                                   xiaotai_cloud_service_state state);
    xiaotai_err_t (*room_leave)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_room *room);
    xiaotai_err_t (*rtc_start)(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                               uint64_t generation);
    xiaotai_err_t (*rtc_connect)(xiaotai_cloud_service_session *s, uint64_t generation,
                                 xiaotai_cloud_service_access_ref ref);
    xiaotai_err_t (*room_member_read)(
        xiaotai_cloud_service_session *s, uint64_t generation, uint64_t revision,
        uint16_t index, xiaotai_cloud_service_room_member *out);
} room_service_ops_t;

typedef struct {
    xiaotai_cloud_service_session *cs;
    room_service_ops_t ops;
} room_cloud_t;

typedef struct {
    room_cloud_t cloud;
    xiaotai_cloud_service_link link;
    uint8_t pending;
    bool available;
} room_drain_t;

typedef struct {
    void (*snapshot)(room_drain_t *);
    bool (*finish)(const room_drain_t *, uint8_t busy);
    void (*copy)(char *, size_t, const char *);
} room_cleanup_ops_t;

extern const room_cleanup_ops_t room_cleanup;
void room_clear(live_room_domain_t *room);
bool room_closed(const live_room_domain_t *room, const char *id);
bool room_record_close(live_room_domain_t *room, const char *id, const char *pending, bool *teardown);
/* False means the snapshot was superseded. Leave the new link and timer alone. */
bool room_finish_drain(live_room_domain_t *room, const room_drain_t *snapshot, uint8_t busy);
xiaotai_err_t live_sess_flush_pending_room_drain(void);
void live_sess_room_log(const char *stage, int err);
void live_sess_continue_room_with_lease_owner(uint64_t gen, const xiaotai_ui_room_invite_t *invite,
                                              live_room_start_mode_t mode);

#if XIAOTAI_FEATURE_ROOM
typedef enum { ROOM_REMOTE, ROOM_REMOTE_PROTECTED, ROOM_LOCAL, ROOM_LOCAL_PROTECTED } room_origin_t;

typedef struct {
    xiaotai_cloud_service_room room;
    room_origin_t origin;
    char password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
    const char *stage;
} room_selection_t;

typedef struct {
    room_cloud_t cloud;
    uint64_t online;
    uint32_t timeout;
} room_login_t;

typedef struct {
    uint64_t gen;
    live_room_start_mode_t mode;
    const xiaotai_ui_room_invite_t *invite;
    bool joining, creating;
} room_start_t;

typedef struct {
    const char *resume_id;
    int64_t resume_version;
    bool online, same_login, can_resume;
} room_signal_context_t;

typedef enum { ROOM_IGNORE, ROOM_CLOSE, ROOM_REFRESH } room_update_t;

typedef struct {
    /* Before lease acquisition login is NULL and admission allocates the generation. */
    bool (*admit)(room_start_t *, room_login_t *login);
    void (*failure)(uint8_t);
    void (*retry_drain)(void);
    void (*release)(void);
    void (*reject)(const char *, xiaotai_err_t);
    void (*grant)(const room_start_t *, xiaotai_lease_key_t, uint32_t mask, bool granted, bool save_invite);
    bool (*resume)(uint64_t, xiaotai_cloud_service_room *);
    void (*unassigned)(uint64_t, int64_t);
    void (*session_id)(uint64_t, char [33]);
    uint64_t (*commit)(uint64_t gen, uint64_t online, room_selection_t *, const char [33]);
    xiaotai_err_t (*arm)(uint64_t, uint32_t, xiaotai_cloud_service_access_ref);
    void (*started)(uint64_t);
    uint64_t (*login)(room_cloud_t *);
    void (*sync)(uint64_t, int64_t, xiaotai_cloud_service_room);
    bool (*enter)(void);
    room_update_t (*signal)(const xiaotai_cloud_service_room_signal *);
    void (*leave)(void);
    /* Only room_signal_update invokes these, in the owner's locked transaction. */
    void (*clear_code)(void);
    void (*clear_resume)(void);
    bool (*record_close)(const char *, bool *);
    void (*publish)(void);
    int64_t lease_timeout_us;
} room_join_ops_t;

extern const room_join_ops_t room_join_owner;
bool room_cloud_ready(const room_start_t *start, const room_service_ops_t *ops);
room_update_t room_signal_update(live_room_domain_t *room, const xiaotai_cloud_service_room_signal *sig,
                                 room_signal_context_t context);
void room_store_selection(live_room_domain_t *room, const room_selection_t *selection,
                          uint64_t online, const char session_id[33]);
void live_sess_start_room_owner(const xiaotai_ui_room_invite_t *invite, live_room_start_mode_t mode);
void live_sess_sync_assignment(int64_t version);

typedef enum { ROOM_NO_SIGNAL, ROOM_JOIN_ACK, ROOM_MIC_ACK, ROOM_MEMBERS_CHANGED } room_ack_t;
typedef struct {
    const xiaotai_live_media_ops_t *media;
    room_cloud_t cloud;
    xiaotai_cloud_service_link link;
} room_media_t;

typedef struct {
    room_ack_t (*take)(const xiaotai_cloud_service_rtc_signal *, bool *expired);
    void (*leave_view)(void);
    void (*snapshot)(room_media_t *);
    void (*ring_stop)(void);
    void (*ring_start)(void);
    void (*prepared)(uint64_t);
    xiaotai_err_t (*pump)(uint64_t, uint8_t, uint8_t);
    xiaotai_err_t (*ready)(uint64_t, xiaotai_err_t);
    bool (*members)(uint64_t, room_cloud_t *);
    /* Returns the table to free, either the displaced one or a stale proposal. */
    xiaotai_ui_room_member_t *(*replace)(uint64_t, xiaotai_ui_room_member_t *, uint16_t);
    bool (*can_run)(bool members, uint64_t);
    bool (*later)(bool members, uint64_t, xiaotai_err_t);
    void (*fail)(uint64_t, const char *, int);
    void (*teardown)(void);
} room_session_ops_t;

extern const room_session_ops_t room_session;
room_ack_t room_acknowledge(live_room_domain_t *room, const xiaotai_cloud_service_rtc_signal *ev);
void live_sess_room_refresh_members_owner(uint64_t rtc);
void live_sess_room_on_rtc_signal(const xiaotai_cloud_service_rtc_signal *ev);

/* A worker borrows one request. Its retry token never exposes the queue item.
 * The owner keeps the original binding until delivery and retries have ended. */
typedef struct room_retry room_retry_t;
typedef struct {
    room_retry_t *retry;
    xiaotai_cloud_service_session *cs;
    xiaotai_err_t (*rtc_send)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_rtc_request *request);
    const xiaotai_cloud_service_rtc_request *request;
    bool leaving;
} room_work_t;

typedef struct {
    uint64_t rtc;
    const xiaotai_live_media_ops_t *media;
} room_capture_t;

typedef enum { ROOM_STALE, ROOM_CANCEL, ROOM_REJECTED, ROOM_CAPTURE } room_action_t;
typedef struct {
    room_cloud_t cloud;
    xiaotai_cloud_service_access_ref ref;
    bool ready;
} room_event_t;

typedef struct {
    bool (*current)(const room_retry_t *);
    bool (*speaking)(void);
    void (*requeue)(const room_retry_t *);
    bool (*again)(room_retry_t *, xiaotai_err_t);
    void (*post_left)(const room_retry_t *);
    bool (*keep)(const room_retry_t *, bool, int64_t *);
    void (*post_failure)(const room_retry_t *, bool, int64_t);
    void (*drain)(void);
    xiaotai_err_t (*command)(uint64_t, bool);
    bool (*capture)(uint64_t, room_capture_t *);
    room_action_t (*exit)(uint64_t, live_room_exit_t, uint32_t);
    bool (*captured)(uint64_t, uint64_t, live_room_phase_t, bool);
    void (*stale)(void);
    bool (*take_event)(uint64_t, room_event_t *);
} room_io_ops_t;

extern const room_io_ops_t room_io;
bool room_stop_capture(uint64_t generation, const room_capture_t *capture);
bool room_prepare_command(live_room_domain_t *room, xiaotai_cloud_service_rtc_request *request, bool join);
void live_sess_room_exec_io_op(const room_work_t *work);
void live_sess_room_ptt_action_owner(uint64_t generation, bool talk);
void live_sess_room_leave_action_owner(uint64_t generation);
void live_sess_room_disconnect_action_owner(uint64_t generation);
/* Called with the owner lock held. A match consumes the lock. */
bool live_sess_room_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev);
#endif
