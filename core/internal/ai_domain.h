// SPDX-License-Identifier: MIT
#pragma once
/* AI protocol and voice handoff. All borrows end on return. The owner
 * serializes commits, validates generations and owns timers and leases. */
#include "ai_sm.h"
#include "../live/feature_defaults.h"
#include "../live/include/xiaotai/live_provider.h"
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/product_policy.h"
#include "xiaotai/resource_lease.h"

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#define LIVE_AI_AUDIO_MODE XIAOTAI_CLOUD_AI_OPUS_16KHZ
#else
#define LIVE_AI_AUDIO_MODE XIAOTAI_CLOUD_AI_G711A_8KHZ
#endif

#define LIVE_AUDIO_STREAM_AI        1U

typedef enum {
    LIVE_AI_HANDOFF_NONE = 0,
    LIVE_AI_HANDOFF_DEVICE_CALL,
    LIVE_AI_HANDOFF_WECHAT_CALL,
    LIVE_AI_HANDOFF_ROOM_JOIN,
} live_ai_handoff_kind_t;

typedef struct {
    live_ai_handoff_kind_t kind;
    uint64_t biz_gen;
    uint64_t rtc_gen;
    uint64_t book_gen;
    uint64_t online_gen;
    uint16_t device_index;
    bool video;
    bool has_opaque_ref;
    xiaotai_cloud_service_wechat_ref opaque_ref;
    char wechat_name[65];
    xiaotai_cloud_service_voip_contact wechat_contact;
    char room_code[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U];
    char room_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
} live_ai_handoff_t;

/* A borrowed queue item is only an identity for retry and enqueue. Neither
 * the queue nor other domains' payloads are visible here. */
typedef struct live_ai_io_op live_ai_io_op_t;
/* The platform session takes one business request at a time and answers BUSY to
 * the others. A step that meets BUSY is asked again under this limit. */
typedef struct {
    uint64_t gen;
    uint64_t online_gen;
    int64_t deadline_us;
    bool pending;
} live_busy_wait_t;

typedef struct {
    char peer_id[65];
    char call_room[64];
    bool has_opaque_ref;
    xiaotai_cloud_service_wechat_ref opaque_ref;
    xiaotai_cloud_service_voip_contact wechat_contact;
    char room_code[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U];
    char room_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
    char room_session_id[33];
} ai_target_args_t;

typedef struct {
    xiaotai_err_t (*hold)(uint64_t, uint64_t *);
    xiaotai_err_t (*resume)(uint64_t, uint64_t);
} live_audio_gate_t;

typedef enum { JOIN_CURRENT, JOIN_STALE, JOIN_OFFLINE, JOIN_CLOSED } join_status_t;
typedef enum { AI_STALE, AI_DEFER, AI_PROCEED } ai_admission_t;
typedef bool (*ai_current_fn)(const live_ai_io_op_t *);

/* The worker has exclusive use of its command buffer until dispatch returns.
 * Audio rollback must validate the command in the same transaction as resume. */
typedef struct {
    bool (*again)(live_busy_wait_t *, xiaotai_err_t, const live_ai_io_op_t *, ai_current_fn);
#if XIAOTAI_FEATURE_AI_TALK
    ai_admission_t (*admit)(const live_ai_io_op_t *);
    xiaotai_err_t (*requeue)(const live_ai_io_op_t *);
    ai_current_fn connecting, command;
    bool (*access)(const live_ai_io_op_t *, xiaotai_cloud_service_access_ref, const char *, uint64_t *);
    bool (*started)(const live_ai_io_op_t *);
    void (*retry_drain)(void);
    bool (*handshake)(const live_ai_io_op_t *, bool sent);
    bool (*ending)(const live_ai_io_op_t *, live_audio_gate_t *);
    xiaotai_err_t (*resume)(const live_ai_io_op_t *, live_audio_gate_t, uint64_t);
    void (*failed)(uint64_t, uint64_t, const char *, xiaotai_err_t, bool);
    void (*replied)(uint64_t, uint64_t, bool);
    void (*ended)(const live_ai_io_op_t *);
    void (*drain)(xiaotai_cloud_service_session *, const xiaotai_live_cloud_ops_t *, uint64_t);
    void (*after_command)(xiaotai_cloud_service_session *, const xiaotai_live_cloud_ops_t *, uint64_t);
#endif
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
    ai_current_fn target;
    void (*completed)(live_ai_handoff_kind_t, uint64_t, uint64_t, uint64_t, xiaotai_err_t, const char *,
                      const char *, const xiaotai_cloud_service_room *, const xiaotai_cloud_service_access_ref *);
#endif
#if CORE_ANY_CALL
    join_status_t (*dial)(const live_ai_io_op_t *);
#endif
#if XIAOTAI_FEATURE_WECHAT
    void (*attempted)(const live_ai_io_op_t *);
#endif
#if XIAOTAI_FEATURE_ROOM
    join_status_t (*join)(const live_ai_io_op_t *, const char *);
    void (*room_log)(const char *, xiaotai_err_t);
#endif
} ai_worker_ops_t;

