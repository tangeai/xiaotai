// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/port/log.h"
#include "cloud_rtc_internal.h"
#include "cloud_audio.h"
#include "cloud_signal.h"
#include "cloud_roster.h"
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#include "cloud_turn.h"
#endif
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/framework.h"
#include "xiaotai/json.h"
#include "xiaotai/rtc_backend.h"
#ifdef XIAOTAI_CLOUD_TIRTC
#include "xiaotai/rtc_tirtc.h"
enum {
    CLOUD_RTC_VIDEO_POOL_SLOTS = 2U,
    CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL = 65536U,
    CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL = 131072U,
};
_Static_assert(CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL <= XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX,
               "external video pool slot must fit TiRTC video frame limit");
#endif

typedef xiaotai_cloud_service_rtc_mode Mode;
typedef xiaotai_cloud_service_rtc_state State;
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name

/* One backend per process. Global control state is guarded by g_lock rather
 * than bare exclusive atomics on ordinary BSS/external memory. */
static xiaotai_critical_t g_lock;
static bool g_lock_ready;
static bool occupied;
static uint64_t highest;

static void g_lock_ensure(void)
{
    if (!g_lock_ready) {
        xiaotai_critical_init(&g_lock);
        g_lock_ready = true;
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void cloud_rtc_lock_ctor(void)
{
    g_lock_ensure();
}
#endif

static bool occupied_try_acquire(void)
{
    g_lock_ensure();
    bool acquired = false;
    xiaotai_critical_enter(&g_lock);
    if (!occupied) {
        occupied = true;
        acquired = true;
    }
    xiaotai_critical_exit(&g_lock);
    return acquired;
}

static void occupied_release(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    occupied = false;
    xiaotai_critical_exit(&g_lock);
}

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
    xiaotai_rtc_frame_t frame;
    uint8_t *data;
    size_t size;
} Lane;

enum { CALL_WORD = 0x2000, PULL_WORD = 0x1105, ROOM_WORD = 0x2200 };

/* Pure-data payload in XIAOTAI_MEM_BULK (no kernel sync primitives or atomics). */
typedef struct {
    uint16_t pull_sequence;
    char room[64];
    xiaotai_api_ai_t access;
    Command control_command;
    Notification early[4];
} RunData;

/* Lightweight control header in XIAOTAI_MEM_INTERNAL: keeps kernel sync
 * primitives (task, owner_task, wake, lock) and cross-thread control fields
 * in internal RAM while large pure-data buffers live in *data (BULK). */
typedef struct CloudRtc {
    RunData *data;
    int64_t join_deadline;
    bool joined, speaking;
    Roster *roster;
    unsigned roster_published, roster_pinned;
    Session *session;
    uint64_t generation;
    Mode mode;
    xiaotai_task_t task;
    xiaotai_task_t owner_task;
    xiaotai_signal_t wake, control_done, pins_drained;
    xiaotai_critical_t lock;
    bool owner_ready;
    bool cancel, done;
    xiaotai_rtc_end_t end_reason;
    int phase;
    /* Published together by WRITING -> PENDING. */
    bool device;
    uint64_t invitation, invitation_epoch;
    Request control;
    int bridge_state;
    Options bridge;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    /* Selected for the current live connection before the pump starts.
     * Explicit bridge_bind callers keep their own format choices. */
    xiaotai_media_audio_pair_t live_formats;
    CloudTurn *turn; /* owner only after PENDING */
    uintptr_t begin_ticket; /* protected by lock */
    bool begin_pending, begin_queued;
    int64_t begin_deadline;
#endif
    xiaotai_media_audio_pair_t formats;
    CloudAudioCaps audio_caps;
    Lane audio, video;
    uint8_t *pool;
    uint32_t pool_frame_bytes;
    /* Owner only, including inline callbacks. */
    bool delivery_failed, down_need_key, audio_sent, audio_received, video_attempted;
    uint32_t audio_rx_dropped;
    bool down_audio_explicit, down_audio_subscribed;
    unsigned down_audio_stream;
    bool remote_audio_sub_seen, remote_audio_subscribed, remote_audio_mismatch_warned;
    uint8_t remote_audio_stream;
    uint32_t tx_audio_ok, tx_audio_err;
    int tx_audio_last_sdk;
    int64_t next_audio_tx_summary;
    int64_t next_send_warning, next_video_warning;
    unsigned count;
    bool started, stopped, ended, expired;
    int64_t deadline;
    xiaotai_rtc_conn_t conn;
    xiaotai_rtc_conn_t reject_conns[4];
    unsigned reject_count;
    xiaotai_err_t result;
} Run;

static bool session_draining(Session *s)
{
    return (atomic_load_explicit(&s->gate, memory_order_acquire) & DRAINING) != 0U;
}

static bool run_is_done(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool done = r->done;
    xiaotai_critical_exit(&r->lock);
    return done;
}

static bool run_is_cancelled(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool cancel = r->cancel;
    xiaotai_critical_exit(&r->lock);
    return cancel;
}

static int run_phase_get(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const int phase = r->phase;
    xiaotai_critical_exit(&r->lock);
    return phase;
}

static void run_phase_set(Run *r, int phase)
{
    xiaotai_critical_enter(&r->lock);
    r->phase = phase;
    xiaotai_critical_exit(&r->lock);
}

static bool run_phase_cas(Run *r, int expected, int desired)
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

static int run_bridge_get(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const int st = r->bridge_state;
    xiaotai_critical_exit(&r->lock);
    return st;
}

static void run_bridge_set(Run *r, int st)
{
    xiaotai_critical_enter(&r->lock);
    r->bridge_state = st;
    xiaotai_critical_exit(&r->lock);
}

/* BUSINESS serializes binders. Publish options, formats and admission
 * together, including against inbound frames during bind and owner close. */
static xiaotai_err_t bind_bridge(Run *r, const Options *opt, xiaotai_media_audio_pair_t formats)
{
    xiaotai_critical_enter(&r->lock);
    xiaotai_err_t e = cloud_audio_check(formats, r->audio_caps, r->phase != STARTING);
    if (r->bridge_state != BRIDGE_OPEN || r->cancel || r->phase == CLOSING)
        e = XIAOTAI_ERR_BUSY;
    if (!e) {
        r->bridge = *opt;
        r->formats = formats;
        r->bridge_state = BRIDGE_BOUND;
    }
    xiaotai_critical_exit(&r->lock);
    return e;
}

static void req_state_set(Run *r, int st)
{
    xiaotai_critical_enter(&r->lock);
    r->control.state = st;
    xiaotai_critical_exit(&r->lock);
    xiaotai_signal_give(&r->wake);
}

static bool req_state_cas(Run *r, int expected, int desired)
{
    bool ok = false;
    xiaotai_critical_enter(&r->lock);
    if (r->control.state == expected) {
        r->control.state = desired;
        ok = true;
    }
    xiaotai_critical_exit(&r->lock);
    return ok;
}

static bool lane_is_full(Run *r, const Lane *lane)
{
    xiaotai_critical_enter(&r->lock);
    const bool full = lane->full;
    xiaotai_critical_exit(&r->lock);
    return full;
}

static void lane_set_full(Run *r, Lane *lane, bool full)
{
    xiaotai_critical_enter(&r->lock);
    lane->full = full;
    xiaotai_critical_exit(&r->lock);
}

static bool lane_try_produce(Run *r, Lane *lane)
{
    bool ok = false;
    xiaotai_critical_enter(&r->lock);
    if (!lane->producing) {
        lane->producing = true;
        ok = true;
    }
    xiaotai_critical_exit(&r->lock);
    return ok;
}

static void wake(void *ctx)
{
    Run *r = ctx;
    xiaotai_signal_give(&r->wake);
}

#ifdef XIAOTAI_CLOUD_TIRTC
static void backend_wake(void *ctx)
{
    /* A no-progress poll may synchronously rearm itself. Only external
     * producers should interrupt the owner's timed wait. */
    Run *r = ctx;
    if (!r || (r->owner_ready && xiaotai_task_is_current(&r->owner_task))) return;
    wake(r);
}
#endif

static xiaotai_rtc_backend_t backend(Run *r)
{
#ifdef XIAOTAI_CLOUD_TIRTC
    /* The pool is lent by this generation through backend uninit. */
    return xiaotai_rtc_tirtc(
        &(xiaotai_rtc_tirtc_config_t){
            .wake = backend_wake,
            .wake_ctx = r,
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
            .opus_16k = true,
#endif
            .accept_inbound = r->mode == RTC(LISTEN),
            .video_pool = r->pool
                ? (xiaotai_rtc_tirtc_video_pool_t){r->pool, CLOUD_RTC_VIDEO_POOL_SLOTS, r->pool_frame_bytes}
                : (xiaotai_rtc_tirtc_video_pool_t){.storage = NULL}});
#else
    (void)r;
    return (xiaotai_rtc_backend_t){.ops = NULL};
#endif
}

static xiaotai_err_t mapped(xiaotai_err_t e)
{
    switch (e) {
    case XIAOTAI_OK:
    case XIAOTAI_ERR_BUSY:
    case XIAOTAI_ERR_INVALID_ARG:
    case XIAOTAI_ERR_INVALID_SIZE:
    case XIAOTAI_ERR_INVALID_STATE:
    case XIAOTAI_ERR_TIMEOUT:
    case XIAOTAI_ERR_NO_MEM:
    case XIAOTAI_ERR_INVALID_RESPONSE:
        return e;
    default:
        return XIAOTAI_FAIL;
    }
}

/* A single slot suffices for the serialized worker. A timed-out caller
 * can revoke an unclaimed copy, but only the owner can release one in use. */
static bool stopping(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool stop = r->bridge_state == BRIDGE_CLOSED || r->cancel;
    xiaotai_critical_exit(&r->lock);
    return stop || session_draining(r->session);
}

static void release_request(Run *r, Request *q)
{
    if (q->rejection) {
        erase(q->rejection, q->rejection_size);
        xiaotai_mem_free(q->rejection);
        q->rejection = NULL;
    }
    erase(&r->data->control_command, sizeof r->data->control_command);
}

static void complete(Run *r, Request *q, xiaotai_err_t result)
{
    q->result = result;
    release_request(r, q);
    xiaotai_critical_enter(&r->lock);
    if (q->state == EXECUTING)
        q->state = COMPLETE;
    else
        q->state = FREE; /* abandoned */
    xiaotai_critical_exit(&r->lock);
    xiaotai_signal_give(&r->control_done);
}

static xiaotai_err_t wait_control(Run *r);
xiaotai_err_t cloud_reject_invite(Session *s, const char *body, const char *token, uint8_t reason)
{
#ifdef XIAOTAI_CLOUD_TIRTC
    Run *r = s->rtc;
    if (r && !run_is_done(r)) {
        if (stopping(r) || run_phase_get(r) != CONNECTED) return XIAOTAI_ERR_BUSY;
        Request *q = &r->control;
        if (!req_state_cas(r, FREE, BUILDING)) return XIAOTAI_ERR_BUSY;
        size_t n = strlen(body) + 1, k = strlen(token) + 1;
        q->rejection = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, n + k);
        if (!q->rejection) {
            req_state_set(r, FREE);
            return XIAOTAI_ERR_NO_MEM;
        }
        q->rejection_size = n + k;
        memcpy(q->rejection, body, n);
        memcpy(q->rejection + n, token, k);
        q->op = REJECT_INVITE;
        q->stream = reason;
        q->deadline = after_ms(s->data->opts.http_ms);
        req_state_set(r, QUEUED);
        return wait_control(r);
    }
    if (!occupied_try_acquire()) return XIAOTAI_ERR_BUSY;
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&(xiaotai_rtc_tirtc_config_t){.wake = backend_wake});
    int detail = 0;
    xiaotai_err_t e = b.ops && b.ops->reject_service
                          ? mapped(b.ops->reject_service(b.self, body, token, reason, &detail))
                          : XIAOTAI_ERR_NOT_SUPPORTED;
    occupied_release();
    return e;
