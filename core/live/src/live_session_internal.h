// SPDX-License-Identifier: MIT
#pragma once
/* Private contract for the live session coordinator and its domain handlers. */
#include "live_state.h"
#include "../feature_defaults.h"
#include "feature_actions.h"

#define LIVE_TAG "live_session"
#define ROOM_JOIN_REQUEST 1U
#define CALL_NOTICE_BUSY_US 20000000LL
/* Two cloud slots plus the completed HTTP request awaiting the live lock. */
#define LIVE_REJECT_CAP 3U
#define CALL_SETTLE_MS 300U
#define WECHAT_STAGE_MS 35000U
#define LIVE_AI_IO_STACK_BYTES 8192U
#define LIVE_AI_IO_STACK_BYTES_EXTERNAL 16384U
#define LIVE_AI_IO_PRIORITY 4U

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#define LIVE_AI_AUDIO_MODE XIAOTAI_CLOUD_AI_OPUS_16KHZ
#else
#define LIVE_AI_AUDIO_MODE XIAOTAI_CLOUD_AI_G711A_8KHZ
#endif

#define LIVE_AUDIO_STREAM_AI        1U
#define LIVE_AUDIO_STREAM_ROOM      1U
#define LIVE_AUDIO_STREAM_CALL      10U
#define LIVE_AUDIO_STREAM_VIEW_DOWN 14U
#define LIVE_VIDEO_STREAM_NONE      0U
#define LIVE_VIDEO_STREAM_CAMERA    11U

typedef xiaotai_video_mode_t (*live_sess_video_query_t)(void);

/* Outgoing attempts outlive MQTT presence. Keep the exact service binding
 * until cancellation completes, independent of the current online generation. */
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_err_t (*cancel)(xiaotai_cloud_service_session *, uint64_t);
    uint64_t attempt;
} live_sess_voip_attempt_t;

/* Mirror the two invitation slots in the cloud service. A BUSY rejection
 * retains its source binding even if MQTT or the live binding disappears. */
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_err_t (*reject)(xiaotai_cloud_service_session *, xiaotai_cloud_service_voip_ref, uint8_t);
    xiaotai_cloud_service_voip_ref ref;
    uint8_t reason;
} live_sess_voip_rejection_t;

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* The board build selects the worker sources. Whole-tree compile probes
 * also visit those translation units in the headless configuration. */
#define LIVE_LOCAL_WORKERS 1
void live_sess_inputs_worker(const live_ai_io_op_t *op);

/* Leave room for three declines even when a previous burst is draining. */
#define LIVE_CALL_NOTICE_CAP 7U

typedef struct {
    uint64_t call, rtc;
    bool muted, off, busy, done, failed, sent_muted, sent_off;
} live_inputs_t;

typedef struct {
    uint64_t biz, rtc;
    int64_t limit_us, tail_us;
    uint32_t timer, token;
    enum { OPEN_WAIT_END, OPEN_DRAIN, OPEN_TAIL, OPEN_RELEASED } phase;
} live_opening_t;

/* Only the primary ring may acquire media. Pending offers carry a separate
 * generation and timer, never an RTC handle or a resource lease. */
#define LIVE_WAITING_CALLS 3U
typedef struct {
    xiaotai_ui_call_t call;
    uint8_t up, down;
    uint32_t timer;
    int64_t deadline;
    uint64_t online;
    char room[64], peer[65];
    live_sess_voip_rejection_t voip;
    bool wechat;
} live_waiting_call_t;
#else
#define LIVE_LOCAL_WORKERS 0
#define LIVE_CALL_NOTICE_CAP 4U
#endif

/* Provider tables and notice capacity vary by build. Keep them and optional
 * local work outside live_state_t, under the same lock and reset epoch. */
typedef struct {
    xiaotai_live_media_ops_t media_ops;
    xiaotai_live_system_hooks_t system_hooks;
    enum { ACCOUNT_OPEN, ACCOUNT_REVOKED } account;
    uint64_t login, revoked_login;
    /* Allocated from the same monotonic sequence as calls. A call older
     * than this boundary cannot belong to the current account, even when
     * its room first arrives after a rebind or reuse of the same handle. */
    uint64_t account_epoch;
    int64_t notice_stop_us;
    uint64_t last_device_end; /* A rollback may prepare END before the owner closes the call. */
    live_call_notice_t notices[LIVE_CALL_NOTICE_CAP]; /* oldest first */
#if LIVE_LOCAL_WORKERS
    /* Private, set before admission. A zero limit leaves all existing sessions unchanged. */
    uint32_t opening_limit_ms, opening_tail_ms;
    live_opening_t opening;
    live_inputs_t inputs;
    uint64_t queued_mic, queued_camera;
    uint64_t local_media_next;
    /* One secret slot per station, not one password per normal queue item. */
    bool profile_pending, local_stopping, local_tick_pending;
    xiaotai_ui_wifi_profile_t station_profile;
#endif
} live_variant_t;

