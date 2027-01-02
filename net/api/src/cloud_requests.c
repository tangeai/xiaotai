// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/port/log.h"
#include "cloud_codec.h"
#include "cloud_payload.h"
#include "cloud_contact_book.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/clock.h"

/* Legacy business endpoints also return numeric zero. Authentication and
 * binding reports keep the strict public API contract. */
static xiaotai_err_t business_result(xiaotai_err_t err, const xiaotai_api_result_t *r)
{
    return err == XIAOTAI_FAIL && !r->transport && r->status == 200 && r->has_code && r->code == 0
               ? XIAOTAI_OK : err;
}

static bool call_end(Operation op)
{
    return op == HANGUP || op == CANCEL || op == REJECT_CALL;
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
    err = business_result(err, &r->result);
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
    e = business_result(e, &r->result);
    /* Both sides may finish the same room. Only a complete END reply can
     * confirm it is gone. Keep normal access invalidation on this path. */
    if (call_end(a->op) && e == XIAOTAI_FAIL && !r->result.transport && r->result.status == 200 &&
        r->result.has_code && r->result.code == 40400)
        e = XIAOTAI_OK;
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
    if (call_end(a.op)) {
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
    job->result = business_result(job->result, &r->result);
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
        if (entry->offer_absent && entry->video_capable) {
            signal_lock(s);
            if (s->online_ready) {
                out->bridge_up = s->data->signals.bridge_up;
                out->bridge_down = s->data->signals.bridge_down;
            }
            signal_unlock(s);
        }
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
    if (e != XIAOTAI_OK && business_result(e, &r) == XIAOTAI_OK)
        e = cloud_decode_ai(w->body, r.body_bytes, &w->access);
    e = response_error(e, &r);
    /* Reserve FAIL for an interrupted transfer or a temporary token miss.
     * A failed credential refresh must never replay the rejected request. */
    if (e == XIAOTAI_FAIL || e == XIAOTAI_ERR_TIMEOUT) {
        const bool interrupted = r.transport == XIAOTAI_FAIL || r.transport == XIAOTAI_ERR_TIMEOUT;
        const bool business = !r.transport && r.status == 200 && r.has_code;
        if ((r.status >= 400 && r.status < 500) || (business && r.code != -1))
            e = XIAOTAI_ERR_NOT_ALLOWED;
        else if (!interrupted && !business)
            e = XIAOTAI_ERR_INVALID_RESPONSE;
    }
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

/* Reject duplicate routing fields as well as malformed or truncated strings. */
static int member(const xiaotai_json_doc_t *doc, int obj, const char *key)
{
    int found = -1;
    for (size_t i = 1; i < doc->count; i++)
        if (doc->tokens[i].parent == obj && xiaotai_json_equals(doc, (int)i, key)) {
            if (found >= 0)
                return -2;
            found = (int)i + 1;
        }
    return found;
}

static bool signal_field(const xiaotai_json_doc_t *doc, int obj, const char *key, char *out, size_t cap)
{
    int i = member(doc, obj, key);
    return i == -1 || (i >= 0 && !xiaotai_json_string(doc, i, out, cap, NULL) && cloud_utf8(out));
}

#define CLOUD(name) XIAOTAI_CLOUD_SERVICE_##name
#if CLOUD_CONTACTS
/* Keep the offer in peer order. Camera flags and the original dial intent
 * can only narrow it. The business layer still matches local codecs. */
static uint8_t signal_video(const xiaotai_json_doc_t *doc, int obj, bool video, xiaotai_cloud_service_peer_video *peer,
                            xiaotai_cloud_service_voip_signal *wx, const Signals *state)
{
    xiaotai_json_view_t view;
    size_t len;
    const char *raw = xiaotai_json_raw(doc, obj, &len);
    if (!raw || xiaotai_json_view_parse(raw, len, NULL, &view)) return CLOUD(VOIP_AUDIO);
    *peer = peer_profile(view, wx != NULL);
    if (!video) return CLOUD(VOIP_AUDIO);
    bool send = peer->down_video >= CLOUD(CODEC_H264);
    bool receive = peer->up_video >= CLOUD(CODEC_H264);
#if XIAOTAI_FEATURE_WECHAT
    if (wx) {
        bool outgoing = wx->attempt != 0;
        uint8_t requested = state->outgoing.video_dir;
        if (peer_offer_absent(view)) {
            wx->bridge_up = state->bridge_up;
            wx->bridge_down = state->bridge_down;
            send = wx->bridge_up == CLOUD(CODEC_H264) || wx->bridge_up == CLOUD(CODEC_MJPEG);
            receive = wx->bridge_down == CLOUD(CODEC_MJPEG);
        }
        bool caller = camera_allowed(view, "wx_caller_camera_status");
        bool listener = camera_allowed(view, "wx_listener_camera_status");
        send &= outgoing ? caller && sends_video(requested) : listener;
        receive &= outgoing ? listener && receives_video(requested) : caller;
    }
#else
    (void)state;
#endif
    if (send) return receive ? CLOUD(VOIP_SENDRECV) : CLOUD(VOIP_SENDONLY);
    return receive ? CLOUD(VOIP_RECVONLY) : CLOUD(VOIP_AUDIO);
}
#endif

typedef xiaotai_cloud_service_voip_ref VoipRef;

#if XIAOTAI_FEATURE_WECHAT
static Invitation *invitation(Session *s, VoipRef ref)
{
    if (!s->online_ready || ref.opaque[0] != online_generation(s) || !ref.opaque[1]) return NULL;
    if (s->data->signals.incoming.id == ref.opaque[1]) return &s->data->signals.incoming;
    if (s->data->signals.secondary.id == ref.opaque[1]) return &s->data->signals.secondary;
    if (s->data->signals.outgoing.id == ref.opaque[1]) return &s->data->signals.outgoing;
    return NULL;
}
#endif

xiaotai_cloud_service_peer_match xiaotai_cloud_service_match_peer(
    const xiaotai_cloud_service_voip_contact *peer, const char *target)
{
#if XIAOTAI_FEATURE_WECHAT
    xiaotai_cloud_service_peer_match match = {.matches = false};
    if (!peer) return match;
    const char *fields[] = {peer->wx_user_openid, peer->wx_app_id, peer->wx_model_id, peer->name};
    for (unsigned i = 0; i < 4; ++i)
        if (field(fields[i], sizeof peer->wx_user_openid, i == 0) || !cloud_utf8(fields[i])) return match;
    /* Legacy calls permit empty application and model identifiers. */
    match.routable = true;
    match.matches = target && !strcmp(target, peer->wx_user_openid);
    return match;
#else
    (void)peer;
    (void)target;
    return (xiaotai_cloud_service_peer_match){0};
#endif
}

#if XIAOTAI_FEATURE_WECHAT
static xiaotai_err_t voip_result(const char *path, Request *r, xiaotai_err_t err)
{
    if (err) {
        xiaotai_api_result_t res = r ? r->result : (xiaotai_api_result_t){.path = NULL};
        XIAOTAI_LOGW("cloud", "%s http_status=%d has_code=%d code=%lld transport=%d err=%d msg=%s",
                     path, res.status, res.has_code, (long long)res.code, (int)res.transport, (int)err,
                     r ? safe_message(r) : "no-http");
    }
    return err;
}
#endif

xiaotai_err_t xiaotai_cloud_service_voip_access(Session *s, VoipRef ref, xiaotai_cloud_service_access *out)
{
#if XIAOTAI_FEATURE_WECHAT
    static const char path[] = "/v1/voip/access";
    if (!out) return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
    *out = (xiaotai_cloud_service_access){.heartbeat_s = 0};
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e) return voip_result(path, NULL, e);
    signal_lock(s);
    Invitation *v = invitation(s, ref);
    /* The RTC owner tracks the primary slot. Promote only when the previous
     * invitation has ended between delivery and acceptance. */
    if (v == &s->data->signals.secondary && !s->data->signals.incoming.id) {
        s->data->signals.incoming = *v;
        erase(v, sizeof *v); /* Move: the primary now owns the payload. */
        v = &s->data->signals.incoming;
    }
    if (!v || v == &s->data->signals.secondary || !v->data || !v->data->access.token[0])
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        invalidate_access(s);
        s->device_access = false;
        s->data->access = v->data->access;
        s->voip_access_id = v->id;
        out->ref = (xiaotai_cloud_service_access_ref){{s->serial, s->access_generation}};
    }
    signal_unlock(s);
    return cloud_leave(s, BUSINESS, voip_result(path, NULL, e));
#else
    (void)s;
    (void)ref;
    if (out) memset(out, 0, sizeof *out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_WECHAT
static void remember_cancel(Session *s, const char *openid);
static void retire_outgoing(Signals *state, const Invitation *v);
static bool ambiguous_target(const Session *s, const char *openid);
typedef xiaotai_cloud_service_voip_signal WxEvent;
typedef struct {
    size_t len;
    bool local, http_id, mqtt_id, openid, bound;
} WxRing;
typedef struct {
    WxEvent event;
    WxRing rings[2];
    unsigned count;
} WxReplay;

static void log_ring(WxRing ring, const char *outcome)
{
    XIAOTAI_LOGI("cloud", "len=%zu local_from=%d has_http_id=%d has_mqtt_id=%d has_openid=%d outcome=%s",
                 ring.len, ring.local, ring.http_id, ring.mqtt_id, ring.openid, outcome);
}

static xiaotai_err_t wx_notice(Session *s, const xiaotai_json_doc_t *doc, int obj, unsigned kind,
                               const char *data, size_t size, WxReplay *pending);
static xiaotai_err_t emit_wx(Session *s, const WxEvent *event);

static xiaotai_err_t voip_call_entered(Session *s, const xiaotai_cloud_service_voip_contact *c, uint8_t dir,
                                       uint64_t attempt)
{
    static const char path[] = "/v1/voip/device/call";
    const char *fields[] = {c->wx_app_id, c->wx_user_openid, c->wx_model_id, c->name};
    const char *keys[] = {"wx_app_id", "wx_user_openid", "wx_model_id"};
    for (unsigned i = 0; i < 4; i++) {
        xiaotai_err_t err = field(fields[i], 65, i == 1);
        if (err) return voip_result(path, NULL, err);
        if (!cloud_utf8(fields[i])) return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
    }
    if (!s->online_ready || attempt == s->data->signals.last_attempt)
        return voip_result(path, NULL, XIAOTAI_ERR_INVALID_STATE);
    if (!service(s, "voip")) return voip_result(path, NULL, XIAOTAI_ERR_NOT_FOUND);
    Request *r = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r);
    if (!r) return voip_result(path, NULL, XIAOTAI_ERR_NO_MEM);
    EarlySignal *early = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, EARLY_SIGNAL_SLOTS, sizeof *early);
    if (!early) {
        xiaotai_mem_free(r);
        return voip_result(path, NULL, XIAOTAI_ERR_NO_MEM);
    }
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, r->json, sizeof r->json);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "device_id", s->data->device);
    for (unsigned i = 0; i < 3; i++)
        xiaotai_json_put_string(&w, keys[i], fields[i]);
    /* Platform camera status uses 0 for enabled and 1 for disabled. */
    const int caller_camera_status = !sends_video(dir);
    const int listener_camera_status = !receives_video(dir);
    xiaotai_json_put_string(&w, "wx_room_type", dir ? "video" : "voice");
    xiaotai_json_put_int(&w, "wx_version_type", 0);
    xiaotai_json_put_int(&w, "calling_timeout_sec", CLOUD_RING_TIMEOUT_S);
    xiaotai_json_put_int(&w, "wx_caller_camera_status", caller_camera_status);
    xiaotai_json_put_int(&w, "wx_listener_camera_status", listener_camera_status);
    xiaotai_json_object_end(&w);
    size_t len, count;
    xiaotai_err_t e = xiaotai_json_writer_end(&w, &len);
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = s->data->opts.http_ms};
    signal_lock(s);
    Invitation *v = &s->data->signals.outgoing;
    if (v->attempt) e = XIAOTAI_ERR_BUSY;
    if (!e) {
        s->data->signals.early = early;
        v->attempt = attempt;
        v->video_dir = dir;
        v->strict_call_id_only = ambiguous_target(s, c->wx_user_openid);
        strcpy(v->openid, c->wx_user_openid);
        s->data->signals.last_attempt = attempt;
    }
    signal_unlock(s);
    if (!e) {
        e = cloud_session_request(s, &api, service(s, "voip"), path, r->json, len, &r->result);
        e = business_result(e, &r->result);
        char id[65] = {0};
        if (!e) {
            e = xiaotai_json_parse(r->body, r->result.body_bytes, r->tokens, 128, &count, &r->doc);
            if (!e) {
                int data = member(&r->doc, 0, "data");
                if (data == -2 || (data >= 0 && r->tokens[data].type != XIAOTAI_JSON_NULL &&
                                  (r->tokens[data].type != XIAOTAI_JSON_OBJECT ||
                                   !signal_field(&r->doc, data, "call_id", id, sizeof id))))
                    e = XIAOTAI_ERR_INVALID_RESPONSE;
            }
        }
        signal_lock(s);
        if (e)
            cloud_clear_invitation(v);
        else {
            strcpy(v->call, id);
            v->id = ++s->data->signals.next;
        }
        /* Only validated WeChat envelopes enter these slots. Resolve both
         * before a concurrent cancel can inspect the HTTP result. A terminal
         * event supersedes an answer that has not been published yet. */
        WxReplay pending = {.count = 0};
        s->data->signals.early = NULL;
        for (unsigned i = 0; i < EARLY_SIGNAL_SLOTS; ++i) {
            EarlySignal *slot = &early[i];
            if (!slot->size) break;
            if (!e && v->attempt && !xiaotai_json_parse(slot->data, slot->size, r->tokens, 128, &count, &r->doc))
                e = wx_notice(s, &r->doc, member(&r->doc, 0, "payload"), slot->kind, slot->data, slot->size, &pending);
        }
        if (e && v->attempt) {
            retire_outgoing(&s->data->signals, v);
            cloud_clear_invitation(v);
        }
        /* A woken receiver can retire the outgoing slot before emit_wx
         * returns. Keep its terminal event ordered after this answer
         * without holding the signal mutex across either publication. */
        WxEvent terminal = {0};
        bool publishing = pending.event.attempt && pending.event.kind == CLOUD(VOIP_ANSWERED);
        if (publishing) s->data->signals.after_answer = &terminal;
        signal_unlock(s);
        if (pending.event.attempt) e = emit_wx(s, &pending.event);
        if (publishing) {
            signal_lock(s);
            s->data->signals.after_answer = NULL;
            signal_unlock(s);
            if (terminal.attempt) {
                xiaotai_err_t ended = emit_wx(s, &terminal);
                if (!e) e = ended;
            }
        }
        const bool answered = !e && pending.event.kind == CLOUD(VOIP_ANSWERED);
        for (unsigned i = 0; i < pending.count; ++i)
            log_ring(pending.rings[i], pending.rings[i].bound && answered ? "bound" : "drop");
    }
    voip_result(path, r, e);
    erase(early, EARLY_SIGNAL_SLOTS * sizeof *early);
    xiaotai_mem_free(early);
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    return e;
}
#endif