typedef struct {
    const ai_worker_ops_t *owner;
    const live_ai_io_op_t *item;
    uint64_t biz_gen, rtc_gen, online_gen;
    xiaotai_cloud_service_session *cs;
    const xiaotai_live_cloud_ops_t *cops;
    union {
        xiaotai_cloud_ai_packet *packet;
        ai_target_args_t *handoff;
    };
    bool wechat, video;
    uint8_t dir;
} ai_work_t;

#if XIAOTAI_FEATURE_AI_TALK
void ai_connect_worker(const ai_work_t *op);
void ai_handshake_worker(const ai_work_t *op);
void ai_command_worker(const ai_work_t *op, bool interrupt);
void ai_end_worker(const ai_work_t *op);
void ai_reply_worker(const ai_work_t *op);
#endif
#if CORE_ANY_CALL
void ai_dial_worker(const ai_work_t *op);
#endif
#if XIAOTAI_FEATURE_ROOM
void ai_join_worker(const ai_work_t *op);
#endif

#if XIAOTAI_FEATURE_AI_TALK
/* Encode into the owner's stack item. Enqueue copies it before returning.
 * This keeps the 768-byte command off nested handler stack frames. */
typedef struct {
    const live_ai_io_op_t *item;
    xiaotai_cloud_ai_packet *packet;
    uint64_t biz, rtc;
    bool can_send;
} ai_tx_t;

typedef struct {
    uint8_t state;
    char device_id[65], role_id[65];
    uint32_t timeout_ms;
} ai_rtc_snapshot_t;

typedef struct {
    uint64_t biz, rtc;
    const char *stage;
    xiaotai_err_t error;
    bool stop_rtc;
} ai_failure_info_t;

typedef struct {
    xiaotai_ui_ai_start_error_t start_error;
    bool net_connected, cloud_online, started;
} ai_failure_snapshot_t;

void live_sess_fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                     bool stop_rtc, xiaotai_ui_ai_start_error_t fallback);

typedef struct {
    bool (*take_failure)(ai_failure_info_t *);
    bool (*reject)(const ai_failure_info_t *, xiaotai_ui_ai_start_error_t, ai_failure_snapshot_t *);
    void (*retire)(uint64_t, bool);
    xiaotai_err_t (*enqueue)(const live_ai_io_op_t *);
    void (*teardown)(void);
    void (*remote_end)(uint64_t, uint64_t);
    void (*ring_stop)(void);
    void (*ring_start)(void);
    void (*prepared)(uint64_t);
    void (*media_failed)(uint64_t, xiaotai_media_status_t);
    bool (*activate)(uint64_t biz, uint64_t rtc, ai_event_t event);
    uint32_t (*timeout_ms)(void);
    bool (*arm)(const ai_tx_t *, uint32_t, const char *);
    bool (*expired)(uint32_t, bool, uint64_t *, uint64_t *, bool *);
    void (*stale)(void);
    bool (*cut)(uint64_t);
    bool (*prepare_end)(uint64_t);
    void (*finish_end)(uint64_t, bool, bool);
} ai_session_ops_t;
extern const ai_session_ops_t ai_session_owner;

void ai_start_session(const ai_session_ops_t *owner, const ai_tx_t *tx,
                      const xiaotai_live_media_ops_t *media, bool cloud);
void ai_rtc_event(const ai_session_ops_t *owner, const ai_tx_t *tx, const ai_rtc_snapshot_t *snap,
                  const xiaotai_cloud_service_rtc_event *event);
void ai_interrupt(const ai_session_ops_t *owner, const ai_tx_t *tx, const xiaotai_live_media_ops_t *media, bool ending);
void ai_submit_speech(const ai_session_ops_t *owner, const ai_tx_t *tx);
void ai_stop(const ai_tx_t *tx);
void ai_pump_result(uint64_t biz, uint64_t rtc, xiaotai_err_t error);
xiaotai_ui_ai_start_error_t ai_start_error(xiaotai_err_t err, xiaotai_ui_ai_start_error_t fallback, bool offline);
xiaotai_ui_ai_start_error_t live_sess_ai_media_error(xiaotai_media_status_t status);
#endif