#else
    (void)s;
    (void)body;
    (void)token;
    (void)reason;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

static xiaotai_err_t room_control(Run *r, xiaotai_rtc_backend_t b, int *detail,
                                  enum Operation op, bool speaking, uint32_t wire)
{
    Command *cmd = &r->data->control_command;
    if (!r->roster || !r->data->room[0] || (op != JOIN_ROOM && !r->joined)) return XIAOTAI_ERR_INVALID_STATE;
    if (op == JOIN_ROOM && !r->joined && !left_ms(r->join_deadline)) return XIAOTAI_ERR_TIMEOUT;
    if (!wire && ((op == MIC && speaking == r->speaking) || (op == JOIN_ROOM && r->joined)))
        return XIAOTAI_OK;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, (char *)cmd->data, sizeof cmd->data);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    if (wire || op == JOIN_ROOM) xiaotai_json_put_int(&w, "id", wire ? wire : 1);
    xiaotai_json_put_string(&w, "method",
                            op == JOIN_ROOM ? "join_room"
                            : op == MIC     ? "set_mic_state"
                                            : "leave_room");
    if (op != LEAVE_ROOM) {
        xiaotai_json_object_begin(&w, "params");
        if (op == JOIN_ROOM) {
            xiaotai_json_put_string(&w, "room_id", r->data->room);
            xiaotai_json_put_string(&w, "device_id", r->session->data->device);
            for (unsigned i = 0; i < 2; i++) {
                xiaotai_json_object_begin(&w, i ? "output_audio" : "input_audio");
                xiaotai_json_put_string(&w, "codec", i ? ROOM_OUTPUT_CODEC : "g711a");
                xiaotai_json_put_int(&w, "sample_rate", i ? ROOM_OUTPUT_RATE : 8000);
                xiaotai_json_put_int(&w, "channels", 1);
                xiaotai_json_object_end(&w);
            }
        }
        xiaotai_json_put_string(&w, "mic_state", speaking ? "speaking" : "off");
        xiaotai_json_object_end(&w);
    }
    xiaotai_json_object_end(&w);
    size_t len;
    xiaotai_err_t e = xiaotai_json_writer_end(&w, &len);
    if (!e) e = b.ops->command(b.self, r->conn, ROOM_WORD, cmd->data, len, detail);
    if (!e) r->speaking = speaking;
    if (!e && !wire) {
        r->joined = op != LEAVE_ROOM;
        if (!r->joined) {
            r->data->room[0] = 0;
            xiaotai_critical_enter(&r->lock);
            r->roster_published = 3U;
            xiaotai_critical_exit(&r->lock);
        }
    }
    return e;
}

static xiaotai_err_t domain_control(Run *r, xiaotai_rtc_backend_t b, int *detail)
{
    Command *cmd = &r->data->control_command;
    Action a;
    memcpy(&a, cmd->data, sizeof a);
    if (a.action == RTC(PULL_VIDEO)) {
        if (!r->invitation) return XIAOTAI_ERR_INVALID_STATE;
        if (!++r->data->pull_sequence) ++r->data->pull_sequence;
        uint32_t word = ((uint32_t)r->data->pull_sequence << 16) | PULL_WORD;
        const uint8_t enabled = 1;
        return b.ops->command(b.self, r->conn, word, &enabled, 1, detail);
    }
    if (a.action == RTC(CONFIRM_CALL)) {
        if (!r->device || strcmp(a.room_id, r->data->room)) return XIAOTAI_ERR_INVALID_STATE;
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, (char *)cmd->data, sizeof cmd->data);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "room_id", a.room_id);
        xiaotai_json_object_end(&w);
        size_t n;
        if (xiaotai_json_writer_end(&w, &n)) return XIAOTAI_ERR_INVALID_ARG;
        return b.ops->command(b.self, r->conn, CALL_WORD, cmd->data, n, detail);
    }
    if (!r->roster) return XIAOTAI_ERR_INVALID_STATE;
    Requests *set = &r->roster->requests;
    for (size_t i = 0; i < set->count; ++i)
        if (set->items[i].request == a.request_id) return XIAOTAI_ERR_INVALID_ARG;
    const bool join = a.action == RTC(JOIN_ROOM);
    if (!*r->data->room || set->joining || (join ? r->joined : !r->joined))
        return XIAOTAI_ERR_INVALID_STATE;
    if (a.action == RTC(LEAVE_ROOM)) return room_control(r, b, detail, LEAVE_ROOM, false, 0);

    /* Install before command: the backend may respond inline. A rejected
     * send leaves the business ID reusable, but never recycle a wire ID. */
    xiaotai_err_t e = reserve_request(set, a.request_id);
    if (e) return e;
    if (join) set->joining = set->sequence;
    e = room_control(r, b, detail, join ? JOIN_ROOM : MIC, a.speaking, set->sequence);
    if (e && set->items[set->count - 1].wire) {
        --set->count;
        if (join) set->joining = 0;
    }
    return e;
}

static void execute(Run *r, xiaotai_rtc_backend_t b)
{
    Request *q = &r->control;
    if (!req_state_cas(r, QUEUED, EXECUTING))
        return;
    const bool domain = q->op == DOMAIN;
    int detail = 0;
    xiaotai_err_t e = XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_rtc_caps_t *caps = b.ops->caps ? b.ops->caps(b.self) : NULL;
    if (stopping(r))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (!left_ms(q->deadline))
        e = XIAOTAI_ERR_TIMEOUT;
    else if (q->op == REJECT_INVITE && b.ops->reject_service)
        e = b.ops->reject_service(b.self, q->rejection, q->rejection + strlen(q->rejection) + 1, q->stream, &detail);
    else if (caps && !(q->op == KEY ? caps->key_requests : q->op == VIDEO ? caps->video : caps->services))
        e = XIAOTAI_ERR_NOT_SUPPORTED;
    else if (q->op == VIDEO && b.ops->subscribe_video)
        e = b.ops->subscribe_video(b.self, r->conn, q->stream, q->on, &detail);
    else if (q->op == AUDIO && b.ops->subscribe_audio)
        e = b.ops->subscribe_audio(b.self, r->conn, q->stream, q->on, &detail);
    else if (q->op == KEY && b.ops->request_key)
        e = b.ops->request_key(b.self, r->conn, q->stream, &detail);
    else if (domain && b.ops->command)
        e = domain_control(r, b, &detail);
    else if (q->op >= JOIN_ROOM && b.ops->command)
        e = room_control(r, b, &detail, q->op, q->on, 0);
    else if (q->op == COMMAND && b.ops->command) {
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        const Command *out = &r->data->control_command;
        const bool cut = r->turn && !r->turn->closed &&
                         turn_method(out->word, out->data, out->size) == TURN_CUT;
        if (cut) turn_discard(r->turn);
#endif
        e = b.ops->command(b.self, r->conn, r->data->control_command.word,
                           r->data->control_command.data, r->data->control_command.size, &detail);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        if (e && cut) r->delivery_failed = true;
#endif
    }
    if (!left_ms(q->deadline))
        e = XIAOTAI_ERR_TIMEOUT;
    if (e && !(domain && (e == XIAOTAI_ERR_BUSY || e == XIAOTAI_ERR_INVALID_ARG)) &&
        e != XIAOTAI_ERR_NOT_SUPPORTED && e != XIAOTAI_ERR_INVALID_STATE &&
        e != XIAOTAI_ERR_NO_MEM && e != XIAOTAI_ERR_TIMEOUT)
        e = XIAOTAI_FAIL;
    if (q->op == AUDIO) {
        xiaotai_critical_enter(&r->lock);
        if (q->on && e == XIAOTAI_OK) {
            r->down_audio_stream = q->stream;
            r->down_audio_explicit = true;
            r->down_audio_subscribed = true;
        } else if (q->on && !r->down_audio_subscribed) {
            r->down_audio_explicit = true;
            r->down_audio_subscribed = false;
        } else if (!q->on && (!r->down_audio_explicit || r->down_audio_stream == q->stream)) {
            r->down_audio_explicit = true;
            r->down_audio_subscribed = false;
            r->down_audio_stream = q->stream;
        }
        xiaotai_critical_exit(&r->lock);
    }
    if (q->op == AUDIO || q->op == VIDEO)
        XIAOTAI_LOGI("rtc", "subscribe stream_id=%u on=%d err=%d", (unsigned)q->stream, q->on, (int)e);
    complete(r, q, e);
}