xiaotai_err_t xiaotai_cloud_service_voip_call(Session *s, const xiaotai_cloud_service_voip_contact *c, uint8_t dir,
                                              uint64_t attempt)
{
#if XIAOTAI_FEATURE_WECHAT
    static const char path[] = "/v1/voip/device/call";
    if (!s || !c || !attempt || dir > CLOUD(VOIP_RECVONLY)) return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
    const char *fields[] = {c->wx_app_id, c->wx_user_openid, c->wx_model_id, c->name};
    for (unsigned i = 0; i < 4; i++) {
        xiaotai_err_t err = field(fields[i], 65, i == 1);
        if (err) return voip_result(path, NULL, err);
        if (!cloud_utf8(fields[i])) return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
    }
#if !XIAOTAI_FEATURE_VIDEO_CALL
    if (dir != CLOUD(VOIP_AUDIO)) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e) return voip_result(path, NULL, e);
    return cloud_leave(s, BUSINESS, voip_call_entered(s, c, dir, attempt));
#else
    (void)s;
    (void)c;
    (void)dir;
    (void)attempt;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_voip_call_by_ref(Session *s, xiaotai_cloud_service_wechat_ref ref, uint8_t dir,
                                                     uint64_t attempt)
{
#if XIAOTAI_FEATURE_WECHAT
    static const char path[] = "/v1/voip/device/call";
    if (!s || !attempt || dir > CLOUD(VOIP_RECVONLY) || (ref.opaque[0] == 0U && ref.opaque[1] == 0U))
        return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
#if !XIAOTAI_FEATURE_VIDEO_CALL
    if (dir != CLOUD(VOIP_AUDIO)) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e) return voip_result(path, NULL, e);
    const uint32_t ref_serial = (uint32_t)(ref.opaque[1] >> 32);
    const uint32_t slot1 = (uint32_t)(ref.opaque[1] & UINT32_MAX);
    if (!s->online_ready || !s->wechat_cache_gen || ref.opaque[0] != s->wechat_cache_gen ||
        ref_serial != s->serial || slot1 == 0U || (slot1 - 1U) >= s->data->wechat_cache_count) {
        return cloud_leave(s, BUSINESS, voip_result(path, NULL, XIAOTAI_ERR_INVALID_STATE));
    }
    xiaotai_cloud_service_voip_contact contact = s->data->wechat_cache[slot1 - 1U].contact;
    e = voip_call_entered(s, &contact, dir, attempt);
    erase(&contact, sizeof contact);
    return cloud_leave(s, BUSINESS, e);
