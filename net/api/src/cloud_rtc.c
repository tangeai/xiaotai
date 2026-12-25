// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/port/log.h"
#include "cloud_rtc_internal.h"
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

/* One backend per process. Only the holder touches the generation watermark. */
static atomic_bool occupied;
static uint64_t highest;

enum Phase { STARTING, READY, WRITING, PENDING, DIALING, CONNECTED, CLOSING };
typedef xiaotai_cloud_service_rtc_command_event Command;
typedef xiaotai_cloud_service_rtc_key_event Key;
typedef xiaotai_cloud_media_bridge_options Options;
typedef xiaotai_media_frame_t Frame;
typedef xiaotai_frame_result_t Result;

enum BridgeState { BRIDGE_OPEN, BRIDGE_BOUND, BRIDGE_CLOSED };
enum Operation { AUDIO, VIDEO, KEY, COMMAND, REJECT_INVITE, JOIN_ROOM, MIC, LEAVE_ROOM };
enum RequestState { FREE, BUILDING, QUEUED, EXECUTING, COMPLETE, ABANDONED, SHUT };
typedef struct {
    atomic_int state;
    enum Operation op;
    uint8_t stream;
    bool on;
    Command command;
    size_t rejection_size;
    char *rejection; /* owned by the control slot through completion or cancellation */
    int64_t deadline;
    xiaotai_err_t result;
} Request;

typedef struct {
    bool key;
    union { Command command; Key request; };
} Notification;

typedef struct {
    atomic_bool producing, full;
    bool need_key;
    xiaotai_rtc_frame_t frame;
    uint8_t *data;
    size_t size;
} Lane;

typedef struct {
    char id[65], name[65];
    bool speaking;
} Participant;
enum { MEMBER_LIMIT = 100, ROOM_WORD = 0x2200 };
typedef struct {
    Participant items[MEMBER_LIMIT];
    unsigned count;
    uint64_t revision;
} Members;

/* One owner publishes, one serialized worker reads. A spare slot always
 * exists even if a reader is preempted, so callbacks never wait. */
typedef struct {
    atomic_uint published, pinned;
    Members slots[3];
} Roster;
typedef struct CloudRtc {
    char room[64];
    int64_t join_deadline;
    bool joined, speaking;
    Roster *roster;
    Session *session;
    uint64_t generation;
    Mode mode;
    xiaotai_task_t task;
    xiaotai_task_t owner_task;
    atomic_bool owner_ready;
    xiaotai_signal_t wake;
    atomic_bool cancel, done;
    atomic_int phase;
    /* Published together by WRITING -> PENDING. */
    xiaotai_api_ai_t access;
    bool device;
    uint64_t invitation, invitation_epoch;
    Request control;
    atomic_int bridge_state;
    Options bridge;
    Lane audio, video;
    uint8_t *pool;
    uint32_t pool_frame_bytes;
    /* Owner only, including inline callbacks. */
    bool delivery_failed, down_need_key, audio_sent, audio_received, video_attempted;
    uint32_t audio_rx_dropped;
    atomic_bool down_audio_explicit, down_audio_subscribed;
    atomic_uint down_audio_stream;
    int64_t next_send_warning, next_video_warning;
    Notification early[4];
    unsigned count;
    bool started, stopped, ended, expired;
    int64_t deadline;
    xiaotai_rtc_conn_t conn;
    xiaotai_err_t result;
} Run;

static void wake(void *ctx)
{
    /* Also called synchronously inside poll. Never dispatch work inline. */
    Run *r = ctx;
    xiaotai_signal_give(&r->wake);
}

static xiaotai_rtc_backend_t backend(Run *r)
{
#ifdef XIAOTAI_CLOUD_TIRTC
    /* The pool is lent by this generation through backend uninit. */
    return xiaotai_rtc_tirtc(
        &(xiaotai_rtc_tirtc_config_t){
            .wake = wake,
            .wake_ctx = r,
            .accept_inbound = r->mode == RTC(LISTEN),
            .video_pool = r->pool
                ? (xiaotai_rtc_tirtc_video_pool_t){r->pool, CLOUD_RTC_VIDEO_POOL_SLOTS, r->pool_frame_bytes}
                : (xiaotai_rtc_tirtc_video_pool_t){0}});
#else
    (void)r;
    return (xiaotai_rtc_backend_t){0};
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
    return atomic_load(&r->bridge_state) == BRIDGE_CLOSED || atomic_load(&r->cancel) ||
           (atomic_load(&r->session->gate) & DRAINING);
}

static void release_request(Request *q)
{
    if (q->rejection) {
        erase(q->rejection, q->rejection_size);
        xiaotai_mem_free(q->rejection);
        q->rejection = NULL;
    }
    erase(&q->command, sizeof q->command);
}