static xiaotai_err_t wait_control(Run *r)
{
    Request *q = &r->control;
    for (;;) {
        const bool expired = !left_ms(q->deadline);
        const bool stop = stopping(r);
        xiaotai_critical_enter(&r->lock);
        const int state = q->state;
        if (state == COMPLETE) {
            xiaotai_err_t e = q->result;
            q->state = FREE;
            xiaotai_critical_exit(&r->lock);
            wake(r);
            return e;
        }
        if (state == QUEUED && (expired || stop)) {
            q->state = BUILDING;
            xiaotai_critical_exit(&r->lock);
            release_request(r, q);
            req_state_set(r, FREE);
            return expired ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_INVALID_STATE;
        }
        if (state == EXECUTING && expired) {
            q->state = ABANDONED;
            xiaotai_critical_exit(&r->lock);
            return XIAOTAI_ERR_TIMEOUT;
        }
        xiaotai_critical_exit(&r->lock);
        /* Completion can race timeout or a stale signal. The state under
         * lock is authoritative and a wake never extends this request. */
        const uint32_t remaining = left_ms(q->deadline);
        if (remaining) (void)xiaotai_signal_take(&r->control_done, remaining);
    }
}

static xiaotai_err_t control(Session *s, uint64_t gen, enum Operation op, uint8_t stream, bool on,
                              uint32_t word, const uint8_t *data, size_t size)
{
    if (!s || !gen || (size && !data))
        return XIAOTAI_ERR_INVALID_ARG;
    if (size > XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX)
        return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->generation != gen || run_is_done(r))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    if (stopping(r) || xiaotai_task_is_current(&r->task))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_BUSY);
    if (run_phase_get(r) != CONNECTED)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    Request *q = &r->control;
    if (!req_state_cas(r, FREE, BUILDING))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_BUSY);
    q->deadline = after_ms(s->data->opts.http_ms);
    q->op = op;
    q->stream = stream;
    q->on = on;
    if (op == AUDIO) {
        xiaotai_critical_enter(&r->lock);
        if (!on && (!r->down_audio_explicit || r->down_audio_stream == stream)) {
            r->down_audio_subscribed = false;
        }
        r->down_audio_explicit = true;
        xiaotai_critical_exit(&r->lock);
    }
    r->data->control_command.word = word;
    r->data->control_command.size = (uint16_t)size;
    if (size)
        memcpy(r->data->control_command.data, data, size);
    req_state_set(r, QUEUED);
    return cloud_leave(s, BUSINESS, wait_control(r));
}

xiaotai_err_t xiaotai_cloud_service_rtc_subscribe_audio(Session *s, uint64_t gen, uint8_t stream, bool on)
{
    return control(s, gen, AUDIO, stream, on, 0, NULL, 0);
}
xiaotai_err_t xiaotai_cloud_service_rtc_subscribe_video(Session *s, uint64_t gen, uint8_t stream, bool on)
{
    return control(s, gen, VIDEO, stream, on, 0, NULL, 0);
}
xiaotai_err_t xiaotai_cloud_service_rtc_request_key(Session *s, uint64_t gen, uint8_t stream)
{
    return control(s, gen, KEY, stream, false, 0, NULL, 0);
}
xiaotai_err_t xiaotai_cloud_service_rtc_send_command(Session *s, uint64_t gen, uint32_t word,
                                                     const uint8_t *data, size_t size)
{
    return control(s, gen, COMMAND, 0, false, word, data, size);
}

xiaotai_err_t xiaotai_cloud_service_rtc_send(Session *s, const Action *a)
{
    if (!s || !a || !a->generation || a->action < RTC(CONFIRM_CALL) || a->action > RTC(LEAVE_ROOM))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = field(a->room_id, sizeof a->room_id, a->action == RTC(CONFIRM_CALL));
    if (e) return e;
    const bool correlated = a->action == RTC(JOIN_ROOM) || a->action == RTC(SET_MIC);
    if (correlated != (a->request_id != 0) || (a->speaking && a->action != RTC(SET_MIC)) ||
        (*a->room_id && a->action != RTC(CONFIRM_CALL)))
        return XIAOTAI_ERR_INVALID_ARG;
    return control(s, a->generation, DOMAIN, 0, false, 0, (const uint8_t *)a, sizeof *a);
}

xiaotai_err_t xiaotai_cloud_service_room_rtc_join(Session *s, uint64_t gen)
{
    return control(s, gen, JOIN_ROOM, 0, false, 0, NULL, 0);
}
xiaotai_err_t xiaotai_cloud_service_room_rtc_mic(Session *s, uint64_t gen, bool on)
{
    return control(s, gen, MIC, 0, on, 0, NULL, 0);
}
xiaotai_err_t xiaotai_cloud_service_room_rtc_leave(Session *s, uint64_t gen)
{
    return control(s, gen, LEAVE_ROOM, 0, false, 0, NULL, 0);
}

xiaotai_err_t xiaotai_cloud_service_room_member_read(Session *s, uint64_t gen, uint64_t revision, uint16_t index,
                                                     xiaotai_cloud_service_room_member *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_room_member){.revision = 0};
    if (!gen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e) return e;
    Run *r = s->rtc;
    if (!r || r->generation != gen || run_phase_get(r) != CONNECTED || stopping(r))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (!r->roster)
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        Roster *book = r->roster;
        xiaotai_critical_enter(&r->lock);
        unsigned slot = r->roster_published;
        if (slot < 3U)
            r->roster_pinned = slot;
        xiaotai_critical_exit(&r->lock);
        if (slot >= 3U) return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
        const Members *m = &book->slots[slot];
        if (revision && revision != m->revision)
            e = XIAOTAI_ERR_INVALID_STATE;
        else if (index >= m->count)
            e = XIAOTAI_ERR_NOT_FOUND;
        else {
            const Participant *p = &m->items[index];
            out->revision = m->revision;
            out->count = m->count;
            strcpy(out->name, p->name);
            out->speaking = p->speaking;
        }
        xiaotai_critical_enter(&r->lock);
        r->roster_pinned = 3U;
        xiaotai_critical_exit(&r->lock);
    }
    return cloud_leave(s, BUSINESS, e);
}

static void publish_signal(Run *r, Signal signal)
{
    signal.generation = r->generation;
    if (xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &signal, sizeof signal))
        r->delivery_failed = true;
}

static void call_signal(Run *r, const uint8_t *data, size_t size)
{
    Signal signal = {.kind = RTC(CALL_CONFIRMED)};
    if (r->device || r->mode == RTC(LISTEN)) {
        xiaotai_json_doc_t doc;
        xiaotai_json_token_t tokens[48];
        size_t n;
        if (xiaotai_json_parse((const char *)data, size, tokens, 48, &n, &doc) ||
            !read_room(&doc, xiaotai_json_get(&doc, 0, "room_id"), signal.room_id)) return;
        if (*r->data->room && strcmp(signal.room_id, r->data->room))
            signal.result = XIAOTAI_ERR_INVALID_RESPONSE;
    } else if (!r->invitation) return;
    publish_signal(r, signal);
}

static void room_signal(Run *r, const uint8_t *data, size_t size)
{
    xiaotai_json_doc_t doc;
    xiaotai_json_token_t tokens[192];
    size_t n;
    if (xiaotai_json_parse((const char *)data, size, tokens, 192, &n, &doc)) return;
    int method = xiaotai_json_get(&doc, 0, "method"), params = xiaotai_json_get(&doc, 0, "params");
    Roster *book = r->roster;
    if (method < 0) {
        Signal signal = room_response(&book->requests, &doc, r->data->room);
        if (signal.kind == RTC(JOIN_RESULT)) r->joined = !signal.result;
        if (signal.kind) publish_signal(r, signal);
        return;
    }
    if (!matches_room(&doc, params, r->data->room)) return;
    xiaotai_critical_enter(&r->lock);
    unsigned current = r->roster_published, pinned = r->roster_pinned;
    xiaotai_critical_exit(&r->lock);
    if (current >= 3U) return;
    unsigned slot = 0;
    while (slot == current || slot == pinned)
        ++slot;
    const Members *before = &book->slots[current];
    Members *next = &book->slots[slot];
    if (!decode_members(book, &doc, method, params, before, next)) return;
    xiaotai_critical_enter(&r->lock);
    r->roster_published = slot;
    pinned = r->roster_pinned;
    xiaotai_critical_exit(&r->lock);
    /* After a large drop, retire oversized spare buffers. New readers can
     * only pin slot; a pre-existing reader was sampled at publication. */
    for (unsigned i = 0; i < 3; ++i)
        if (i != slot && i != pinned && book->slots[i].capacity > 2 * next->count)
            release_members(&book->slots[i]);
    publish_signal(r, (Signal){.kind = RTC(MEMBERS_CHANGED)});
}

