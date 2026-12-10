/** \file main.c
 * \brief TiRTC device runtime.
 *
 * One process-wide TiRTC SDK instance serves streaming, VoIP, AI and device
 * calls.  The coordinator switches business sessions without restarting the
 * SDK, and restores streaming after each foreground session.
 *
 */

#include <getopt.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

#include <curl/curl.h>
#include <cjson/cJSON.h>

#include "common.h"
#include "device_adapter.h"
#include "device_wake_action.h"
#include "device_vision_alarm_action.h"
#include "device_ai_start_action.h"
#include "device_reference.h"
#include "device_flow.h"
#include "device_observer.h"
#include "http_tls.h"
#include "media_format.h"
#include "tirtc_stream.h"
#include "tirtc_voip.h"
#include "tirtc_ai.h"
#include "tirtc_room.h"
#include "tirtc_call.h"
#include "tirtc_runtime.h"
#include "call_session.h"
#include "session_arbiter.h"
#include "session_coordinator.h"

#define EXPERIENCE_PLATFORM_URL "https://xiaotai.chat"
/* Optional application-owned wake permission; standalone adapters deny it. */
extern int device_product_wake_check(const DeviceProductAction *,int) __attribute__((weak));
extern int device_product_vision_alarm_check(const DeviceProductAction *,int) __attribute__((weak));
extern void device_product_vision_alarm_result(const DeviceProductAction *,int) __attribute__((weak));
extern int device_product_ai_start_scope(const DeviceActionScope *,int) __attribute__((weak));
extern int device_product_room_foreground(void) __attribute__((weak));

/* ── Signal handler ──────────────────────────────────────────────────────── */

static volatile sig_atomic_t s_permanent_exit;
static atomic_int s_reconnect;
static atomic_uint_fast64_t s_action_epoch;
static _Thread_local const DeviceActionScope *s_pending_action_scope;
static pthread_mutex_t s_run_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t s_initialize = PTHREAD_ONCE_INIT;
static int s_initialize_result = 1;

void device_reference_request_stop(void) {
    s_permanent_exit = 1;
    g_stop = 1;
}
void device_reference_request_reconnect(void) {
    atomic_store(&s_reconnect, 1);
    g_stop = 1;
}
int device_reference_reconnect_pending(void) { return atomic_load(&s_reconnect); }
int device_reference_should_exit(void) { return s_permanent_exit != 0; }

static void _on_sigint(int sig) {
    (void)sig;
    device_reference_request_stop();
}

/* ── Default (dummy) MQTT handler for stream mode ────────────────────────── */

typedef struct {
    SessionCoordinator coordinator;
    SessionArbiter arbiter;
    const char *device_id;
    const char *secret_key;
    const char *client_id;
    const char *endpoint;
    const char *voip_server;
    const char *ai_server;
    const char *mqtt_token;
    const char *ai_audio;
    VoipState *voip;
    AiState *ai;
    CallState *call;
    RoomState *room;
    const char *up_audio_format;
    const char *up_video_format;
    char video[512];
    char audio[512];
    int pending_selection; /* 0=none, 1=wxcall, 2=device/mixed contact */
    char pending_call_type[16];
    pthread_mutex_t lease_lock;
    SessionLease leases[SESSION_ROOM + 1];
    uint64_t rtc_generations[SESSION_ROOM + 1];
    /* Written by the command thread; read after that thread is joined. */
    int media_restart_requested;
    int64_t ptt_deadline_ms; /* command-thread owned, refreshed by held touch */
    uint64_t action_epoch;
} DeviceRuntime;

static void _mqtt_room_sync(void *ctx){DeviceRuntime *rt=ctx;room_sync(rt->room);}
static void _mqtt_product_unbind(void *ctx) {
    (void)ctx; device_observe_binding_invalidated();
}
static void _mqtt_product_recognition(void *ctx,const char *type,const cJSON *payload) {
    (void)ctx; device_observe_recognition_notify(type,payload);
}
static void _mqtt_product_notification_overflow(void *ctx) {
    (void)ctx; device_observe_notification_overflow();
}

static int _activate_runtime(DeviceRuntime *rt, SessionKind kind,
                             TirtcService service) {
    uint64_t generation = tirtc_runtime_activate(service);
    if (!generation) {
        LOG_E("无法激活 TiRTC 业务 service=%s",
              tirtc_runtime_service_name(service));
        return -1;
    }
    rt->rtc_generations[kind] = generation;
    return 0;
}

static void _deactivate_runtime(DeviceRuntime *rt, SessionKind kind,
                                TirtcService service) {
    uint64_t generation = rt->rtc_generations[kind];
    rt->rtc_generations[kind] = 0;
    if (generation)
        (void)tirtc_runtime_deactivate(service, generation);
}

static int _start_stream(void *ctx) {
    DeviceRuntime *rt = ctx;
    if (_activate_runtime(rt, SESSION_STREAM, TIRTC_SERVICE_STREAM) != 0)
        return -1;
    int rc = stream_service_start(rt->video, rt->audio,
                                  rt->up_audio_format,
                                  rt->up_video_format);
    if (rc != 0)
        _deactivate_runtime(rt, SESSION_STREAM, TIRTC_SERVICE_STREAM);
    return rc;
}
static void _stop_stream(void *ctx) {
    DeviceRuntime *rt = ctx;
    _deactivate_runtime(rt, SESSION_STREAM, TIRTC_SERVICE_STREAM);
    stream_service_stop();
}
static int _start_voip(void *ctx) {
    DeviceRuntime *rt = ctx;
    if (_activate_runtime(rt, SESSION_VOIP, TIRTC_SERVICE_VOIP) != 0)
        return -1;
    int rc = voip_service_start(rt->voip);
    if (rc != 0)
        _deactivate_runtime(rt, SESSION_VOIP, TIRTC_SERVICE_VOIP);
    return rc;
}
static void _stop_voip(void *ctx) {
    DeviceRuntime *rt = ctx;
    _deactivate_runtime(rt, SESSION_VOIP, TIRTC_SERVICE_VOIP);
    voip_service_stop(rt->voip);
}
static int _start_ai(void *ctx) {
    DeviceRuntime *rt = ctx;
    if (_activate_runtime(rt, SESSION_AI, TIRTC_SERVICE_AI) != 0)
        return -1;
    int rc = ai_service_start(rt->ai);
    if (rc != 0)
        _deactivate_runtime(rt, SESSION_AI, TIRTC_SERVICE_AI);
    return rc;
}
static void _stop_ai(void *ctx) {
    DeviceRuntime *rt = ctx;
    _deactivate_runtime(rt, SESSION_AI, TIRTC_SERVICE_AI);
    ai_service_stop(rt->ai);
}
static int _start_call(void *ctx) {
    DeviceRuntime *rt = ctx;
    if (_activate_runtime(rt, SESSION_CALL, TIRTC_SERVICE_CALL) != 0)
        return -1;
    int rc = call_service_start();
    if (rc != 0)
        _deactivate_runtime(rt, SESSION_CALL, TIRTC_SERVICE_CALL);
    return rc;
}
static void _stop_call(void *ctx) {
    DeviceRuntime *rt = ctx;
    _deactivate_runtime(rt, SESSION_CALL, TIRTC_SERVICE_CALL);
    call_service_stop();
}

static void _store_lease(DeviceRuntime *rt, const SessionLease *lease) {
    if (!rt || !lease || lease->kind <= SESSION_NONE ||
        lease->kind > SESSION_CALL) return;
    pthread_mutex_lock(&rt->lease_lock);
    rt->leases[lease->kind] = *lease;
    pthread_mutex_unlock(&rt->lease_lock);
}

static SessionLease _copy_lease(DeviceRuntime *rt, SessionKind kind) {
    SessionLease lease = {kind, 0, ""};
    pthread_mutex_lock(&rt->lease_lock);
    if (kind > SESSION_NONE && kind <= SESSION_CALL)
        lease = rt->leases[kind];
    pthread_mutex_unlock(&rt->lease_lock);
    return lease;
}

static void _publish_lease(void *ctx, const SessionLease *lease) {
    _store_lease(ctx, lease);
}

static int _begin_session(DeviceRuntime *rt, SessionKind kind, int consume_pending,
                          const char *session_id, SessionLease *lease_out) {
    return session_arbiter_begin_id_ex(&rt->arbiter, kind, consume_pending,
                                       session_id, lease_out, _publish_lease, rt);
}

static void _finish_kind(void *ctx, SessionKind kind) {
    DeviceRuntime *rt = ctx;
    SessionLease lease = _copy_lease(rt, kind);
    if (lease.generation)
        session_arbiter_finish_lease_async(&rt->arbiter, &lease);
    else
        session_arbiter_finish_async(&rt->arbiter, kind);
}

static void _finish_voip(void *ctx) { _finish_kind(ctx, SESSION_VOIP); }
static void _finish_ai(void *ctx) { _finish_kind(ctx, SESSION_AI); }
static int _recover_voip(void *ctx) {
    DeviceRuntime *rt = ctx;
    SessionKind current = session_arbiter_current(&rt->arbiter);
    if (current == SESSION_VOIP) return 0;
    return _begin_session(rt, SESSION_VOIP, 1, NULL, NULL);
}
static int _begin_call(void *ctx, int consume_pending) {
    DeviceRuntime *rt = ctx;
    if(consume_pending && s_pending_action_scope) {
        const DeviceActionScope *scope=s_pending_action_scope;
        if(scope->runtime_epoch!=rt->action_epoch || scope->kind!=SESSION_CALL || !scope->pending)return -1;
        return session_arbiter_begin_ticket(&rt->arbiter,SESSION_CALL,scope->session_id,
            scope->generation,NULL,_publish_lease,rt);
    }
    char room_id[128] = "";
    if (consume_pending) {
        pthread_mutex_lock(&rt->call->lock);
        if (rt->call->pending_call)
            STR_COPY(room_id, rt->call->pending_room_id);
        pthread_mutex_unlock(&rt->call->lock);
        if (!room_id[0]) return -1;
    }
    return _begin_session(rt, SESSION_CALL, consume_pending, room_id, NULL);
}