static void complete(Request *q, xiaotai_err_t result)
{
    q->result = result;
    release_request(q);
    int state = EXECUTING;
    if (!atomic_compare_exchange_strong(&q->state, &state, COMPLETE))
        atomic_store(&q->state, FREE); /* abandoned */
}

static xiaotai_err_t wait_control(Run *r);
xiaotai_err_t cloud_reject_invite(Session *s, const char *body, const char *token, uint8_t reason)
{
#ifdef XIAOTAI_CLOUD_TIRTC
    Run *r = s->rtc;
    if (r && !atomic_load(&r->done)) {
        if (stopping(r) || atomic_load(&r->phase) != CONNECTED) return XIAOTAI_ERR_BUSY;
        Request *q = &r->control;
        int state = FREE;
        if (!atomic_compare_exchange_strong(&q->state, &state, BUILDING)) return XIAOTAI_ERR_BUSY;
        size_t n = strlen(body) + 1, k = strlen(token) + 1;
        q->rejection = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, n + k);
        if (!q->rejection) {
            atomic_store(&q->state, FREE);
            return XIAOTAI_ERR_NO_MEM;
        }
        q->rejection_size = n + k;
        memcpy(q->rejection, body, n);
        memcpy(q->rejection + n, token, k);
        q->op = REJECT_INVITE;
        q->stream = reason;
        q->deadline = after_ms(s->data->opts.http_ms);
        atomic_store(&q->state, QUEUED);
        wake(r);
        return wait_control(r);
    }
    if (atomic_exchange(&occupied, true)) return XIAOTAI_ERR_BUSY;
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&(xiaotai_rtc_tirtc_config_t){.wake = wake});
    int detail = 0;
    xiaotai_err_t e = b.ops && b.ops->reject_service
                          ? mapped(b.ops->reject_service(b.self, body, token, reason, &detail))
                          : XIAOTAI_ERR_NOT_SUPPORTED;
    atomic_store(&occupied, false);
    return e;
#else
    (void)s;
    (void)body;
    (void)token;
    (void)reason;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

static xiaotai_err_t room_control(Run *r, xiaotai_rtc_backend_t b, int *detail)
{
    Request *q = &r->control;
    if (!r->room[0] || (q->op != JOIN_ROOM && !r->joined)) return XIAOTAI_ERR_INVALID_STATE;
    if (q->op == JOIN_ROOM && !r->joined && !left_ms(r->join_deadline)) return XIAOTAI_ERR_TIMEOUT;
    if ((q->op == MIC && q->on == r->speaking) || (q->op == JOIN_ROOM && r->joined)) return XIAOTAI_OK;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, (char *)q->command.data, sizeof q->command.data);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    if (q->op == JOIN_ROOM) xiaotai_json_put_int(&w, "id", 1);
    xiaotai_json_put_string(&w, "method",
                            q->op == JOIN_ROOM ? "join_room"
                            : q->op == MIC     ? "set_mic_state"
                                               : "leave_room");
    if (q->op != LEAVE_ROOM) {
        xiaotai_json_object_begin(&w, "params");
        if (q->op == JOIN_ROOM) {
            xiaotai_json_put_string(&w, "room_id", r->room);
            xiaotai_json_put_string(&w, "device_id", r->session->data->device);
            for (unsigned i = 0; i < 2; i++) {
                xiaotai_json_object_begin(&w, i ? "output_audio" : "input_audio");
                xiaotai_json_put_string(&w, "codec", "g711a");
                xiaotai_json_put_int(&w, "sample_rate", 8000);
                xiaotai_json_put_int(&w, "channels", 1);
                xiaotai_json_object_end(&w);
            }
        }
        xiaotai_json_put_string(&w, "mic_state", q->on ? "speaking" : "off");
        xiaotai_json_object_end(&w);
    }
    xiaotai_json_object_end(&w);
    size_t len;
    xiaotai_err_t e = xiaotai_json_writer_end(&w, &len);
    if (!e) e = b.ops->command(b.self, r->conn, ROOM_WORD, q->command.data, len, detail);
    if (!e) {
        r->joined = q->op != LEAVE_ROOM;
        r->speaking = q->on;
        if (!r->joined) {
            r->room[0] = 0;
            atomic_store(&r->roster->published, 3);
        }
    }
    return e;
}