static bool current(Run *r, xiaotai_rtc_conn_t conn)
{
    return conn && conn == r->conn && !r->delivery_failed && !r->ended && !r->stopped && !r->expired && !stopping(r);
}

static xiaotai_err_t emit_command(Run *r, uint32_t word, const uint8_t *data, uint16_t size)
{
    Command command = {.generation = r->generation, .word = word, .size = size};
    if (size) memcpy(command.data, data, size);
    return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, NULL, &command, sizeof command);
}

static void post(Run *r, bool key, uint8_t stream, uint32_t word, const uint8_t *data, uint16_t size)
{
    xiaotai_err_t e;
    if (key) {
        const Key request = {r->generation, stream};
        e = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, NULL, &request, sizeof request);
    } else {
        if (word == ROOM_WORD && r->roster && *r->data->room) room_signal(r, data, size);
        if (word == CALL_WORD) call_signal(r, data, size);
        e = emit_command(r, word, data, size);
    }
    if (e) r->delivery_failed = true;
}

static void release_early(Notification *n)
{
    if (n->data) {
        erase(n->data, n->size);
        xiaotai_mem_free(n->data);
    }
    *n = (Notification){.data = NULL};
}

/* Only the owner holds these copies, between an inline upcall and CONNECTED.
 * A final batch may already be closed when its prefix must be delivered. */
static void flush_early(Run *r, bool final)
{
    for (unsigned i = 0; i < r->count; ++i) {
        Notification *n = &r->data->early[i];
        if (!r->delivery_failed && (final || !stopping(r)))
            post(r, n->key, n->stream, n->word, n->data, n->size);
        release_early(n);
    }
    r->count = 0;
}

static void notify(Run *r, xiaotai_rtc_conn_t conn, bool key, uint8_t stream, uint32_t word,
                   const uint8_t *data, size_t size)
{
    if (!current(r, conn))
        return;
    if ((size && !data) || size > XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX ||
        r->count == sizeof r->data->early / sizeof *r->data->early) {
        r->delivery_failed = true;
        return;
    }
    if (run_phase_get(r) == CONNECTED) {
        post(r, key, stream, word, data, (uint16_t)size);
        return;
    }
    uint8_t *copy = NULL;
    if (size) {
        copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size);
        if (!copy) {
            r->delivery_failed = true;
            return;
        }
        memcpy(copy, data, size);
    }
    r->data->early[r->count++] = (Notification){copy, word, (uint16_t)size, stream, key};
}

static void on_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    Run *r = ctx;
    /* A backend can publish a connection and its first batch from the same
     * call. Stage that batch, but expose no events before CONNECTED. */
    const int phase = run_phase_get(r);
    if ((phase == DIALING || phase == CONNECTED) && current(r, conn) && r->turn &&
        size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX) {
        bool fence;
        if (!turn_note(r->turn, word, data, size, &fence)) return;
        if (fence) {
            r->begin_pending = true;
            r->begin_queued = false;
            r->begin_deadline = after_ms(3000);
        }
    }
#endif
    notify(ctx, conn, false, 0, word, data, size);
}
static void on_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    notify(ctx, conn, true, stream, 0, NULL, 0);
}

/* One RTC backend, no context argument on a frame sink. Pin under g_lock
 * before reading the active pointer; closing the high bit drains producers. */
#define BLOCK_FRAME (1u << 31)
static unsigned pins = BLOCK_FRAME;
static Run *active;

#define LIVE_BLOCK (1u << 31)
typedef void (*live_notify_fn)(void);
static unsigned live_pins = LIVE_BLOCK;
static Run *live_run;
static live_notify_fn live_notify;

static void frame_publish(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    active = r;
    pins = 0u;
    xiaotai_critical_exit(&g_lock);
}

static Run *frame_pin(void)
{
    g_lock_ensure();
    Run *r = NULL;
    xiaotai_critical_enter(&g_lock);
    if (!(pins & BLOCK_FRAME)) {
        ++pins;
        r = active;
    }
    xiaotai_critical_exit(&g_lock);
    return r;
}

static void frame_unpin(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    Run *last = --pins == BLOCK_FRAME ? active : NULL;
    xiaotai_critical_exit(&g_lock);
    if (last) xiaotai_signal_give(&last->pins_drained);
}

static void frame_seal(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    pins |= BLOCK_FRAME;
    const bool join = pins != BLOCK_FRAME;
    xiaotai_critical_exit(&g_lock);
    if (join) (void)xiaotai_signal_take(&r->pins_drained, XIAOTAI_WAIT_FOREVER);
    xiaotai_critical_enter(&g_lock);
    active = NULL;
    xiaotai_critical_exit(&g_lock);
}

static void live_notify_call(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_notify_fn fn = live_notify;
    xiaotai_critical_exit(&g_lock);
    if (fn)
        fn();
}

static Run *live_pin(void)
{
    g_lock_ensure();
    Run *r = NULL;
    xiaotai_critical_enter(&g_lock);
    if (!(live_pins & LIVE_BLOCK)) {
        ++live_pins;
        r = live_run;
    }
    xiaotai_critical_exit(&g_lock);
    return r;
}

static void live_unpin(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    Run *last = --live_pins == LIVE_BLOCK ? live_run : NULL;
    xiaotai_critical_exit(&g_lock);
    if (last) xiaotai_signal_give(&last->pins_drained);
}

static void live_publish(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_run = r;
    live_pins = 0u;
    xiaotai_critical_exit(&g_lock);
}

static void live_unpublish(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_pins |= LIVE_BLOCK;
    const bool join = live_pins != LIVE_BLOCK;
    xiaotai_critical_exit(&g_lock);
    if (join) (void)xiaotai_signal_take(&r->pins_drained, XIAOTAI_WAIT_FOREVER);
    xiaotai_critical_enter(&g_lock);
    live_run = NULL;
    xiaotai_critical_exit(&g_lock);
}

bool cloud_rtc_live_is_owner_thread(void)
{
    Run *r = live_pin();
    if (!r)
        return false;
    xiaotai_critical_enter(&r->lock);
    const bool ready = r->owner_ready;
    xiaotai_critical_exit(&r->lock);
    bool is_owner = ready && xiaotai_task_is_current(&r->owner_task);
    live_unpin();
    return is_owner;
}

bool cloud_rtc_live_is_connected(uint64_t generation)
{
    if (!generation)
        return false;
    Run *r = live_pin();
    if (!r)
        return false;
    xiaotai_critical_enter(&r->lock);
    const bool ok = !r->cancel && r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
    xiaotai_critical_exit(&r->lock);
    bool connected = r->generation == generation && ok && !session_draining(r->session);
    live_unpin();
    return connected;
}

bool cloud_rtc_live_is_stopping(uint64_t generation)
{
    if (!generation)
        return true;
    Run *r = live_pin();
    if (!r)
        return true;
    xiaotai_critical_enter(&r->lock);
    const bool stop_flags = r->bridge_state == BRIDGE_CLOSED || r->cancel || r->done;
    xiaotai_critical_exit(&r->lock);
    bool stop = r->generation != generation || stop_flags || session_draining(r->session);
    live_unpin();
    return stop;
}

xiaotai_err_t cloud_rtc_live_bind(uint64_t generation,
                                  const xiaotai_cloud_media_bridge_options *options,
                                  xiaotai_frame_sink_t *out_uplink)
{
    if (out_uplink)
        *out_uplink = NULL;
    if (!generation || !options || !out_uplink)
        return XIAOTAI_ERR_INVALID_ARG;
    Run *r = live_pin();
    if (!r)
        return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_critical_enter(&r->lock);
    const bool ready = r->owner_ready;
    const bool done = r->done;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = r->live_formats;
#endif
    xiaotai_critical_exit(&r->lock);
    xiaotai_err_t e;
    if (ready && xiaotai_task_is_current(&r->owner_task))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (r->generation != generation || done)
        e = XIAOTAI_ERR_INVALID_STATE;
    else
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        e = xiaotai_cloud_media_bridge_bind_audio_profile(r->session, generation, options, formats, out_uplink);
#else
        e = xiaotai_cloud_media_bridge_bind(r->session, generation, options, out_uplink);
#endif
    live_unpin();
    return e;
}

void cloud_rtc_live_set_notify(void (*notify)(void))
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_notify = notify;
    xiaotai_critical_exit(&g_lock);
}

static bool valid_video(const Frame *f)
{
    if (f->format == XIAOTAI_FRAME_MJPEG)
        return f->key && f->size >= 4 && f->data[0] == 0xff && f->data[1] == 0xd8 &&
               f->data[f->size - 2] == 0xff && f->data[f->size - 1] == 0xd9;
    if (f->format != XIAOTAI_FRAME_H264)
        return false;
    /* Inspect Annex B framing only. An IDR without both parameter sets
     * cannot be the first picture after loss. */
    bool sps = false, pps = false, idr = false, delta = false, start = false;
    size_t zeros = 0;
    for (size_t i = 0; i < f->size; i++) {
        uint8_t byte = f->data[i];
        if (!byte) {
            zeros++;
            continue;
        }
        if (byte == 1 && zeros >= 2) {
            if (++i == f->size || (f->data[i] & 128))
                return false;
            start = true;
            unsigned nal = f->data[i] & 31;
            if (!nal || nal >= 24)
                return false;
            if (nal == 7)
                sps = true;
            if (nal == 8)
                pps = true;
            if (nal == 5) {
                if (!sps || !pps)
                    return false;
                idr = true;
            }
            if (nal == 1)
                delta = true;
        } else if (!start)
            return false;
        zeros = 0;
    }
    return f->key ? idr && !delta : delta && !idr;
}

