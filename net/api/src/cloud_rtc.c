// SPDX-License-Identifier: MIT
#include "cloud_rtc_run.h"
#include "cloud_hw_ctrl_internal.h"
#if XIAOTAI_FEATURE_AI_TALK
#include "cloud_turn.h"
#endif
#if XIAOTAI_FEATURE_ROOM
#include "cloud_roster.h"
#else
#include "cloud_signal.h"
#endif
#if XIAOTAI_CLOUD_TIRTC
#include "xiaotai/rtc_tirtc.h"
enum {
    CLOUD_RTC_VIDEO_POOL_SLOTS = 2U,
    CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL = 65536U,
    CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL = 131072U,
};
_Static_assert(CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL <= XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX,
               "external video pool slot must fit TiRTC video frame limit");
#endif

static uint64_t highest;

static bool run_is_cancelled(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool cancel = r->cancel;
    xiaotai_critical_exit(&r->lock);
    return cancel;
}

static void run_bridge_set(Run *r, int st)
{
    xiaotai_critical_enter(&r->lock);
    r->bridge_state = st;
    xiaotai_critical_exit(&r->lock);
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

#if XIAOTAI_CLOUD_TIRTC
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
#if XIAOTAI_CLOUD_TIRTC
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
static void release_request(Run *r, Request *q)
{
#if XIAOTAI_FEATURE_WECHAT
    if (q->rejection) {
        erase(q->rejection, q->rejection_size);
        xiaotai_mem_free(q->rejection);
        q->rejection = NULL;
    }
#else
    (void)q;
#endif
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

static xiaotai_rtc_start_t start_options(Session *s)
{
    return (xiaotai_rtc_start_t){
        .device_id = s->data->device, .device_secret = s->data->device_secret,
        .endpoint = service(s, "tirtc"),
        .client_id = s->data->rtc_client_id[0] ? s->data->rtc_client_id : NULL,
        .links = 1};
}

#if XIAOTAI_FEATURE_WECHAT
#include "cloud_voip_rtc.h"
#endif

#if XIAOTAI_FEATURE_ROOM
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
    /* Capture opens before the queued MIC command. Arm on release, so
     * the first successful frame may precede the next MIC command. */
    if (!e && op == MIC && !speaking) {
        xiaotai_critical_enter(&r->lock);
        r->nodes.tx_tail = r->audio_q.count;
        xiaotai_critical_exit(&r->lock);
        if (!r->nodes.tx_tail) r->nodes.tx_seen = false;
    }
    if (!e) r->speaking = speaking;
    if (!e && !wire) {
        r->joined = op != LEAVE_ROOM;
        if (op == JOIN_ROOM) r->roster->request_pending = true;
        if (!r->joined) {
            r->data->room[0] = 0;
            xiaotai_critical_enter(&r->lock);
            r->roster_published = 3U;
            xiaotai_critical_exit(&r->lock);
        }
    }
    return e;
}
#endif

#if CLOUD_DEVICE_CALL || XIAOTAI_FEATURE_ROOM
static xiaotai_err_t domain_control(Run *r, xiaotai_rtc_backend_t b, int *detail)
{
    Command *cmd = &r->data->control_command;
    Action a;
    memcpy(&a, cmd->data, sizeof a);
#if XIAOTAI_FEATURE_WECHAT && XIAOTAI_FEATURE_VIDEO_CALL
    if (a.action == RTC(PULL_VIDEO)) {
        if (!r->invitation) return XIAOTAI_ERR_INVALID_STATE;
        if (!++r->data->pull_sequence) ++r->data->pull_sequence;
        uint32_t word = ((uint32_t)r->data->pull_sequence << 16) | PULL_WORD;
        const uint8_t enabled = 1;
        return b.ops->command(b.self, r->conn, word, &enabled, 1, detail);
    }
#endif
#if CLOUD_DEVICE_CALL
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
#endif
#if XIAOTAI_FEATURE_ROOM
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
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
#endif

static void execute(Run *r, xiaotai_rtc_backend_t b)
{
    Request *q = &r->control;
#if XIAOTAI_FEATURE_WECHAT
    if (collect_rejection(r)) return;
#endif
    if (!req_state_cas(r, QUEUED, EXECUTING))
        return;
    const bool domain = q->op == DOMAIN;
    int detail = 0;
    xiaotai_err_t e = XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_rtc_caps_t *caps = b.ops->caps ? b.ops->caps(b.self) : NULL;
    if (stopping(r) || (q->op == COMMAND && r->data->control_command.generation != r->generation))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (!left_ms(q->deadline))
        e = XIAOTAI_ERR_TIMEOUT;
#if XIAOTAI_FEATURE_WECHAT
    else if (q->op == REJECT_INVITE) {
        e = r->reply ? XIAOTAI_ERR_BUSY : submit_rejection(b, q->rejection, &r->reply);
        if (e) complete(r, q, e);
        else (void)collect_rejection(r);
        return;
    }
#endif
    else if (caps && !(q->op == KEY ? caps->key_requests : q->op == VIDEO ? caps->video : caps->services))
        e = XIAOTAI_ERR_NOT_SUPPORTED;
#if CLOUD_VIDEO
    else if (q->op == VIDEO && b.ops->subscribe_video)
        e = b.ops->subscribe_video(b.self, r->conn, q->stream, q->on, &detail);
#endif
    else if (q->op == AUDIO && b.ops->subscribe_audio)
        e = b.ops->subscribe_audio(b.self, r->conn, q->stream, q->on, &detail);
#if CLOUD_VIDEO
    else if (q->op == KEY && b.ops->request_key)
        e = b.ops->request_key(b.self, r->conn, q->stream, &detail);
#endif
#if CLOUD_DEVICE_CALL || XIAOTAI_FEATURE_ROOM
    else if (domain && b.ops->command)
        e = domain_control(r, b, &detail);
#endif
#if XIAOTAI_FEATURE_ROOM
    else if (q->op >= JOIN_ROOM && b.ops->command)
        e = room_control(r, b, &detail, q->op, q->on, 0);
#endif
    else if (q->op == COMMAND && b.ops->command) {
#if XIAOTAI_FEATURE_AI_TALK
        const Command *out = &r->data->control_command;
        const bool interrupt = r->nodes.assistant && turn_method(out->word, out->data, out->size) == TURN_CUT;
        if (interrupt) audio_node_listen(&r->nodes);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        const bool cut = r->turn && !r->turn->closed && interrupt;
        if (cut) turn_discard(r->turn);
#endif
#endif
        e = b.ops->command(b.self, r->conn, r->data->control_command.word,
                           r->data->control_command.data, r->data->control_command.size, &detail);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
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
    if (stopping(r))
        return cloud_leave(s, BUSINESS, op == COMMAND && word == XIAOTAI_HW_CTRL_ACK_ID
                                            ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_BUSY);
    if (xiaotai_task_is_current(&r->task))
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
    r->data->control_command.generation = gen;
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
#if CLOUD_VIDEO
    return control(s, gen, VIDEO, stream, on, 0, NULL, 0);
#else
    (void)s;
    (void)gen;
    (void)stream;
    (void)on;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_rtc_request_key(Session *s, uint64_t gen, uint8_t stream)
{
#if CLOUD_VIDEO
    return control(s, gen, KEY, stream, false, 0, NULL, 0);
#else
    (void)s;
    (void)gen;
    (void)stream;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
xiaotai_err_t xiaotai_cloud_service_rtc_send_command(Session *s, uint64_t gen, uint32_t word,
                                                     const uint8_t *data, size_t size)
{
    return control(s, gen, COMMAND, 0, false, word, data, size);
}

xiaotai_err_t xiaotai_cloud_service_send_hw_ctrl_ack(Session *s, const xiaotai_hw_ctrl_ack_t *ack)
{
    if (!s || !ack) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) return XIAOTAI_ERR_BUSY;
    const size_t cap = XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX + 1U;
    char *buf = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, cap);
    if (!buf) return XIAOTAI_ERR_NO_MEM;
    size_t len;
    xiaotai_err_t e = xiaotai_cloud_hw_ctrl_encode_ack(ack, buf, cap, &len);
    if (!e) e = xiaotai_cloud_service_rtc_send_command(s, ack->generation, XIAOTAI_HW_CTRL_ACK_ID,
                                                       (const uint8_t *)buf, len);
    xiaotai_mem_free(buf);
    return e;
}

xiaotai_err_t xiaotai_cloud_service_rtc_send(Session *s, const Action *a)
{
#if !CLOUD_DEVICE_CALL
    if (a && a->action == RTC(CONFIRM_CALL)) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
#if !XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_VIDEO_CALL
    if (a && a->action == RTC(PULL_VIDEO)) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
#if !XIAOTAI_FEATURE_ROOM
    if (a && a->action >= RTC(JOIN_ROOM) && a->action <= RTC(LEAVE_ROOM)) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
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
#if XIAOTAI_FEATURE_ROOM
    return control(s, gen, JOIN_ROOM, 0, false, 0, NULL, 0);
#else
    (void)s;
    (void)gen;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_rtc_mic(Session *s, uint64_t gen, bool on)
{
#if XIAOTAI_FEATURE_ROOM
    return control(s, gen, MIC, 0, on, 0, NULL, 0);
#else
    (void)s;
    (void)gen;
    (void)on;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_rtc_leave(Session *s, uint64_t gen)
{
#if XIAOTAI_FEATURE_ROOM
    return control(s, gen, LEAVE_ROOM, 0, false, 0, NULL, 0);
#else
    (void)s;
    (void)gen;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_member_read(Session *s, uint64_t gen, uint64_t revision, uint16_t index,
                                                     xiaotai_cloud_service_room_member *out)
{
#if XIAOTAI_FEATURE_ROOM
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
#else
    (void)s;
    (void)gen;
    (void)revision;
    (void)index;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if CLOUD_CONTACTS || XIAOTAI_FEATURE_ROOM
static void publish_signal(Run *r, Signal signal)
{
    signal.generation = r->generation;
    if (xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &signal, sizeof signal))
        r->delivery_failed = true;
}
#endif

#if CLOUD_CONTACTS
static void call_signal(Run *r, const uint8_t *data, size_t size)
{
    Signal signal = {.kind = RTC(CALL_CONFIRMED)};
#if CLOUD_DEVICE_CALL
    if (r->device || r->mode == RTC(LISTEN)) {
        xiaotai_json_doc_t doc;
        xiaotai_json_token_t tokens[48];
        size_t n;
        if (xiaotai_json_parse((const char *)data, size, tokens, 48, &n, &doc) ||
            !read_room(&doc, xiaotai_json_get(&doc, 0, "room_id"), signal.room_id)) return;
        if (*r->data->room && strcmp(signal.room_id, r->data->room))
            signal.result = XIAOTAI_ERR_INVALID_RESPONSE;
        publish_signal(r, signal);
        return;
    }
#else
    (void)data;
    (void)size;
#endif
#if XIAOTAI_FEATURE_WECHAT
    if (r->invitation && r->voip_state != PEER_LEFT) {
        r->voip_state = CONFIRMED;
        publish_signal(r, signal);
    }
#endif
}
#endif

#if XIAOTAI_FEATURE_ROOM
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
        if (signal.kind == RTC(JOIN_RESULT)) {
            r->joined = !signal.result;
            book->request_pending = r->joined;
        }
        if (signal.kind) publish_signal(r, signal);
        return;
    }
    if (!matches_room(&doc, params, r->data->room)) return;
    if (!update_roster(r, &doc, method, params)) return;
    publish_signal(r, (Signal){.kind = RTC(MEMBERS_CHANGED)});
}
#endif

/* An item is owned by exactly one of the early FIFO, the framework job or
 * the default reply FIFO. No session pointer crosses the framework queue. */
static bool hw_push(HwQueue *q, HwDelivery *item)
{
    if (q->count >= XIAOTAI_FRAMEWORK_QUEUE_DEPTH) return false;
    item->next = NULL;
    if (q->tail) q->tail->next = item;
    else q->head = item;
    q->tail = item;
    ++q->count;
    return true;
}

static HwDelivery *hw_pop(HwQueue *q)
{
    HwDelivery *item = q->head;
    if (item) {
        q->head = item->next;
        if (!q->head) q->tail = NULL;
        --q->count;
    }
    return item;
}

/* Quotes keep escaped client control characters on a single log line. */
static void hw_quote(char *buf, size_t cap, const char *text)
{
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, buf, cap);
    xiaotai_json_put_string(&w, NULL, text);
}

static void hw_log(const xiaotai_hw_ctrl_cmd_t *cmd)
{
    if (!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "hw_ctrl")) return;
    char field[6 * XIAOTAI_HW_CTRL_FIELD_CHARS_MAX + 3];
    char value[6 * (XIAOTAI_HW_CTRL_VALUE_CAP - 1) + 3];
    char id[6 * (XIAOTAI_HW_CTRL_REQ_ID_CAP - 1) + 3];
    hw_quote(field, sizeof field, cmd->field);
    hw_quote(value, sizeof value, cmd->value);
    hw_quote(id, sizeof id, cmd->req_id);
    XIAOTAI_LOGD("hw_ctrl", "gen=%llu control=%s field=%s action=%s value=%s seq=%llu req_id=%s ts=%llu",
                 (unsigned long long)cmd->generation, cmd->control, field, cloud_hw_action_name(cmd->action),
                 value, (unsigned long long)cmd->seq, id, (unsigned long long)cmd->ts_ms);
}

static void hw_dispatch(void *ctx)
{
    HwDelivery *item = ctx;
    const xiaotai_hw_ctrl_cmd_t *cmd = &item->cmd;
    if (item->error) {
        XIAOTAI_LOGW("hw_ctrl", "gen=%llu err=%d", (unsigned long long)cmd->generation, (int)item->error);
        xiaotai_mem_free(item);
        return;
    }
    hw_log(cmd);
    /* The FIFO places this callback before ENDED, even if the transport
     * has already closed. Only outbound admission depends on link state. */
    Run *r = item->run;
    if (r->generation == cmd->generation) {
        Session *s = r->session;
        s->hw_dispatching = true;
        bool handled = s->hw_handler && s->hw_handler(s->hw_ctx, cmd);
        s->hw_dispatching = false;
        if (!handled && run_phase_get(r) == CONNECTED && !stopping(r)) {
            xiaotai_critical_enter(&r->lock);
            bool queued = hw_push(&r->hw_acks, item);
            xiaotai_critical_exit(&r->lock);
            if (queued) {
                item = NULL;
                wake(r);
            } else {
                XIAOTAI_LOGW("hw_ctrl", "gen=%llu ack queue full", (unsigned long long)r->generation);
            }
        }
    }
    cloud_rtc_unpin_live();
    xiaotai_mem_free(item);
}

static void hw_post(Run *r, HwDelivery *item)
{
    /* Queue the public event before the handler, in the same FIFO as
     * CONNECTED and ENDED. An ordinary subscriber never claims the reply. */
    if (!item->error) {
        item->error = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_HW_CTRL, NULL,
                                         &item->cmd, sizeof item->cmd);
        if (item->error) r->delivery_failed = true;
    }
    /* Pin here, before this RTC owner can unpublish the generation. */
    if (!item->error) {
        item->run = cloud_rtc_pin_live();
        if (!item->run) {
            r->delivery_failed = true;
            xiaotai_mem_free(item);
            return;
        }
    }
    if (xiaotai_run(hw_dispatch, item)) {
        if (!item->error) {
            cloud_rtc_unpin_live();
            r->delivery_failed = true;
        }
        xiaotai_mem_free(item);
    }
}

static void hw_receive(Run *r, xiaotai_rtc_conn_t conn, const uint8_t *data, size_t size)
{
    if (!current(r, conn)) return;
    HwDelivery *item = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *item);
    if (!item) {
        r->delivery_failed = true;
        return;
    }
    item->error = xiaotai_cloud_hw_ctrl_decode((const char *)data, size, r->generation, &item->cmd);
    if (item->error) item->cmd.generation = r->generation;
    if (item->error || run_phase_get(r) == CONNECTED) hw_post(r, item);
    else if (!hw_push(&r->data->hw_early, item)) {
        xiaotai_mem_free(item);
        r->delivery_failed = true;
    }
}