static int _run_call_action(void *ctx, const char *session_id,
                            int (*action)(void *action_user),
                            void *action_user) {
    DeviceRuntime *rt = ctx;
    SessionLease lease = _copy_lease(rt, SESSION_CALL);
    if (!lease.generation ||
        (session_id && session_id[0] &&
         strcmp(lease.session_id, session_id) != 0))
        return -1;
    return session_arbiter_run_action(
        &rt->arbiter, &lease, action, action_user);
}
static void _finish_call(void *ctx) {
    DeviceRuntime *rt = ctx;
    SessionLease lease = _copy_lease(rt, SESSION_CALL);
    if (lease.generation) {
        if (call_session_has_pending(rt->call))
            session_arbiter_finish_lease_async_restore_pending(
                &rt->arbiter, &lease);
        else
            session_arbiter_finish_lease_async(&rt->arbiter, &lease);
    } else if (call_session_has_pending(rt->call)) {
        session_arbiter_finish_async_restore_pending(
            &rt->arbiter, SESSION_CALL);
    } else {
        session_arbiter_finish_async(&rt->arbiter, SESSION_CALL);
    }
}

static const char *_payload_string(const cJSON *payload, const char *key) {
    const cJSON *item =
        payload ? cJSON_GetObjectItemCaseSensitive(payload, key) : NULL;
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : "";
}

static void _mqtt_voip_incoming(void *ctx, const cJSON *p) {
    DeviceRuntime *rt = ctx;
    const char *room_id = _payload_string(p, "wx_room_id");
    if (!room_id[0]) {
        LOG_W("忽略缺少 wx_room_id 的 VoIP 来电");
        (void)voip_reject_incoming_payload_async(rt->voip, p, 7);
        return;
    }
    SessionIncomingDecision decision = session_arbiter_admit_incoming_id(
        &rt->arbiter, SESSION_VOIP, room_id, 45000);
    if (decision == SESSION_INCOMING_DUPLICATE)
        return;
    if (decision == SESSION_INCOMING_CURRENT) {
        /* The callback may be the answer/ringback for our own VoIP call. */
        if (voip_matches_active_room(rt->voip, room_id))
            return;
        if (voip_is_active(rt->voip))
            voip_on_call_incoming(rt->voip, p);
        else {
            LOG_W("VoIP 正在切换生命周期，拒绝非当前回铃来电");
            (void)voip_reject_incoming_payload_async(rt->voip, p, 5);
        }
        return;
    }
    if (decision == SESSION_INCOMING_BUSY) {
        LOG_W("当前会话忙，直接拒绝微信来电");
        (void)voip_reject_incoming_payload_async(rt->voip, p, 5);
        return;
    }
    /* The arbiter may have lazily expired an old ticket milliseconds before
     * the command-loop TTL cleanup.  A fresh grant is authoritative. */
    voip_clear_pending_local(rt->voip);
    voip_on_call_incoming(rt->voip, p);
    if (!voip_has_pending(rt->voip) &&
        session_arbiter_current(&rt->arbiter) != SESSION_VOIP)
        session_arbiter_clear_pending_id(&rt->arbiter, SESSION_VOIP,
                                         room_id);
}
static void _mqtt_voip_callers(void *ctx) { DeviceRuntime *rt = ctx; voip_on_callers_update(rt->voip); }
static void _mqtt_voip_cancel(void *ctx, const cJSON *p) {
    DeviceRuntime *rt = ctx;
    const char *room_id = _payload_string(p, "wx_room_id");
    voip_on_call_cancel(rt->voip, p);
    if (!voip_has_pending(rt->voip)) {
        int cancelled = session_arbiter_cancel_id(
            &rt->arbiter, SESSION_VOIP, room_id);
        if (cancelled == 2)
            _finish_kind(rt, SESSION_VOIP);
    }
}
static void _mqtt_call_incoming(void *ctx, const cJSON *p) {
    DeviceRuntime *rt = ctx;
    const char *room_id = _payload_string(p, "room_id");
    if (!room_id[0]) {
        LOG_W("忽略缺少 room_id 的设备来电");
        return;
    }
    if (session_arbiter_offer_pending_id(
            &rt->arbiter, SESSION_CALL, room_id, 45000) != 0) {
        LOG_W("当前会话忙，直接拒绝设备来电");
        call_session_reject_incoming_payload_async(rt->call, p, "busy");
        return;
    }
    call_on_device_call_incoming(rt->call, p);
    if (!call_session_has_pending(rt->call))
        session_arbiter_clear_pending_id(&rt->arbiter, SESSION_CALL,
                                         room_id);
}
static void _mqtt_call_cancel(void *ctx, const cJSON *p) {
    DeviceRuntime *rt = ctx;
    const char *room_id = _payload_string(p, "room_id");
    call_on_device_room_cancel(rt->call, p);
    if (!call_session_has_pending(rt->call)) {
        int cancelled = session_arbiter_cancel_id(
            &rt->arbiter, SESSION_CALL, room_id);
        if (cancelled == 2)
            _finish_kind(rt, SESSION_CALL);
    }
}
static void _mqtt_call_reject(void *ctx, const cJSON *p) {
    DeviceRuntime *rt = ctx;
    const char *room_id = _payload_string(p, "room_id");
    call_on_device_call_reject(rt->call, p);
    if (!call_session_has_pending(rt->call)) {
        int cancelled = session_arbiter_cancel_id(
            &rt->arbiter, SESSION_CALL, room_id);
        if (cancelled == 2)
            _finish_kind(rt, SESSION_CALL);
    }
}
static void _mqtt_callers(void *ctx, const cJSON *p) { DeviceRuntime *rt = ctx; call_on_device_callers_update_ex(rt->call, p); }
static void _mqtt_callee_answered(void *ctx, const cJSON *p) { DeviceRuntime *rt = ctx; call_on_device_callee_answered(rt->call, p); }

static void _print_commands(void) {
    printf("[terminal] room create [密码] | room join 房间号 [密码] | room leave | room status | room ptt down/up\n");
    printf("[terminal] wxcall [N] [video|audio] | call [N|device_id] [video|audio] | aicall\n");
    printf("[terminal] accept/reject [reason] | cancel | hangup | ct list|pending|add|accept|reject|del|remark\n");
    printf("[terminal] room | help | exit（缩写: w/a/r/h/e）\n");
}

static int _parse_index(const char *text, int *index) {
    if (!text || !text[0]) return 0;
    char *end = NULL;
    long parsed = strtol(text, &end, 10);
    if (!end || *end || parsed < 0 || parsed > INT_MAX) return 0;
    *index = (int)parsed;
    return 1;
}

static int _valid_call_type(const char *call_type) {
    return call_type && (strcmp(call_type, "video") == 0 ||
                         strcmp(call_type, "audio") == 0);
}

static const char *_default_call_type(const DeviceRuntime *rt) {
    return rt->video[0] ? "video" : "audio";
}

static int _dial_wx_index(DeviceRuntime *rt, int index,
                          const char *call_type) {
    SessionLease lease;
    if (_begin_session(rt, SESSION_VOIP, 0, "", &lease) != 0)
        return -1;
    int rc = voip_dial_authorized_ex(rt->voip, index, call_type);
    if (rc != 0)
        session_arbiter_finish_lease(&rt->arbiter, &lease);
    return rc;
}

static int _dial_contact(DeviceRuntime *rt, const cJSON *contact,
                         const char *call_type) {
    if (!contact) return -1;
    cJSON *type = cJSON_GetObjectItem(contact, "type");
    cJSON *openid = cJSON_GetObjectItem(contact, "wx_open_id");
    int is_voip = (cJSON_IsString(type) &&
                   strcmp(type->valuestring, "voip") == 0) ||
                  (cJSON_IsString(openid) && openid->valuestring[0]);
    if (is_voip) {
        SessionLease lease;
        if (_begin_session(rt, SESSION_VOIP, 0, "", &lease) != 0)
            return -1;
        int rc = voip_do_outgoing_call_ex(rt->voip, contact, call_type);
        if (rc != 0)
            session_arbiter_finish_lease(&rt->arbiter, &lease);
        return rc;
    }

    cJSON *device_id = cJSON_GetObjectItem(contact, "device_id");
    if (!cJSON_IsString(device_id) || !device_id->valuestring[0]) {
        LOG_W("联系人缺少 device_id，无法呼叫");
        return -1;
    }
    return call_session_do_call(rt->call, device_id->valuestring, call_type);
}

/* A single bounded worker performs fresh authorization lookup. Network I/O
 * never runs on SDK callbacks or blocks interrupt/hangup in the control loop. */
typedef struct {
    DeviceRuntime *rt;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    pthread_t thread;
    int stop, state; /* 0 idle, 1 lookup, 2 result, 3 accepted/queued */
    AiCallRequest request;
    cJSON *contact;
    char error[64];
    int64_t dispatch_at;
} AiContactWorker;