/* Only a successfully accepted H.264 IDR with parameter sets (valid_video)
 * can start or restore a prediction chain. JPEG pictures are independent. */
static void video_result(bool *need_key, const Frame *f, Result result)
{
    if (result != XIAOTAI_FRAME_OK || f->format != XIAOTAI_FRAME_H264)
        *need_key = true;
    else if (f->key)
        *need_key = false;
}

static Result enqueue(Run *r, Lane *lane, const Frame *f)
{
    bool audio = lane == &r->audio;
    if (!audio) {
        if (!valid_video(f))
            return XIAOTAI_FRAME_INVALID;
        xiaotai_critical_enter(&r->lock);
        const bool need_key = lane->need_key;
        const bool full = lane->full;
        xiaotai_critical_exit(&r->lock);
        if (full || (need_key && !f->key))
            return XIAOTAI_FRAME_AGAIN;
    } else if (lane_is_full(r, lane))
        return XIAOTAI_FRAME_AGAIN;
    uint8_t *copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, f->size);
    if (!copy)
        return XIAOTAI_FRAME_FAILED;
    memcpy(copy, f->data, f->size);
    if (stopping(r)) {
        xiaotai_mem_free(copy);
        return XIAOTAI_FRAME_INACTIVE;
    }
    lane->frame = (xiaotai_rtc_frame_t){
        .media = audio ? XIAOTAI_RTC_MEDIA_AUDIO : XIAOTAI_RTC_MEDIA_VIDEO,
        .stream = audio ? r->bridge.audio_stream : r->bridge.video_stream,
        .key = f->key, .timestamp_ms = f->timestamp_ms,
        .codec = audio ? cloud_audio_codec(r->formats.up) :
                 f->format == XIAOTAI_FRAME_H264 ? XIAOTAI_RTC_VIDEO_H264 : XIAOTAI_RTC_VIDEO_MJPEG};
    lane->data = copy;
    lane->size = f->size;
    return XIAOTAI_FRAME_OK;
}

static Result uplink(uint64_t generation, const Frame *f)
{
    if (!generation || !f || !f->data || !f->size || f->size > UINT32_MAX ||
        (f->format == XIAOTAI_FRAME_PCMA && (f->key || f->size != XIAOTAI_PCMA_UP_BYTES)))
        return XIAOTAI_FRAME_INVALID;
    Run *r = frame_pin();
    if (!r)
        return XIAOTAI_FRAME_INACTIVE;
    Result result = XIAOTAI_FRAME_INACTIVE;
    xiaotai_critical_enter(&r->lock);
    const bool ready = !r->cancel && r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
    xiaotai_critical_exit(&r->lock);
    if (generation == r->generation && ready && !session_draining(r->session) &&
        !xiaotai_task_is_current(&r->task)) {
        Lane *lane = f->format == XIAOTAI_FRAME_H264 || f->format == XIAOTAI_FRAME_MJPEG ? &r->video : &r->audio;
        if (lane == &r->audio && !cloud_audio_up(r->formats.up, f))
            result = XIAOTAI_FRAME_INVALID;
        else if (!lane_try_produce(r, lane))
            result = XIAOTAI_FRAME_AGAIN;
        else {
            result = enqueue(r, lane, f);
            /* Publish the prediction state and payload together. The owner
             * can now rearm a dropped IDR without waiting for a producer. */
            xiaotai_critical_enter(&r->lock);
            if (lane == &r->video)
                video_result(&lane->need_key, f, result);
            if (result == XIAOTAI_FRAME_OK) lane->full = true;
            lane->producing = false;
            xiaotai_critical_exit(&r->lock);
            if (result == XIAOTAI_FRAME_OK) wake(r);
        }
    }
    frame_unpin();
    return result;
}

xiaotai_err_t xiaotai_cloud_media_bridge_bind(Session *s, uint64_t gen, const Options *opt,
                                              xiaotai_frame_sink_t *out)
{
    const xiaotai_media_audio_pair_t formats = {.up = XIAOTAI_AUDIO_UP_PCMA_8K, .down = XIAOTAI_AUDIO_DOWN_PCMA_8K};
    return xiaotai_cloud_media_bridge_bind_audio_profile(s, gen, opt, formats, out);
}

xiaotai_err_t xiaotai_cloud_media_bridge_bind_audio_profile(
    Session *s, uint64_t gen, const Options *opt, xiaotai_media_audio_pair_t formats,
    xiaotai_frame_sink_t *out)
{
    if (out)
        *out = NULL;
    if (!out || !opt || !gen ||
        cloud_audio_check(formats, (CloudAudioCaps){.fixed = false}, false) == XIAOTAI_ERR_INVALID_ARG)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->generation != gen || run_is_done(r))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (stopping(r) || xiaotai_task_is_current(&r->task))
        e = XIAOTAI_ERR_BUSY;
    else if (run_bridge_get(r) != BRIDGE_OPEN)
        e = stopping(r) ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
    else {
#ifdef CLOUD_INTERLEAVING_TEST
        extern void cloud_test_bind_window(void);
        cloud_test_bind_window();
#endif
        e = session_draining(s) ? XIAOTAI_ERR_BUSY : bind_bridge(r, opt, formats);
        if (!e)
            *out = uplink;
    }
    return cloud_leave(s, BUSINESS, e);
}

static void on_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media,
                            uint8_t stream, bool remote, bool on)
{
    Run *r = ctx;
    if (!current(r, conn))
        return;
    if (media == XIAOTAI_RTC_MEDIA_AUDIO) {
        XIAOTAI_LOGI("rtc", "audio subscription stream_id=%u remote=%d on=%d", (unsigned)stream, remote, on);
        if (remote) {
            if (on) {
                const bool resumed = r->remote_audio_sub_seen && !r->remote_audio_subscribed;
                r->remote_audio_sub_seen = true;
                r->remote_audio_subscribed = true;
                r->remote_audio_stream = stream;
                r->remote_audio_mismatch_warned = false;
                xiaotai_critical_enter(&r->lock);
                const bool bound = r->bridge_state == BRIDGE_BOUND;
                const uint8_t tx_stream = r->bridge.audio_stream;
                xiaotai_critical_exit(&r->lock);
                if (bound && stream != tx_stream) {
                    r->remote_audio_mismatch_warned = true;
                    XIAOTAI_LOGW("rtc", "remote audio subscription stream mismatch: remote=%u tx=%u",
                                 (unsigned)stream, (unsigned)tx_stream);
                }
                if (resumed) {
                    XIAOTAI_LOGI("rtc", "remote audio uplink resumed stream_id=%u", (unsigned)stream);
                }
            } else if (!r->remote_audio_sub_seen || r->remote_audio_stream == stream) {
                r->remote_audio_sub_seen = true;
                r->remote_audio_subscribed = false;
                r->remote_audio_stream = stream;
            }
        }
        return;
    }
    if (media == XIAOTAI_RTC_MEDIA_VIDEO) {
        XIAOTAI_LOGI("rtc", "video subscription stream_id=%u remote=%d on=%d", (unsigned)stream, remote, on);
        if (remote && on)
            notify(ctx, conn, true, stream, 0, NULL, 0);
    }
}

static void on_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *wire,
                     const uint8_t *data, size_t size)
{
    Run *r = ctx;
    if (!current(r, conn) || !wire)
        return;
    xiaotai_critical_enter(&r->lock);
    const bool bound = r->bridge_state == BRIDGE_BOUND;
    const bool ready = bound && r->phase == CONNECTED;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const bool can_stage = r->phase == DIALING || r->phase == CONNECTED;
    const xiaotai_audio_downlink_t down = bound ? r->formats.down : r->live_formats.down;
#endif
    const bool audio_explicit = r->down_audio_explicit;
    const bool audio_sub = r->down_audio_subscribed;
    const uint8_t exp_stream = audio_explicit ? (uint8_t)r->down_audio_stream
                                              : r->bridge.audio_stream;
    xiaotai_critical_exit(&r->lock);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO && can_stage && r->turn) {
        CloudTurn *t = r->turn;
        if (t->closed || t->wait_begin || (audio_explicit && !audio_sub) ||
            wire->stream != (audio_explicit || bound ? exp_stream : 1U)) return;
        Frame early = {.data = data, .size = size, .timestamp_ms = wire->timestamp_ms, .key = wire->key};
        if (!cloud_audio_down(down, wire->codec, &early)) return;
        if (!ready || r->begin_pending || t->count || !t->admitted) {
            turn_hold(t, &early, wire->stream, wire->codec);
            return;
        }
    }