extern live_variant_t g_live_variant;

void live_sess_revoke_owner(void);
void live_report_revocation(uint64_t online);
void live_view_forget_account_locked(void);

typedef struct {
    xiaotai_media_status_t media;
    xiaotai_err_t cloud;
    xiaotai_err_t pump;
} live_sess_fg_cleanup_t;

typedef struct {
    uint64_t generation;
    xiaotai_err_t result;
} live_sess_handover_msg_t;

/* Session runtime state shared across live_session*.c (all guarded by live_lock). */
typedef struct {
    /* LISTEN can synchronously deliver CONNECTED, which can itself be
     * interrupted by revocation and nested teardown. */
    unsigned view_depth;
    /* The worker is counted in the drain barrier but never owns a reentrant
     * owner reset. Only the outermost owner frame may perform that reset. */
    unsigned wire_depth;
    bool deferred_reset;
    /* An admission overtaken by reset is only eligible for cancellation. */
    uint64_t guide_retiring;
    /* Only the serialized owner starts a view. A nested teardown transfers
     * cleanup back to that owner because media_stop rejects STARTING. */
    uint64_t view_starting;
    live_sess_voip_attempt_t outgoing;
    live_sess_voip_attempt_t cancel_pending;
    live_sess_voip_rejection_t incoming;
    live_sess_voip_rejection_t reject_pending[LIVE_REJECT_CAP];
    int64_t reject_deadline_us[LIVE_REJECT_CAP];
#ifdef LIVE_WAITING_CALLS
    live_waiting_call_t waiting[LIVE_WAITING_CALLS];
    unsigned waiting_count;
#endif
} live_sess_rt_t;

live_sess_rt_t *live_sess_rt(void);
#define g_sess (*live_sess_rt())

#ifdef LIVE_WAITING_CALLS
static inline unsigned live_waiting_index_locked(uint64_t gen)
{
    for (unsigned i = 0; i < g_sess.waiting_count; ++i)
        if (g_sess.waiting[i].call.generation == gen) return i;
    return LIVE_WAITING_CALLS;
}

void live_sess_cancel_waiting_locked(void);
void live_sess_drop_online_rings_locked(void);

static inline bool live_has_waiting_call_locked(uint64_t gen)
{
    return live_waiting_index_locked(gen) != LIVE_WAITING_CALLS;
}
#else
static inline void live_sess_cancel_waiting_locked(void) {}
static inline void live_sess_drop_online_rings_locked(void) {}
static inline bool live_has_waiting_call_locked(uint64_t gen)
{
    (void)gen;
    return false;
}
#endif

static inline bool live_sess_deadline_expired(int64_t deadline_us)
{
    return deadline_us > 0 && xiaotai_time_us() >= deadline_us;
}

static inline xiaotai_video_mode_t live_sess_preferred_video(live_sess_video_query_t query)
{
    const xiaotai_video_mode_t mode = query ? query() : XIAOTAI_VIDEO_OFF;
    return mode == XIAOTAI_VIDEO_H264 || mode == XIAOTAI_VIDEO_MJPEG ? mode : XIAOTAI_VIDEO_OFF;
}

/* Coordinator & shared infrastructure (live_session.c, session_*.c). */
void live_sess_cancel_rtc_drain_timer_locked(void);
void live_sess_cancel_sys_pending_timer_locked(void);
bool live_sess_answer_handover_ready_locked(void);
void live_sess_system_request_owner(const xiaotai_ui_request_t *req, bool external);
bool live_sess_system_busy_locked(void);
void live_sess_leave_view_locked(void);

/* The service and owner may deliver signals independently. Terminal
 * notifications must still reach the session that owns them. */
bool live_call_signal_enabled(const xiaotai_cloud_service_call_signal *signal);

bool live_sess_enter_operation(void);
void live_sess_leave_operation(void);
/* Process-wide transport operations, installed under live_lock by the
 * production provider. Offline builds have no RTC queue or backend. */
