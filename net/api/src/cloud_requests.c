// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/port/log.h"
#include "cloud_codec.h"
#include "cloud_payload.h"
#include "cloud_contact_book.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/clock.h"
#include "cloud_notice_internal.h"

/* Legacy business endpoints also return numeric zero. Authentication and
 * binding reports keep the strict public API contract. */
xiaotai_err_t cloud_request_business_result(xiaotai_err_t err, const xiaotai_api_result_t *r)
{
    return err == XIAOTAI_FAIL && !r->transport && r->status == 200 && r->has_code && r->code == 0
               ? XIAOTAI_OK : err;
}

static bool scene_without_video(xiaotai_cloud_service_profile_scene scene, bool previous, bool published)
{
    if (scene.op == XIAOTAI_CLOUD_SERVICE_PROFILE_OMIT)
        return previous;
    /* HTTP has committed. If MQTT failed, resume video where needed but
     * never disable a pool based on an incomplete publication. */
    return (published || previous) && scene.op == XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE &&
           scene.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           scene.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
}

#if XIAOTAI_FEATURE_WECHAT && XIAOTAI_FEATURE_VIDEO_CALL
static void publish_bridge(Session *s, xiaotai_cloud_service_profile_scene scene, bool published)
{
    if (scene.op == XIAOTAI_CLOUD_SERVICE_PROFILE_OMIT) return;
    signal_lock(s);
    Signals *state = &s->data->signals;
    /* A replacement starts a new offer even with identical codecs. Leave the
     * routing data intact for cancellation or rejection, but revoke access. */
    Invitation *slots[] = {&state->incoming, &state->secondary, &state->outgoing};
    for (size_t i = 0; i < sizeof slots / sizeof *slots; ++i) {
        Invitation *v = slots[i];
        if (!v->video_dir || !v->data) continue;
        if (s->voip_access_id == v->id) invalidate_access(s);
        erase(&v->data->access, sizeof v->data->access);
    }
    const bool active = published && s->online_ready && scene.op == XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE;
    state->bridge_up = active ? scene.up_video : 0;
    /* The gateway offers only MJPEG on the return leg. */
    state->bridge_down = active && (scene.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG ||
                                    scene.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE) ? scene.down_video : 0;
    signal_unlock(s);
}
#endif

static xiaotai_err_t profile(Session *s, const xiaotai_cloud_service_profile_fields *f, Request *r)
{
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = s->data->opts.http_ms};
    size_t len = 0;
    int64_t deadline = after_ms(api.timeout_ms);
    uint64_t version = cloud_token_copy(s, api.body);
    xiaotai_err_t err = submit_profile(&api, service(s, "device"), api.body, f, r, &len);
    err = cloud_session_result(s, version, deadline, err, &r->result, NULL);
    err = cloud_request_business_result(err, &r->result);
    if (err)
        return err;
    if (s->online_ready && s->online && len > 0) {
        /* MQTT alone needs the event discriminator. Reuse the response buffer. */
        static const char prefix[] = "{\"type\":\"device.profile\",";
        _Static_assert(sizeof r->json + sizeof prefix <= PRESENCE_PROFILE_MAX, "profile exceeds MQTT budget");
        _Static_assert(sizeof r->body >= PRESENCE_PROFILE_MAX, "profile staging buffer too small");
        const size_t size = sizeof prefix - 2 + len;
        memcpy(r->body, prefix, sizeof prefix - 1);
        memcpy(r->body + sizeof prefix - 1, r->json + 1, len);
        err = size <= XIAOTAI_PRESENCE_FRAME_MAX
                  ? xiaotai_presence_publish(s->online, r->body, size)
                  : presence_publish_profile(s->online, r->body, size);
        if (err) {
            r->failed_field = "mqtt.device.profile";
            r->result.body_bytes = 0; /* The staging buffer no longer contains the HTTP response. */
        }
    }
    const bool published = err == XIAOTAI_OK;
#if XIAOTAI_FEATURE_WECHAT && XIAOTAI_FEATURE_VIDEO_CALL
    publish_bridge(s, f->voip, published);