static void *_ai_contact_worker(void *opaque) {
    AiContactWorker *w=opaque;
    for(;;) {
        pthread_mutex_lock(&w->lock);
        while(!w->stop && w->state!=1) pthread_cond_wait(&w->ready,&w->lock);
        if(w->stop) { pthread_mutex_unlock(&w->lock); break; }
        AiCallRequest request=w->request;
        pthread_mutex_unlock(&w->lock);
        cJSON *contacts=NULL, *contact=NULL;
        const char *error="contacts_unavailable";
        if(!strcmp(request.contact_type,"wechat")) {
            if(voip_refresh_contacts(w->rt->voip_server,w->rt->mqtt_token,&contacts)==0)
                error=device_protocol_resolve_contact(contacts,&request,&contact);
        } else if(call_session_do_list_contacts(w->rt->call)==0) {
            pthread_mutex_lock(&w->rt->call->lock);
            contacts=cJSON_Duplicate(w->rt->call->contact_list,1);
            pthread_mutex_unlock(&w->rt->call->lock);
            error=device_protocol_resolve_contact(contacts,&request,&contact);
        }
        cJSON_Delete(contacts);
        pthread_mutex_lock(&w->lock);
        w->contact=contact;
        str_copy(w->error,sizeof(w->error),error?error:"");
        w->state=2;
        pthread_mutex_unlock(&w->lock);
    }
    return NULL;
}
static void _ai_contact_poll(AiContactWorker *w) {
    DeviceRuntime *rt=w->rt;
    pthread_mutex_lock(&w->lock);
    int state=w->state;
    pthread_mutex_unlock(&w->lock);
    if(state==2) {
        const char *kind=w->contact && cJSON_IsString(cJSON_GetObjectItemCaseSensitive(w->contact,"wx_open_id"))?"wechat":"device";
        int rc=ai_complete_call_request(rt->ai,&w->request,
            w->error[0]?w->error:NULL,kind);
        pthread_mutex_lock(&w->lock);
        if(rc==0 && !w->error[0] && !g_stop) {
            /* Allow the accepted reply to leave the reliable control channel
             * before the coordinator tears down AI to start the phone call. */
            w->state=3; w->dispatch_at=now_ms()+250;
        } else { cJSON_Delete(w->contact); w->contact=NULL; w->state=0; }
        pthread_mutex_unlock(&w->lock);
    } else if(state==3 && now_ms()>=w->dispatch_at) {
        if(!g_stop && session_arbiter_current(&rt->arbiter)==SESSION_AI &&
           ai_call_request_is_current(rt->ai,&w->request)) {
            session_arbiter_finish(&rt->arbiter,SESSION_AI);
            int rc=_dial_contact(rt,w->contact,w->request.call_type);
            if(rc!=0) LOG_W("Accepted AI call could not be started by coordinator: %d",rc);
        }
        cJSON_Delete(w->contact); w->contact=NULL;
        pthread_mutex_lock(&w->lock); w->state=0; pthread_mutex_unlock(&w->lock);
    } else if(state==0) {
        AiCallRequest request;
        if(ai_take_call_request(rt->ai,&request)) {
            pthread_mutex_lock(&w->lock);
            w->request=request; w->state=1; w->error[0]=0;
            pthread_cond_signal(&w->ready);
            pthread_mutex_unlock(&w->lock);
        }
    }
}

static int _dial_contact_index(DeviceRuntime *rt, int index,
                               const char *call_type) {
    cJSON *contact = call_session_copy_contact(rt->call, index);
    if (!contact) {
        if (call_session_do_list_contacts(rt->call) == 0)
            contact = call_session_copy_contact(rt->call, index);
    }
    if (!contact) {
        LOG_W("无效的联系人下标: %d", index);
        return -1;
    }
    int rc = _dial_contact(rt, contact, call_type);
    cJSON_Delete(contact);
    return rc;
}

static int _accept_voip_action(void *opaque) {
    DeviceRuntime *rt = opaque;
    return voip_accept_pending(rt->voip);
}

static void _product_ptt(DeviceRuntime *rt, int pressed) {
    if (pressed) {
        room_ptt(rt->room, 1); /* room renews its media deadline, RPC is idempotent */
        rt->ptt_deadline_ms = now_ms() + 1000;
    } else {
        room_ptt(rt->room, 0); /* Release remains safe across a changed/cleared scope. */
        rt->ptt_deadline_ms = 0;
    }
}
static void _product_ptt_expire(DeviceRuntime *rt) {
    if (rt->ptt_deadline_ms && now_ms() >= rt->ptt_deadline_ms)
        _product_ptt(rt, 0);
}
static int _start_room_with_product_intent(DeviceRuntime *rt) {
    if(device_product_room_foreground) {
        int result=room_set_foreground(rt->room,device_product_room_foreground());
        if(result)return result;
    }
    return room_start(rt->room,&rt->arbiter,&rt->coordinator);
}

static void _observe_session(DeviceRuntime *rt);
typedef struct {
    DeviceRuntime *rt;
    const DeviceProductAction *wake_action;
    const DeviceActionScope *scope;
    const char *peer,*token,*role;
} AiStartRequest;
static int _ai_start_permission(const DeviceActionScope *scope,int phase) {
    return !device_product_ai_start_scope || device_product_ai_start_scope(scope,phase);
}
static int _start_ai_request_checked(void *opaque) {
    AiStartRequest *start=opaque;DeviceRuntime *rt=start->rt;
    if(g_stop || (start->wake_action && (!device_product_wake_check ||
        !device_product_wake_check(start->wake_action,DEVICE_WAKE_CONTINUE))) ||
       !_ai_start_permission(start->scope,DEVICE_AI_START_COMMIT))return -1;
    return ai_start_session(rt->ai,start->peer,start->token,rt->ai_audio,rt->device_id,start->role);
}
/* Called after lifecycle reservation, outside coordinator/arbiter locks. The
 * UI sees the true lease before token HTTP, and its scoped stop can revoke the
 * result while this existing command owner is waiting for the network. */
static void _start_ai_after_lease(DeviceRuntime *rt,const SessionLease *lease,
                                 const DeviceProductAction *wake_action) {
    DeviceActionScope scope={.runtime_epoch=rt->action_epoch,.generation=lease->generation,
        .kind=SESSION_AI,.media_generation=device_adapter_session_generation(DEVICE_BUSINESS_AI)};
    str_copy(scope.session_id,sizeof(scope.session_id),lease->session_id);
    char peer[512]="",token[1024]="",role[64]="";
    AiStartRequest request={rt,wake_action,&scope,peer,token,role};
    int permitted=_ai_start_permission(&scope,DEVICE_AI_START_BEGIN),result=-1;
    if(permitted) {
        _observe_session(rt);
        if(!g_stop && _ai_start_permission(&scope,DEVICE_AI_START_CHECK) &&
           (!wake_action || device_product_wake_check(wake_action,DEVICE_WAKE_CONTINUE)))
            result=ai_get_token(rt->ai_server,rt->mqtt_token,rt->device_id,peer,sizeof(peer),
                                token,sizeof(token),role,sizeof(role));
        if(!result)result=session_arbiter_run_action(&rt->arbiter,lease,_start_ai_request_checked,&request);
    }
    if(result)session_arbiter_finish_lease(&rt->arbiter,lease);
    (void)_ai_start_permission(&scope,DEVICE_AI_START_END);
    _observe_session(rt);
    volatile unsigned char *secret=(volatile unsigned char *)token;
    for(size_t i=0;i<sizeof(token);++i)secret[i]=0;
}
static int _room_ui_token(const char **input,char *out,size_t size) {
    const char *p=*input;while(*p==' ' || *p=='\t')++p;
    const char *begin=p;while(*p && *p!=' ' && *p!='\t')++p;
    size_t length=(size_t)(p-begin);
    if(!length || length>=size)return -1;
    memcpy(out,begin,length);out[length]=0;*input=p;return 0;
}
/* An assignment operation is valid while room media is paused too. Keep its
 * checked generation separate from the active CALL/AI/ROOM resource lease. */