static void hw_send_defaults(Run *r, xiaotai_rtc_backend_t b)
{
    /* Detach a finite batch. The backend may deliver new commands inline. */
    xiaotai_critical_enter(&r->lock);
    HwQueue batch = r->hw_acks;
    r->hw_acks = (HwQueue){0};
    xiaotai_critical_exit(&r->lock);
    HwDelivery *item;
    while ((item = hw_pop(&batch))) {
        char buf[512]; /* fixed envelope, slot and up to 64 six-byte escapes */
        size_t len;
        int detail = 0;
        xiaotai_err_t e = cloud_hw_default_ack(&item->cmd, buf, sizeof buf, &len);
        if (!e && r->generation == item->cmd.generation && current(r, r->conn))
            e = b.ops->command ? b.ops->command(b.self, r->conn, XIAOTAI_HW_CTRL_ACK_ID,
                                                (const uint8_t *)buf, len, &detail) : XIAOTAI_ERR_NOT_SUPPORTED;
        if (e) XIAOTAI_LOGW("hw_ctrl", "gen=%llu ack err=%d", (unsigned long long)r->generation, (int)e);
        xiaotai_mem_free(item);
    }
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
#if XIAOTAI_FEATURE_ROOM
        if (word == ROOM_WORD && r->roster && *r->data->room) room_signal(r, data, size);
#endif
#if CLOUD_CONTACTS
        if (word == CALL_WORD) call_signal(r, data, size);
#endif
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
    HwDelivery *item;
    while ((item = hw_pop(&r->data->hw_early))) {
        if (!r->delivery_failed && (final || !stopping(r))) hw_post(r, item);
        else xiaotai_mem_free(item);
    }
}