#endif
    CloudNoVideo *v = &s->data->no_video;
    v->stream = !XIAOTAI_FEATURE_LIVE_VIEW || scene_without_video(f->stream, v->stream, published);
    v->call = !CLOUD_DEVICE_CALL || scene_without_video(f->call, v->call, published);
    v->voip = !XIAOTAI_FEATURE_WECHAT || scene_without_video(f->voip, v->voip, published);
    return err;
}

static const char *const paths[] = {
    [PROFILE] = XIAOTAI_API_PATH_PROFILE,
#if XIAOTAI_FEATURE_ROOM
    [JOIN] = "/v1/call/group/device/join",
    [CREATE] = "/v1/call/group/device/create",
    [ASSIGN] = "/v1/call/group/device/assignment",
    [CONNECT] = "/v1/call/group/device/connect-token",
    [PRESENCE] = "/v1/call/group/device/presence",
    [LEAVE] = "/v1/call/group/device/leave",
#endif
#if CLOUD_DEVICE_CALL
    [INFO] = "/v1/call/device/info",
    [CALL] = "/v1/call/request",
    [REJECT_CALL] = "/v1/call/reject",
    [CANCEL] = "/v1/call/cancel",
    [HANGUP] = "/v1/call/hangup",
#endif
};

#if CLOUD_DEVICE_CALL || XIAOTAI_FEATURE_ROOM
static xiaotai_err_t decode(Session *s, const Input *a, Request *r)
{
    xiaotai_err_t e;
#if XIAOTAI_FEATURE_ROOM
    if (a->op == ASSIGN) {
        xiaotai_cloud_service_room room = {.id = ""};
        r->failed_field = "data";
        int data = xiaotai_json_get(&r->doc, 0, "data");
        if (data < 0 || (r->tokens[data].type != XIAOTAI_JSON_OBJECT && r->tokens[data].type != XIAOTAI_JSON_NULL))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        int i = xiaotai_json_find(&r->doc, 0, "data.room_id");
        int desired = xiaotai_json_get(&r->doc, data, "desired_state");
        bool want_assigned = false;
        if (desired >= 0) {
            char state[16];
            if ((e = read_text(r, "data.desired_state", state, sizeof state))) return e;
            want_assigned = !strcmp(state, "joined");
        } else {
            /* Legacy replies omit desired_state and indicate assignment by id. */
            want_assigned = i >= 0 && r->tokens[i].type != XIAOTAI_JSON_NULL;
        }
        if (want_assigned) {
            if ((e = read_text(r, "data.room_id", room.id, sizeof room.id)))
                return e;
            int code = xiaotai_json_find(&r->doc, 0, "data.room_code");
            if (code >= 0 && r->tokens[code].type != XIAOTAI_JSON_NULL &&
                (e = read_text(r, "data.room_code", room.code, sizeof room.code)))
                return e;
            r->failed_field = "data.room_code";
            if (desired >= 0 && decimal_field(room.code, 6)) return XIAOTAI_ERR_INVALID_RESPONSE;
            r->failed_field = "data.assignment_version";
            if (xiaotai_json_int(&r->doc, xiaotai_json_find(&r->doc, 0, "data.assignment_version"), &room.version) ||
                room.version < 0)
                return XIAOTAI_ERR_INVALID_RESPONSE;
            room.assigned = true;
        }
        signal_lock(s);
        if (!room.assigned || room.version >= s->data->signals.room.version) s->data->signals.room = room;
        *a->assigned = s->data->signals.room;
        signal_unlock(s);
    }
#endif
#if CLOUD_DEVICE_CALL
    if (a->op == CALL) {
        char room[64];
        if ((e = read_text(r, "data.room_id", room, sizeof room)))
            return e;
        if (strlen(room) >= a->cap)
            return XIAOTAI_ERR_INVALID_SIZE;
        strcpy(a->out, room);
    }
#endif
    if (a->op == CONNECT || a->op == INFO) {
        xiaotai_api_ai_t access = {.peer = ""};
        const bool group = XIAOTAI_FEATURE_ROOM && a->op == CONNECT;
        e = read_text(r, group ? "data.peer_id" : "data.device_id", access.peer, group ? sizeof access.peer : 65);
#if CLOUD_DEVICE_CALL
        if (!e && !group && strcmp(access.peer, a->peer))
            e = XIAOTAI_ERR_INVALID_RESPONSE;
#endif
        if (!e)
            e = read_text(r, "data.token", access.token, sizeof access.token);
        if (!e) {
#if XIAOTAI_FEATURE_ROOM
            int64_t hb = 0;
            xiaotai_json_int(&r->doc, xiaotai_json_find(&r->doc, 0, "data.heartbeat_seconds"), &hb);
            // A token lookup never ends a joined room or resets its due time.
            if (group)
                s->heartbeat_s = hb > 0 && hb <= 300 ? (uint32_t)hb : 30;
#endif
            s->voip_access_id = 0;
            strcpy(s->data->access_room, group ? a->link->room.id : a->room);
#if XIAOTAI_FEATURE_ROOM
            if (group) {
                signal_lock(s);
                if (a->link->room.version >= s->data->signals.room.version) s->data->signals.room = a->link->room;
                signal_unlock(s);
            }
#endif
            s->ai_access = false;
            s->device_access = !group;
            s->data->access = access;
            *a->access = (xiaotai_cloud_service_access){.ref = {{s->serial, ++s->access_generation}},
                                                        .heartbeat_s = group ? s->heartbeat_s : 0};
        }
        erase(&access, sizeof access);
        return e;
    }
    return 0;
}
#endif