static int _handle_room_ui(DeviceRuntime *rt,const char *line) {
    if(strncmp(line,"room ui ",8))return 0;
    const char *p=line+8;char number[24],expected[8];
    if(_room_ui_token(&p,number,sizeof(number)) || _room_ui_token(&p,expected,sizeof(expected)))return 1;
    for(const char *n=number;*n;++n)if(*n<'0' || *n>'9')return 1;
    errno=0;char *end=NULL;unsigned long long generation=strtoull(number,&end,10);
    if(errno || !generation || !end || *end)return 1;
    if(strcmp(expected,"-")) {
        if(strlen(expected)!=6)return 1;
        for(const char *n=expected;*n;++n)if(*n<'0' || *n>'9')return 1;
    }
    while(*p==' ' || *p=='\t')++p;
    char command[1024];int length=snprintf(command,sizeof(command),"room %s",p);
    if(length<0 || (size_t)length>=sizeof(command))return 1;
    int result=room_command_checked(rt->room,command,(uint64_t)generation,!strcmp(expected,"-")?"":expected);
    volatile unsigned char *secret=(volatile unsigned char *)command;
    for(size_t n=0;n<sizeof(command);++n)secret[n]=0;
    if(result<0)LOG_W("房间操作未受理 code=%d（状态已变化或请求忙）",result);
    return 1;
}
static void _handle_command(DeviceRuntime *rt, const char *line) {
    if (!strcmp(line, "room ptt down")) { _product_ptt(rt, 1); return; }
    if (!strcmp(line, "room ptt up")) { _product_ptt(rt, 0); return; }
    if(rt->room && _handle_room_ui(rt,line))return;
    if (rt->room && room_command(rt->room,line)) return;
    char command[32] = "", arg1[256] = "", arg2[32] = "";
    sscanf(line, "%31s %255s %31s", command, arg1, arg2);

    int selected_index;
    if (rt->pending_selection && _parse_index(command, &selected_index)) {
        const char *call_type = arg1[0] ? arg1 : rt->pending_call_type;
        int selection = rt->pending_selection;
        rt->pending_selection = 0;
        if (!_valid_call_type(call_type)) {
            LOG_W("通话类型仅支持 video/audio");
            return;
        }
        if (selection == 1)
            _dial_wx_index(rt, selected_index, call_type);
        else
            _dial_contact_index(rt, selected_index, call_type);
        return;
    }
    rt->pending_selection = 0;

    if (strcmp(command, "help") == 0) { _print_commands(); return; }
    if (strcmp(command,"interrupt")==0) { (void)ai_interrupt_session(rt->ai); return; }
    if (strcmp(command,"contacts")==0) { (void)call_session_do_list_contacts(rt->call); return; }
    if (strcmp(command,"wxcontacts")==0) {
        cJSON *contacts=NULL;
        if(voip_refresh_contacts(rt->voip_server,rt->mqtt_token,&contacts)==0)
            voip_set_auth_list(rt->voip,contacts);
        (void)voip_list_authorized(rt->voip); return;
    }
    if (strcmp(command, "yes") == 0 || strcmp(command, "accept") == 0 ||
        strcmp(command, "a") == 0) {
        if (voip_has_pending(rt->voip)) {
            char room_id[128] = "";
            SessionLease lease;
            if (voip_copy_pending_room(rt->voip, room_id,
                                       sizeof(room_id)) == 0 &&
                _begin_session(rt, SESSION_VOIP, 1, room_id, &lease) == 0) {
                session_arbiter_run_action(
                    &rt->arbiter, &lease, _accept_voip_action, rt);
            }
        } else {
            call_session_do_accept(rt->call);
        }
        return;
    }
    if (strcmp(command, "no") == 0 || strcmp(command, "reject") == 0 ||
        strcmp(command, "r") == 0) {
        if (voip_has_pending(rt->voip)) {
            char room_id[128] = "";
            voip_copy_pending_room(rt->voip, room_id, sizeof(room_id));
            voip_reject_pending(rt->voip);
            session_arbiter_clear_pending_id(&rt->arbiter, SESSION_VOIP,
                                             room_id);
        } else {
            char room_id[128] = "";
            pthread_mutex_lock(&rt->call->lock);
            if (rt->call->pending_call)
                STR_COPY(room_id, rt->call->pending_room_id);
            pthread_mutex_unlock(&rt->call->lock);
            call_session_do_reject(rt->call, arg1[0] ? arg1 : "decline");
            if (!call_session_has_pending(rt->call))
                session_arbiter_clear_pending_id(&rt->arbiter, SESSION_CALL,
                                                 room_id);
        }
        return;
    }
    if (strcmp(command, "wxcall") == 0 || strcmp(command, "w") == 0) {
        const char *call_type = _default_call_type(rt);
        int index;
        if (!arg1[0] || _valid_call_type(arg1)) {
            if (_valid_call_type(arg1)) call_type = arg1;
            int count = voip_list_authorized(rt->voip);
            if (count > 0) {
                rt->pending_selection = 1;
                STR_COPY(rt->pending_call_type, call_type);
                LOG_I("请输入联系人序号发起%s呼叫，输入其他命令取消选择",
                      strcmp(call_type, "video") == 0 ? "视频" : "语音");
            }
            return;
        }
        if (!_parse_index(arg1, &index)) {
            LOG_W("无效的 VoIP 联系人下标: %s", arg1);
            return;
        }
        if (arg2[0]) call_type = arg2;
        if (!_valid_call_type(call_type)) {
            LOG_W("微信通话类型仅支持 video/audio");
            return;
        }
        _dial_wx_index(rt, index, call_type);
        return;
    }
    if (strcmp(command, "call") == 0) {
        const char *call_type = _default_call_type(rt);
        int index;
        if (!arg1[0] || _valid_call_type(arg1)) {
            if (_valid_call_type(arg1)) call_type = arg1;
            if (call_session_do_list_contacts(rt->call) == 0) {
                cJSON *first = call_session_copy_contact(rt->call, 0);
                if (first) {
                    cJSON_Delete(first);
                    rt->pending_selection = 2;
                    STR_COPY(rt->pending_call_type, call_type);
                    LOG_I("请输入联系人序号发起%s呼叫，输入其他命令取消选择",
                          strcmp(call_type, "video") == 0 ? "视频" : "语音");
                }
            }
            return;
        }
        if (arg2[0]) call_type = arg2;
        if (!_valid_call_type(call_type)) {
            LOG_W("设备通话类型仅支持 video/audio");
            return;
        }
        if (_parse_index(arg1, &index)) {
            _dial_contact_index(rt, index, call_type);
            return;
        }
        cJSON *contact = call_session_find_contact(rt->call, arg1);
        if (contact) {
            _dial_contact(rt, contact, call_type);
            cJSON_Delete(contact);
            return;
        }
        contact = voip_find_authorized(rt->voip, arg1);
        if (contact) {
            _dial_contact(rt, contact, call_type);
            cJSON_Delete(contact);
        } else {
            call_session_do_call(rt->call, arg1, call_type);
        }
        return;
    }
    if (strcmp(command, "aicall") == 0) {
        SessionLease lease;
        if (_begin_session(rt, SESSION_AI, 0, "", &lease) != 0)
            return;
        _start_ai_after_lease(rt,&lease,NULL);
        return;
    }
    if (strcmp(command, "hangup") == 0 || strcmp(command, "h") == 0 ||
        strcmp(command, "cancel") == 0) {
        SessionKind current = session_arbiter_current(&rt->arbiter);
        if (current == SESSION_VOIP) session_arbiter_finish(&rt->arbiter, SESSION_VOIP);
        else if (current == SESSION_AI) session_arbiter_finish(&rt->arbiter, SESSION_AI);
        else if (current == SESSION_CALL) { if (strcmp(command, "cancel") == 0) call_session_do_cancel(rt->call); else call_session_do_hangup(rt->call); session_arbiter_finish(&rt->arbiter, SESSION_CALL); }
        else {
            pthread_mutex_lock(&rt->call->lock);
            int recovered_call = rt->call->active;
            pthread_mutex_unlock(&rt->call->lock);
            if (recovered_call)
                call_session_do_hangup(rt->call);
            else if (voip_is_active(rt->voip))
                voip_stop_session(rt->voip);
            else
                LOG_W("没有进行中的通话");
        }
        return;
    }
    if (strcmp(command, "exit") == 0 || strcmp(command, "e") == 0) {
        device_reference_request_stop();
        return;
    }
    call_session_dispatch(rt->call, line);
}

typedef struct { DeviceRuntime *rt;const DeviceProductAction *action;const DeviceActionScope *scope;
    SessionLease lease;int executed; } ScopedProductAction;
/* Called only after the business ticket matches, while its short pending lock
 * is held. Arbiter state operations never call back into a business lock. */
static int _claim_scoped_pending(void *opaque) {
    ScopedProductAction *call=opaque;const DeviceActionScope *s=call->scope;
    return session_arbiter_clear_ticket(&call->rt->arbiter,(SessionKind)s->kind,s->session_id,s->generation);
}
static int _scoped_voip_accept(void *opaque) {
    ScopedProductAction *call=opaque;
    return voip_accept_pending_checked(call->rt->voip,call->scope->ticket_generation,call->scope->session_id);
}
static int _scoped_active_action(void *opaque) {
    ScopedProductAction *call=opaque;DeviceRuntime *rt=call->rt;
    const DeviceActionScope *scope=call->scope;const DeviceProductAction *action=call->action;
    if(scope->media_generation && scope->media_generation!=device_adapter_session_generation((DeviceBusiness)scope->kind))return 0;
    if(action->type==DEVICE_ACTION_ROOM_PTT_DOWN) {
        if(scope->kind==SESSION_ROOM && scope->ticket_generation &&
           !room_ptt_checked(rt->room,scope->ticket_generation,1)) {
            rt->ptt_deadline_ms=now_ms()+1000;call->executed=1;
        }
    } else if(action->type==DEVICE_ACTION_INTERRUPT_AI) {
        if(scope->kind==SESSION_AI){(void)ai_interrupt_session(rt->ai);call->executed=1;}
    } else if(action->type==DEVICE_ACTION_RAW_COMMAND) {
        if(scope->kind==SESSION_ROOM && !strcmp(action->raw_command,"room leave"))
            call->executed=room_leave_checked(rt->room,&call->lease,scope->ticket_generation)==0;
        else if(scope->kind==SESSION_AI && scope->media_generation &&
                (!strcmp(action->raw_command,"ai vision on") || !strcmp(action->raw_command,"ai vision off")))
            call->executed=ai_set_video_enabled(rt->ai,!strcmp(action->raw_command,"ai vision on"))==0;
    } else if(action->type==DEVICE_ACTION_HANGUP || action->type==DEVICE_ACTION_CANCEL) {
        if(scope->kind==SESSION_CALL) {
            if(action->type==DEVICE_ACTION_CANCEL)(void)call_session_do_cancel(rt->call);
            else (void)call_session_do_hangup(rt->call);
        }
        call->executed=1;
    }
    /* Rejection of a stale UI scope is a no-op, not a transport failure. */
    return 0;
}
static void _handle_scoped_product_action(DeviceRuntime *rt,const DeviceProductAction *action,const DeviceActionScope *scope) {
    if(!rt->action_epoch || scope->runtime_epoch!=rt->action_epoch)return;
    int pending_action=action->type==DEVICE_ACTION_ACCEPT || action->type==DEVICE_ACTION_REJECT;
    if(scope->pending!=(unsigned)pending_action)return;
    SessionLease lease={(SessionKind)scope->kind,scope->generation,""};
    str_copy(lease.session_id,sizeof(lease.session_id),scope->session_id);
    ScopedProductAction call={.rt=rt,.action=action,.scope=scope,.lease=lease};
    if(pending_action) {
        if(scope->kind==SESSION_CALL) {
            if(action->type==DEVICE_ACTION_ACCEPT) {
                s_pending_action_scope=scope;
                (void)call_session_do_accept_checked(rt->call,scope->ticket_generation,scope->session_id);
                s_pending_action_scope=NULL;
            } else {
                (void)call_session_do_reject_checked(rt->call,"decline",scope->ticket_generation,scope->session_id,
                    _claim_scoped_pending,&call);
            }
        } else if(scope->kind==SESSION_VOIP) {
            if(action->type==DEVICE_ACTION_ACCEPT) {
                uint64_t ticket=0;char id[128];
                if(voip_pending_ticket(rt->voip,&ticket,id,sizeof(id)) || ticket!=scope->ticket_generation || strcmp(id,scope->session_id))return;
                if(!session_arbiter_begin_ticket(&rt->arbiter,SESSION_VOIP,scope->session_id,
                        scope->generation,&lease,_publish_lease,rt))
                    (void)session_arbiter_run_action(&rt->arbiter,&lease,_scoped_voip_accept,&call);
            } else {
                (void)voip_reject_pending_checked(rt->voip,scope->ticket_generation,scope->session_id,
                    _claim_scoped_pending,&call);
            }
        }
        return;
    }
    if(!session_arbiter_run_action(&rt->arbiter,&lease,_scoped_active_action,&call) && call.executed &&
       (action->type==DEVICE_ACTION_HANGUP || action->type==DEVICE_ACTION_CANCEL))
        session_arbiter_finish_lease(&rt->arbiter,&lease);
}
static int _try_scoped_product_action(DeviceRuntime *rt,const DeviceProductAction *action) {
    DeviceActionScope scope;int scoped=device_action_scope_unpack(action,&scope);
    if(scoped<0){LOG_W("拒绝无效的 UI 会话操作上下文");return 1;}
    if(scoped){_handle_scoped_product_action(rt,action,&scope);return 1;}
    return 0;
}
static int _claim_wake_ai(void *opaque) {
    return !g_stop && device_product_wake_check &&
        device_product_wake_check(opaque,DEVICE_WAKE_CLAIM);
}
static void _handle_wake_ai(DeviceRuntime *rt,const DeviceProductAction *action) {
    if(g_stop || !device_product_wake_check ||
       !device_product_wake_check(action,DEVICE_WAKE_CHECK))return;
    SessionLease lease={0};
    if(session_arbiter_begin_idle_ai(&rt->arbiter,&lease,_publish_lease,rt,
                                   _claim_wake_ai,(void *)action))return;
    _start_ai_after_lease(rt,&lease,action);
}
typedef struct {
    const DeviceProductAction *action;
    int result, reserved;
} VisionAlarmAdmission;