void cloud_rtc_notify(Run *r, xiaotai_rtc_conn_t conn, bool key, uint8_t stream, uint32_t word,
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
#if XIAOTAI_FEATURE_WECHAT
    Run *run = ctx;
    if (word == HANGUP_WORD && conn && conn == run->conn && run->invitation)
        run->voip_state = PEER_LEFT;
#endif
    if (word == XIAOTAI_HW_CTRL_CMD_ID) {
        hw_receive(ctx, conn, data, size);
        return;
    }
#if XIAOTAI_FEATURE_AI_TALK
    Run *r = ctx;
    /* A backend may deliver end_session inside send(), before the
     * business worker can run or even observe CONNECTED. */
    const int phase = run_phase_get(r);
    if ((phase == DIALING || phase == CONNECTED) && current(r, conn) &&
        size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX) {
        CloudAudioNodes *nodes = &r->nodes;
        const TurnMethod method = nodes->assistant ? turn_method(word, data, size) : TURN_OTHER;
        if (method == TURN_BEGIN) {
            if (nodes->round_started) nodes->rx_seen = false;
            nodes->round_started = true;
            nodes->listening = false;
        } else if (method == TURN_ROUND_END || method == TURN_CUT) {
            audio_node_listen(nodes);
        }
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        bool fence;
        if (r->turn && !turn_apply(r->turn, method, word, data, size, &fence)) {
            if (r->turn->closed) retire_uplink(r);
            return;
        }
        if (r->turn && fence) {
            r->begin_pending = true;
            r->begin_queued = false;
            r->begin_deadline = after_ms(3000);
        }
#else
        if (method == TURN_END) retire_uplink(r);
#endif
    }
#endif
    cloud_rtc_notify(ctx, conn, false, 0, word, data, size);
}
#if CLOUD_VIDEO
static void on_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    cloud_rtc_notify(ctx, conn, true, stream, 0, NULL, 0);
}
#endif