static xiaotai_err_t request(Session *s, const Input *a, Request *r)
{
    if (a->op == PROFILE)
        return profile(s, a->profile, r);
#if CLOUD_DEVICE_CALL || XIAOTAI_FEATURE_ROOM
    if (!service(s, "call"))
        return XIAOTAI_ERR_NOT_FOUND;
    size_t len = 0;
    xiaotai_err_t e = payload(a, r, &len);
    if (e)
        return e;
#if XIAOTAI_FEATURE_ROOM
    if (a->op == LEAVE || (a->op == PRESENCE && a->state == XIAOTAI_CLOUD_SERVICE_LEFT)) {
        ++s->room_generation;
        s->next_room = 0;
    }
#endif
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = s->data->opts.http_ms};
    bool get = a->op == ASSIGN;
    e = cloud_session_request(s, &api, service(s, "call"), paths[a->op], get ? NULL : r->json,
                              get ? 0 : len, &r->result);
    e = cloud_request_business_result(e, &r->result);
    // This transport buffer is internal. A remote body that cannot fit
    // cannot be repaired by increasing a caller's output capacity.
    if (e == XIAOTAI_ERR_INVALID_SIZE)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (e)
        return e;
    size_t count;
    if (xiaotai_json_parse(r->body, r->result.body_bytes, r->tokens, 128, &count, &r->doc) ||
        r->tokens[0].type != XIAOTAI_JSON_OBJECT)
        return XIAOTAI_ERR_INVALID_RESPONSE;
#if XIAOTAI_FEATURE_ROOM
    if (a->op == PRESENCE && a->state == XIAOTAI_CLOUD_SERVICE_JOINED) {
        signal_lock(s);
        if (a->link->room.version >= s->data->signals.room.version) s->data->signals.room = a->link->room;
        signal_unlock(s);
        ++s->room_generation;
        s->data->joined = *a->link;
        s->joined_interval_s = s->heartbeat_s ? s->heartbeat_s : 30;
        s->next_room = after_ms(s->joined_interval_s * 1000);
        xiaotai_signal_give(&s->tick);
    }
    if (a->op == LEAVE) {
        signal_lock(s);
        if (!strcmp(a->assignment->id, s->data->signals.room.id))
            s->data->signals.room = (xiaotai_cloud_service_room){.id = ""};
        signal_unlock(s);
    }
#endif
    if (a->op == LEAVE || a->op == HANGUP || a->op == CANCEL)
        invalidate_access(s);
    return decode(s, a, r);
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