#else
    (void)s;
    (void)ref;
    (void)dir;
    (void)attempt;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_WECHAT
/* Before the first ring, even a known HTTP ID may be omitted on MQTT. Keep the target
 * ambiguous for one advertised ringing interval. Never evict a live guard. */
static void remember_cancel(Session *s, const char *openid)
{
    const int64_t now = xiaotai_time_us();
    const int64_t until = now + CLOUD_RING_TIMEOUT_S * 1000000LL;
    PendingCancel *slot = NULL;
    for (size_t i = 0; i < sizeof s->data->ambiguous / sizeof s->data->ambiguous[0]; ++i) {
        PendingCancel *p = &s->data->ambiguous[i];
        if (p->until <= now) slot = p;
        else if (!strcmp(p->openid, openid)) {
            slot = p;
            break;
        }
    }
    if (slot) {
        strcpy(slot->openid, openid);
        slot->until = until;
    } else {
        /* Fail closed for uncorrelated replies when every slot is occupied. */
        s->overflow_until = until;
    }
}

static bool ambiguous_target(const Session *s, const char *openid)
{
    const int64_t now = xiaotai_time_us();
    if (s->overflow_until > now) return true;
    for (size_t i = 0; i < sizeof s->data->ambiguous / sizeof s->data->ambiguous[0]; ++i)
        if (s->data->ambiguous[i].until > now && (!*openid || !strcmp(s->data->ambiguous[i].openid, openid)))
            return true;
    return false;
}

