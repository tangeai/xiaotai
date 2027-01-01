// SPDX-License-Identifier: MIT
#include "cloud_request_internal.h"
#include "cloud_notice_internal.h"
#include "xiaotai/port/log.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/http.h"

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
        e = cloud_request_business_result(e, &r->result);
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
        WxEvent terminal = {.online_gen = 0};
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
    bool native_id = cloud_request_wx_call_id(doc, obj, call, sizeof call);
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
    event.video_dir = cloud_notice_video(doc, obj, event.video && binding, &event.peer_video, &event, state);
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

xiaotai_err_t cloud_notice_wechat(Session *s, const xiaotai_json_doc_t *doc, int obj, unsigned kind,
                                  const char *data, size_t size)
{
    return wx_notice(s, doc, obj, kind, data, size, NULL);
}
#endif