static void execute(Run *r, xiaotai_rtc_backend_t b)
{
    Request *q = &r->control;
    int state = QUEUED;
    if (!atomic_compare_exchange_strong(&q->state, &state, EXECUTING))
        return;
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
    else if (q->op >= JOIN_ROOM && b.ops->command)
        e = room_control(r, b, &detail);
    else if (q->op == COMMAND && b.ops->command)
        e = b.ops->command(b.self, r->conn, q->command.word, q->command.data, q->command.size, &detail);
    if (!left_ms(q->deadline))
        e = XIAOTAI_ERR_TIMEOUT;
    if (e && e != XIAOTAI_ERR_NOT_SUPPORTED && e != XIAOTAI_ERR_INVALID_STATE &&
        e != XIAOTAI_ERR_NO_MEM && e != XIAOTAI_ERR_TIMEOUT)
        e = XIAOTAI_FAIL;
    if (q->op == AUDIO) {
        if (q->on && e == XIAOTAI_OK) {
            atomic_store(&r->down_audio_stream, q->stream);
            atomic_store(&r->down_audio_explicit, true);
            atomic_store(&r->down_audio_subscribed, true);
        } else if (q->on && !atomic_load(&r->down_audio_subscribed)) {
            atomic_store(&r->down_audio_explicit, true);
            atomic_store(&r->down_audio_subscribed, false);
        } else if (!q->on && (!atomic_load(&r->down_audio_explicit) ||
                              atomic_load(&r->down_audio_stream) == q->stream)) {
            atomic_store(&r->down_audio_explicit, true);
            atomic_store(&r->down_audio_subscribed, false);
            atomic_store(&r->down_audio_stream, q->stream);
        }
    }
    if (q->op == AUDIO || q->op == VIDEO)
        XIAOTAI_LOGI("rtc", "subscribe stream_id=%u on=%d err=%d", (unsigned)q->stream, q->on, (int)e);
    complete(q, e);
}

static xiaotai_err_t wait_control(Run *r)
{
    Request *q = &r->control;
    for (;;) {
        int state = atomic_load(&q->state);
        if (state == COMPLETE) {
            xiaotai_err_t e = q->result;
            atomic_store(&q->state, FREE);
            return e;
        }
        bool expired = !left_ms(q->deadline);
        if (state == QUEUED && (expired || stopping(r))) {
            if (!atomic_compare_exchange_strong(&q->state, &state, BUILDING))
                continue;
            release_request(q);
            atomic_store(&q->state, FREE);
            return expired ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_INVALID_STATE;
        }
        if (state == EXECUTING && expired) {
            if (atomic_compare_exchange_strong(&q->state, &state, ABANDONED))
                return XIAOTAI_ERR_TIMEOUT;
            continue;
        }
        xiaotai_delay_ms(1);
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
    if (!r || r->generation != gen || atomic_load(&r->done))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    if (stopping(r) || xiaotai_task_is_current(&r->task))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_BUSY);
    if (atomic_load(&r->phase) != CONNECTED)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    Request *q = &r->control;
    int state = FREE;
    if (!atomic_compare_exchange_strong(&q->state, &state, BUILDING))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_BUSY);
    q->deadline = after_ms(s->data->opts.http_ms);
    q->op = op;
    q->stream = stream;
    q->on = on;
    if (op == AUDIO) {
        if (!on && (!atomic_load(&r->down_audio_explicit) || atomic_load(&r->down_audio_stream) == stream)) {
            atomic_store(&r->down_audio_subscribed, false);
        }
        atomic_store(&r->down_audio_explicit, true);
    }
    q->command.word = word;
    q->command.size = (uint16_t)size;
    if (size)
        memcpy(q->command.data, data, size);
    atomic_store(&q->state, QUEUED);
    wake(r);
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
    *out = (xiaotai_cloud_service_room_member){0};
    if (!gen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e) return e;
    Run *r = s->rtc;
    if (!r || r->generation != gen || atomic_load(&r->phase) != CONNECTED || stopping(r))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (!r->roster)
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        Roster *book = r->roster;
        unsigned slot = atomic_load(&book->published);
        if (slot >= 3) return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
        atomic_store(&book->pinned, slot);
        const Members *m = &book->slots[slot];
        if (atomic_load(&book->published) != slot)
            e = XIAOTAI_ERR_BUSY;
        else if (revision && revision != m->revision)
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
        atomic_store(&book->pinned, 3);
    }
    return cloud_leave(s, BUSINESS, e);
}

static bool participant(const xiaotai_json_doc_t *doc, int obj, Members *m, bool left, bool mic)
{
    char id[65] = {0}, name[65] = {0};
    int key = xiaotai_json_get(doc, obj, "participant_id");
    int device = xiaotai_json_get(doc, obj, "device_id");
    if (xiaotai_json_string(doc, key >= 0 ? key : device, id, sizeof id, NULL) || !*id) return false;
    unsigned i = 0;
    while (i < m->count && strcmp(id, m->items[i].id))
        i++;
    if (left) {
        if (i == m->count) return false;
        memmove(&m->items[i], &m->items[i + 1], (m->count - i - 1) * sizeof(Participant));
        m->items[--m->count] = (Participant){0};
        return true;
    }
    if (i == MEMBER_LIMIT || (mic && i == m->count)) return false;
    int state = xiaotai_json_get(doc, obj, "mic_state");
    bool speaking = xiaotai_json_equals(doc, state, "speaking");
    if ((state >= 0 || mic) && !speaking && !xiaotai_json_equals(doc, state, "off")) return false;
    Participant *p = &m->items[i];
    if (!mic) {
        int label = xiaotai_json_get(doc, obj, "name");
        if (label < 0) label = xiaotai_json_get(doc, obj, "device_name");
        if (label < 0) label = device;
        if (label >= 0 && xiaotai_json_string(doc, label, name, sizeof name, NULL)) return false;
        if (i == m->count) m->count++;
        strcpy(p->id, id);
        strcpy(p->name, *name ? name : id);
    }
    p->speaking = speaking;
    return true;
}