typedef struct {
    xiaotai_err_t (*hold)(uint64_t, uint64_t *);
    xiaotai_err_t (*resume)(uint64_t, uint64_t);
} live_audio_gate_t;
extern live_audio_gate_t g_live_audio_gate;
void live_sess_hold_final_audio_locked(uint64_t generation);
xiaotai_err_t live_sess_stop_pump_if_running(uint64_t generation);
xiaotai_err_t live_sess_start_pump_for_gen(uint64_t generation, uint8_t audio_stream, uint8_t video_stream);
xiaotai_err_t live_sess_stop_cloud_rtc(uint64_t generation);
xiaotai_media_status_t live_sess_stop_media_for_gen(uint64_t generation);
void live_sess_lease_release_owner(live_lease_t *slot);
bool live_sess_fg_lease_usable_owner(void);
void live_sess_cancel_pending_fg_owner(bool count_failure);
void live_sess_cancel_pending_dial_owner(bool publish_failure);
void live_sess_try_complete_pending_system_action_owner(void);
static inline void live_clear_resume_locked(void)
{
    g_live.call.resume_online = 0;
    g_live.call.resume_room = (xiaotai_cloud_service_room){0};
}

bool live_sess_background_only_locked(void);
bool live_sess_foreground_open_locked(void);
bool live_sess_session_open_locked(void);
live_sess_fg_cleanup_t live_sess_teardown_fg_activity_owner(void);
void live_sess_cancel_rtc_drain_timer_if_idle_locked(void);
void live_sess_arm_drain_retry_owner(void);
void live_sess_arm_rtc_drain_retry_owner(uint64_t rtc_gen);
void live_sess_request_drain_retry(void);
void live_sess_notify_progress(void);
bool live_sess_wait_progress(int64_t deadline_us, uint32_t max_ms);
/* The predicate and operation are borrowed only for the synchronous retry. */
typedef bool (*live_post_keep_fn)(const live_ai_io_op_t *op);
xiaotai_err_t live_sess_post_until(void (*fn)(void *), void *ctx, int64_t deadline_us,
                                     live_post_keep_fn keep_locked, const live_ai_io_op_t *op);
void live_sess_request_rtc_drain_retry(uint64_t rtc_gen);
void live_sess_post_wire_drain_if_needed(void);
/* What to do when the platform answers BUSY: one rule, a worker loop and an owner retry. */
bool live_sess_has_busy_step_locked(void);
void live_sess_run_busy_steps_owner(void);
bool live_sess_busy_wait_locked(live_busy_wait_t *wait, uint64_t gen);
bool live_sess_busy_again(live_busy_wait_t *wait, xiaotai_err_t err, const live_ai_io_op_t *op,
                          bool (*current)(const live_ai_io_op_t *op));
bool live_sess_busy_can_run(live_busy_step_t step, uint64_t rtc_gen);
void live_sess_start_target_rtc_owner(uint64_t rtc_gen);
bool live_sess_busy_later_owner(live_busy_step_t step, uint64_t rtc_gen, xiaotai_err_t err);
xiaotai_err_t live_sess_recheck_draining_rtc_owner(void);
void live_sess_clear_older_draining_locked(uint64_t started_rtc_gen);
void live_sess_drain_cancelled_rtc_worker(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                          uint64_t rtc_gen);
void live_sess_post_op_drain_if_needed(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                       uint64_t op_rtc_gen);
xiaotai_err_t live_sess_enqueue_ai_io(const live_ai_io_op_t *op);
void live_sess_dispatch_request_impl(const xiaotai_ui_request_t *req, bool external);

/* Telling the platform that a call is over, and starts that wait for it (live_session_pending.c).
 * Add under live_lock before the local teardown, so that a system action waits for it,
 * and start it afterwards, so that the teardown finds the business slot free. */
void live_sess_add_call_notice(live_call_notice_lane_t lane, xiaotai_cloud_service_session *cs,
                               xiaotai_err_t (*tell)(xiaotai_cloud_service_session *, const char *),
                               const char *room);
void live_sess_queue_notice_locked(live_call_notice_t notice, const char *room);
void live_sess_cancel_late_dial_locked(uint64_t login, uint64_t gen, const char *room);
void live_sess_start_call_notices(void);
bool live_sess_call_end_pending_locked(void);
bool live_sess_call_notice_thread_locked(void);
void live_sess_warn_call_notices(const char *when);
void live_sess_drop_call_notices(void);
bool live_sess_hold_start_owner(const xiaotai_ui_request_t *req, bool external);
bool live_sess_has_waiting_locked(void);
void live_sess_run_waiting_owner(void);