static void seal(Run *r)
{
    run_bridge_set(r, BRIDGE_CLOSED);
    cloud_rtc_live_notify();
    cloud_rtc_frame_seal(r);
#if XIAOTAI_FEATURE_WECHAT
    /* A service callback can still be pending. Detach the waiter now,
     * keep only the mailbox until stop/uninit has drained the callback. */
    if (r->reply && !r->reply->detached) complete(r, &r->control, XIAOTAI_ERR_INVALID_STATE);
#endif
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

/* The one backend owner holds cloud_rtc_acquire through uninit. Only
 * that task, including its inline upcalls, touches these IDs. */
static xiaotai_rtc_conn_t closing_ids[XIAOTAI_RTC_LINKS_MAX + 1];
static unsigned closing_count;
static bool awaiting_answer;

/* Only the backend owner and its inline upcalls enter here. Snapshot before
 * another event in this poll, deadline mapping or cleanup can erase detail. */
static struct {
    const char *source;
    int64_t at_us;
    int error, detail;
} dial_stop;

static void capture_dial_stop(Run *r, int detail, xiaotai_err_t error)
{
    const int phase = run_phase_get(r);
    if (dial_stop.source || (phase != DIALING && phase != STARTING)) return;
    dial_stop.at_us = xiaotai_time_us();
    dial_stop.error = error;
    dial_stop.detail = detail;
    dial_stop.source = run_is_cancelled(r) || session_draining(r->session) ? "owner_stop" :
        r->expired || (r->result == XIAOTAI_ERR_TIMEOUT && dial_stop.at_us >= r->deadline) ?
        (phase == DIALING ? "dial_timeout" : "start_timeout") :
        error ? "backend_error" : r->end_reason == XIAOTAI_RTC_END_REMOTE ? "peer_hangup" : "closed";
}

static unsigned conn_index(const xiaotai_rtc_conn_t *ids, unsigned n, xiaotai_rtc_conn_t conn)
{
    for (unsigned i = 0; i < n; ++i)
        if (ids[i] == conn) return i;
    return n;
}

static void forget_conn(xiaotai_rtc_conn_t *ids, unsigned *n, xiaotai_rtc_conn_t conn)
{
    const unsigned i = conn_index(ids, *n, conn);
    if (i < *n) ids[i] = ids[--*n];
}

static void system_event(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    Run *r = ctx;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) {
        if (!r->started && !left_ms(r->deadline)) r->expired = true;
        r->started = true;
    } else {
        /* Check before clearing the handle: a timely result can precede
         * STOPPED in the very same poll, before drive advances the phase. */
        if (r->attempt != RETIRING_DIAL && !r->ended && !run_is_cancelled(r)) {
            int phase = run_phase_get(r);
            if (((phase == STARTING && !r->started) || (phase == DIALING && !r->conn)) &&
                !left_ms(r->deadline))
                r->expired = true;
            r->result = XIAOTAI_FAIL;
            capture_dial_stop(r, detail, r->result);
        }
        if (r->attempt != RETIRING_DIAL) {
            run_bridge_set(r, BRIDGE_CLOSED);
            cloud_rtc_live_notify();
        }
        r->stopped = true;
        r->conn = 0;
        r->reject_count = 0;
        closing_count = 0;
        awaiting_answer = false;
    }
}