/* Only the owner writes. Readers borrow a short, coherent copy. */
static void update_members(Run *r, const Command *cmd)
{
    xiaotai_json_doc_t doc;
    xiaotai_json_token_t tokens[192];
    size_t n;
    if (xiaotai_json_parse((const char *)cmd->data, cmd->size, tokens, 192, &n, &doc)) return;
    int method = xiaotai_json_get(&doc, 0, "method"), params = xiaotai_json_get(&doc, 0, "params");
    Roster *book = r->roster;
    unsigned current = atomic_load(&book->published), pinned = atomic_load(&book->pinned);
    if (current >= 3) return;
    unsigned slot = 0;
    while (slot == current || slot == pinned)
        ++slot;
    const Members *before = &book->slots[current];
    Members *next = &book->slots[slot];
    if (xiaotai_json_equals(&doc, method, "room_snapshot")) {
        memset(next, 0, sizeof *next);
        int list = xiaotai_json_get(&doc, params, "participants");
        if (list < 0 || tokens[list].type != XIAOTAI_JSON_ARRAY) return;
        for (unsigned i = 0; i < tokens[list].children; i++)
            if (!participant(&doc, xiaotai_json_at(&doc, list, i), next, false, false)) return;
    } else {
        bool left = xiaotai_json_equals(&doc, method, "participant_left");
        bool mic = xiaotai_json_equals(&doc, method, "participant_mic_state_changed") ||
                   xiaotai_json_equals(&doc, method, "mic_state_changed");
        if (!left && !mic && !xiaotai_json_equals(&doc, method, "participant_joined")) return;
        *next = *before;
        int nested = xiaotai_json_get(&doc, params, "participant");
        if (!participant(&doc, nested >= 0 ? nested : params, next, left, mic)) return;
    }
    if (before->count == next->count && !memcmp(before->items, next->items, next->count * sizeof(Participant))) return;
    next->revision = before->revision + 1;
    atomic_store(&book->published, slot);
}

static bool current(Run *r, xiaotai_rtc_conn_t conn)
{
    return conn && conn == r->conn && !r->delivery_failed && !r->ended && !r->stopped && !r->expired && !stopping(r);
}

static void post(Run *r, Notification *n)
{
    if (!n->key && n->command.word == ROOM_WORD && *r->room) update_members(r, &n->command);
    xiaotai_err_t e = n->key
        ? xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, NULL, &n->request, sizeof n->request)
        : xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, NULL, &n->command, sizeof n->command);
    if (e)
        r->delivery_failed = true;
}

static void notify(Run *r, xiaotai_rtc_conn_t conn, bool key, uint8_t stream, uint32_t word,
                   const uint8_t *data, size_t size)
{
    if (!current(r, conn))
        return;
    if ((size && !data) || size > XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX ||
        r->count == sizeof r->early / sizeof *r->early) {
        r->delivery_failed = true;
        return;
    }
    Notification *n = &r->early[r->count];
    memset(n, 0, sizeof *n);
    n->key = key;
    if (key)
        n->request = (Key){r->generation, stream};
    else {
        n->command.generation = r->generation;
        n->command.word = word;
        n->command.size = (uint16_t)size;
        if (size)
            memcpy(n->command.data, data, size);
    }
    if (atomic_load(&r->phase) == CONNECTED)
        post(r, n);
    else
        ++r->count;
}

static void on_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    notify(ctx, conn, false, 0, word, data, size);
}
static void on_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    notify(ctx, conn, true, stream, 0, NULL, 0);
}

/* One RTC backend, no context argument on a frame sink. Pin before loading
 * the active pointer. Closing the high bit joins even a preempted producer. */
#define BLOCK_FRAME (1u << 31)
static atomic_uint pins = BLOCK_FRAME;
static Run *active;

#define LIVE_BLOCK (1u << 31)
typedef void (*live_notify_fn)(void);
static atomic_uint live_pins = LIVE_BLOCK;
static Run *live_run;
static _Atomic(live_notify_fn) live_notify;

static void live_notify_call(void)
{
    live_notify_fn fn = atomic_load(&live_notify);
    if (fn)
        fn();
}