static int _claim_vision_alarm(void *opaque) {
    VisionAlarmAdmission *admission = opaque;
    if (g_stop || !device_product_vision_alarm_check(admission->action,DEVICE_VISION_ALARM_CLAIM)) {
        admission->result = -ESTALE;
        return 0;
    }
    admission->reserved = stream_service_reserve_idle();
    return admission->reserved;
}

static void _handle_vision_alarm(DeviceRuntime *rt,const DeviceProductAction *action) {
    if (!device_product_vision_alarm_check || !device_product_vision_alarm_result) return;
    int result = -EACCES;
    cJSON *contact = voip_find_authorized(rt->voip, action->target);
    if (contact) {
        VisionAlarmAdmission admission = {.action=action,.result=-EBUSY};
        SessionLease lease = {0};
        int begun = session_arbiter_begin_idle_voip(&rt->arbiter,&lease,_publish_lease,rt,
                                                   _claim_vision_alarm,&admission);
        if (admission.reserved) stream_service_release_idle();
        if (begun) result = admission.result;
        else {
            /* Re-read authorization after the idle media handoff. */
            cJSON_Delete(contact);
            contact = voip_find_authorized(rt->voip, action->target);
            if (!contact) result = -EACCES;
            else if (g_stop || !device_product_vision_alarm_check(action,DEVICE_VISION_ALARM_CONTINUE))
                result = -ESTALE;
            else if (voip_do_outgoing_call_ex(rt->voip,contact,"video")) result = -EIO;
            else result = 0;
            if (result) session_arbiter_finish_lease(&rt->arbiter,&lease);
        }
    }
    cJSON_Delete(contact);
    device_product_vision_alarm_result(action,result);
}

static void _handle_product_action(DeviceRuntime *rt,
                                   const DeviceProductAction *action) {
    if (!rt || !action) return;
    if(action->type==DEVICE_ACTION_WAKE_AI){_handle_wake_ai(rt,action);return;}
    if(action->type==DEVICE_ACTION_VISION_ALARM){_handle_vision_alarm(rt,action);return;}
    if(_try_scoped_product_action(rt,action))return;
    char command[1024];
    command[0] = '\0';
    switch (action->type) {
    case DEVICE_ACTION_RAW_COMMAND:
        STR_COPY(command, action->raw_command);
        break;
    case DEVICE_ACTION_ACCEPT:
        STR_COPY(command, "accept");
        break;
    case DEVICE_ACTION_REJECT:
        snprintf(command, sizeof(command), "reject %s",
                 action->reason[0] ? action->reason : "decline");
        break;
    case DEVICE_ACTION_INTERRUPT_AI:
        STR_COPY(command,"interrupt");
        break;
    case DEVICE_ACTION_START_AI:
        STR_COPY(command, "aicall");
        break;
    case DEVICE_ACTION_HANGUP:
        STR_COPY(command, "hangup");
        break;
    case DEVICE_ACTION_CANCEL:
        STR_COPY(command, "cancel");
        break;
    case DEVICE_ACTION_DIAL_DEVICE:
        snprintf(command, sizeof(command), "call %s %s", action->target,
                 action->call_type[0] ? action->call_type :
                 _default_call_type(rt));
        break;
    case DEVICE_ACTION_DIAL_CONTACT_INDEX:
        if (action->target[0]) {
            cJSON *contact = call_session_find_contact(rt->call, action->target);
            const char *type = action->call_type[0] ? action->call_type : _default_call_type(rt);
            if (contact && _valid_call_type(type)) _dial_contact(rt, contact, type);
            else LOG_W("联系人已变化或通话类型无效，未拨号");
            cJSON_Delete(contact);
            return;
        }
        snprintf(command, sizeof(command), "call %d %s", action->index,
                 action->call_type[0] ? action->call_type :
                 _default_call_type(rt));
        break;
    case DEVICE_ACTION_DIAL_WX_INDEX:
        if (action->target[0]) {
            cJSON *contact = voip_find_authorized(rt->voip, action->target);
            const char *type = action->call_type[0] ? action->call_type : _default_call_type(rt);
            if (contact && _valid_call_type(type)) _dial_contact(rt, contact, type);
            else LOG_W("微信授权联系人已变化或通话类型无效，未拨号");
            cJSON_Delete(contact);
            return;
        }
        snprintf(command, sizeof(command), "wxcall %d %s", action->index,
                 action->call_type[0] ? action->call_type :
                 _default_call_type(rt));
        break;
    case DEVICE_ACTION_EXIT:
        STR_COPY(command, "exit");
        break;
    case DEVICE_ACTION_ROOM_PTT_DOWN: _product_ptt(rt,1); return;
    case DEVICE_ACTION_ROOM_PTT_UP: _product_ptt(rt,0); return;
    case DEVICE_ACTION_NONE:
    default:
        return;
    }
    if (command[0]) _handle_command(rt, command);
}

static int _accept_media_failure(DeviceRuntime *rt, SessionKind kind,
                                 DeviceBusiness business, uint64_t generation,
                                 int error) {
    if (error >= 0 || !generation) return 0;
    /* Session transitions use this same lock: an old producer cannot mark a
     * replacement business failed between the current/generation checks. */
    pthread_mutex_lock(&rt->coordinator.lock);
    int current = !g_stop && !rt->coordinator.closed &&
                  rt->coordinator.current == kind &&
                  device_adapter_session_generation(business) == generation;
    if (current && !rt->media_restart_requested) {
        rt->media_restart_requested = 1;
        g_stop = 1;
        device_adapter_session_failed(business, error,
                                      "runtime media producer failed");
        LOG_E("媒体采集失败 business=%d code=%d；清理会话后退出并请求重试", business, error);
    }
    pthread_mutex_unlock(&rt->coordinator.lock);
    return current;
}

static int _poll_media_failures(DeviceRuntime *rt) {
    uint64_t generation = 0;
    int error = stream_service_take_media_failure(&generation);
    if (_accept_media_failure(rt, SESSION_STREAM, DEVICE_BUSINESS_STREAM,
                              generation, error)) return 1;
    error = call_service_take_media_failure(&generation);
    if (_accept_media_failure(rt, SESSION_CALL, DEVICE_BUSINESS_CALL,
                              generation, error)) return 1;
    error = voip_take_media_failure(rt->voip, &generation);
    if (_accept_media_failure(rt, SESSION_VOIP, DEVICE_BUSINESS_VOIP,
                              generation, error)) return 1;
    error = room_take_media_failure(rt->room, &generation);
    return _accept_media_failure(rt, SESSION_ROOM, DEVICE_BUSINESS_ROOM,
                                 generation, error);
}

static int _runtime_exit_code(const DeviceRuntime *rt, int mqtt_result) {
    return rt->media_restart_requested || device_auth_restart_requested() ||
           mqtt_result != 0 ? DEVICE_RESTART_TEMPORARY : 0;
}

static void _observe_session(DeviceRuntime *rt) {
    SessionKind owner = session_arbiter_current(&rt->arbiter);
    int incoming = 0, connected = 0;
    char peer[96] = "";
    /* The idle stream remains active while the caller waits for an answer. */
    if (voip_has_pending(rt->voip)) {
        owner = SESSION_VOIP;
        incoming = 1;
    } else {
        pthread_mutex_lock(&rt->call->lock);
        if (rt->call->pending_call) {
            owner = SESSION_CALL;
            incoming = 1;
            snprintf(peer, sizeof(peer), "%s", rt->call->pending_caller_name[0] ?
                     rt->call->pending_caller_name : rt->call->pending_caller_id);
        }
        pthread_mutex_unlock(&rt->call->lock);
    }
    if (!incoming) {
        if (owner == SESSION_VOIP) connected = voip_is_connected(rt->voip);
        else if (owner == SESSION_AI) connected = ai_is_connected(rt->ai);
        else if (owner == SESSION_CALL) {
            connected = !strcmp(call_get_state_str(), "IN_CALL");
            CallPeerSnapshot current;
            if(call_copy_current_peer(rt->call,&current)>0)
                str_copy(peer,sizeof(peer),current.peer_name[0]?current.peer_name:current.peer_id);
        }
        else if (owner == SESSION_ROOM) connected = room_is_connected(rt->room);
    }
    device_observe_session((int)owner, incoming, connected, peer);
    SessionLease active={0},pending={0};
    session_arbiter_action_snapshot(&rt->arbiter,&active,&pending);
    DeviceActionScope scope={.runtime_epoch=rt->action_epoch};
    if(incoming && pending.kind==owner) {
        uint64_t ticket=0;char id[128]="";
        if(owner==SESSION_VOIP)(void)voip_pending_ticket(rt->voip,&ticket,id,sizeof(id));
        else if(owner==SESSION_CALL) {
            pthread_mutex_lock(&rt->call->lock);
            if(rt->call->pending_call){ticket=rt->call->pending_generation;str_copy(id,sizeof(id),rt->call->pending_room_id);}
            pthread_mutex_unlock(&rt->call->lock);
        }
        if(ticket && !strcmp(id,pending.session_id)) {
            scope.kind=(unsigned)owner;scope.pending=1;scope.generation=pending.generation;
            scope.ticket_generation=ticket;str_copy(scope.session_id,sizeof(scope.session_id),id);
        }
    } else if(!incoming && active.kind==owner) {
        scope.kind=(unsigned)owner;scope.generation=active.generation;
        str_copy(scope.session_id,sizeof(scope.session_id),active.session_id);
        if(owner==SESSION_AI)scope.media_generation=device_adapter_session_generation(DEVICE_BUSINESS_AI);
        if(owner==SESSION_ROOM)scope.ticket_generation=room_action_generation(rt->room);
    }
    if(!device_action_scope_valid(&scope))memset(&scope,0,sizeof(scope));
    device_observe_action_scope(&scope);
}