#endif
    if (!ready || !r->bridge.downlink)
        return;
    Frame f = {.data = data, .size = size, .timestamp_ms = wire->timestamp_ms, .key = wire->key};
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO) {
        /* In RTC_LISTEN (live_view), a Web/H5 publisher's stream_id is independent of the
         * locally subscribed stream_id, so any audio stream passes once subscribed.
         * In RTC_DIAL (WeChat VoIP / AI / room / device call), keep exact stream matching. */
        const bool audio_match = audio_explicit
            ? (audio_sub && (r->mode == RTC(LISTEN) || wire->stream == exp_stream))
            : (wire->stream == exp_stream);
        if (!audio_match || !cloud_audio_down(r->formats.down, wire->codec, &f)) {
            const uint32_t n = ++r->audio_rx_dropped;
            if (n <= 3U || (n % 100U) == 0U) {
                XIAOTAI_LOGW("rtc",
                             "audio rx drop count=%u mode=%d stream=%u explicit=%d sub=%d exp_stream=%u size=%u codec=%u key=%d",
                             (unsigned)n, (int)r->mode, (unsigned)wire->stream, (int)audio_explicit,
                             (int)audio_sub, (unsigned)exp_stream, (unsigned)size,
                             (unsigned)wire->codec, (int)wire->key);
            }
            return;
        }
        if (!r->audio_received) {
            r->audio_received = true;
            XIAOTAI_LOGI("rtc", "first audio rx stream_id=%u bytes=%u", (unsigned)wire->stream, (unsigned)size);
        }
        r->bridge.downlink(r->generation, &f);
    } else if (wire->media == XIAOTAI_RTC_MEDIA_VIDEO && wire->stream == r->bridge.video_stream) {
        if (!data || !size || (r->down_need_key && !wire->key) ||
            (wire->codec != XIAOTAI_RTC_VIDEO_H264 && wire->codec != XIAOTAI_RTC_VIDEO_MJPEG)) {
            r->down_need_key = true;
            return;
        }
        f.format = wire->codec == XIAOTAI_RTC_VIDEO_H264 ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG;
        Result result = valid_video(&f) ? r->bridge.downlink(r->generation, &f) : XIAOTAI_FRAME_INVALID;
        video_result(&r->down_need_key, &f, result);
    }
}

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
/* Command events and xiaotai_run use the same FIFO. This marker passes
 * only after the business owner has processed the matching interrupt
 * and BEGIN. A late job cannot touch a retired Run or open a newer turn. */
static void begin_processed(void *ctx)
{
    Run *r = live_pin();
    if (!r) return;
    xiaotai_critical_enter(&r->lock);
    bool match = r->begin_ticket == (uintptr_t)ctx;
    if (match) r->begin_ticket = 0;
    xiaotai_critical_exit(&r->lock);
    if (match) wake(r);
    live_unpin();
}

static void deliver_turn(Run *r)
{
    CloudTurn *t = r->turn;
    if (r->begin_pending) {
        if (!r->begin_queued) {
            static uintptr_t serial; /* one RTC owner */
            if (!++serial) ++serial;
            xiaotai_critical_enter(&r->lock);
            r->begin_ticket = serial;
            xiaotai_critical_exit(&r->lock);
            r->begin_queued = xiaotai_run(begin_processed, (void *)serial) == XIAOTAI_OK;
        }
        xiaotai_critical_enter(&r->lock);
        r->begin_pending = !r->begin_queued || r->begin_ticket != 0;
        xiaotai_critical_exit(&r->lock);
        if (r->begin_pending) {
            if (!left_ms(r->begin_deadline)) r->delivery_failed = true;
            return;
        }
    }
    if (t->count) {
        xiaotai_critical_enter(&r->lock);
        bool ready = r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
        const bool subscribed = !r->down_audio_explicit || r->down_audio_subscribed;
        const uint8_t stream = r->down_audio_explicit ? (uint8_t)r->down_audio_stream : r->bridge.audio_stream;
        xiaotai_critical_exit(&r->lock);
        if (!ready) return;
        turn_submit(t, r->generation, subscribed ? r->bridge.downlink : NULL,
                    xiaotai_time_us(), stream, r->formats.down);
    }
    if (!t->count && t->end_size) {
        notify(r, r->conn, false, 0, t->end_word, t->end_data, t->end_size);
        erase(t->end_data, t->end_size);
        t->end_size = 0;
    }
}
#endif

static void discard(Run *r, Lane *lane)
{
    if (lane_is_full(r, lane)) {
        xiaotai_mem_free(lane->data);
        lane->data = NULL;
        lane_set_full(r, lane, false);
    }
}

static void transmit(Run *r, xiaotai_rtc_backend_t b, Lane *lane)
{
    if (!lane_is_full(r, lane) || !current(r, r->conn))
        return;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    if (r->turn && r->turn->closed) {
        discard(r, lane);
        return;
    }
#endif
    if (lane == &r->audio) {
        if (r->remote_audio_sub_seen && r->remote_audio_subscribed &&
            r->remote_audio_stream != lane->frame.stream && !r->remote_audio_mismatch_warned) {
            r->remote_audio_mismatch_warned = true;
            XIAOTAI_LOGW("rtc", "remote audio subscription stream mismatch: remote=%u tx=%u",
                         (unsigned)r->remote_audio_stream, (unsigned)lane->frame.stream);
        }
        /* In live_view (RTC_LISTEN), pause uplink audio if the peer explicitly
         * unsubscribed our uplink audio stream, and resume automatically on
         * re-subscribe; preserve immediate streaming until a remote sub arrives. */
        if (r->mode == RTC(LISTEN) && r->remote_audio_sub_seen && !r->remote_audio_subscribed &&
            r->remote_audio_stream == lane->frame.stream) {
            discard(r, lane);
            live_notify_call();
            return;
        }
    }
    int detail = 0;
    xiaotai_err_t err = b.ops->send ? b.ops->send(b.self, r->conn, &lane->frame, lane->data, lane->size, &detail)
                                     : XIAOTAI_ERR_NOT_SUPPORTED;
    if (lane->frame.media == XIAOTAI_RTC_MEDIA_AUDIO && !r->audio_sent) {
        r->audio_sent = true;
        XIAOTAI_LOGI("rtc", "first audio tx stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
    }
    if (lane == &r->audio) {
        if (err == XIAOTAI_OK) ++r->tx_audio_ok;
        else ++r->tx_audio_err;
        r->tx_audio_last_sdk = detail;
        const int64_t now = xiaotai_time_us();
        if (!r->next_audio_tx_summary) r->next_audio_tx_summary = now + 2000000LL;
        if (now >= r->next_audio_tx_summary) {
            r->next_audio_tx_summary = now + 2000000LL;
            XIAOTAI_LOGD("rtc",
                         "audio tx summary stream_id=%u tx_audio_ok=%u tx_audio_err=%u last_sdk=%d "
                         "remote_audio_sub=%d remote_stream=%u",
                         (unsigned)lane->frame.stream, (unsigned)r->tx_audio_ok, (unsigned)r->tx_audio_err,
                         r->tx_audio_last_sdk, r->remote_audio_subscribed ? 1 : 0,
                         (unsigned)r->remote_audio_stream);
            r->tx_audio_ok = 0;
            r->tx_audio_err = 0;
        }
    }
    if (lane == &r->video && !r->video_attempted) {
        r->video_attempted = true;
        XIAOTAI_LOGI("rtc", "first video tx rtc=%llu stream_id=%u bytes=%u sdk=%d err=%d",
                     (unsigned long long)r->generation, (unsigned)lane->frame.stream,
                     (unsigned)lane->size, detail, (int)err);
    }
    /* Subscription may lag connection. Drop this frame without stalling the next one. */
    const bool transient = err == XIAOTAI_ERR_BUSY || err == XIAOTAI_ERR_TIMEOUT;
    if (transient && lane->frame.codec == XIAOTAI_RTC_VIDEO_H264) {
        xiaotai_critical_enter(&r->lock);
        lane->need_key = true;
        xiaotai_critical_exit(&r->lock);
    }
    int64_t *warning = lane == &r->video ? &r->next_video_warning : &r->next_send_warning;
    if (err && (!transient || !current(r, r->conn))) {
        XIAOTAI_LOGW("rtc", "send stopped stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
        r->delivery_failed = true;
    } else if (err && xiaotai_time_us() >= *warning) {
        *warning = after_ms(1000);
        XIAOTAI_LOGW("rtc", "frame dropped stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
    }
    discard(r, lane);
    live_notify_call();
}

static void seal(Run *r)
{
    run_bridge_set(r, BRIDGE_CLOSED);
    live_notify_call();
    frame_seal(r);
    discard(r, &r->audio);
    discard(r, &r->video);
    /* Wait for a worker copying, revoking or collecting a command. No
     * transport operation can still be executing here on this owner. */
    for (;;) {
        bool took_queued = false;
        xiaotai_critical_enter(&r->lock);
        if (r->control.state == FREE) {
            r->control.state = SHUT;
            xiaotai_critical_exit(&r->lock);
            return;
        }
        if (r->control.state == QUEUED) {
            r->control.state = EXECUTING;
            took_queued = true;
        }
        xiaotai_critical_exit(&r->lock);
        if (took_queued)
            complete(r, &r->control, XIAOTAI_ERR_INVALID_STATE);
        else
            (void)xiaotai_signal_take(&r->wake, XIAOTAI_WAIT_FOREVER);
    }
}

static void system_event(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    Run *r = ctx;
    (void)detail;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) {
        if (!r->started && !left_ms(r->deadline))
            r->expired = true;
        r->started = true;
    } else {
        /* Check before clearing the handle: a timely result can precede
         * STOPPED in the very same poll, before drive advances the phase. */
        if (!r->ended && !run_is_cancelled(r)) {
            int phase = run_phase_get(r);
            if (((phase == STARTING && !r->started) || (phase == DIALING && !r->conn)) &&
                !left_ms(r->deadline))
                r->expired = true;
            r->result = XIAOTAI_FAIL;
        }
        run_bridge_set(r, BRIDGE_CLOSED);
        live_notify_call();
        r->stopped = true;
        r->conn = 0;
    }
}

static xiaotai_err_t reason_error(xiaotai_rtc_end_t reason)
{
    if (reason == XIAOTAI_RTC_END_TIMEOUT)
        return XIAOTAI_ERR_TIMEOUT;
    if (reason == XIAOTAI_RTC_END_LOCAL || reason == XIAOTAI_RTC_END_REMOTE)
        return XIAOTAI_OK;
    return XIAOTAI_FAIL;
}

static void connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason,
                      int detail)
{
    Run *r = ctx;
    (void)detail;
    if (request != 1 || r->mode != RTC(DIAL) || r->stopped || r->conn)
        return;
    /* Keep even a late handle for disconnect. Timestamp the upcall, not
     * the return of poll, which can deliver other events in the same batch. */
    if (!left_ms(r->deadline))
        r->expired = true;
    if (conn)
        r->conn = conn;
    else {
        r->ended = true;
        r->end_reason = reason;
        r->result = reason_error(reason);
    }
}

static void inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (!conn) return;
    if (r->mode == RTC(LISTEN) && !r->stopped && !r->ended && !stopping(r) && !r->conn) {
        r->conn = conn;
        return;
    }
    XIAOTAI_LOGW("rtc", "rejecting extra inbound conn=%llu mode=%d active=%llu stopped=%d ended=%d gen=%llu",
                 (unsigned long long)conn, (int)r->mode, (unsigned long long)r->conn,
                 (int)r->stopped, (int)r->ended, (unsigned long long)r->generation);
    if (r->stopped || conn == r->conn) return;
    for (unsigned i = 0; i < r->reject_count; ++i) {
        if (r->reject_conns[i] == conn) return;
    }
    if (r->reject_count < (sizeof r->reject_conns / sizeof r->reject_conns[0])) {
        r->reject_conns[r->reject_count++] = conn;
    } else {
        XIAOTAI_LOGW("rtc", "reject queue full; dropping extra inbound conn=%llu gen=%llu",
                     (unsigned long long)conn, (unsigned long long)r->generation);
    }
}