static Run *live_pin(void)
{
    unsigned old = atomic_load(&live_pins);
    do {
        if (old & LIVE_BLOCK)
            return NULL;
    } while (!atomic_compare_exchange_weak(&live_pins, &old, old + 1u));
    return live_run;
}

static void live_unpin(void)
{
    atomic_fetch_sub(&live_pins, 1u);
}

static void live_publish(Run *r)
{
    live_run = r;
    atomic_store(&live_pins, 0u);
}

static void live_unpublish(Run *r)
{
    atomic_fetch_or(&live_pins, LIVE_BLOCK);
    while (atomic_load(&live_pins) != LIVE_BLOCK)
        xiaotai_delay_ms(1);
    if (live_run == r)
        live_run = NULL;
}

bool cloud_rtc_live_is_owner_thread(void)
{
    Run *r = live_pin();
    if (!r)
        return false;
    bool is_owner = atomic_load(&r->owner_ready) && xiaotai_task_is_current(&r->owner_task);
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
    bool connected = r->generation == generation && !stopping(r) &&
                     atomic_load(&r->bridge_state) == BRIDGE_BOUND &&
                     atomic_load(&r->phase) == CONNECTED;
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
    bool stop = r->generation != generation || stopping(r) || atomic_load(&r->done);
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
    xiaotai_err_t e;
    if (atomic_load(&r->owner_ready) && xiaotai_task_is_current(&r->owner_task))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (r->generation != generation || atomic_load(&r->done))
        e = XIAOTAI_ERR_INVALID_STATE;
    else
        e = xiaotai_cloud_media_bridge_bind(r->session, generation, options, out_uplink);
    live_unpin();
    return e;
}

void cloud_rtc_live_set_notify(void (*notify)(void))
{
    atomic_store(&live_notify, notify);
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
        if (lane->need_key && !f->key)
            return XIAOTAI_FRAME_AGAIN;
    }
    if (atomic_load(&lane->full))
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
        .codec = audio ? XIAOTAI_RTC_VIDEO_NONE :
                 f->format == XIAOTAI_FRAME_H264 ? XIAOTAI_RTC_VIDEO_H264 : XIAOTAI_RTC_VIDEO_MJPEG};
    lane->data = copy;
    lane->size = f->size;
    atomic_store(&lane->full, true);
    wake(r);
    return XIAOTAI_FRAME_OK;
}

static Result uplink(uint64_t generation, const Frame *f)
{
    if (!generation || !f || !f->data || !f->size || f->size > UINT32_MAX ||
        (f->format == XIAOTAI_FRAME_PCMA && (f->key || f->size != XIAOTAI_PCMA_UP_BYTES)))
        return XIAOTAI_FRAME_INVALID;
    unsigned old = atomic_load(&pins);
    do {
        if (old & BLOCK_FRAME)
            return XIAOTAI_FRAME_INACTIVE;
    } while (!atomic_compare_exchange_weak(&pins, &old, old + 1));
    Run *r = active;
    Result result = XIAOTAI_FRAME_INACTIVE;
    if (generation == r->generation && !stopping(r) && atomic_load(&r->bridge_state) == BRIDGE_BOUND &&
        atomic_load(&r->phase) == CONNECTED && !xiaotai_task_is_current(&r->task)) {
        Lane *lane = f->format == XIAOTAI_FRAME_PCMA ? &r->audio : &r->video;
        if (atomic_exchange(&lane->producing, true))
            result = XIAOTAI_FRAME_AGAIN;
        else {
            result = enqueue(r, lane, f);
            if (lane == &r->video)
                video_result(&lane->need_key, f, result);
            atomic_store(&lane->producing, false);
        }
    }
    atomic_fetch_sub(&pins, 1);
    return result;
}

xiaotai_err_t xiaotai_cloud_media_bridge_bind(Session *s, uint64_t gen, const Options *opt,
                                              xiaotai_frame_sink_t *out)
{
    if (out)
        *out = NULL;
    if (!out || !opt || !gen)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->generation != gen || atomic_load(&r->done))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (stopping(r) || xiaotai_task_is_current(&r->task))
        e = XIAOTAI_ERR_BUSY;
    else if (atomic_load(&r->bridge_state) != BRIDGE_OPEN)
        e = stopping(r) ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
    else {
        r->bridge = *opt;
#ifdef CLOUD_INTERLEAVING_TEST
        extern void cloud_test_bind_window(void);
        cloud_test_bind_window();
#endif
        /* BUSINESS serializes binders. Publish the options and commit success
         * in one step against owner close. Never revoke an exposed binding. */
        int open = BRIDGE_OPEN;
        *out = uplink;
        if ((atomic_load(&s->gate) & DRAINING) ||
            !atomic_compare_exchange_strong(&r->bridge_state, &open, BRIDGE_BOUND)) {
            *out = NULL;
            e = XIAOTAI_ERR_BUSY;
        }
    }
    return cloud_leave(s, BUSINESS, e);
}