/* This is the control loop's blocking-poll/dispatch boundary. A stop may
 * arrive while poll_action waits, even when the same wakeup returns an action. */
static int _runtime_poll_action(DeviceRuntime *rt,
        void (*dispatch)(DeviceRuntime *, const DeviceProductAction *)) {
    DeviceProductAction action = {0};
    int result = device_product_poll_action(&action, 100);
    if (g_stop) {
        volatile unsigned char *p = (volatile unsigned char *)&action;
        for (size_t i = 0; i < sizeof(action); ++i) p[i] = 0;
        return 0;
    }
    if (result > 0) dispatch(rt, &action);
    volatile unsigned char *p = (volatile unsigned char *)&action;
    for (size_t i = 0; i < sizeof(action); ++i) p[i] = 0;
    _product_ptt_expire(rt);
    if (result < 0) {
        device_recovery_report(DEVICE_RECOVERY_PLATFORM, result,
                               "product action poll failed");
        sleep_ms(100);
    }
    return 1;
}

static void *_runtime_cmd_thread(void *arg) {
    DeviceRuntime *rt = arg;
    rt->action_epoch=atomic_fetch_add(&s_action_epoch,1)+1;
    _print_commands();
    AiContactWorker worker;
    memset(&worker,0,sizeof(worker)); worker.rt=rt;
    pthread_mutex_init(&worker.lock,NULL);
    pthread_cond_init(&worker.ready,NULL);
    int worker_started=pthread_create(&worker.thread,NULL,_ai_contact_worker,&worker)==0;
    while (!g_stop) {
        _observe_session(rt);
        if (_poll_media_failures(rt)) break;
        ai_poll(rt->ai);
        if(worker_started) _ai_contact_poll(&worker);
        else {
            AiCallRequest request;
            if(ai_take_call_request(rt->ai,&request))
                ai_complete_call_request(rt->ai,&request,"temporarily_unavailable",NULL);
        }
        voip_expire_outgoing(rt->voip);
        voip_expire_connection(rt->voip);
        char expired_room[128];
        if (voip_expire_pending(rt->voip, expired_room,
                                sizeof(expired_room)))
            session_arbiter_clear_pending_id(
                &rt->arbiter, SESSION_VOIP, expired_room);
        if (call_expire_pending(rt->call, expired_room,
                                sizeof(expired_room)))
            session_arbiter_clear_pending_id(
                &rt->arbiter, SESSION_CALL, expired_room);
        if (!_runtime_poll_action(rt, _handle_product_action)) break;
    }
    _product_ptt(rt, 0);
    device_observe_session(DEVICE_BUSINESS_NONE, 0, 0, "");
    device_observe_action_scope(NULL);
    if(worker_started) {
        pthread_mutex_lock(&worker.lock); worker.stop=1;
        pthread_cond_signal(&worker.ready); pthread_mutex_unlock(&worker.lock);
        pthread_join(worker.thread,NULL);
    }
    cJSON_Delete(worker.contact);
    pthread_cond_destroy(&worker.ready);
    pthread_mutex_destroy(&worker.lock);
    return NULL;
}

/* ── Print banner ────────────────────────────────────────────────────────── */

static void _banner(void) {
    printf(C_BOLD "──────────────────────────────────────────────────" C_RESET "\n");
    printf("  TiRTC Linux C 设备端参考实现\n");
    printf(C_BOLD "──────────────────────────────────────────────────" C_RESET "\n\n");
}

static int _validate_media_sources(const char *audio_path,
                                 const AudioFormat *audio_format,
                                 const char *video_path,
                                 const VideoFormat *video_format,
                                 const char *ai_audio_path,
                                 const AudioFormat *ai_audio_format) {
    DeviceMediaSource source;
    DeviceMediaSourceConfig config = {
        .audio_locator = audio_path,
        .audio_format = audio_format ? audio_format->name : NULL,
        .video_locator = video_path,
        .video_format = video_format ? video_format->name : NULL,
        .audio_packet_ms = AUDIO_PKT_MS_VOIP,
        .business = DEVICE_BUSINESS_STREAM,
    };
    if (device_media_source_open(&source, &config) != 0) {
        LOG_E("启动媒体校验失败: stream audio=%s video=%s packet_ms=%d",
              config.audio_format ? config.audio_format : "none",
              config.video_format ? config.video_format : "none",config.audio_packet_ms);
        return -1;
    }
    device_media_source_close(&source);
    config.audio_locator = ai_audio_path;
    config.audio_format = ai_audio_format ? ai_audio_format->name : NULL;
    config.video_locator = "";
    config.video_format = NULL;
    config.audio_packet_ms = AUDIO_PKT_MS_AI;
    config.business = DEVICE_BUSINESS_AI;
    if (device_media_source_open(&source, &config) != 0) {
        LOG_E("启动媒体校验失败: AI audio=%s packet_ms=%d",
              config.audio_format ? config.audio_format : "none",config.audio_packet_ms);
        return -1;
    }
    device_media_source_close(&source);
    return 0;
}

static int _configure_media_startup(const char *audio_path,const AudioFormat *up_audio,
    const AudioFormat *down_audio,const char *video_path,const VideoFormat *up_video,
    const VideoFormat *down_video,const char *ai_audio_path,const AudioFormat *ai_audio) {
    if(!up_audio || !down_audio || !up_video || !down_video || !ai_audio) {
        LOG_E("启动媒体配置包含未知格式"); return -1;
    }
    if(video_path && *video_path && !strcmp(up_video->codec,"none")) {
        LOG_E("摄像头输入已配置但上行视频格式为none"); return -1;
    }
    /* WeChat negotiates its own downlink. Keep the shared format unchanged for
     * AI, room, stream and device calls, including their reported capabilities. */
    const char *voip_down_name=getenv("VOIP_DOWN_AUDIO_FORMAT");
    const AudioFormat *voip_down=voip_down_name ? audio_format_find(voip_down_name) : down_audio;
    if(!voip_down) {
        LOG_E("VOIP_DOWN_AUDIO_FORMAT 包含未知或空音频格式"); return -1;
    }
    if(voip_configure_profile(up_audio->name,voip_down->name,up_video->name,
        down_video->name,video_path && *video_path)!=0) {
        LOG_E("VoIP能力配置失败: up_audio=%s down_audio=%s up_video=%s down_video=%s",
              up_audio->name,voip_down->name,up_video->name,down_video->name);
        return -1;
    }
    LOG_I("下行音频能力: shared=%s voip=%s",down_audio->name,voip_down->name);
    return _validate_media_sources(audio_path,up_audio,video_path,up_video,ai_audio_path,ai_audio);
}


/* ── Usage ───────────────────────────────────────────────────────────────── */

static void _usage(const char *prog) {
    printf("Usage: %s [OPTIONS]\n\n", prog);
    printf("Runtime: live streaming is always started; VoIP, AI and device calls are available in one process.\n\n");
    printf("Device options:\n");
    printf("  --device-id    ID       Bound device ID (env: DEVICE_ID)\n");
    printf("  --device-key   KEY      Device key (env: DEVICE_KEY)\n");
    printf("  --creds-file   PATH     Credentials file path (env: CREDS_FILE, default: device_creds.json)\n");
    printf("  --mac          MAC      MAC address (default: AA:BB:CC:DD:EE:FF)\n");
    printf("  --timeout      SEC      auth_grant timeout (default: 190)\n\n");
    printf("  --ca-cert      PATH     MQTT/HTTPS CA certificate (env: MQTT_CA_CERT, default: ../assets/ca-certificates.crt)\n\n");
    printf("Product media adapter options:\n");
    printf("  --up-audio-file SOURCE    Audio source locator for stream/VoIP/device calls\n");
    printf("  --up-audio-format FMT     Its format (default: alaw_8khz)\n");
    printf("  --up-video-file PATH      Video source locator; pass an empty locator for audio-only\n");
    printf("  --up-video-format FMT     Its format: %s (default: h264)\n", video_format_choices());
    printf("  --down-audio-format FMT   Downlink negotiation format (default: alaw_8khz)\n");
    printf("  VOIP_DOWN_AUDIO_FORMAT   Optional environment override for WeChat downlink only\n");
    printf("  --down-video-format FMT   Downlink negotiation format (default: h264)\n");
    printf("  --ai-audio-file PATH      AI audio source locator (default: --up-audio-file)\n");
    printf("  --ai-up-audio-format FMT  AI request audio format (default: --up-audio-format)\n");
    printf("Other:\n");
    printf("  --endpoint     URL      service discovery entry (default: https://ep-open.tangeopen.com)\n");
    printf("  --check-config         validate adapter/formats only; no network or hardware acquisition\n");
    printf("  --log-level    LEVEL    debug|info|warn|error (default: debug)\n");
    printf("  --help                  Show this help\n");
}

/* ── Main ────────────────────────────────────────────────────────────────── */

/* A product may link an object that provides a strong implementation of this
 * Linux-only hook. It must install DeviceAdapterV1 before worker threads are
 * created. Initialization fails if the product has not supplied an adapter. */
__attribute__((weak)) int device_product_adapter_install(void) {
    return DEVICE_ADAPTER_NOT_HANDLED;
}

static void _initialize_reference(void) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = _on_sigint;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL)) return;
    action.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &action, NULL)) return;
    int product_adapter_result = device_adapter_is_installed() ? 0 : device_product_adapter_install();
    if (product_adapter_result != 0 || !device_adapter_is_installed()) {
        fprintf(stderr, "Product media adapter initialization failed: %d\n", product_adapter_result);
        return;
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        fprintf(stderr, "初始化 libcurl 失败\n");
        return;
    }
    atexit(curl_global_cleanup);
    s_initialize_result = 0;
}

int device_reference_init(void) {
    if (pthread_once(&s_initialize, _initialize_reference)) return 1;
    return s_initialize_result;
}