static xiaotai_err_t reason_error(xiaotai_rtc_end_t reason)
{
    if (reason == XIAOTAI_RTC_END_TIMEOUT) return XIAOTAI_ERR_TIMEOUT;
    if (reason == XIAOTAI_RTC_END_LOCAL || reason == XIAOTAI_RTC_END_REMOTE) return XIAOTAI_OK;
    return XIAOTAI_FAIL;
}

static void inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (!conn || conn_index(closing_ids, closing_count, conn) < closing_count) return;
    if (r->mode == RTC(LISTEN) && !r->stopped && !r->ended && !stopping(r) && !r->conn) {
        r->conn = conn;
        return;
    }
    XIAOTAI_LOGW("rtc", "rejecting extra inbound conn=%llu mode=%d active=%llu stopped=%d ended=%d gen=%llu",
                 (unsigned long long)conn, (int)r->mode, (unsigned long long)r->conn,
                 (int)r->stopped, (int)r->ended, (unsigned long long)r->generation);
    if (r->stopped || conn == r->conn || conn_index(r->reject_conns, r->reject_count, conn) < r->reject_count) return;
    if (r->reject_count < sizeof r->reject_conns / sizeof r->reject_conns[0])
        r->reject_conns[r->reject_count++] = conn;
    else
        XIAOTAI_LOGW("rtc", "reject queue full gen=%llu", (unsigned long long)r->generation);
}

static void connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason,
                      int detail)
{
    Run *r = ctx;
    if (request != (uint32_t)r->attempt) {
        if (conn && r->mode == RTC(DIAL) && conn != r->conn) inbound(ctx, conn);
        return;
    }
    if (r->mode != RTC(DIAL) || r->stopped || r->conn ||
        conn_index(closing_ids, closing_count, conn) < closing_count) return;
    awaiting_answer = false;
    /* Keep even a late handle for disconnect. Timestamp the upcall, not
     * the return of poll, which can deliver other events in the same batch. */
    if (!left_ms(r->deadline)) r->expired = true;
    r->conn = conn;
    if (!conn) {
        r->ended = true;
        r->end_reason = reason;
        r->result = reason_error(reason);
        capture_dial_stop(r, detail, r->result);
    }
}

static void disconnect_once(Run *r, xiaotai_rtc_backend_t b, xiaotai_rtc_conn_t conn)
{
    if (!b.ops->disconnect || conn_index(closing_ids, closing_count, conn) < closing_count) return;
    /* Register before the downcall: CLOSED or STOPPED can run inline. */
    if (closing_count < sizeof closing_ids / sizeof closing_ids[0])
        closing_ids[closing_count++] = conn;
    else
        XIAOTAI_LOGW("rtc", "close tracking full gen=%llu", (unsigned long long)r->generation);
    int detail = 0;
    const xiaotai_err_t err = b.ops->disconnect(b.self, conn, &detail);
    if (err) {
        forget_conn(closing_ids, &closing_count, conn);
        XIAOTAI_LOGW("rtc", "disconnect conn=%llu failed err=%d sdk=%d gen=%llu",
                     (unsigned long long)conn, (int)err, detail, (unsigned long long)r->generation);
    }
}

static void disconnect_rejected(Run *r, xiaotai_rtc_backend_t b)
{
    while (r->reject_count) {
        const xiaotai_rtc_conn_t extra = r->reject_conns[--r->reject_count];
        if (extra != r->conn) disconnect_once(r, b, extra);
    }
}

static void ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    Run *r = ctx;
    if (conn && r->conn == conn) {
        run_bridge_set(r, BRIDGE_CLOSED);
        cloud_rtc_live_notify();
        r->ended = true;
        r->end_reason = reason;
        r->result = reason_error(reason);
        capture_dial_stop(r, detail, r->result);
    }
}