/* live_view & H5 stream-14 downlink talkback domain (live_session_view.c). */
bool live_sess_has_pending_view_io_locked(void);
void live_sess_cancel_passive_view_timer_locked(void);
void live_sess_schedule_passive_view_reconcile(void);
void live_sess_reconcile_passive_view_owner(void);
void live_sess_complete_view_drain_owner(uint64_t rtc_gen, xiaotai_err_t drain_err);
void live_sess_begin_view_teardown_owner(void);
xiaotai_err_t live_view_subscription(const xiaotai_live_cloud_ops_t *ops, xiaotai_cloud_service_session *cs,
                                     uint64_t rtc, bool on);
void live_sess_flush_pending_view_io_owner(void);
/* Called with live_lock held and releases it on every path. */
void live_promote_passive_inbound_locked(uint64_t rtc_gen);
void live_sess_start_view_owner(void);
void live_sess_view_talkback_stop_action_owner(uint64_t generation);
void live_sess_view_exec_io_op(live_ai_io_op_t *op);
/* Called with live_lock held: if matched, releases live_lock and returns true;
 * otherwise leaves live_lock held and returns false. */
bool live_sess_view_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev);

/* WeChat VoIP & device 1:1 call domain (live_session_call.c and call_*.c). */
void live_sess_cancel_call_timers_locked(void);
/* Invalidate the request without blocking in the hook. Separately, the
 * owner's media control must retire this generation before another thread
 * may borrow the dynamic asset. Keep the ticket across a failed fence. */
typedef enum { GUIDE_NONE, GUIDE_RETIRED, GUIDE_PENDING } live_guide_stop_t;
static inline live_guide_stop_t live_guide_cancel_owner(void)
{
    live_lock_acquire();
    const uint64_t id = g_sess.guide_retiring ? g_sess.guide_retiring : g_live.guide_request;
    const xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
    xiaotai_media_status_t (*fence)(uint64_t) = g_live_variant.media_ops.prompt_cancel;
    live_lock_release();
    if (!id) return GUIDE_NONE;
    if (hooks.on_local_guide && hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_CANCEL, id, hooks.ctx))
        return GUIDE_PENDING;
    if (fence && fence(id) != XIAOTAI_MEDIA_OK) return GUIDE_PENDING;
    live_lock_acquire();
    if (g_live.guide_request == id) g_live.guide_request = 0;
    if (g_sess.guide_retiring == id) g_sess.guide_retiring = 0;
    live_lock_release();
    return GUIDE_RETIRED;
}
void live_ring_stop_owner(void);
void live_ring_start_owner(void);
xiaotai_err_t live_sess_flush_voip_cancel(void);
bool live_sess_has_voip_rejection_locked(void);
void live_sess_join_notice_workers(void);
bool live_sess_flush_voip_rejections(void);
void live_sess_expire_rejections_locked(void);
bool live_sess_retry_rejection_worker(unsigned i);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
void live_sess_toggle_inputs_owner(uint64_t call, bool camera);
void live_sess_inputs_done_owner(void *unused);
#endif
void live_sess_finish_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources);
void live_sess_finish_platform_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources);
void live_call_prepare_end_locked(uint64_t gen);
void live_sess_on_answer_timeout(void *ctx);
void live_sess_handover_complete_job(void *ctx);
void live_sess_on_answer_lease_granted_owner(uint64_t gen);
void live_sess_on_answer_lease_failed_owner(uint64_t gen, bool timed_out);
void live_sess_retry_answer_lease_owner(void);
void live_sess_retry_voip_access_owner(void);
void live_sess_call_start_pump_owner(uint64_t rtc_gen);
void live_sess_start_answer_owner(uint64_t gen);
void live_sess_remember_dial_locked(uint64_t gen, const char *peer, bool video);
void live_sess_publish_dial_failure(uint64_t gen);
void live_sess_queue_dial_owner(live_ai_io_op_t *op, uint32_t timeout);
void live_sess_continue_dial_with_lease_owner(uint64_t gen, uint64_t book_gen, uint16_t index, uint8_t action);
void live_sess_start_dial_owner(uint64_t book_gen, uint16_t index, uint8_t action);
void live_sess_call_reject_action_owner(uint64_t generation);
void live_sess_call_hangup_action_owner(uint64_t generation);
void live_sess_call_mic_toggle_action_owner(uint64_t generation);
void live_sess_call_camera_toggle_action_owner(uint64_t generation);
void live_sess_call_video_rotate_action_owner(uint64_t generation);
void live_sess_call_exec_io_op(live_ai_io_op_t *op);
/* Called with live_lock held: if matched, releases live_lock and returns true;
 * otherwise leaves live_lock held and returns false. */
bool live_sess_call_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev);
void live_sess_call_on_rtc_signal(const xiaotai_cloud_service_rtc_signal *ev);