static xiaotai_err_t invoke(Session *s, Input a)
{
    Request *r = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r);
    if (!r)
        return XIAOTAI_ERR_NO_MEM;
    const int64_t start = xiaotai_time_us();
    xiaotai_err_t e = request(s, &a, r);
    const xiaotai_api_result_t *res = &r->result;
    if (a.op == HANGUP || a.op == CANCEL || a.op == REJECT_CALL) {
        if (e)
            XIAOTAI_LOGW("cloud", "END %s http_status=%d code=%lld transport=%d err=%d",
                         paths[a.op], res->status, (long long)res->code, (int)res->transport, (int)e);
        else
            XIAOTAI_LOGI("cloud", "END %s http_status=%d code=%lld err=0",
                         paths[a.op], res->status, (long long)res->code);
    } else if (a.op == CALL && res->has_code && res->code == 40202) {
        XIAOTAI_LOGW("cloud", "call request conflict http_status=%d code=40202 err=%d", res->status, (int)e);
    } else if (e && (a.op == PROFILE || a.op == CALL || a.op == ASSIGN || a.op == CREATE || a.op == JOIN)) {
        XIAOTAI_LOGW("cloud", "%s http_status=%d has_code=%d code=%lld transport=%d elapsed_ms=%lld field=%s err=%d msg=%s",
                     paths[a.op], res->status, res->has_code,
                     (long long)res->code, (int)res->transport, (long long)((xiaotai_time_us() - start) / 1000),
                     r->failed_field ? r->failed_field : (res->has_code ? "code" : "envelope"), (int)e, safe_message(r));
    }
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    return e;
}
static xiaotai_err_t run(Session *s, Input a)
{
    enum admission admission = a.op == REJECT_CALL ? REJECT : BUSINESS;
    xiaotai_err_t e = cloud_enter(s, admission);
    if (e)
        return e;
#if CLOUD_DEVICE_CALL
    char snapshot[64];
    if (a.op == REJECT_CALL) {
        e = field(a.room, sizeof snapshot, true);
        if (!e) {
            strcpy(snapshot, a.room);
            a.room = snapshot;
        }
    }
#endif
    if (!e)
        e = invoke(s, a);
    return cloud_leave(s, admission, e);
}
#if XIAOTAI_FEATURE_ROOM
// One in-flight renewal per session. Destruction must drain this job before
// freeing the session. Only admission borrows it; HTTP uses owned copies.
typedef struct Renewal {
    Session *session;
    Request request;
    char base[XIAOTAI_ENDPOINT_URL_MAX], token[1024];
    uint64_t login, room, ticket_version;
    uint32_t timeout_ms;
    size_t len;
    xiaotai_task_t task;
    bool committed;
    atomic_bool done;
    xiaotai_err_t result;
} Renewal;

#ifdef CLOUD_INTERLEAVING_TEST
void cloud_test_probe(const char *point);
#define RENEW_PROBE(point) cloud_test_probe(point)
#else
#define RENEW_PROBE(point) ((void)0)
#endif

// Serialize the transport handoff with LEFT, leave and login. TICK is
// exclusive against all of them; it is never held during network I/O.
static xiaotai_err_t submit_renewal(void *ctx, const xiaotai_api_request_t *request, xiaotai_api_reply_t *reply)
{
    Renewal *job = ctx;
    Session *s = job->session;
    RENEW_PROBE("renew");
    int64_t deadline = after_ms(request->timeout_ms);
    xiaotai_err_t e = cloud_enter_renewal(s, deadline);
    if (e)
        return e;
    xiaotai_api_request_t send = *request;
    send.timeout_ms = left_ms(deadline);
    job->committed = send.timeout_ms && s->renewal == job && s->next_room &&
                     job->login == s->login_generation && job->room == s->room_generation;
    cloud_leave(s, TICK, XIAOTAI_OK);
    if (!job->committed)
        return send.timeout_ms ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT;
    return xiaotai_api_http_transport(NULL, &send, reply);
}