static void closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    forget_conn(closing_ids, &closing_count, conn);
    forget_conn(r->reject_conns, &r->reject_count, conn);
    if (conn && r->conn == conn) {
        run_bridge_set(r, BRIDGE_CLOSED);
        cloud_rtc_live_notify();
        r->conn = 0;
        r->ended = true;
    }
}

/* Owner only. A failed send can outrun the queued end callback. The
 * generic audio/video errors also describe local failures, so require
 * both the adapter's exact classification and the active link's end. */
void cloud_rtc_send_stopped(Run *r, xiaotai_rtc_backend_t b, xiaotai_err_t err, int detail)
{
#if XIAOTAI_CLOUD_TIRTC && CLOUD_DEVICE_CALL
    if (r->device && !r->delivery_failed && (err == XIAOTAI_FAIL || err == XIAOTAI_ERR_INVALID_STATE) &&
        xiaotai_rtc_tirtc_end(detail) == XIAOTAI_RTC_END_REMOTE) {
        /* Allow one normal owner tick for publication. No lock, retry or
         * further media send while waiting for confirmation. */
        const int64_t deadline = after_ms(20);
        while (b.ops->poll && current(r, r->conn)) {
            b.ops->poll(b.self);
            const uint32_t left = left_ms(deadline);
            if (!left || !current(r, r->conn)) break;
            if (!xiaotai_signal_take(&r->wake, left)) {
                b.ops->poll(b.self);
                break;
            }
        }
        if (r->ended && r->end_reason == XIAOTAI_RTC_END_REMOTE) return;
    }
#else
    (void)b;
    (void)err;
    (void)detail;
#endif
    r->delivery_failed = true;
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

#if XIAOTAI_FEATURE_LIVE_VIEW
/* Keep retrying on queue pressure. A replacement run never inherits this request. */
static void deliver_view_stop(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool pending = r->view_stop_pending;
    xiaotai_critical_exit(&r->lock);
    if (pending && !xiaotai_event_emit("cloud.service.view_stop", NULL, &r->generation, sizeof r->generation)) {
        xiaotai_critical_enter(&r->lock);
        r->view_stop_pending = false;
        xiaotai_critical_exit(&r->lock);
    }
}
#endif

static void drive(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    int64_t probe_deadline = 0;
    while (!stopping(r)) {
        if (r->started && !r->delivery_failed)
            execute(r, b);
        unsigned progress = b.ops->poll ? b.ops->poll(b.self) : 0;
        disconnect_rejected(r, b);
        audio_nodes_report(&r->nodes, r->generation);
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
        if ((phase == PENDING || phase == DIALING) && !outgoing_current(r)) break;
        if (phase == PENDING || (phase == DIALING && r->attempt == SECOND_DIAL &&
                                 r->started && !awaiting_answer && !r->conn)) {
#if XIAOTAI_FEATURE_WECHAT
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP READY rtc=%llu", (unsigned long long)r->generation);
#endif
            run_phase_set(r, DIALING);
            if (phase == PENDING) r->deadline = after_ms(r->session->data->opts.http_ms);
            if (stopping(r)) break;
            if (!left_ms(r->deadline)) {
                r->result = XIAOTAI_ERR_TIMEOUT;
                break;
            }
            xiaotai_err_t (*dial)(void *, const char *, const char *, uint32_t, int *) =
                r->device ? b.ops->connect : b.ops->connect_service;
            if (r->outgoing_voip && !r->device && r->attempt == FIRST_DIAL)
                probe_deadline = after_ms(5500);
            awaiting_answer = true;
            xiaotai_err_t e = dial ? dial(b.self, r->data->access.peer, r->data->access.token, r->attempt, &detail)
                                   : XIAOTAI_FAIL;
            if (e) {
                awaiting_answer = false;
                r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
                capture_dial_stop(r, detail, e);
                break;
            }
            continue;
        }
        if (r->conn && (phase == DIALING || (phase == READY && r->mode == RTC(LISTEN)))) {
#if XIAOTAI_FEATURE_ROOM
            r->join_deadline = after_ms(10000);
#endif
            run_phase_set(r, CONNECTED);
#if XIAOTAI_FEATURE_WECHAT
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP CONNECTED rtc=%llu", (unsigned long long)r->generation);
#endif
            if ((r->result = emit(r, RTC(CONNECTED))))
                break;
            cloud_rtc_live_notify();
        } else if ((phase == STARTING || phase == DIALING) && !left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        /* Only on_connected completes a pending request, regardless of backend. */
        if (probe_deadline && awaiting_answer && !r->delivery_failed && !left_ms(probe_deadline)) {
            r->attempt = RETIRING_DIAL;
            if (b.ops->cancel && !b.ops->cancel(b.self, FIRST_DIAL)) awaiting_answer = false;
            break;
        }
        if (run_phase_get(r) == CONNECTED) {
#if XIAOTAI_FEATURE_LIVE_VIEW
            if (r->mode == RTC(LISTEN)) deliver_view_stop(r);
#endif
            flush_early(r, false);
            if (!r->delivery_failed)
                execute(r, b);
            hw_send_defaults(r, b);
#if XIAOTAI_FEATURE_ROOM
            request_snapshot(r, b);
#endif
            cloud_rtc_transmit(r, b);
            audio_nodes_report(&r->nodes, r->generation);
        }
        if (r->delivery_failed || stopping(r))
            break;
        const bool pending_tx = run_phase_get(r) == CONNECTED && cloud_rtc_pending_tx(r);
        if (!progress && !pending_tx) {
            const uint32_t left = phase == DIALING && !r->conn ? left_ms(r->deadline) : 20;
            (void)xiaotai_signal_take(&r->wake, left < 20 ? left : 20);
        }
    }
}

static void drain(Run *r, xiaotai_rtc_backend_t b)
{
    /* A late answer and all rejected links share one grace period. Only
     * STOPPED permits uninit, even after the grace period has elapsed. */
    int64_t deadline = after_ms(250);
    if (awaiting_answer && r->outgoing_voip && r->deadline < deadline) deadline = r->deadline;
    bool stopping_sent = false;
    while (!r->stopped) {
        if (r->conn) {
            const xiaotai_rtc_conn_t conn = r->conn;
            r->conn = 0;
            disconnect_once(r, b, conn);
        }
        disconnect_rejected(r, b);
        if (r->stopped) break;
        const bool waiting = (awaiting_answer || closing_count) && left_ms(deadline);
        if (!stopping_sent && !waiting) {
            int detail = 0;
            stopping_sent = !b.ops->stop(b.self, &detail);
        }
        if (!r->stopped && b.ops->poll) b.ops->poll(b.self);
        if (r->stopped || r->conn || r->reject_count) continue;
        /* Yield on re-armed polls and rejected stops, never past the grace period. */
        const uint32_t left = waiting ? left_ms(deadline) : 20;
        if (waiting && (!left || (!awaiting_answer && !closing_count))) continue;
        (void)xiaotai_signal_take(&r->wake, left < 20 ? left : 20);
    }
    b.ops->uninit(b.self);
}

static void owner(void *arg)
{
    Run *r = arg;
    closing_count = 0;
    dial_stop.source = NULL;
    awaiting_answer = false;
    if (xiaotai_task_borrow_current(&r->owner_task) == XIAOTAI_OK) {
        xiaotai_critical_enter(&r->lock);
        r->owner_ready = true;
        xiaotai_critical_exit(&r->lock);
    }
    /* Login owns this identity copy. Login replacement and session release
     * both require done, so the owner can borrow it without taking the gate. */
    Session *s = r->session;
#if XIAOTAI_CLOUD_TIRTC && CLOUD_VIDEO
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
    const xiaotai_rtc_start_t options = start_options(s);
    xiaotai_rtc_upcalls_t up = {.ctx = r,
                                .on_system = system_event,
                                .on_connected = connected,
                                .on_inbound = inbound,
                                .on_closed = closed,
                                .on_frame = cloud_rtc_on_frame,
                                .on_subscription = cloud_rtc_on_subscription,
                                .on_command = on_command,
#if CLOUD_VIDEO
                                .on_key_request = on_key,
#endif
                                .on_ended = ended};
    int detail = 0;
    r->deadline = after_ms(s->data->opts.http_ms);
    r->attempt = FIRST_DIAL;
    xiaotai_err_t e;
    for (;;) {
        e = b.ops ? b.ops->start(b.self, &options, &up, &detail) : XIAOTAI_FAIL;
        if (e) {
            r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
            break;
        }
        drive(r, b);
        if (r->attempt != RETIRING_DIAL) break;
        /* Even without pending cancellation, STOPPED/uninit retires the
         * first request. Retain ownership and the original deadline. */
        drain(r, b);
        if (!outgoing_current(r) || stopping(r)) break;
        if (!left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        r->attempt = SECOND_DIAL;
        r->started = r->stopped = false;
        XIAOTAI_LOGW("rtc", "WHIP retry rtc=%llu remaining_ms=%u",
                     (unsigned long long)r->generation, (unsigned)left_ms(r->deadline));
    }
    capture_dial_stop(r, e ? detail : 0, e);
    if (dial_stop.source) {
        const int64_t start = r->deadline - (int64_t)s->data->opts.http_ms * 1000;
        XIAOTAI_LOGW("rtc", "dial_stop=%s rtc=%llu elapsed_ms=%lld at_us=%lld result=%d backend=%d detail=%d",
                     dial_stop.source, (unsigned long long)r->generation, (long long)((dial_stop.at_us - start) / 1000),
                     (long long)dial_stop.at_us, (int)r->result, dial_stop.error, dial_stop.detail);
    }

    /* A peer can send a final command and hang up in the very batch
     * that establishes the connection. Preserve that prefix before ENDED,
     * without reopening outbound admission for the already closed link. */
    if ((r->count || r->data->hw_early.count) && !r->expired && !r->delivery_failed && (r->ended || r->stopped) &&
        !run_is_cancelled(r) && !session_draining(s)) {
        if ((run_phase_get(r) == STARTING && emit(r, RTC(READY))) || emit(r, RTC(CONNECTED)))
            r->delivery_failed = true;
        flush_early(r, true);
    }
    seal(r);
#if XIAOTAI_FEATURE_WECHAT
    if (!e && r->attempt != RETIRING_DIAL) hangup_voip(r, b);
#endif
    if (r->delivery_failed) r->result = XIAOTAI_FAIL;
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
    if (!e && r->attempt != RETIRING_DIAL) drain(r, b);
#if XIAOTAI_FEATURE_WECHAT
    if (r->reply) release_reply(r->reply);
    if (r->invitation) {
        signal_lock(s);
        Invitation *slots[] = {&s->data->signals.incoming, &s->data->signals.outgoing};
        for (unsigned i = 0; i < 2; ++i)
            if (r->invitation_epoch == online_generation(s) && slots[i]->id == r->invitation)
                cloud_clear_invitation(slots[i]);
        signal_unlock(s);
    }
#endif
    const uint64_t closed_gen = r->generation;
    erase(&r->data->access, sizeof r->data->access);
    cloud_rtc_live_unpublish(r);
    /* Local rollback timeout: keep wake_ctx, video pool and occupancy.
     * SDK timeouts carry nonzero detail and follow normal cleanup. */
    if (e == XIAOTAI_ERR_TIMEOUT && !detail) {
        XIAOTAI_LOGE("rtc", "start callbacks still pinned gen=%llu", (unsigned long long)closed_gen);
        xiaotai_task_exit();
    }
    cloud_rtc_release();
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
#if XIAOTAI_FEATURE_ROOM
    if (r->roster) {
        for (unsigned i = 0; i < 3; ++i)
            release_members(&r->roster->slots[i]);
        xiaotai_mem_free(r->roster->requests.items);
        xiaotai_mem_free(r->roster);
    }
#endif
    xiaotai_mem_free(r->pool);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (r->turn) {
        erase(r->turn, sizeof *r->turn);
        xiaotai_mem_free(r->turn);
    }
#endif
    if (r->data) {
        for (unsigned i = 0; i < r->count; ++i) release_early(&r->data->early[i]);
        HwDelivery *item;
        while ((item = hw_pop(&r->data->hw_early))) xiaotai_mem_free(item);
        while ((item = hw_pop(&r->hw_acks))) xiaotai_mem_free(item);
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
    Run *r = s->rtc;
    xiaotai_critical_enter(&r->lock);
    if (!r->cancel)
        r->cancel = r->phase == CONNECTED && r->bridge_state == BRIDGE_BOUND ? CANCEL_CONNECTED : CANCEL_OTHER;
    r->bridge_state = BRIDGE_CLOSED;
    xiaotai_critical_exit(&r->lock);
    cloud_rtc_live_notify();
    wake(r);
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
#if XIAOTAI_CLOUD_TIRTC && CLOUD_VIDEO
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
#if XIAOTAI_FEATURE_ROOM
    r->roster_published = 3U;
    r->roster_pinned = 3U;
#endif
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
                                     .priority = 6,
                                     .core = XIAOTAI_CORE_ANY};
        uint64_t previous = highest;
        uint64_t previous_last = s->last_rtc;
        highest = generation;
        s->rtc = r;
        s->last_rtc = generation;
        /* Audio may be held as soon as the live run becomes visible. */
        cloud_rtc_frame_publish(r);
        cloud_rtc_live_publish(r);
        e = xiaotai_task_create(&cfg, &r->task);
        if (e) {
            cloud_rtc_live_unpublish(r);
            cloud_rtc_frame_seal(r);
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
    } else if (s->rtc || !cloud_rtc_acquire())
        e = XIAOTAI_ERR_BUSY;
    else {
        e = launch(s, mode, generation);
        if (e)
            cloud_rtc_release();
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
#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_ROOM
        signal_lock(s);
        bool stale = false;
#if XIAOTAI_FEATURE_WECHAT
        stale = s->voip_access_id && s->voip_access_id != s->data->signals.outgoing.id &&
                s->voip_access_id != s->data->signals.incoming.id;
        if (!stale) {
            s->data->signals.rtc_invitation = s->voip_access_id;
            r->outgoing_voip = s->voip_access_id && s->voip_access_id == s->data->signals.outgoing.id;
        }
#endif
#if XIAOTAI_FEATURE_ROOM
        stale = stale || (!s->device_access && *s->data->access_room &&
                          strcmp(s->data->access_room, s->data->signals.room.id));
#endif
        signal_unlock(s);
        if (stale) {
            invalidate_access(s);
            run_phase_set(r, READY);
            return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
        }
#endif
#if XIAOTAI_FEATURE_ROOM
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
#endif
#if XIAOTAI_FEATURE_WECHAT
        r->invitation = s->voip_access_id;
        r->invitation_epoch = online_generation(s);
#endif
        strcpy(r->data->room, s->data->access_room);
#if CLOUD_DEVICE_CALL
        r->device = s->device_access;
#endif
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
#if XIAOTAI_FEATURE_AI_TALK
                if (!r->data->room[0]) {
                    r->turn = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->turn);
                    if (!r->turn) {
                        run_phase_set(r, READY);
                        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
                    }
                    formats.up = XIAOTAI_AUDIO_UP_OPUS_16K;
                }
#endif
            }
        }
        xiaotai_critical_enter(&r->lock);
        r->live_formats = formats;
        xiaotai_critical_exit(&r->lock);
#endif
        r->nodes.assistant = s->ai_access;
        r->data->access = s->data->access;
        invalidate_access(s);
        run_phase_set(r, PENDING);
        wake(r);
    }
    return cloud_leave(s, BUSINESS, e);
}

/* Linux, Beken and the terminal replays still enumerate only cloud_rtc.c.
 * The component and its host fixtures build the bridge separately. */
#if XIAOTAI_CLOUD_TIRTC && !defined(XIAOTAI_RTC_SEPARATE_BRIDGE)
#include "cloud_rtc_bridge.c"
#endif