/* Multi-party room / PTT / mic / pre-assigned join domain (live_session_room.c, room_join.c, room_io.c). */
void live_sess_cancel_room_timer_locked(void);
bool live_sess_has_pending_room_drain_locked(void);
xiaotai_err_t live_sess_flush_pending_room_drain(void);
void live_sess_clear_room_private_locked(void);
bool live_sess_record_room_closed_if_inflight_locked(const char *room_id, bool *out_teardown_now);
bool live_sess_room_id_closed_during_join_locked(uint64_t rtc_gen, const char *room_id);
void live_sess_format_session_id(uint64_t gen, char out[33]);
void live_sess_room_log(const char *stage, int err);
void live_sess_fail_room_owner(uint64_t rtc, const char *stage, int err);
void live_sess_room_timeout(void *ctx);
void live_sess_continue_room_with_lease_owner(uint64_t gen, const xiaotai_ui_room_invite_t *invite,
                                              live_room_start_mode_t mode);
void live_sess_start_room_owner(const xiaotai_ui_room_invite_t *invite, live_room_start_mode_t mode);
void live_sess_sync_assignment(int64_t version);
void live_sess_room_refresh_members_owner(uint64_t rtc_gen);
void live_sess_room_ptt_action_owner(uint64_t generation, bool talk);
void live_sess_room_leave_action_owner(uint64_t generation);
void live_sess_room_disconnect_action_owner(uint64_t generation);
void live_sess_room_exec_io_op(live_ai_io_op_t *op);
/* Called with live_lock held: if matched, releases live_lock and returns true;
 * otherwise leaves live_lock held and returns false. */
bool live_sess_room_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev);
void live_sess_room_on_rtc_signal(const xiaotai_cloud_service_rtc_signal *ev);

/* AI chat & AI voice intent handoff domain (live_session_ai.c, ai_*.c). */
static inline bool live_sess_ai_offline_locked(void)
{
    /* A standalone local session needs no network. Cloud login can arrive
     * before the first link snapshot, and a link alone does not imply login. */
    return (g_live.business_installed || g_live.has_cloud_ops) && !g_live.net_connected && !g_live.cloud_online;
}

typedef enum { OPEN_ACCEPT, OPEN_BEGIN, OPEN_END, OPEN_CUT, OPEN_CHECK } live_open_event_t;
#if LIVE_LOCAL_WORKERS && XIAOTAI_FEATURE_AI_TALK
bool live_opening_owner(uint64_t rtc, live_open_event_t event);
void live_opening_reset_locked(void);
#else
static inline bool live_opening_owner(uint64_t rtc, live_open_event_t event)
{
    (void)rtc;
    (void)event;
    return true;
}
static inline void live_opening_reset_locked(void) {}
#endif

void live_sess_fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                     bool stop_rtc, xiaotai_ui_ai_start_error_t fallback);
xiaotai_ui_ai_start_error_t live_sess_ai_media_error(xiaotai_media_status_t status);
void live_sess_cancel_ai_connect_timer_locked(void);
void live_sess_cancel_ai_handshake_timer_locked(void);
#if XIAOTAI_FEATURE_AI_TALK && CORE_ANY_CALL
uint64_t live_sess_ai_dial_actions_locked(void);
xiaotai_err_t live_sess_ai_dial_target_locked(const xiaotai_ui_request_t *req);
void live_sess_ai_dial_owner(const xiaotai_ui_request_t *req, uint64_t ai_gen);
#endif
void live_sess_clear_ai_handoff_locked(void);
void live_sess_clear_ai_handoff_target_locked(void);
void live_sess_clear_ai_protocol_locked(void);
void live_sess_flush_pending_ai_fail_owner(void);
void live_sess_ai_post_handoff_done_job_owner(void);
void live_sess_ai_post_handoff_target_done_job_owner(void);
void live_sess_continue_ai_with_lease_owner(uint64_t gen);
void live_sess_start_ai_owner(void);
bool live_sess_ai_can_interrupt_locked(void);
void live_sess_ai_interrupt_action_owner(uint64_t generation);
void live_sess_ai_submit_action_owner(uint64_t generation);
void live_sess_ai_stop_action_owner(uint64_t generation);
void live_sess_execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff);
void live_sess_flush_pending_ai_handoff_target_owner(void);
void live_sess_flush_pending_ai_handoff_owner(void);
void live_sess_ai_exec_io_op(live_ai_io_op_t *op);
void live_sess_ai_start_pump_owner(uint64_t rtc_gen);
/* Called with live_lock held: if matched, releases live_lock and returns true;
 * otherwise leaves live_lock held and returns false. */
bool live_sess_ai_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev);
void live_sess_ai_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev);