static void renew(void *arg)
{
    Renewal *job = arg;
    Request *r = &job->request;
    xiaotai_api_t api = {.transport = submit_renewal,
                         .transport_ctx = job,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = job->timeout_ms};
    int64_t deadline = after_ms(api.timeout_ms);
    size_t size;
    job->result =
        xiaotai_api_session(&api, job->base, paths[PRESENCE], job->token, r->json, job->len, &size, &r->result);
    job->result = cloud_session_result(job->session, job->ticket_version, deadline, job->result, &r->result, NULL);
    job->result = cloud_request_business_result(job->result, &r->result);
    erase(job->token, sizeof job->token);
    erase(r, sizeof *r);
    RENEW_PROBE("renewed");
    atomic_store(&job->done, true);
    xiaotai_task_exit();
}

// Called under TICK or exclusive destruction. Preserve the launch cadence
// on success. Back off a failed, overdue request only for its original room.
bool cloud_collect_room(Session *s)
{
    Renewal *job = s->renewal;
    if (!job)
        return true;
    if (!atomic_load(&job->done))
        return false;
    if (job->result && s->next_room && job->login == s->login_generation && job->room == s->room_generation &&
        !left_ms(s->next_room))
        s->next_room = after_ms(s->joined_interval_s * 1000);
    s->renewal = NULL;
    xiaotai_mem_free(job);
    return true;
}