static void retire_ids(Signals *state, const char *call, const char *room)
{
    if (!*call && !*room) return;
    unsigned i = state->cancel_next;
    state->cancelled[i].bound = false;
    strcpy(state->cancelled[i].call, call);
    strcpy(state->cancelled[i].room, room);
    state->cancel_next = (i + 1) % (sizeof state->cancelled / sizeof state->cancelled[0]);
}

static void retire_outgoing(Signals *state, const Invitation *v)
{
    unsigned slot = state->cancel_next;
    retire_ids(state, v->call, v->room);
    if (*v->room) state->cancelled[slot].bound = true;
}
#endif

xiaotai_err_t xiaotai_cloud_service_voip_cancel(Session *s, uint64_t attempt)
{
#if XIAOTAI_FEATURE_WECHAT
    static const char path[] = "/v1/voip/device/cancel";
    if (!attempt) return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e) return voip_result(path, NULL, e);
    signal_lock(s);
    Invitation *v = &s->data->signals.outgoing;
    if (!s->online_ready || v->attempt != attempt)
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        if (!*v->room) remember_cancel(s, v->openid);
        retire_outgoing(&s->data->signals, v);
        if (v->id && s->voip_access_id == v->id) invalidate_access(s);
        cloud_clear_invitation(v);
    }
    signal_unlock(s);
    return cloud_leave(s, BUSINESS, voip_result(path, NULL, e));
#else
    (void)s;
    (void)attempt;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_WECHAT
/* The RTC service owns HTTP authentication. Only encode the invitation
 * here, without a session bearer or a media access token. */