static void disconnect_rejected(Run *r, xiaotai_rtc_backend_t b)
{
    if (!b.ops || !b.ops->disconnect) {
        r->reject_count = 0;
        return;
    }
    while (r->reject_count) {
        xiaotai_rtc_conn_t extra = r->reject_conns[--r->reject_count];
        int detail = 0;
        if (extra && extra != r->conn && !r->stopped) {
            const xiaotai_err_t derr = b.ops->disconnect(b.self, extra, &detail);
            if (derr != XIAOTAI_OK) {
                XIAOTAI_LOGW("rtc", "disconnect extra inbound conn=%llu failed err=%d sdk=%d gen=%llu",
                             (unsigned long long)extra, (int)derr, detail, (unsigned long long)r->generation);
            }
        }
    }
}

static void ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    Run *r = ctx;
    (void)detail;
    if (r->conn == conn) {
        run_bridge_set(r, BRIDGE_CLOSED);
        live_notify_call();
        r->ended = true;
        r->end_reason = reason;
        r->result = reason_error(reason);
    }
}

static void closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    for (unsigned i = 0; i < r->reject_count;) {
        if (r->reject_conns[i] == conn)
            r->reject_conns[i] = r->reject_conns[--r->reject_count];
        else
            ++i;
    }
    if (r->conn == conn) {
        run_bridge_set(r, BRIDGE_CLOSED);
        live_notify_call();
        r->conn = 0;
        r->ended = true;
    }
}

static xiaotai_cloud_service_rtc_end_reason end_reason(Run *r)
{
    if (r->result == XIAOTAI_ERR_TIMEOUT) return RTC(END_TIMEOUT);
    if (r->delivery_failed) return RTC(END_FAILED);
    switch (r->end_reason) {
    case XIAOTAI_RTC_END_LOCAL: return RTC(END_LOCAL);
    case XIAOTAI_RTC_END_REMOTE: return RTC(END_REMOTE);
    case XIAOTAI_RTC_END_REFUSED: return RTC(END_REFUSED);
    case XIAOTAI_RTC_END_FAILED: return RTC(END_FAILED);
    default:
        if (r->result) return RTC(END_FAILED);
        return run_is_cancelled(r) || session_draining(r->session) ? RTC(END_LOCAL) : RTC(END_UNKNOWN);
    }
}

static xiaotai_err_t emit(Run *r, State state)
{
    xiaotai_cloud_service_rtc_event event = {
        .generation = r->generation, .state = state, .result = state == RTC(ENDED) ? r->result : XIAOTAI_OK};
    if (state == RTC(ENDED)) {
        const xiaotai_cloud_service_rtc_ended_event detail = {.event = event, .reason = end_reason(r)};
        (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, NULL, &detail, sizeof detail);
    }
    return mapped(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &event, sizeof event));
}