void cloud_repeat_room(Session *s)
{
    s->next_room = after_ms(s->joined_interval_s * 1000);
    Renewal *job = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *job);
    if (!job)
        return;
    job->session = s;
    job->login = s->login_generation;
    job->room = s->room_generation;
    job->timeout_ms = s->data->opts.http_ms;
    const char *base = service(s, "call");
    if (field(base, sizeof job->base, true)) {
        xiaotai_mem_free(job);
        return;
    }
    strcpy(job->base, base);
    job->ticket_version = cloud_token_copy(s, job->token);
    Input input = {.op = PRESENCE, .link = &s->data->joined, .state = XIAOTAI_CLOUD_SERVICE_JOINED};
    xiaotai_task_config_t cfg = {.name = "room_renew",
                                 .entry = renew,
                                 .arg = job,
                                 .stack_bytes = 12288,
                                 .stack = XIAOTAI_MEM_BULK,
                                 .priority = 4,
                                 .core = XIAOTAI_CORE_ANY};
    if (payload(&input, &job->request, &job->len) || xiaotai_task_create(&cfg, &job->task)) {
        erase(job, sizeof *job);
        xiaotai_mem_free(job);
        return;
    }
    s->renewal = job;
}
#endif
xiaotai_err_t xiaotai_cloud_service_profile(Session *s, const xiaotai_cloud_service_profile_fields *f)
{
    return run(s, (Input){.op = PROFILE, .profile = f});
}
xiaotai_err_t xiaotai_cloud_service_room_join(Session *s, const char *code, const char *password)
{
#if XIAOTAI_FEATURE_ROOM
    return run(s, (Input){.op = JOIN, .code = code, .password = password});
#else
    (void)s;
    (void)code;
    (void)password;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_create(Session *s, const char *password)
{
#if XIAOTAI_FEATURE_ROOM
    return run(s, (Input){.op = CREATE, .password = password});
#else
    (void)s;
    (void)password;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_assignment(Session *s, xiaotai_cloud_service_room *out)
{
#if XIAOTAI_FEATURE_ROOM
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_room){.id = ""};
    return run(s, (Input){.op = ASSIGN, .assigned = out});
#else
    (void)s;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_connect(Session *s, const xiaotai_cloud_service_link *link,
                                                 xiaotai_cloud_service_access *out)
{
#if XIAOTAI_FEATURE_ROOM
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_access){.heartbeat_s = 0};
    return run(s, (Input){.op = CONNECT, .link = link, .access = out});
#else
    (void)s;
    (void)link;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_presence(Session *s, const xiaotai_cloud_service_link *link,
                                                  xiaotai_cloud_service_state state)
{
#if XIAOTAI_FEATURE_ROOM
    return run(s, (Input){.op = PRESENCE, .link = link, .state = state});
#else
    (void)s;
    (void)link;
    (void)state;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_room_leave(Session *s, const xiaotai_cloud_service_room *room)
{
#if XIAOTAI_FEATURE_ROOM
    return run(s, (Input){.op = LEAVE, .assignment = room});
#else
    (void)s;
    (void)room;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
xiaotai_err_t xiaotai_cloud_service_call_info(Session *s, const char *peer, const char *room,
                                              xiaotai_cloud_service_access *out)
{
#if CLOUD_DEVICE_CALL
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_access){.heartbeat_s = 0};
    return run(s, (Input){.op = INFO, .peer = peer, .room = room, .access = out});
#else
    (void)s;
    (void)peer;
    (void)room;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
xiaotai_err_t xiaotai_cloud_service_call_request(Session *s, const char *peer, bool video, char *room, size_t cap)
{
#if CLOUD_DEVICE_CALL
#if !XIAOTAI_FEATURE_VIDEO_CALL
    if (video) {
        if (room && cap) *room = 0;
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
#endif
    if (!room || !cap)
        return XIAOTAI_ERR_INVALID_ARG;
    *room = 0;
    return run(s, (Input){.op = CALL, .peer = peer, .video = video, .out = room, .cap = cap});
#else
    (void)s;
    (void)peer;
    (void)video;
    if (room && cap) *room = 0;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
xiaotai_err_t xiaotai_cloud_service_call_reject(Session *s, const char *room)
{
#if CLOUD_DEVICE_CALL
    return run(s, (Input){.op = REJECT_CALL, .room = room});
#else
    (void)s;
    (void)room;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
xiaotai_err_t xiaotai_cloud_service_call_cancel(Session *s, const char *room)
{
#if CLOUD_DEVICE_CALL
    return run(s, (Input){.op = CANCEL, .room = room});
#else
    (void)s;
    (void)room;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
xiaotai_err_t xiaotai_cloud_service_call_hangup(Session *s, const char *room)
{
#if CLOUD_DEVICE_CALL
    return run(s, (Input){.op = HANGUP, .room = room});
#else
    (void)s;
    (void)room;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_contacts(Session *s, Contact *items, size_t cap, ContactStats *stats)
{
    if (stats)
        *stats = (ContactStats){.count = 0};
    if (items && cap <= 256)
        memset(items, 0, cap * sizeof *items);
#if CLOUD_CONTACTS
    if (!items || !stats || !s)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!cap || cap > 256)
        return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    BookReply book = {.api = {.transport = book_transport, .transport_ctx = &book,
                               .capacity = BOOK_INITIAL, .timeout_ms = s->data->opts.http_ms}};
    book.api.body = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, BOOK_INITIAL);
    if (!book.api.body)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
    size_t n = 0, count = 0;
    xiaotai_api_result_t r = {.path = NULL};
    const int64_t deadline = after_ms(book.api.timeout_ms);
    bool retry = false;
    uint64_t version = cloud_token_copy(s, book.api.body);
    e = xiaotai_api_contacts(&book.api, service(s, "call"), book.api.body, &n, &r);
    e = cloud_session_result(s, version, deadline, e, &r, &retry);
    if (retry) {
        erase(book.api.body, book.used);
        book.used = 0;
        book.api.timeout_ms = left_ms(deadline);
        cloud_token_copy(s, book.api.body);
        e = book.api.timeout_ms ? xiaotai_api_contacts(&book.api, service(s, "call"), book.api.body, &n, &r)
                                : XIAOTAI_ERR_TIMEOUT;
        e = revocation_result(e, &r);
    }
    e = response_error(e, &r);
    char *body = book.api.body;
    if (!e && (xiaotai_json_parse(body, n, NULL, 0, &count, NULL) || !count || count > BOOK_TOKENS))
        e = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!e) {
        xiaotai_json_token_t *tokens = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, count * sizeof *tokens);
        xiaotai_json_doc_t doc;
        if (!tokens)
            e = XIAOTAI_ERR_NO_MEM;
        else if (xiaotai_json_parse(body, n, tokens, count, &count, &doc))
            e = XIAOTAI_ERR_INVALID_RESPONSE;
        else
            e = keep_contacts(s, &doc, items, cap, stats);
        if (tokens)
            xiaotai_mem_free(tokens);
    }
    erase(body, book.used < XIAOTAI_API_TOKEN_MAX ? XIAOTAI_API_TOKEN_MAX : book.used);
    xiaotai_mem_free(body);
    return cloud_leave(s, BUSINESS, e);
#else
    (void)s;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_wechat_contact_get(Session *s, uint16_t index,
                                                       xiaotai_cloud_service_wechat_entry *out)
{
#if XIAOTAI_FEATURE_WECHAT
    if (out)
        *out = (xiaotai_cloud_service_wechat_entry){.name = ""};
    if (!s || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    if (!s->wechat_cache_gen)
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (index >= s->data->wechat_cache_count)
        e = XIAOTAI_ERR_NOT_FOUND;
    else {
        const WechatCacheEntry *entry = &s->data->wechat_cache[index];
        out->ref = (xiaotai_cloud_service_wechat_ref){
            {s->wechat_cache_gen, ((uint64_t)s->serial << 32) | (uint64_t)(index + 1U)}};
        memcpy(out->name, entry->contact.name, sizeof out->name);
        out->name[sizeof out->name - 1U] = '\0';
        out->video_capable = entry->video_capable;
        out->peer_video = entry->peer_video;
#if XIAOTAI_FEATURE_VIDEO_CALL
        if (entry->offer_absent && entry->video_capable) {
            signal_lock(s);
            if (s->online_ready) {
                out->bridge_up = s->data->signals.bridge_up;
                out->bridge_down = s->data->signals.bridge_down;
            }
            signal_unlock(s);
        }
#endif
    }
    return cloud_leave(s, BUSINESS, e);
#else
    (void)s;
    (void)index;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_ai_access(Session *s, xiaotai_cloud_service_access *out)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_access){.heartbeat_s = 0};
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    struct Work {
        char body[8192];
        xiaotai_api_ai_t access;
    } *w = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *w);
    if (!w)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = w->body,
                         .capacity = sizeof w->body,
                         .timeout_ms = s->data->opts.http_ms};
    xiaotai_api_result_t r = {.path = NULL};
    int64_t deadline = after_ms(api.timeout_ms);
    uint64_t version = cloud_token_copy(s, api.body);
    e = xiaotai_api_ai_token(&api, service(s, "ai"), api.body, &w->access, &r);
    e = cloud_session_result(s, version, deadline, e, &r, NULL);
    if (e != XIAOTAI_OK && cloud_request_business_result(e, &r) == XIAOTAI_OK)
        e = cloud_decode_ai(w->body, r.body_bytes, &w->access);
    e = response_error(e, &r);
    if (!e) {
        s->voip_access_id = 0;
        s->data->access_room[0] = 0;
        s->ai_access = true;
        s->device_access = false;
        s->data->access = w->access;
        out->ref = (xiaotai_cloud_service_access_ref){{s->serial, ++s->access_generation}};
    }
    erase(w, sizeof *w);
    xiaotai_mem_free(w);
    return cloud_leave(s, BUSINESS, e);
#else
    (void)s;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_ai_role_id(Session *s, xiaotai_cloud_service_access_ref ref,
                                               char *out, size_t cap)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, cap);
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    if (!s->ai_access || ref.opaque[0] != s->serial || ref.opaque[1] != s->access_generation)
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        size_t n = strlen(s->data->access.role) + 1;
        if (n > cap)
            e = XIAOTAI_ERR_INVALID_SIZE;
        else
            memcpy(out, s->data->access.role, n);
    }
    return cloud_leave(s, BUSINESS, e);
#else
    (void)s;
    (void)ref;
    if (out) memset(out, 0, cap);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_WECHAT
bool cloud_request_wx_call_id(const xiaotai_json_doc_t *doc, int obj, char *call, size_t cap)
{
    optional_field(doc, obj, "wx_call_id", call, cap);
    bool native_id = *call != 0;
    if (!native_id) optional_field(doc, obj, "call_id", call, cap);
    return native_id;
}
#endif