#if XIAOTAI_FEATURE_AI_TALK
typedef struct {
    const char *err_status;
    const char *err_message;
    int32_t err_code;
    xiaotai_cloud_ai_channel channel;
    char target_id[65];
    char matched_name[65];
    char message[96];
} ai_tool_reply_t;

#if CORE_ANY_CALL
/* Contact fields are borrowed only while resolving a voice request.
 * Routing and video capability negotiation remain with the owner. */
typedef struct {
    const char *id, *name;
    bool offline, alias_match;
} ai_peer_t;

typedef struct {
    uint16_t device_count, wechat_count;
    uint64_t book_gen, online_gen;
    bool device_supported;
    ai_peer_t (*peer)(bool wechat, uint16_t index, bool first_matches);
    bool (*normalize)(const char *, char *, size_t);
    bool (*omitted)(bool wechat, const char *);
    xiaotai_cloud_service_peer_match (*match_first)(const char *);
    uint8_t (*video_direction)(bool wechat, uint16_t index);
    void (*route)(uint16_t, bool, live_ai_handoff_t *, ai_tool_reply_t *);
    void (*copy)(char *, size_t, const char *);
} ai_directory_t;

#endif
typedef struct {
    bool busy, online;
#if CORE_ANY_CALL
    ai_directory_t book;
#endif
#if XIAOTAI_FEATURE_ROOM
    bool room_supported;
    uint64_t online_gen;
#endif
} ai_routes_t;

void ai_resolve_tool(const ai_routes_t *routes, const xiaotai_cloud_ai_method *msg,
                     live_ai_handoff_t *handoff, ai_tool_reply_t *reply);
void ai_tool_reply(const ai_tx_t *tx, const xiaotai_cloud_ai_message *msg, int32_t error_code,
                   const char *status, const char *message, const xiaotai_cloud_ai_sound *sound);
bool ai_handoff_reply(const xiaotai_cloud_ai_message *request, const ai_tool_reply_t *reply,
                      xiaotai_cloud_ai_packet *packet);
void ai_handoff_scheduled(uint64_t biz, uint64_t rtc, live_ai_handoff_kind_t kind, xiaotai_err_t error);
#endif

typedef struct {
    live_ai_handoff_kind_t kind;
    uint64_t biz_gen, online_gen;
    xiaotai_err_t err;
#if CORE_ANY_CALL
    char call_room[64];
#endif
#if XIAOTAI_FEATURE_ROOM
    uint64_t rtc_gen;
    const char *stage;
    xiaotai_cloud_service_room room;
    xiaotai_cloud_service_access_ref access_ref;
#endif
} ai_target_result_t;

/* The reply is consumed once. The owner alone may commit the transition,
 * drain the old RTC and release its lease before opening the target. */
typedef enum { AI_NO_REPLY, AI_RESTORE, AI_CLOSE, AI_TRANSFER } ai_reply_action_t;
typedef struct {
    bool failed, cancelled, remote_ended, online;
} ai_reply_status_t;

typedef struct {
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
    void (*take_result)(ai_target_result_t *);
#endif
    bool (*enter)(void);
    void (*leave)(void);
#if XIAOTAI_FEATURE_AI_TALK
    ai_reply_action_t (*take_reply)(live_ai_handoff_t *, uint64_t *);
    void (*restore)(uint64_t);
    bool (*drain)(uint64_t, uint64_t, bool);
#if CORE_ANY_CALL
    void (*call)(const live_ai_handoff_t *);
#endif
#if XIAOTAI_FEATURE_ROOM
    void (*room)(const live_ai_handoff_t *);
#endif
#endif
#if CORE_ANY_CALL
    void (*finish_call)(live_ai_handoff_kind_t, uint64_t, uint64_t, xiaotai_err_t, const char *);
#endif
#if XIAOTAI_FEATURE_ROOM
    void (*finish_room)(uint64_t, uint64_t, uint64_t, xiaotai_err_t, const char *,
                        const xiaotai_cloud_service_room *, const xiaotai_cloud_service_access_ref *);
#endif
} ai_handoff_ops_t;

extern const ai_handoff_ops_t ai_handoff_owner;
ai_reply_action_t ai_reply_action(ai_reply_status_t status);
void live_sess_execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff);
void live_sess_flush_pending_ai_handoff_owner(void);
void live_sess_flush_pending_ai_handoff_target_owner(void);