static xiaotai_err_t reject_http(Session *s, VoipRef ref, uint8_t reason)
{
    const char *path = CLOUD_REJECT_PATH;
    if (reason != CLOUD(VOIP_DECLINED) && reason != CLOUD(VOIP_BUSY)) return voip_result(path, NULL, XIAOTAI_ERR_INVALID_ARG);
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    /* Contention has not sent a request. Only diagnose terminal errors. */
    if (e) return e == XIAOTAI_ERR_BUSY ? e : voip_result(path, NULL, e);
    Request *r = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r);
    size_t len = 0;
    signal_lock(s);
    Invitation *v = invitation(s, ref);
    if (!v || v->attempt || !v->data)
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (!r)
        e = XIAOTAI_ERR_NO_MEM;
    else {
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, r->body, sizeof r->body);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "wx_app_id", v->app);
        xiaotai_json_put_string(&w, "wx_model_id", v->model);
        xiaotai_json_put_string(&w, "wx_session_token", v->data->server);
        xiaotai_json_put_string(&w, "wx_room_id", v->room);
        xiaotai_json_put_string(&w, "wx_payload", v->data->payload);
        const Invitation *out = &s->data->signals.outgoing;
        const bool waiting = reason == CLOUD(VOIP_BUSY) && out->attempt && !*out->room;
        xiaotai_json_put_int(&w, "hangup_reason", waiting ? 5 : 7);
        xiaotai_json_object_end(&w);
        e = xiaotai_json_writer_end(&w, &len);
    }
    signal_unlock(s);
    if (!e) e = cloud_reject_invite(s, r->body);
    /* Only contention allows the caller to retry. A failed notification
     * still terminates the local invitation, including on allocation failure. */
    if (e != XIAOTAI_ERR_BUSY) {
        signal_lock(s);
        v = invitation(s, ref);
        if (v && !v->attempt) {
            if (s->voip_access_id == v->id) invalidate_access(s);
            cloud_clear_invitation(v);
        }
        signal_unlock(s);
        voip_result(path, NULL, e);
    }
    if (r) {
        erase(r, sizeof *r);
        xiaotai_mem_free(r);
    }
    return cloud_leave(s, BUSINESS, e);
}
#endif

xiaotai_err_t xiaotai_cloud_service_voip_reject(Session *s, VoipRef ref, uint8_t reason)
{
#if XIAOTAI_FEATURE_WECHAT
    return reject_http(s, ref, reason);
#else
    (void)s;
    (void)ref;
    (void)reason;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_cloud_service_reject_invitation(
    Session *s, const xiaotai_cloud_service_reject_request *request)
{
#if XIAOTAI_FEATURE_WECHAT
    if (!s || !request || (request->reason != CLOUD(VOIP_DECLINED) && request->reason != CLOUD(VOIP_BUSY)))
        return XIAOTAI_ERR_INVALID_ARG;
    const VoipRef ref = request->invitation;
    if (!ref.opaque[0] && !ref.opaque[1]) return XIAOTAI_ERR_INVALID_ARG;
    if (!ref.opaque[0] || !ref.opaque[1]) return XIAOTAI_ERR_INVALID_STATE;
    return reject_http(s, ref, (uint8_t)request->reason);
#else
    (void)s;
    (void)request;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_ROOM
static xiaotai_err_t room_notice(Session *s, const xiaotai_json_doc_t *doc, bool close)
{
    xiaotai_cloud_service_room_signal event = {.online_generation = online_generation(s),
                                               .kind = close ? CLOUD(ROOM_CLOSED) : CLOUD(ROOM_ASSIGNMENT_CHANGED)};
    if (xiaotai_json_int(doc, member(doc, 0, "assignment_version"), &event.assignment_version) ||
        event.assignment_version < 0 || event.assignment_version > INT64_C(9007199254740991) ||
        !signal_field(doc, 0, "room_id", event.room_id, sizeof event.room_id))
        return XIAOTAI_OK;
    if (!close) {
        char request[65] = {0}, ack[512];
        int64_t expires;
        if (!signal_field(doc, 0, "request_id", request, sizeof request) || !*request ||
            xiaotai_json_int(doc, member(doc, 0, "expires_at"), &expires) || expires <= 0 ||
            (xiaotai_clock_synced() && expires <= xiaotai_clock_unix_ms() / 1000))
            return XIAOTAI_OK;
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, ack, sizeof ack);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "request_id", request);
        xiaotai_json_put_bool(&w, "ack", true);
        xiaotai_json_object_end(&w);
        size_t size;
        if (xiaotai_json_writer_end(&w, &size) || xiaotai_presence_publish(s->online, ack, size)) return XIAOTAI_FAIL;
    }
    if (!signal_try_lock(s)) return XIAOTAI_FAIL;
    Signals *state = &s->data->signals;
    xiaotai_err_t e = XIAOTAI_OK;
    bool current = close ? *event.room_id && !strcmp(event.room_id, state->room.id) &&
                               event.assignment_version >= state->room.version &&
                               event.assignment_version >= state->version
                         : !state->version_known || event.assignment_version > state->version;
    if (current && atomic_load(&s->receiving)) {
        e = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL, NULL, &event, sizeof event);
        if (!e) {
            state->version_known = true;
            state->version = event.assignment_version;
            if (close) {
                strcpy(state->closed_room, event.room_id);
                state->room = (xiaotai_cloud_service_room){.version = event.assignment_version};
                xiaotai_signal_give(&s->tick);
            }
        }
    }
    signal_unlock(s);
    return e;
}
#endif

static bool wechat(const char *channel)
{
    return !strcmp(channel, "wx") || !strcmp(channel, "wechat") || !strcmp(channel, "voip");
}

#if CLOUD_CONTACTS
static void optional_field(const xiaotai_json_doc_t *doc, int obj, const char *key, char *out, size_t cap)
{
    if (!signal_field(doc, obj, key, out, cap)) *out = 0;
}
#endif

#if XIAOTAI_FEATURE_WECHAT
static xiaotai_err_t emit_wx(Session *s, const WxEvent *event)
{
    xiaotai_err_t e = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL, NULL, event, sizeof *event);
    if (e && event->kind < CLOUD(VOIP_CANCELLED)) {
        signal_lock(s);
        Invitation *cur = invitation(s, event->ref);
        if (cur) {
            if (cur == &s->data->signals.outgoing) {
                if (!*cur->room) remember_cancel(s, cur->openid);
                retire_outgoing(&s->data->signals, cur);
            }
            cloud_clear_invitation(cur);
        }
        signal_unlock(s);
    }
    return e;
}