static void on_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media,
                            uint8_t stream, bool remote, bool on)
{
    if (!current(ctx, conn))
        return;
    if (media == XIAOTAI_RTC_MEDIA_AUDIO) {
        XIAOTAI_LOGI("rtc", "audio subscription stream_id=%u remote=%d on=%d", (unsigned)stream, remote, on);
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
    if (!current(r, conn) || !wire || atomic_load(&r->bridge_state) != BRIDGE_BOUND ||
        !r->bridge.downlink || atomic_load(&r->phase) != CONNECTED)
        return;
    Frame f = {.data = data, .size = size, .timestamp_ms = wire->timestamp_ms, .key = wire->key};
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO) {
        const bool audio_explicit = atomic_load(&r->down_audio_explicit);
        const bool audio_sub = atomic_load(&r->down_audio_subscribed);
        const uint8_t exp_stream = audio_explicit ? (uint8_t)atomic_load(&r->down_audio_stream)
                                                  : r->bridge.audio_stream;
        /* In RTC_LISTEN (live_view), a Web/H5 publisher's stream_id is independent of the
         * locally subscribed stream_id, so any audio stream passes once subscribed.
         * In RTC_DIAL (WeChat VoIP / AI / room / device call), keep exact stream matching. */
        const bool audio_match = audio_explicit
            ? (audio_sub && (r->mode == RTC(LISTEN) || wire->stream == exp_stream))
            : (wire->stream == exp_stream);
        if (!audio_match || !data || !size || size > XIAOTAI_PCMA_DOWN_MAX || wire->codec || wire->key) {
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
        f.format = XIAOTAI_FRAME_PCMA;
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

static void discard(Lane *lane)
{
    if (atomic_load(&lane->full)) {
        xiaotai_mem_free(lane->data);
        lane->data = NULL;
        atomic_store(&lane->full, false);
    }
}

static void transmit(Run *r, xiaotai_rtc_backend_t b, Lane *lane)
{
    if (!atomic_load(&lane->full) || !current(r, r->conn))
        return;
    int detail = 0;
    xiaotai_err_t err = b.ops->send ? b.ops->send(b.self, r->conn, &lane->frame, lane->data, lane->size, &detail)
                                     : XIAOTAI_ERR_NOT_SUPPORTED;
    if (lane->frame.media == XIAOTAI_RTC_MEDIA_AUDIO && !r->audio_sent) {
        r->audio_sent = true;
        XIAOTAI_LOGI("rtc", "first audio tx stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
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
        /* The producer publishes full before committing video_result. Serialize
         * with that commit and rearm before discard makes the lane writable. */
        while (atomic_exchange(&lane->producing, true))
            xiaotai_delay_ms(1);
        lane->need_key = true;
        atomic_store(&lane->producing, false);
    }
    int64_t *warning = lane == &r->video ? &r->next_video_warning : &r->next_send_warning;
    if (err && (!transient || !current(r, r->conn))) {
        XIAOTAI_LOGW("rtc", "send stopped stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
        r->delivery_failed = true;
    } else if (err && xiaotai_time_us() >= *warning) {
        *warning = after_ms(1000);
        XIAOTAI_LOGW("rtc", "frame dropped stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
    }
    discard(lane);
    live_notify_call();
}

static void seal(Run *r)
{
    atomic_store(&r->bridge_state, BRIDGE_CLOSED);
    live_notify_call();
    atomic_fetch_or(&pins, BLOCK_FRAME);
    while (atomic_load(&pins) != BLOCK_FRAME)
        xiaotai_delay_ms(1);
    active = NULL;
    discard(&r->audio);
    discard(&r->video);
    /* Wait for a worker copying, revoking or collecting a command. No
     * transport operation can still be executing here on this owner. */
    for (;;) {
        int state = FREE;
        if (atomic_compare_exchange_strong(&r->control.state, &state, SHUT))
            return;
        if (state == QUEUED && atomic_compare_exchange_strong(&r->control.state, &state, EXECUTING))
            complete(&r->control, XIAOTAI_ERR_INVALID_STATE);
        else
            xiaotai_delay_ms(1);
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
        if (!r->ended && !atomic_load(&r->cancel)) {
            int phase = atomic_load(&r->phase);
            if (((phase == STARTING && !r->started) || (phase == DIALING && !r->conn)) &&
                !left_ms(r->deadline))
                r->expired = true;
            r->result = XIAOTAI_FAIL;
        }
        atomic_store(&r->bridge_state, BRIDGE_CLOSED);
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
        r->result = reason_error(reason);
    }
}

static void inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (r->mode == RTC(LISTEN) && !r->stopped && !r->conn)
        r->conn = conn;
}

static void ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    Run *r = ctx;
    (void)detail;
    if (r->conn == conn) {
        atomic_store(&r->bridge_state, BRIDGE_CLOSED);
        live_notify_call();
        r->ended = true;
        r->result = reason_error(reason);
    }
}

static void closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (r->conn == conn) {
        atomic_store(&r->bridge_state, BRIDGE_CLOSED);
        live_notify_call();
        r->conn = 0;
        r->ended = true;
    }
}

static xiaotai_err_t emit(Run *r, State state)
{
    xiaotai_cloud_service_rtc_event event = {
        .generation = r->generation, .state = state, .result = state == RTC(ENDED) ? r->result : XIAOTAI_OK};
    return mapped(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &event, sizeof event));
}

static void drive(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    while (!stopping(r)) {
        if (atomic_load(&r->phase) == CONNECTED && !r->delivery_failed)
            execute(r, b);
        unsigned progress = b.ops->poll ? b.ops->poll(b.self) : 0;
        if (r->expired) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (r->stopped || r->ended || stopping(r))
            break;
        int phase = atomic_load(&r->phase);
        if (phase == STARTING && r->started) {
            atomic_store(&r->phase, READY);
            if ((r->result = emit(r, RTC(READY))))
                break;
            continue;
        }
        if (phase == PENDING) {
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP READY rtc=%llu", (unsigned long long)r->generation);
            atomic_store(&r->phase, DIALING);
            r->deadline = after_ms(r->session->data->opts.http_ms);
            xiaotai_err_t (*dial)(void *, const char *, const char *, uint32_t, int *) =
                r->device ? b.ops->connect : b.ops->connect_service;
            xiaotai_err_t e = dial ? dial(b.self, r->access.peer, r->access.token, 1, &detail) : XIAOTAI_FAIL;
            if (e) {
                r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        if (r->conn && (phase == DIALING || (phase == READY && r->mode == RTC(LISTEN)))) {
            r->join_deadline = after_ms(10000);
            atomic_store(&r->phase, CONNECTED);
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP CONNECTED rtc=%llu", (unsigned long long)r->generation);
            if ((r->result = emit(r, RTC(CONNECTED))))
                break;
            live_notify_call();
        } else if ((phase == STARTING || phase == DIALING) && !left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (atomic_load(&r->phase) == CONNECTED) {
            for (unsigned i = 0; i < r->count && !r->delivery_failed && !stopping(r); i++)
                post(r, &r->early[i]);
            r->count = 0;
            if (!r->delivery_failed)
                execute(r, b);
            transmit(r, b, &r->audio);
            transmit(r, b, &r->video);
        }
        if (r->delivery_failed || stopping(r))
            break;
        /* A synchronous re-arm can keep the signal permanently set while
         * a lower priority producer still holds its pin. Block a tick. */
        if (xiaotai_signal_take(&r->wake, 20) && !progress)
            xiaotai_delay_ms(1);
    }
}

static void drain(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    bool stopping = false;
    while (!r->stopped) {
        if (r->conn) {
            b.ops->disconnect(b.self, r->conn, &detail);
            r->conn = 0;
        }
        if (!stopping && !r->stopped)
            stopping = !b.ops->stop(b.self, &detail);
        if (!r->stopped && b.ops->poll)
            b.ops->poll(b.self);
        if (!r->stopped) {
            /* A re-arming poll or a rejected stop must still let producers run. */
            if (xiaotai_signal_take(&r->wake, 20))
                xiaotai_delay_ms(1);
        }
    }
    /* The SDK callback ABI has no run identifier. As in the adapter, uninit
     * must join producers and no old callback may first enter after restart. */
    b.ops->uninit(b.self);
}

static void owner(void *arg)
{
    Run *r = arg;
    if (xiaotai_task_borrow_current(&r->owner_task) == XIAOTAI_OK)
        atomic_store(&r->owner_ready, true);
    /* Login owns this identity copy. Login replacement and session release
     * both require done, so the owner can borrow it without taking the gate. */
    Session *s = r->session;
#ifdef XIAOTAI_CLOUD_TIRTC
    r->pool_frame_bytes = xiaotai_mem_has_external()
        ? CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL
        : CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL;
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
    active = r;
    atomic_store(&pins, 0);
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
        !atomic_load(&r->cancel) && !(atomic_load(&s->gate) & DRAINING)) {
        if ((atomic_load(&r->phase) == STARTING && emit(r, RTC(READY))) || emit(r, RTC(CONNECTED)))
            r->delivery_failed = true;
        for (unsigned i = 0; i < r->count && !r->delivery_failed; ++i)
            post(r, &r->early[i]);
    }
    seal(r);
    if (r->delivery_failed)
        r->result = XIAOTAI_FAIL;
    /* Never erase the command while the caller is pinning its access. */
    for (;;) {
        int phase = atomic_load(&r->phase);
        if (phase == WRITING)
            xiaotai_signal_take(&r->wake, 20);
        else if (atomic_compare_exchange_weak(&r->phase, &phase, CLOSING))
            break;
    }
    emit(r, RTC(ENDED));
    if (!e)
        drain(r, b);
    if (r->invitation) {
        signal_lock(s);
        Invitation *slots[] = {&s->data->signals.incoming, &s->data->signals.outgoing};
        for (unsigned i = 0; i < 2; ++i)
            if (r->invitation_epoch == online_generation(s) && slots[i]->id == r->invitation)
                erase(slots[i], sizeof *slots[i]);
        signal_unlock(s);
    }
    const uint64_t closed_gen = r->generation;
    erase(&r->access, sizeof r->access);
    live_unpublish(r);
    atomic_store(&occupied, false);
    atomic_store(&r->done, true); /* final access; session caller reclaims */
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = closed_gen, .state = RTC(CLOSED), .result = XIAOTAI_OK,
    };
    (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &closed_ev, sizeof closed_ev);
    xiaotai_task_exit();
}

void cloud_rtc_collect(Session *s)
{
    Run *r = s->rtc;
    if (!r || !atomic_load(&r->done))
        return;
    xiaotai_signal_deinit(&r->wake);
    xiaotai_mem_free(r->roster);
    xiaotai_mem_free(r->pool);
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    s->rtc = NULL;
}

bool cloud_rtc_drain(Session *s)
{
    cloud_rtc_collect(s);
    if (!s->rtc)
        return true;
    atomic_store(&s->rtc->cancel, true);
    atomic_store(&s->rtc->bridge_state, BRIDGE_CLOSED);
    live_notify_call();
    wake(s->rtc);
    return false;
}

static xiaotai_err_t launch(Session *s, Mode mode, uint64_t generation)
{
    if (generation <= highest)
        return XIAOTAI_ERR_INVALID_STATE;
    Run *r = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r);
    if (!r)
        return XIAOTAI_ERR_NO_MEM;
    r->session = s;
    r->generation = generation;
    r->mode = mode;
    r->video.need_key = r->down_need_key = true;
    atomic_init(&r->control.state, FREE);
    atomic_init(&r->bridge_state, BRIDGE_OPEN);
    atomic_init(&r->audio.producing, false);
    atomic_init(&r->video.producing, false);
    atomic_init(&r->audio.full, false);
    atomic_init(&r->video.full, false);
    atomic_init(&r->phase, STARTING);
    atomic_init(&r->cancel, false);
    atomic_init(&r->done, false);
    atomic_init(&r->owner_ready, false);
    atomic_init(&r->down_audio_explicit, false);
    atomic_init(&r->down_audio_subscribed, false);
    atomic_init(&r->down_audio_stream, 0U);
    xiaotai_err_t e = xiaotai_signal_init(&r->wake);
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
            highest = previous;
            xiaotai_signal_deinit(&r->wake);
        }
    }
    if (e) {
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
    } else if (s->rtc || atomic_exchange(&occupied, true))
        e = XIAOTAI_ERR_BUSY;
    else {
        e = launch(s, mode, generation);
        if (e)
            atomic_store(&occupied, false);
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
    if (!r || r->mode != RTC(DIAL) || generation != r->generation || atomic_load(&r->cancel))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    int phase = atomic_load(&r->phase);
    if (phase == PENDING || phase == DIALING)
        e = XIAOTAI_ERR_BUSY;
    else if (phase != READY || !s->data->access.token[0] || ref.opaque[0] != s->serial ||
             ref.opaque[1] != s->access_generation ||
             !atomic_compare_exchange_strong(&r->phase, &phase, WRITING))
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        signal_lock(s);
        bool stale = (s->voip_access_id && s->voip_access_id != s->data->signals.outgoing.id &&
                      s->voip_access_id != s->data->signals.incoming.id) ||
                     (*s->data->access_room && strcmp(s->data->access_room, s->data->signals.room.id));
        signal_unlock(s);
        if (stale) {
            invalidate_access(s);
            atomic_store(&r->phase, READY);
            return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
        }
        if (*s->data->access_room) {
            r->roster = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->roster);
            if (!r->roster) {
                atomic_store(&r->phase, READY);
                return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
            }
            atomic_init(&r->roster->published, 0);
            atomic_init(&r->roster->pinned, 3);
        }
        r->invitation = s->voip_access_id;
        r->invitation_epoch = online_generation(s);
        strcpy(r->room, s->data->access_room);
        r->device = s->device_access;
        r->access = s->data->access;
        invalidate_access(s);
        atomic_store(&r->phase, PENDING);
        wake(r);
    }
    return cloud_leave(s, BUSINESS, e);
}
