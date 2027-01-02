// SPDX-License-Identifier: MIT
#pragma once
/* Private state shared by the RTC owner and its frame bridge. */
#include "cloud_internal.h"
#include "xiaotai/port/log.h"
#include "cloud_audio.h"
#include "cloud_audio_nodes.h"
#include "cloud_audio_ring.h"
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
#include "cloud_turn.h"
#endif
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/framework.h"
#include "xiaotai/json.h"
#include "xiaotai/rtc_backend.h"

typedef xiaotai_cloud_service_rtc_mode Mode;
typedef xiaotai_cloud_service_rtc_state State;
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name

enum Phase { STARTING, READY, WRITING, PENDING, DIALING, CONNECTED, CLOSING };
typedef xiaotai_cloud_service_rtc_command_event Command;
typedef xiaotai_cloud_service_rtc_key_event Key;
typedef xiaotai_cloud_media_bridge_options Options;
typedef xiaotai_media_frame_t Frame;
typedef xiaotai_frame_result_t Result;

enum BridgeState { BRIDGE_OPEN, BRIDGE_BOUND, BRIDGE_CLOSED };
enum Operation { AUDIO, VIDEO, KEY, COMMAND, DOMAIN, REJECT_INVITE, JOIN_ROOM, MIC, LEAVE_ROOM };
enum RequestState { FREE, BUILDING, QUEUED, EXECUTING, COMPLETE, ABANDONED, SHUT };
typedef struct {
    int state;
    enum Operation op;
    uint8_t stream;
    bool on;
    size_t rejection_size;
    char *rejection; /* owned by the control slot through completion or cancellation */
    int64_t deadline;
    xiaotai_err_t result;
} Request;

typedef struct {
    uint8_t *data;
    uint32_t word;
    uint16_t size;
    uint8_t stream;
    bool key;
} Notification;

typedef struct {
    bool producing, full;
    bool need_key;
#if CLOUD_VIDEO
    unsigned backoff_ms;
    int64_t resume_us;
#endif
    xiaotai_rtc_frame_t frame;
    uint8_t *data;
    size_t size;
} Lane;

enum { CALL_WORD = 0x2000, HANGUP_WORD = 0x2001, PULL_WORD = 0x1105, ROOM_WORD = 0x2200 };

typedef struct HwDelivery {
    struct HwDelivery *next;
    struct CloudRtc *run; /* live pin held from event admission through owner dispatch */
    xiaotai_hw_ctrl_cmd_t cmd;
    xiaotai_err_t error;
} HwDelivery;

typedef struct {
    HwDelivery *head, *tail;
    unsigned count;
} HwQueue;

/* Pure-data payload in XIAOTAI_MEM_BULK (no kernel sync primitives or atomics). */
typedef struct {
    uint16_t pull_sequence;
    char room[64];
    xiaotai_api_ai_t access;
    Command control_command;
    Notification early[4];
    HwQueue hw_early; /* RTC owner, before CONNECTED */
    CloudAudioSlot audio_slots[CLOUD_RTC_AUDIO_SLOTS];
} RunData;

/* Lightweight control header in XIAOTAI_MEM_INTERNAL: keeps kernel sync
 * primitives (task, owner_task, wake, lock) and cross-thread control fields
 * in internal RAM while large pure-data buffers live in *data (BULK). */
typedef struct CloudRtc {
    RunData *data;
    int64_t join_deadline;
    bool joined, speaking;
    struct Roster *roster;
    unsigned roster_published, roster_pinned;
    Session *session;
    uint64_t generation;
    Mode mode;
    xiaotai_task_t task;
    xiaotai_task_t owner_task;
    xiaotai_signal_t wake, control_done, pins_drained;
    xiaotai_critical_t lock;
    bool owner_ready;
#if XIAOTAI_FEATURE_LIVE_VIEW
    bool view_stop_pending; /* MQTT -> RTC owner, under lock until queued or this run ends. */
#endif
    enum { NOT_CANCELLED, CANCEL_OTHER, CANCEL_CONNECTED } cancel;
    bool done;
    xiaotai_rtc_end_t end_reason;
    int phase;
    /* Published together by WRITING -> PENDING. */
    bool device, outgoing_voip;
    uint64_t invitation, invitation_epoch;
#if XIAOTAI_FEATURE_WECHAT
    struct RejectReply *reply; /* RTC owner through callback completion or backend uninit */
    enum { UNCONFIRMED, CONFIRMED, PEER_LEFT } voip_state;
#endif
    Request control;
    HwQueue hw_acks; /* framework owner -> RTC owner, under lock */
    int bridge_state;
    Options bridge;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    /* Selected for the current live connection before the pump starts.
     * Explicit bridge_bind callers keep their own format choices. */
    xiaotai_media_audio_pair_t live_formats;
#if XIAOTAI_FEATURE_AI_TALK
    CloudTurn *turn; /* owner only after PENDING */
    uintptr_t begin_ticket; /* protected by lock */
    bool begin_pending, begin_queued;
    int64_t begin_deadline;
#endif
#endif
    xiaotai_media_audio_pair_t formats;
    CloudAudioCaps audio_caps;
    CloudAudioRing audio_q;
    Lane video;
    uint8_t *pool;
    uint32_t pool_frame_bytes;
    /* Owner only, including inline callbacks. */
    bool delivery_failed, down_need_key, audio_sent, audio_received, video_attempted;
    uint32_t audio_rx_dropped;
    bool down_audio_explicit, down_audio_subscribed;
    unsigned down_audio_stream;
    bool remote_audio_sub_seen, remote_audio_subscribed, remote_audio_mismatch_warned;
    uint8_t remote_audio_stream;
    CloudAudioTxStats audio_tx;
    CloudAudioNodes nodes;
    int64_t next_send_warning, next_video_warning;
    unsigned count;
    enum { FIRST_DIAL = 1, SECOND_DIAL, RETIRING_DIAL } attempt;
    bool started, stopped, ended, expired;
    int64_t deadline;
    xiaotai_rtc_conn_t conn;
    xiaotai_rtc_conn_t reject_conns[4];
    unsigned reject_count;
    xiaotai_err_t result;
} Run;