/* Consume the signal lock, leaving the next publication to the replay
 * owner if the matching answer has not finished posting yet. */
static xiaotai_err_t publish_wx_locked(Session *s, const WxEvent *event, bool outgoing)
{
    WxEvent *slot = s->data->signals.after_answer;
    bool defer = outgoing && event->kind >= CLOUD(VOIP_CANCELLED) && slot;
    if (defer) *slot = *event;
    signal_unlock(s);
    return defer ? XIAOTAI_OK : emit_wx(s, event);
}

/* Preserve the RTC identity on local cancel. A peer terminal signal
 * invalidates it before the business owner can react by requesting IDLE. */
static void peer_ended_locked(Session *s, Invitation *v, bool outgoing)
{
    Signals *state = &s->data->signals;
    if (state->rtc_invitation == v->id) state->rtc_invitation = 0;
    if (outgoing) {
        if (!*v->room) remember_cancel(s, v->openid);
        retire_outgoing(state, v);
    }
    cloud_clear_invitation(v);
}

static xiaotai_err_t wx_notice(Session *s, const xiaotai_json_doc_t *doc, int obj, unsigned kind, const char *data,
                               size_t size, WxReplay *pending)
{
    const bool replayed = pending != NULL;
    char call[65] = {0}, openid[65] = {0}, from[65] = {0}, room[129] = {0};
    if (!signal_field(doc, obj, "wx_room_id", room, sizeof room)) return XIAOTAI_OK;
    /* Invalid optional values are absent, but duplicate routing keys are ambiguous. */
    if (member(doc, obj, "wx_call_id") == -2 || member(doc, obj, "call_id") == -2 ||
        member(doc, obj, "wx_user_openid") == -2 || member(doc, obj, "wx_from") == -2)
        return XIAOTAI_OK;
    optional_field(doc, obj, "wx_call_id", call, sizeof call);
    bool native_id = *call != 0;
    if (!native_id) optional_field(doc, obj, "call_id", call, sizeof call);
    optional_field(doc, obj, "wx_user_openid", openid, sizeof openid);
    optional_field(doc, obj, "wx_from", from, sizeof from);
    if (!replayed) signal_lock(s);
    Signals *state = &s->data->signals;
    Invitation *out = &state->outgoing;
    bool local = *from && !strcmp(from, s->data->device);
    bool binding = kind == CLOUD(CALL_INCOMING) || kind == CLOUD(CALLEE_ANSWERED);
    bool bare = !*from && !*call && !*openid;
    bool bare_during_outgoing = out->attempt && binding && bare;
    bool candidate = out->attempt && (local || (!*from && (!binding || !bare)));
    bool by_call = *call && !strcmp(call, out->call);
    bool early = candidate && !out->id && (*call || binding);
    bool match = *openid && !strcmp(openid, out->openid);
    bool http_id = *out->call != 0;
    WxRing ring = {size, local, http_id, *call != 0, *openid != 0, false};
    bool strict = out->strict_call_id_only;
    const char *outcome = "drop";
    bool by_target = candidate && binding && out->id &&
                     (!*call || (!http_id && local && (match || (native_id && !*openid))));
    bool outgoing = false;
    bool emit = false;
    WxEvent event = {.online_gen = online_generation(s)};
    xiaotai_err_t e = XIAOTAI_OK;
    if (!atomic_load(&s->receiving)) goto done;
    /* A rejected, unbound room may be reused by an exact HTTP match.
     * Previously bound rooms and cancelled IDs remain final. */
    bool retired_room = false;
    for (size_t i = 0; i < sizeof state->cancelled / sizeof state->cancelled[0]; ++i) {
        if (*call && !strcmp(call, state->cancelled[i].call)) goto done;
        if (*room && !strcmp(room, state->cancelled[i].room)) {
            if (state->cancelled[i].bound && candidate && binding) goto done;
            retired_room = true;
        }
    }
    if (retired_room && candidate && binding && !by_call && !(early && *call)) {
        if (replayed && *call) retire_ids(state, call, room);
        goto done;
    }
    if (candidate && binding) {
        /* A legacy call_id alias still requires target corroboration. Never
         * retire the current HTTP ID on a contradictory target. */
        if ((*openid && !match) || (*call && !native_id && !match)) {
            if (!retired_room) retire_ids(state, by_call || early ? "" : call, room);
            goto done;
        }
        if (!early && http_id && *call && !by_call) {
            retire_ids(state, call, room);
            goto done;
        }
        if (!*openid && ambiguous_target(s, openid)) strict = true;
        if (strict && !by_call && !(early && *call)) {
            retire_ids(state, call, room);
            goto done;
        }
    }
    if (early) {
        for (unsigned i = 0; state->early && i < EARLY_SIGNAL_SLOTS && size <= PRESENCE_SIGNAL_MAX; ++i) {
            EarlySignal *slot = &state->early[i];
            if (slot->size == size && !memcmp(slot->data, data, size)) break;
            if (slot->size) continue;
            memcpy(slot->data, data, size);
            slot->size = (uint16_t)size;
            slot->kind = (uint8_t)kind;
            outcome = "cached";
            break;
        }
        goto done;
    }
    /* Only a terminal signal can use a room established by a matching call ID. */
    outgoing = candidate && (by_call || by_target || (!binding && !*call && *room && !strcmp(room, out->room)));
    if ((local || replayed || (candidate && binding)) && !outgoing) {
        if (binding && (replayed || (out->strict_call_id_only && !strcmp(openid, out->openid))))
            retire_ids(state, call, room);
        goto done;
    }
    Invitation *v = outgoing ? out : &state->incoming;
    if (!outgoing) {
        Invitation *other = &state->secondary;
        if (binding) {
            /* Never replace the ringing or connected primary. Duplicate
             * notifications and overflow must not evict either reference. */
            if ((v->id && !strcmp(v->room, room)) || (other->id && !strcmp(other->room, room))) goto done;
            if (v->id) v = other;
            if (v->id) goto done;
        } else if (other->id && (*call ? !strcmp(other->call, call) : !strcmp(other->room, room))) {
            v = other;
        }
    }
    event.attempt = v->attempt;
    event.video = xiaotai_json_equals(doc, member(doc, obj, "wx_room_type"), "video");
    event.video_dir = signal_video(doc, obj, event.video && binding, &event.peer_video, &event, state);
    if (binding) {
        if (!*room || (v->id && !strcmp(v->room, room)) || (outgoing && *v->room)) goto done;
        if (kind == CLOUD(CALLEE_ANSWERED) && !outgoing) goto done;
        Invitation next = {.attempt = v->attempt, .strict_call_id_only = v->strict_call_id_only};
        if (event.bridge_up || event.bridge_down) next.video_dir = event.video_dir;
        InvitationData fields = {.server = ""};
#define WX(key, dst) signal_field(doc, obj, key, dst, sizeof dst)
        bool ok = WX("peer_id", fields.access.peer) && *fields.access.peer && WX("token", fields.access.token) &&
                  *fields.access.token;
#undef WX
#define OPTIONAL(key, dst) optional_field(doc, obj, key, dst, sizeof dst)
        OPTIONAL("wx_app_id", next.app);
        OPTIONAL("wx_model_id", next.model);
        OPTIONAL("wx_server_token", fields.server);
        OPTIONAL("wx_payload", fields.payload);
        OPTIONAL("wx_user_remark", event.name);
#undef OPTIONAL
        if (ok) {
            next.data = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof fields);
            if (next.data) *next.data = fields;
            else e = XIAOTAI_ERR_NO_MEM;
        }
        erase(&fields, sizeof fields);
        if (next.data) {
            strcpy(next.call, outgoing && !*call ? out->call : call);
            if (outgoing) strcpy(next.openid, out->openid);
            strcpy(next.room, room);
            next.id = outgoing ? v->id : ++state->next;
            *v = next;
        }
        erase(&next, sizeof next);
        if (!ok || e) goto done;
        event.kind = outgoing ? CLOUD(VOIP_ANSWERED) : CLOUD(VOIP_INCOMING);
    } else {
        if (!v->id || (*call ? strcmp(call, v->call) : (!*room || strcmp(room, v->room)))) goto done;
        event.kind = kind == CLOUD(CALL_CANCEL)   ? CLOUD(VOIP_CANCELLED)
                     : kind == CLOUD(CALL_REJECT) ? CLOUD(VOIP_REJECTED)
                                                  : CLOUD(VOIP_ENDED);
    }
    event.ref = (VoipRef){{event.online_gen, v->id}};
    emit = true;
    if (event.kind >= CLOUD(VOIP_CANCELLED)) peer_ended_locked(s, v, outgoing);