static void drive(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    while (!stopping(r)) {
        if (run_phase_get(r) == CONNECTED && !r->delivery_failed)
            execute(r, b);
        unsigned progress = b.ops->poll ? b.ops->poll(b.self) : 0;
        disconnect_rejected(r, b);
        if (r->expired) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (r->stopped || r->ended || stopping(r))
            break;
        int phase = run_phase_get(r);
        if (phase == STARTING && r->started) {
            /* Backend capabilities are borrowed on the owner only. Publish
             * a value snapshot before making this generation ready. */
            const CloudAudioCaps caps = cloud_audio_caps(b.ops->caps ? b.ops->caps(b.self) : NULL);
            xiaotai_critical_enter(&r->lock);
            r->audio_caps = caps;
            r->phase = READY;
            xiaotai_critical_exit(&r->lock);
            if ((r->result = emit(r, RTC(READY))))
                break;
            continue;
        }
        if (phase == PENDING) {
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP READY rtc=%llu", (unsigned long long)r->generation);
            run_phase_set(r, DIALING);
            r->deadline = after_ms(r->session->data->opts.http_ms);
            xiaotai_err_t (*dial)(void *, const char *, const char *, uint32_t, int *) =
                r->device ? b.ops->connect : b.ops->connect_service;
            xiaotai_err_t e = dial ? dial(b.self, r->data->access.peer, r->data->access.token, 1, &detail)
                                   : XIAOTAI_FAIL;
            if (e) {
                r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        if (r->conn && (phase == DIALING || (phase == READY && r->mode == RTC(LISTEN)))) {
            r->join_deadline = after_ms(10000);
            run_phase_set(r, CONNECTED);
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP CONNECTED rtc=%llu", (unsigned long long)r->generation);
            if ((r->result = emit(r, RTC(CONNECTED))))
                break;
            live_notify_call();
        } else if ((phase == STARTING || phase == DIALING) && !left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (run_phase_get(r) == CONNECTED) {
            flush_early(r, false);
            if (!r->delivery_failed)
                execute(r, b);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
            if (r->turn && current(r, r->conn)) deliver_turn(r);
#endif
            transmit(r, b, &r->audio);
            transmit(r, b, &r->video);
        }
        if (r->delivery_failed || stopping(r))
            break;
        if (!progress) (void)xiaotai_signal_take(&r->wake, 20);
    }
}

static void drain(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    bool stopping_sent = false;
    while (!r->stopped) {
        if (r->conn) {
            b.ops->disconnect(b.self, r->conn, &detail);
            r->conn = 0;
        }
        if (!stopping_sent && !r->stopped)
            stopping_sent = !b.ops->stop(b.self, &detail);
        if (!r->stopped && b.ops->poll) b.ops->poll(b.self);
        if (!r->stopped) disconnect_rejected(r, b);
        if (!r->stopped) {
            /* A re-arming poll or a rejected stop must still let producers run. */
            (void)xiaotai_signal_take(&r->wake, 20);
        }
    }
    /* The SDK callback ABI has no run identifier. As in the adapter, uninit
     * must join producers and no old callback may first enter after restart. */
    b.ops->uninit(b.self);
}

static void owner(void *arg)
{
    Run *r = arg;
    if (xiaotai_task_borrow_current(&r->owner_task) == XIAOTAI_OK) {
        xiaotai_critical_enter(&r->lock);
        r->owner_ready = true;
        xiaotai_critical_exit(&r->lock);
    }
    /* Login owns this identity copy. Login replacement and session release
     * both require done, so the owner can borrow it without taking the gate. */
    Session *s = r->session;
#ifdef XIAOTAI_CLOUD_TIRTC
    if (r->pool_frame_bytes)
        r->pool = xiaotai_mem_alloc(XIAOTAI_MEM_BULK,
                                    (size_t)CLOUD_RTC_VIDEO_POOL_SLOTS * r->pool_frame_bytes);
    if (!r->pool && r->pool_frame_bytes > CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL) {
        r->pool_frame_bytes = CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL;
        r->pool = xiaotai_mem_alloc(XIAOTAI_MEM_BULK,
                                    (size_t)CLOUD_RTC_VIDEO_POOL_SLOTS * r->pool_frame_bytes);
    }
#endif
    xiaotai_rtc_backend_t b = backend(r);
    xiaotai_rtc_start_t options = {.device_id = s->data->device,
                                   .device_secret = s->data->device_secret,
                                   .endpoint = service(s, "tirtc"),
                                   .client_id = s->data->rtc_client_id[0] ? s->data->rtc_client_id : NULL,
                                   .links = 1};
    xiaotai_rtc_upcalls_t up = {.ctx = r,
                                .on_system = system_event,
                                .on_connected = connected,
                                .on_inbound = inbound,
                                .on_closed = closed,
                                .on_frame = on_frame,
                                .on_subscription = on_subscription,
                                .on_command = on_command,
                                .on_key_request = on_key,
                                .on_ended = ended};
    int detail = 0;
    frame_publish(r);
    r->deadline = after_ms(s->data->opts.http_ms);
    xiaotai_err_t e = b.ops ? b.ops->start(b.self, &options, &up, &detail) : XIAOTAI_FAIL;
    if (e)
        r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
    else
        drive(r, b);

    /* A peer can send a final command and hang up in the very batch
     * that establishes the connection. Preserve that prefix before ENDED,
     * without reopening outbound admission for the already closed link. */
    if (r->count && !r->expired && !r->delivery_failed && (r->ended || r->stopped) &&
        !run_is_cancelled(r) && !session_draining(s)) {
        if ((run_phase_get(r) == STARTING && emit(r, RTC(READY))) || emit(r, RTC(CONNECTED)))
            r->delivery_failed = true;
        flush_early(r, true);
    }
    seal(r);
    if (r->delivery_failed)
        r->result = XIAOTAI_FAIL;
    /* Never erase the command while the caller is pinning its access. */
    for (;;) {
        xiaotai_critical_enter(&r->lock);
        const bool closed_now = r->phase != WRITING;
        if (closed_now)
            r->phase = CLOSING;
        xiaotai_critical_exit(&r->lock);
        if (closed_now)
            break;
        xiaotai_signal_take(&r->wake, 20);
    }
    emit(r, RTC(ENDED));
    if (!e)
        drain(r, b);
    if (r->invitation) {
        signal_lock(s);
        Invitation *slots[] = {&s->data->signals.incoming, &s->data->signals.outgoing};
        for (unsigned i = 0; i < 2; ++i)
            if (r->invitation_epoch == online_generation(s) && slots[i]->id == r->invitation)
                cloud_clear_invitation(slots[i]);
        signal_unlock(s);
    }
    const uint64_t closed_gen = r->generation;
    erase(&r->data->access, sizeof r->data->access);
    live_unpublish(r);
    occupied_release();
    xiaotai_critical_enter(&r->lock);
    r->done = true; /* final access; session caller reclaims */
    xiaotai_critical_exit(&r->lock);
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = closed_gen, .state = RTC(CLOSED), .result = XIAOTAI_OK,
    };
    (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &closed_ev, sizeof closed_ev);
    xiaotai_task_exit();
}

void cloud_rtc_collect(Session *s)
{
    Run *r = s->rtc;
    if (!r || !run_is_done(r))
        return;
    xiaotai_signal_deinit(&r->pins_drained);
    xiaotai_signal_deinit(&r->control_done);
    xiaotai_signal_deinit(&r->wake);
    if (r->roster) {
        for (unsigned i = 0; i < 3; ++i)
            release_members(&r->roster->slots[i]);
        xiaotai_mem_free(r->roster->requests.items);
        xiaotai_mem_free(r->roster);
    }
    xiaotai_mem_free(r->pool);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    if (r->turn) {
        erase(r->turn, sizeof *r->turn);
        xiaotai_mem_free(r->turn);
    }
#endif
    if (r->data) {
        for (unsigned i = 0; i < r->count; ++i) release_early(&r->data->early[i]);
        erase(r->data, sizeof *r->data);
        xiaotai_mem_free(r->data);
    }
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    s->rtc = NULL;
}

bool cloud_rtc_drain(Session *s)
{
    cloud_rtc_collect(s);
    if (!s->rtc)
        return true;
    xiaotai_critical_enter(&s->rtc->lock);
    s->rtc->cancel = true;
    s->rtc->bridge_state = BRIDGE_CLOSED;
    xiaotai_critical_exit(&s->rtc->lock);
    live_notify_call();
    wake(s->rtc);
    return false;
}

static xiaotai_err_t launch(Session *s, Mode mode, uint64_t generation)
{
    if (generation <= highest)
        return XIAOTAI_ERR_INVALID_STATE;
    Run *r = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *r);
    if (!r)
        return XIAOTAI_ERR_NO_MEM;
    r->data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->data);
    if (!r->data) {
        xiaotai_mem_free(r);
        return XIAOTAI_ERR_NO_MEM;
    }
    xiaotai_critical_init(&r->lock);
    r->session = s;
    r->generation = generation;
    r->mode = mode;
#ifdef XIAOTAI_CLOUD_TIRTC
    /* Snapshot under BUSINESS before publishing the run. A later profile
     * must not change the video storage borrowed by this owner. */
    const CloudNoVideo v = s->data->no_video;
    if (s->data->opts.rtc_video_rx_pool != XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DISABLED &&
        !(v.stream && v.call && v.voip))
        r->pool_frame_bytes = xiaotai_mem_has_external()
            ? CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL
            : CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL;
#endif
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    if (mode == RTC(LISTEN)) r->live_formats.down = XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS;
#endif
    r->video.need_key = r->down_need_key = true;
    r->control.state = FREE;
    r->bridge_state = BRIDGE_OPEN;
    r->phase = STARTING;
    r->roster_published = 3U;
    r->roster_pinned = 3U;
    xiaotai_err_t e = xiaotai_signal_init(&r->wake);
    if (!e) {
        e = xiaotai_signal_init(&r->control_done);
        if (e) xiaotai_signal_deinit(&r->wake);
    }
    if (!e) {
        e = xiaotai_signal_init(&r->pins_drained);
        if (e) {
            xiaotai_signal_deinit(&r->control_done);
            xiaotai_signal_deinit(&r->wake);
        }
    }
    if (!e) {
        xiaotai_task_config_t cfg = {.name = "cloud_rtc",
                                     .entry = owner,
                                     .arg = r,
                                     .stack_bytes = 12288,
                                     .stack = XIAOTAI_MEM_BULK,
                                     .priority = 4,
                                     .core = XIAOTAI_CORE_ANY};
        uint64_t previous = highest;
        uint64_t previous_last = s->last_rtc;
        highest = generation;
        s->rtc = r;
        s->last_rtc = generation;
        live_publish(r);
        e = xiaotai_task_create(&cfg, &r->task);
        if (e) {
            live_unpublish(r);
            s->rtc = NULL;
            s->last_rtc = previous_last;
            xiaotai_signal_deinit(&r->pins_drained);
            xiaotai_signal_deinit(&r->control_done);
            highest = previous;
            xiaotai_signal_deinit(&r->wake);
        }
    }
    if (e) {
        xiaotai_mem_free(r->data);
        xiaotai_mem_free(r);
        return mapped(e);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_rtc_start(Session *s, Mode mode, uint64_t generation)
{
    if (!generation || (mode != RTC(IDLE) && mode != RTC(DIAL) && mode != RTC(LISTEN)))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    cloud_rtc_collect(s);
    if (mode == RTC(IDLE)) {
        if (s->last_rtc != generation)
            e = XIAOTAI_ERR_INVALID_STATE;
        else if (!cloud_rtc_drain(s))
            e = XIAOTAI_ERR_BUSY;
    } else if (s->rtc || !occupied_try_acquire())
        e = XIAOTAI_ERR_BUSY;
    else {
        e = launch(s, mode, generation);
        if (e)
            occupied_release();
    }
    return cloud_leave(s, BUSINESS, e);
}

xiaotai_err_t xiaotai_cloud_service_rtc_connect(Session *s, uint64_t generation,
                                                xiaotai_cloud_service_access_ref ref)
{
    if (!generation)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->mode != RTC(DIAL) || generation != r->generation || run_is_cancelled(r))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    int phase = run_phase_get(r);
    if (phase == PENDING || phase == DIALING)
        e = XIAOTAI_ERR_BUSY;
    else if (phase != READY || !s->data->access.token[0] || ref.opaque[0] != s->serial ||
             ref.opaque[1] != s->access_generation ||
             !run_phase_cas(r, READY, WRITING))
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        signal_lock(s);
        bool stale = (s->voip_access_id && s->voip_access_id != s->data->signals.outgoing.id &&
                      s->voip_access_id != s->data->signals.incoming.id) ||
                     (!s->device_access && *s->data->access_room && strcmp(s->data->access_room, s->data->signals.room.id));
        signal_unlock(s);
        if (stale) {
            invalidate_access(s);
            run_phase_set(r, READY);
            return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
        }
        if (!s->device_access && *s->data->access_room) {
            r->roster = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->roster);
            if (!r->roster) {
                run_phase_set(r, READY);
                return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
            }
            xiaotai_critical_enter(&r->lock);
            r->roster_published = 0U;
            r->roster_pinned = 3U;
            xiaotai_critical_exit(&r->lock);
        }
        r->invitation = s->voip_access_id;
        r->invitation_epoch = online_generation(s);
        strcpy(r->data->room, s->data->access_room);
        r->device = s->device_access;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        /* Access distinguishes a dialled call, an invitation, a room and
         * an assistant. The latter two share stream 1. Never infer a codec
         * from that number or from the packet size. */
        xiaotai_media_audio_pair_t formats = {.up = XIAOTAI_AUDIO_UP_PCMA_8K, .down = XIAOTAI_AUDIO_DOWN_PCMA_8K};
        if (!r->invitation) {
            if (r->device)
                formats.down = XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS;
            else {
                formats.down = XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET;
                if (!r->data->room[0]) {
                    r->turn = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->turn);
                    if (!r->turn) {
                        run_phase_set(r, READY);
                        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
                    }
                    formats.up = XIAOTAI_AUDIO_UP_OPUS_16K;
                }
            }
        }
        xiaotai_critical_enter(&r->lock);
        r->live_formats = formats;
        xiaotai_critical_exit(&r->lock);
#endif
        r->data->access = s->data->access;
        invalidate_access(s);
        run_phase_set(r, PENDING);
        wake(r);
    }
    return cloud_leave(s, BUSINESS, e);
}