static inline void retire_uplink(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    r->audio_q.held = true;
    r->audio_q.retired = true;
    xiaotai_critical_exit(&r->lock);
    cloud_audio_ring_discard(&r->lock, &r->audio_q, r->data->audio_slots);
}

static inline bool session_draining(Session *s)
{
    return (atomic_load_explicit(&s->gate, memory_order_acquire) & DRAINING) != 0U;
}

static inline int run_phase_get(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const int phase = r->phase;
    xiaotai_critical_exit(&r->lock);
    return phase;
}

static inline void run_phase_set(Run *r, int phase)
{
    xiaotai_critical_enter(&r->lock);
    r->phase = phase;
    xiaotai_critical_exit(&r->lock);
}

static inline bool run_phase_cas(Run *r, int expected, int desired)
{
    bool ok = false;
    xiaotai_critical_enter(&r->lock);
    if (r->phase == expected) {
        r->phase = desired;
        ok = true;
    }
    xiaotai_critical_exit(&r->lock);
    return ok;
}

/* Recheck the outgoing slot and peer cancellation fence before redial,
 * including after STOPPED and the asynchronous second STARTED. */
static inline bool outgoing_current(Run *r)
{
#if XIAOTAI_FEATURE_WECHAT
    if (r->outgoing_voip) {
        Session *s = r->session;
        signal_lock(s);
        const bool active = r->invitation_epoch == online_generation(s) &&
                            s->data->signals.outgoing.id == r->invitation &&
                            s->data->signals.rtc_invitation == r->invitation;
        if (!active) r->end_reason = s->data->signals.rtc_invitation == r->invitation ?
                                     XIAOTAI_RTC_END_LOCAL : XIAOTAI_RTC_END_REMOTE;
        signal_unlock(s);
        return active;
    }
#else
    (void)r;
#endif
    return true;
}

static inline bool run_is_done(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool done = r->done;
    xiaotai_critical_exit(&r->lock);
    return done;
}

static inline void wake(void *ctx)
{
    Run *r = ctx;
    xiaotai_signal_give(&r->wake);
}

static inline bool stopping(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool stop = r->bridge_state == BRIDGE_CLOSED || r->cancel;
    xiaotai_critical_exit(&r->lock);
    return stop || session_draining(r->session);
}

static inline bool current(Run *r, xiaotai_rtc_conn_t conn)
{
    return conn && conn == r->conn && !r->delivery_failed && !r->ended && !r->stopped && !r->expired && !stopping(r);
}

/* Only the owner controls publication, sealing and frame transmission. */
Run *cloud_rtc_pin_live(void);
void cloud_rtc_unpin_live(void);
bool cloud_rtc_acquire(void);
void cloud_rtc_release(void);
void cloud_rtc_frame_publish(Run *r);
void cloud_rtc_frame_seal(Run *r);
bool cloud_rtc_pending_tx(Run *r);
void cloud_rtc_live_publish(Run *r);
void cloud_rtc_live_unpublish(Run *r);
void cloud_rtc_live_notify(void);
void cloud_rtc_send_stopped(Run *r, xiaotai_rtc_backend_t backend, xiaotai_err_t err, int detail);
void cloud_rtc_transmit(Run *r, xiaotai_rtc_backend_t backend);
void cloud_rtc_on_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *wire,
                        const uint8_t *data, size_t size);
void cloud_rtc_on_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media,
                               uint8_t stream, bool remote, bool on);
void cloud_rtc_notify(Run *r, xiaotai_rtc_conn_t conn, bool key, uint8_t stream, uint32_t word,
                      const uint8_t *data, size_t size);