static int _reference_round(int argc, char *argv[]) {

    /* ── Options ───────────────────────────────────────────────────────── */
    const char *device_id   = "";
    const char *device_key  = "";
    const char *mac         = "AA:BB:CC:DD:EE:FF";
    int         timeout     = 190;
    const char *services_base = "https://ep-open.tangeopen.com"; /* service discovery entry */
    const char *log_level   = "debug";
    const char *creds_file  = "device_creds.json";
    const char *ca_cert     = "../assets/ca-certificates.crt";
    const char *up_audio_format = "alaw_8khz";
    const char *down_audio_format = "alaw_8khz";
    const char *up_video_format = "h264";
    const char *down_video_format = "h264";
    const char *ai_up_audio_format = NULL;
    int check_config = 0;

    /* The application supplies media source locators for its hardware. */
    char video_path[512] = "";
    char audio_path[512] = "";
    char ai_audio_path[512] = "";

    /* Parse env vars */
    const char *env;
    if ((env = getenv("DEVICE_ID")))       device_id   = env;
    if ((env = getenv("DEVICE_KEY")))      device_key  = env;
    if ((env = getenv("DEVICE_MAC")))      mac         = env;
    if ((env = getenv("LOG_LEVEL")))       log_level   = env;
    if ((env = getenv("CREDS_FILE")))      creds_file  = env;
    if ((env = getenv("MQTT_CA_CERT")))    ca_cert     = env;
    if ((env = getenv("DOWN_AUDIO_FORMAT"))) down_audio_format = env;
    if ((env = getenv("UP_AUDIO_FORMAT"))) up_audio_format = env;
    if ((env = getenv("UP_VIDEO_FORMAT"))) up_video_format = env;
    if ((env = getenv("DOWN_VIDEO_FORMAT"))) down_video_format = env;
    if ((env = getenv("AI_UP_AUDIO_FORMAT"))) ai_up_audio_format = env;

    /* ── Parse CLI args ────────────────────────────────────────────────── */
    static struct option long_opts[] = {
        {"device-id",   required_argument, 0, 'i'},
        {"device-key",  required_argument, 0, 'k'},
        {"mac",         required_argument, 0, 'm'},
        {"timeout",     required_argument, 0, 't'},
        {"up-video-file", required_argument, 0, 'v'},
        {"up-audio-file", required_argument, 0, 'a'},
        {"up-audio-format", required_argument, 0, 'A'},
        {"up-video-format", required_argument, 0, 'V'},
        {"down-audio-format", required_argument, 0, 'd'},
        {"down-video-format", required_argument, 0, 'D'},
        {"ai-audio-file", required_argument, 0, 'p'},
        {"ai-up-audio-format", required_argument, 0, 'P'},
        {"endpoint",    required_argument, 0, 'e'},
        {"log-level",   required_argument, 0, 'l'},
        {"creds-file",  required_argument, 0, 'f'},
        {"ca-cert",     required_argument, 0, 'c'},
        {"check-config",no_argument,       0, 'C'},
        {"help",        no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "i:k:m:t:v:a:A:V:d:D:p:P:e:l:f:c:Ch", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'i': device_id   = optarg; break;
            case 'k': device_key  = optarg; break;
            case 'm': mac         = optarg; break;
            case 't': timeout     = atoi(optarg); break;
            case 'v': snprintf(video_path, sizeof(video_path), "%s", optarg); break;
            case 'a': snprintf(audio_path, sizeof(audio_path), "%s", optarg); break;
            case 'A': up_audio_format = optarg; break;
            case 'V': up_video_format = optarg; break;
            case 'd': down_audio_format = optarg; break;
            case 'D': down_video_format = optarg; break;
            case 'p': snprintf(ai_audio_path, sizeof(ai_audio_path), "%s", optarg); break;
            case 'P': ai_up_audio_format = optarg; break;
            case 'e': services_base = optarg; break;
            case 'l': log_level   = optarg; break;
            case 'f': creds_file  = optarg; break;
            case 'c': ca_cert     = optarg; break;
            case 'C': check_config = 1; break;
            case 'h': _usage(argv[0]); return 0;
            default:  _usage(argv[0]); return 1;
        }
    }
    if (!ai_audio_path[0])
        snprintf(ai_audio_path, sizeof(ai_audio_path), "%s", audio_path);
    if (!ai_up_audio_format)
        ai_up_audio_format = up_audio_format;

    /* ── Set log level ─────────────────────────────────────────────────── */
    if (strcmp(log_level, "info") == 0)      log_set_level(LOG_INFO);
    else if (strcmp(log_level, "warn") == 0) log_set_level(LOG_WARN);
    else if (strcmp(log_level, "error") == 0)log_set_level(LOG_ERROR);
    else                                      log_set_level(LOG_DEBUG);

    set_mqtt_ca_cert(ca_cert);
    set_mqtt_insecure(0);
    http_tls_configure(ca_cert, 0);
    const AudioFormat *up_audio_spec = audio_format_find(up_audio_format);
    const AudioFormat *down_audio_spec = audio_format_find(down_audio_format);
    const AudioFormat *ai_up_audio_spec = audio_format_find(ai_up_audio_format);
    const VideoFormat *up_video_spec = video_format_find(up_video_format);
    const VideoFormat *down_video_spec = video_format_find(down_video_format);
    if (!up_audio_spec || !ai_up_audio_spec) {
        LOG_E("不支持的上行音频格式（可选: %s）", audio_format_choices());
        return 1;
    }
    if (!down_audio_spec) {
        LOG_E("不支持的 --down-audio-format: %s（可选: %s）",
              down_audio_format, audio_format_choices());
        return 1;
    }
    if (!audio_format_ai_codec(ai_up_audio_spec) ||
        !audio_format_ai_codec(down_audio_spec)) {
        LOG_E("AI 音频格式仅支持 alaw、PCM、AMR、Opus");
        return 1;
    }
    if (!up_video_spec || !down_video_spec) {
        LOG_E("不支持的视频格式（可选: %s）", video_format_choices());
        return 1;
    }
    LOG_I("验证启动媒体配置: up=%s down=%s camera=%s display=%s AI=%s",
          up_audio_spec->name,down_audio_spec->name,up_video_spec->name,
          down_video_spec->name,ai_up_audio_spec->name);
    if (_configure_media_startup(audio_path,up_audio_spec,down_audio_spec,
            video_path,up_video_spec,down_video_spec,ai_audio_path,ai_up_audio_spec)!=0)
        return 1;
    if(check_config) {
        LOG_I("配置校验通过：适配器、Opus/视频能力及媒体源配置可用；未连接网络或申请硬件");
        return 0;
    }

    _banner();

    /* ── Service discovery ─────────────────────────────────────────────── */
    LOG_I("阶段 0: 服务发现 (base=%s)", services_base);
    device_observe_phase(DEVICE_OBS_CONNECTING, "Connecting to device service", "");
    DeviceServices svc;
    if (fetch_services(&svc, services_base) != 0) return 1;

    /* Resolve TiRTC endpoint: explicit environment override, then discovery. */
    const char *tirtc_endpoint = getenv("TIRTC_ENDPOINT");
    if (!tirtc_endpoint || !tirtc_endpoint[0])
        tirtc_endpoint = svc.tirtc_endpoint;

    /* ── Phase 1: Bind if needed ───────────────────────────────────────── */
    char did[64]  = "";
    char dkey[256] = "";
    STR_COPY(did, device_id);
    STR_COPY(dkey, device_key);

    if (!did[0] || !dkey[0]) {
        /* Try loading from local creds file before scan-binding */
        if (device_identity_load(creds_file, did, sizeof(did),
                                 dkey, sizeof(dkey)) == 0)
            LOG_I("从身份适配器加载凭证 device_id=%s", did);
    }
    if (!did[0] || !dkey[0]) {
        PHASE_TITLE("阶段一：未绑定上线 — 获取验证码并等待绑定");
        ReportResult rep;
        if (report_device(svc.device_server, mac, did[0] ? did : NULL,
                          dkey[0] ? dkey : NULL, &rep) != 0) {
            return device_binding_retry(rep.retry_after_seconds);
        }
        LOG_I("验证码      : \033[1m%s\033[0m  ← 在小苔绑定页面输入此 6 位数字", rep.code);
        LOG_D("已获取临时 MQTT 凭证（敏感内容已隐藏）");
        LOG_I("temp_client  : %s", rep.temp_client_id);
        LOG_I("注册/登录入口: %s", EXPERIENCE_PLATFORM_URL);
        PROMPT_BOX("进入设备绑定并输入验证码: \033[1m%s\033[0m", rep.code);

        if (connect_temp_mqtt(svc.mqtt_host, svc.mqtt_port,
                              rep.temp_client_id, rep.temp_token,
                              timeout, svc.mqtt_tls,
                              did, sizeof(did), dkey, sizeof(dkey),creds_file) != 0) {
            return device_binding_retry(rep.retry_after_seconds);
        }
        if (did[0] && dkey[0]) {
            SEP_LINE();
            PROMPT_KV("绑定完成！本地持久化存储（Flash）：");
            PROMPT_KV("  device_id  = %s", did);
            PROMPT_KV("  device_key = <hidden>");
            PROMPT_KV("  (来源: auth_grant 下发)");
            SEP_LINE();
            if (device_identity_save(creds_file, did, dkey) != 0) {
                LOG_E("身份适配器无法持久化新凭证");
                device_recovery_report(DEVICE_RECOVERY_IDENTITY, -1,
                                       "save granted credentials failed");
                return 1;
            }
        }
    } else {
        LOG_I("使用预存凭证 device_id=%s，直接进入阶段二", did);
        if (device_identity_save(creds_file, did, dkey) != 0)
            LOG_W("身份适配器未保存显式提供的凭证");
    }

    /* ── Phase 2: Get mqtt_token ───────────────────────────────────────── */
    PHASE_TITLE("阶段二：已绑定上线");

    char mqtt_token[512] = "";
    int tok_ret = get_mqtt_token(svc.device_server, did, dkey, mac,
                                 mqtt_token, sizeof(mqtt_token));
    if (tok_ret == -2) {
        device_observe_binding_invalidated();
        /* 6006: device unbound — restart unbound flow */
        LOG_W("设备已解绑，重新进入验证码绑定流程（保留原 device_id=%s）", did);
        ReportResult rep;
        if (report_device(svc.device_server, mac, did, dkey, &rep) != 0)
            return device_binding_retry(rep.retry_after_seconds);
        if (connect_temp_mqtt(svc.mqtt_host, svc.mqtt_port,
                              rep.temp_client_id, rep.temp_token,
                              timeout, svc.mqtt_tls,
                              did, sizeof(did), dkey, sizeof(dkey),creds_file) != 0)
            return device_binding_retry(rep.retry_after_seconds);
        if (get_mqtt_token(svc.device_server, did, dkey, mac,
                           mqtt_token, sizeof(mqtt_token)) != 0)
            return 1;
        if (device_identity_save(creds_file, did, dkey) != 0) {
            LOG_E("重新绑定后无法持久化凭证");
            device_recovery_report(DEVICE_RECOVERY_IDENTITY, -1,
                                   "save rebound credentials failed");
            return 1;
        }
    } else if (tok_ret != 0) {
        return 1;
    }

    DeviceRuntime rt;
    memset(&rt, 0, sizeof(rt));
    rt.device_id = did;
    rt.secret_key = dkey;
    rt.client_id = mac;
    rt.endpoint = tirtc_endpoint;
    rt.voip_server = svc.voip_server;
    rt.ai_server = svc.ai_server;
    rt.mqtt_token = mqtt_token;
    rt.ai_audio = ai_audio_path;
    rt.up_audio_format = up_audio_spec->name;
    rt.up_video_format = up_video_spec->name;
    snprintf(rt.video, sizeof(rt.video), "%s", video_path);
    snprintf(rt.audio, sizeof(rt.audio), "%s", audio_path);
    rt.voip = voip_create(svc.voip_server, did, mqtt_token, audio_path);
    rt.ai = ai_create_ex(svc.ai_server, did, mqtt_token, ai_audio_path,
                         ai_up_audio_spec->name, down_audio_spec->name);
    rt.call = call_create_ex(svc.call_server, did, mqtt_token,
                             audio_path, up_audio_spec->name,
                             video_path, up_video_spec->name);
    rt.room=room_create(svc.call_server,did,mqtt_token,audio_path,up_audio_spec->name,down_audio_spec->name);
    if (!rt.voip || !rt.ai || !rt.call || !rt.room) {
        LOG_E("创建业务会话状态失败");
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        return 1;
    }
    if (voip_configure_media(rt.voip, audio_path, up_audio_spec->name,
                             video_path, up_video_spec->name) != 0) {
        LOG_E("配置 VoIP 上行媒体源失败");
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        return 1;
    }
    if (stream_service_register() != 0 ||
        voip_service_register() != 0 ||
        ai_service_register() != 0 ||
        call_service_register() != 0 || room_register(rt.room) != 0) {
        LOG_E("注册 TiRTC 业务回调失败");
        tirtc_runtime_stop();
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        return 1;
    }
    if (tirtc_runtime_start(did, dkey, mac, tirtc_endpoint) != 0) {
        LOG_E("启动进程级 TiRTC runtime 失败");
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        return 1;
    }

    SessionAdapter stream = {_start_stream, _stop_stream, &rt};
    SessionAdapter voip = {_start_voip, _stop_voip, &rt};
    SessionAdapter ai = {_start_ai, _stop_ai, &rt};
    SessionAdapter call = {_start_call, _stop_call, &rt};
    pthread_mutex_init(&rt.lease_lock, NULL);
    if (session_coordinator_init(
            &rt.coordinator, &stream, &voip, &ai, &call) != 0) {
        tirtc_runtime_stop();
        pthread_mutex_destroy(&rt.lease_lock);
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        return 1;
    }
    session_arbiter_init(&rt.arbiter, &rt.coordinator);
    if (!session_arbiter_ready(&rt.arbiter)) {
        session_arbiter_destroy(&rt.arbiter);
        session_coordinator_destroy(&rt.coordinator);
        tirtc_runtime_stop();
        pthread_mutex_destroy(&rt.lease_lock);
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        return 1;
    }
    voip_set_session_end_callback(rt.voip, _finish_voip, &rt);
    voip_set_recovered_start_callback(rt.voip, _recover_voip, &rt);
    ai_set_session_end_callback(rt.ai, _finish_ai, &rt);
    call_set_runtime_callbacks_ex(rt.call, _begin_call, _finish_call, &rt);
    call_set_runtime_action_callback(rt.call, _run_call_action);

    char media_profile[1536];
    char voip_profile[512];
    StreamPresentation stream_presentation = {
        .aspect_ratio = getenv("STREAM_ASPECT_RATIO"),
        .object_fit = getenv("STREAM_OBJECT_FIT"),
        .camera_rotation = getenv("STREAM_CAMERA_ROTATION"),
        .hor_mirror = getenv("STREAM_HOR_MIRROR"),
        .vert_mirror = getenv("STREAM_VERT_MIRROR"),
    };
    if (voip_profile_json(voip_profile, sizeof(voip_profile)) != 0 ||
        device_media_profile_json(media_profile, sizeof(media_profile),
                                  up_audio_spec->name, down_audio_spec->name,
                                  up_video_spec->name, down_video_spec->name,
                                  video_path[0] != '\0', voip_profile,
                                  &stream_presentation) != 0 ||
        report_device_media(svc.device_server, mqtt_token, media_profile) != 0)
        LOG_W("设备信息与媒体能力未同步，请检查 device-server，恢复后重新启动设备应用上报");

    if (session_coordinator_start_stream(&rt.coordinator) != 0) {
        room_shutdown(rt.room);
        session_arbiter_shutdown(&rt.arbiter);
        tirtc_runtime_stop();
        voip_destroy(rt.voip);
        ai_destroy(rt.ai);
        call_destroy(rt.call);
        room_destroy(rt.room);
        session_arbiter_destroy(&rt.arbiter);
        session_coordinator_destroy(&rt.coordinator);
        pthread_mutex_destroy(&rt.lease_lock);
        return 1;
    }

    if(_start_room_with_product_intent(&rt)!=0){rt.media_restart_requested=1;g_stop=1;}
    MqttMsgHandler handler;
    memset(&handler, 0, sizeof(handler));
    handler.on_unbind = _mqtt_product_unbind;
    handler.on_recognition_notify = _mqtt_product_recognition;
    handler.on_notification_overflow = _mqtt_product_notification_overflow;
    handler.on_room_assignment_changed = _mqtt_room_sync;
    handler.on_call_incoming = _mqtt_voip_incoming;
    handler.on_callers_update = _mqtt_voip_callers;
    handler.on_call_cancel = _mqtt_voip_cancel;
    handler.on_device_call_incoming = _mqtt_call_incoming;
    handler.on_device_room_cancel = _mqtt_call_cancel;
    handler.on_device_call_reject = _mqtt_call_reject;
    handler.on_device_callers_update_ex = _mqtt_callers;
    handler.on_device_callee_answered = _mqtt_callee_answered;

    pthread_t cmd_tid;
    if (pthread_create(&cmd_tid, NULL, _runtime_cmd_thread, &rt) != 0) {
        LOG_E("无法创建终端线程");
        room_shutdown(rt.room);
        session_arbiter_shutdown(&rt.arbiter);
        tirtc_runtime_stop();
        voip_destroy(rt.voip); ai_destroy(rt.ai); call_destroy(rt.call);
        room_destroy(rt.room);
        session_arbiter_destroy(&rt.arbiter);
        session_coordinator_destroy(&rt.coordinator);
        pthread_mutex_destroy(&rt.lease_lock);
        return 1;
    }
    DeviceObservedRuntime observed_runtime={.recognition_server=svc.recognition_server,
        .device_id=did,.mqtt_token=mqtt_token,.ca_file=ca_cert};
    device_observe_runtime_authenticated(&observed_runtime);
    /* Publish the initial contact list only after its binding owns the UI. */
    cJSON *initial_callers = NULL;
    if (voip_refresh_contacts(svc.voip_server, mqtt_token, &initial_callers) == 0)
        voip_set_auth_list(rt.voip, initial_callers);
    int mqtt_result=connect_mqtt_blocking(svc.mqtt_host, svc.mqtt_port, did, mqtt_token,
                          &handler, &rt, &g_stop, svc.mqtt_tls);

    g_stop = 1;
    pthread_join(cmd_tid, NULL);
    LOG_I("正在关闭...");
    room_shutdown(rt.room);
    session_arbiter_shutdown(&rt.arbiter);
    tirtc_runtime_stop();
    voip_destroy(rt.voip);
    ai_destroy(rt.ai);
    call_destroy(rt.call);
    room_destroy(rt.room);
    session_arbiter_destroy(&rt.arbiter);
    session_coordinator_destroy(&rt.coordinator);
    pthread_mutex_destroy(&rt.lease_lock);

    LOG_I("已退出。");
    return _runtime_exit_code(&rt, mqtt_result);
}

