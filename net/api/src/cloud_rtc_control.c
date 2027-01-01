// SPDX-License-Identifier: MIT
#include "cloud_rtc_owner.h"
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
#endif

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

void cloud_rtc_execute(Run *r, xiaotai_rtc_backend_t b)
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
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
        const Command *out = &r->data->control_command;
        const bool cut = r->turn && !r->turn->closed &&
                         turn_method(out->word, out->data, out->size) == TURN_CUT;
        if (cut) turn_discard(r->turn);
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

#if XIAOTAI_FEATURE_ROOM || CLOUD_CONTACTS
void cloud_rtc_dispatch_signal(Run *r, uint32_t word, const uint8_t *data, uint16_t size)
{
#if XIAOTAI_FEATURE_ROOM
    if (word == ROOM_WORD && r->roster && *r->data->room) room_signal(r, data, size);
#endif
#if CLOUD_CONTACTS
    if (word == CALL_WORD) call_signal(r, data, size);
#endif
}
#endif

#if XIAOTAI_FEATURE_ROOM
struct Roster *cloud_rtc_new_roster(void)
{
    return xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(struct Roster));
}

void cloud_rtc_free_roster(Run *r)
{
    if (r->roster) {
        for (unsigned i = 0; i < 3; ++i)
            release_members(&r->roster->slots[i]);
        xiaotai_mem_free(r->roster->requests.items);
        xiaotai_mem_free(r->roster);
    }
}
#endif

void cloud_rtc_seal(Run *r)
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