typedef enum { OPEN_ACCEPT, OPEN_BEGIN, OPEN_END, OPEN_CUT, OPEN_CHECK } live_open_event_t;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
typedef struct {
    uint64_t biz, rtc;
    int64_t limit_us, tail_us;
    uint32_t timer, token;
    enum { OPEN_WAIT_END, OPEN_DRAIN, OPEN_TAIL, OPEN_RELEASED } phase;
} live_opening_t;

#if XIAOTAI_FEATURE_AI_TALK
xiaotai_media_status_t ai_opening_step(live_opening_t *o, const xiaotai_live_media_ops_t *media,
                                           live_open_event_t event, uint32_t limit_ms, uint32_t tail_ms,
                                           uint32_t *next_ms);
#endif
#endif

#if XIAOTAI_FEATURE_AI_TALK
/* The owner lends its decode buffers for one serialized command. */
typedef struct {
    uint64_t biz;
    bool talking, sent, acknowledged, handing_off;
    char request_id[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX];
} ai_rx_t;

typedef struct {
    void (*accept)(uint64_t, uint64_t, const xiaotai_cloud_ai_packet *);
    void (*caption)(uint64_t, uint64_t, const xiaotai_cloud_ai_caption *);
    void (*begin)(uint64_t, uint64_t);
    void (*finish)(uint64_t, uint64_t, bool);
    bool (*drain)(uint64_t);
    bool (*sound)(uint64_t, uint64_t, xiaotai_cloud_ai_sound *);
    void (*handoff)(uint64_t, uint64_t, const xiaotai_cloud_ai_message *);
    void (*reply)(uint64_t, uint64_t, const xiaotai_cloud_ai_message *, int32_t, const char *, const char *,
                  const xiaotai_cloud_ai_sound *);
    void (*error)(uint64_t, uint64_t, const xiaotai_cloud_ai_message *, int32_t, const char *, const char *);
#if CORE_ANY_CALL
    void (*hangup)(uint64_t);
#endif
} ai_command_ops_t;

bool ai_set_output(const xiaotai_live_media_ops_t *media, xiaotai_cloud_ai_sound *sound);
void ai_receive(const ai_command_ops_t *owner, const ai_rx_t *rx, const xiaotai_voice_policy_t *policy,
                const xiaotai_cloud_service_rtc_command_event *ev, xiaotai_cloud_ai_scratch_t *scratch,
                xiaotai_cloud_ai_message *msg, xiaotai_cloud_ai_packet *turn);
#endif

void live_sess_flush_pending_ai_fail_owner(void);
typedef enum { AI_NOTICE_FAILURE, AI_NOTICE_REPLY, AI_NOTICE_TARGET } ai_notice_t;
typedef struct {
    bool (*ready)(ai_notice_t);
    void (*posted)(ai_notice_t);
    void (*retry)(void);
    void (*arm)(void);
} ai_delivery_ops_t;
extern const ai_delivery_ops_t ai_delivery_owner;
void ai_post_notice(ai_notice_t notice);
void live_sess_ai_post_handoff_done_job_owner(void);
void live_sess_ai_post_handoff_target_done_job_owner(void);

#if XIAOTAI_FEATURE_AI_TALK
/* Only a new AI session can wait for a partial grant. Handoffs need the
 * entire mask immediately. The owner returns any unconsumed grant. */
typedef struct {
    xiaotai_lease_key_t key;
    uint32_t mask, held, pending;
    xiaotai_err_t error;
    bool granted;
} ai_grant_t;

ai_grant_t ai_request_grant(uint64_t gen, live_ai_handoff_kind_t target, bool up, bool down, int64_t timeout_us);
#if CORE_ANY_CALL
void ai_dial_args(ai_target_args_t *args, const live_ai_handoff_t *handoff,
                  xiaotai_cloud_service_wechat_ref route, const char peer_id[65]);
#endif
#if XIAOTAI_FEATURE_ROOM
void ai_room_args(ai_target_args_t *args, const live_ai_handoff_t *handoff, const char session_id[33]);
#endif
#endif

/* The transcript writer only borrows the two UTF-8 buffers, never the
 * complete view model. The owner publishes the resulting speaker and cursor. */
typedef struct {
    char *text, *emotion;
    size_t text_size, emotion_size;
    uint8_t speaker;
    bool open, cut;
    uint32_t duration_ms;
    void (*copy)(char *, size_t, const char *);
} ai_caption_t;

bool ai_append_caption(ai_caption_t *line, const xiaotai_cloud_ai_caption *msg);