static int _reference_serial_run(int argc, char *argv[],
                                 int (*round)(int, char **)) {
    if (device_reference_init()) return 1;
    if (pthread_mutex_trylock(&s_run_lock)) return DEVICE_RESTART_TEMPORARY;
    if (s_permanent_exit) { pthread_mutex_unlock(&s_run_lock); return 0; }
    /* No callback or worker from the last round may survive this boundary. */
    atomic_exchange(&s_reconnect, 0);
    device_auth_reset_restart();
    /* glibc/uClibc getopt keep parser state between calls. */
    optind = 0;
    g_stop = 0;
    if (s_permanent_exit || atomic_load(&s_reconnect)) g_stop = 1;
    device_observe_binding("", 0);
    int result = g_stop ? DEVICE_RESTART_TEMPORARY : round(argc, argv);
    g_stop = 1;
    /* No application HTTP/PCM worker or borrowed credential may cross into
     * another serial authentication round, including early startup failures. */
    device_observe_runtime_stopped();
    /* Also release queues registered before an early startup failure. */
    tirtc_runtime_stop();
    if (s_permanent_exit) result = 0;
    else if (atomic_load(&s_reconnect)) result = DEVICE_RESTART_TEMPORARY;
    device_observe_binding("", 0);
    device_observe_phase(result ? DEVICE_OBS_ERROR : DEVICE_OBS_OFFLINE,
                         result ? "Connection stopped; waiting to retry" : "Offline",
                         result ? "Device service is temporarily unavailable" : "");
    pthread_mutex_unlock(&s_run_lock);
    return result;
}

int device_reference_run(int argc, char *argv[]) {
    return _reference_serial_run(argc, argv, _reference_round);
}