done:
    if (pending) {
        if (emit) pending->event = event;
        ring.bound = emit;
        if (binding) pending->rings[pending->count++] = ring;
        return e;
    }
    if (emit) {
        e = publish_wx_locked(s, &event, outgoing);
        if (!e) outcome = outgoing ? "bound" : "incoming";
    } else signal_unlock(s);
    if (bare_during_outgoing)
        XIAOTAI_LOGW("cloud", "len=%zu has_from=0 local_from=0 has_http_id=%d has_mqtt_id=0 "
                     "has_openid=0 openid_match=0 strict=%d outcome=%s",
                     size, http_id, strict, outcome);
    else if (binding)
        log_ring(ring, outcome);
    return e;
}
#endif

#if CLOUD_CONTACTS
static xiaotai_err_t emit_contacts(uint64_t generation, xiaotai_cloud_service_contacts_scope scope)
{
    const xiaotai_cloud_service_contacts_updated update = {.online_generation = generation, .scope = scope};
    return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, NULL, &update, sizeof update);
}
#endif

xiaotai_err_t cloud_signal(void *ctx, presence_source_t source, const char *data, size_t size)
{
    Session *s = ctx;
    if (!atomic_load(&s->receiving))
        return XIAOTAI_OK;
#if CLOUD_CONTACTS
    xiaotai_cloud_service_call_signal event = {.online_generation = online_generation(s)};
    if (source == PRESENCE_CONTACTS_RETRY)
        return emit_contacts(event.online_generation, CLOUD(CONTACTS_ALL));
#endif
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
    size_t count;
    if (xiaotai_json_parse(data, size, tokens, 128, &count, &doc) || tokens[0].type != XIAOTAI_JSON_OBJECT)
        return size > XIAOTAI_PRESENCE_FRAME_MAX ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK;
    int payload = member(&doc, 0, "payload");
    char channel[32] = {0}, nested[32] = {0};
    if (payload == -2 || !signal_field(&doc, 0, "channel", channel, sizeof channel) ||
        (payload >= 0 && !signal_field(&doc, payload, "channel", nested, sizeof nested)))
        return size > XIAOTAI_PRESENCE_FRAME_MAX ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK;
    char type[32] = {0};
    if (!signal_field(&doc, 0, "type", type, sizeof type))
        return size > XIAOTAI_PRESENCE_FRAME_MAX ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK;
#if XIAOTAI_FEATURE_LIVE_VIEW
    if (xiaotai_json_equals(&doc, member(&doc, 0, "type"), "watch_revoke")) {
        if (source != PRESENCE_CMD) return XIAOTAI_OK;
        const int reason = member(&doc, 0, "reason");
        const int at = member(&doc, 0, "revoked_at");
        int64_t timestamp;
        if (at != -1 && (xiaotai_json_int(&doc, at, &timestamp) || timestamp < 0))
            return XIAOTAI_OK;
        if (xiaotai_json_equals(&doc, reason, "share_revoked") || xiaotai_json_equals(&doc, reason, "share_left") ||
            xiaotai_json_equals(&doc, reason, "unbound") || xiaotai_json_equals(&doc, reason, "account_disabled"))
            cloud_rtc_request_view_stop(s);
        return XIAOTAI_OK;
    }
#endif
#if CLOUD_CONTACTS
    if (!strcmp(type, "callers_update")) {
        if (source != PRESENCE_NOTIFY || !event.online_generation || !atomic_load(&s->receiving))
            return XIAOTAI_OK;
        xiaotai_cloud_service_contacts_scope scope = CLOUD(CONTACTS_ALL);
        /* A delta is only a refresh hint. Never merge unversioned capabilities into a live book. */
        if (!*channel && payload >= 0) optional_field(&doc, payload, "contact_type", channel, sizeof channel);
#if !XIAOTAI_FEATURE_WECHAT
        if (wechat(channel) || wechat(nested)) return XIAOTAI_OK;
#endif
        if (presence_coalesce_contacts(s->online)) return XIAOTAI_OK;
#if XIAOTAI_FEATURE_WECHAT
        if (wechat(channel)) scope = CLOUD(CONTACTS_WECHAT);
#endif
        if (!strcmp(channel, "device")) scope = CLOUD(CONTACTS_DEVICE);
        xiaotai_err_t e = emit_contacts(event.online_generation, scope);
        if (e) presence_defer_contacts(s->online);
        return e;
    }
#endif
    bool wx = wechat(channel) || wechat(nested);
#if !XIAOTAI_FEATURE_WECHAT
    if (wx) return XIAOTAI_OK;
#endif
    if (wx && source == PRESENCE_RETAINED_CMD)
        return XIAOTAI_OK;
    if (!wx && size > XIAOTAI_PRESENCE_FRAME_MAX)
        return XIAOTAI_ERR_NOT_FOUND;
#if XIAOTAI_FEATURE_ROOM
    if (!strcmp(type, "room_assignment_changed") || !strcmp(type, "room_closed"))
        return room_notice(s, &doc, !strcmp(type, "room_closed"));
#endif
    if (!wx && source == PRESENCE_RETAINED_CMD &&
        (!strcmp(type, "call_incoming") || !strcmp(type, "callee_answered")))
        return XIAOTAI_OK;
    if (!wx && source == PRESENCE_NOTIFY && strcmp(type, "callee_answered") && strcmp(type, "call_reject") &&
        strcmp(type, "call_cancel") && strcmp(type, "room_cancel"))
        return XIAOTAI_OK;
    /* Preserve the independent protocol envelope, never forward a call signal as raw JSON. */
    if (wx && (!*type || !strcmp(type, "device.profile") || !strcmp(type, "ai.caption") || !strncmp(type, "call.", 5)))
        return XIAOTAI_OK;
    if ((payload == -1 && member(&doc, 0, "type") == -1) ||
        !strcmp(type, "device.profile") || !strcmp(type, "ai.caption") ||
        !strcmp(type, "call.incoming") || !strcmp(type, "call.accept") || !strcmp(type, "call.reject") ||
        !strcmp(type, "call.hangup"))
        return XIAOTAI_ERR_NOT_FOUND;
#if CLOUD_CONTACTS
    static const char *const names[] = {"call_incoming", "callee_answered", "call_cancel",
                                         "call_reject", "room_cancel"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        if (strcmp(type, names[i]))
            continue;
#if XIAOTAI_FEATURE_WECHAT
        if (wx) return payload >= 0 ? wx_notice(s, &doc, payload, i, data, size, NULL) : XIAOTAI_OK;
#endif
#if CLOUD_DEVICE_CALL
        char mode[16] = {0};
        if (payload < 0 || !signal_field(&doc, payload, "call_type", mode, sizeof mode)) break;
        event.video = !strcmp(mode, "video");
        event.video_dir = signal_video(&doc, payload, event.video, &event.peer_video, NULL, NULL);
        event.kind = (xiaotai_cloud_service_signal_kind)i;
        if (payload < 0 || tokens[payload].type != XIAOTAI_JSON_OBJECT ||
            !signal_field(&doc, payload, "room_id", event.room_id, sizeof event.room_id) ||
            !signal_field(&doc, payload, "caller_id", event.caller_id, sizeof event.caller_id) ||
            !event.room_id[0] || (!event.caller_id[0] && event.kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) ||
            !atomic_load(&s->receiving))
            break;
        return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &event, sizeof event)
                   ? XIAOTAI_FAIL : XIAOTAI_OK;
#endif
    }
#endif
    return XIAOTAI_OK;
}
