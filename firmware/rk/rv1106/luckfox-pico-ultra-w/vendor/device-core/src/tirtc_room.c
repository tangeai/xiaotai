#include "tirtc_media_send.h"
#define LOG_MODULE "room"
#include "tirtc_room.h"
#include "common.h"
#include "device_adapter.h"
#include "device_protocol.h"
#include "device_observer.h"
#include "http_tls.h"
#include "media_format.h"
#include "tirtc_runtime.h"
#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ROOM_CMD 0x2200u
#include "xiaotai_media_policy.h"

#define ROOM_QUEUE 32
#define ROOM_JSON_CAP 32768
#define ROOM_OWNER_TERMINAL 1

typedef struct {
    int type, error;
    uint64_t generation;
    uint64_t mic_off_generation; /* type 5: stop the exact old PTT connection. */
    int64_t assignment_version;
    char expected_code[7];
    tirtc_conn_t conn;
    SessionLease action_lease; /* Only type 6, product-scoped leave. */
    char text[ROOM_JSON_CAP];
} RoomEvent;
typedef struct {
    uint64_t generation;
    tirtc_conn_t conn;
    TIRTCFRAMEINFO frame;
    uint32_t received_ms;
    unsigned char data[8192];
} RoomAudio;
struct RoomState {
    pthread_mutex_t lock, queue_lock, media_lock;
    pthread_t worker, media_worker;
    int started, media_started, closed, wake, active, ptt, joined;
    _Atomic int foreground;
    int pause_pending, assigned, suspended, recovering, sync_pending;
    uint64_t view_generation, pending_generation, snapshot_revision, wake_serial;
    DeviceObservedRoomOperation operation;
    int pending, operation_error;
    char operation_message[160];
    int assignment_confirmed, assignment_error, assignment_requested;
    char closed_room_id[65];
    int64_t closed_assignment_version, minimum_assignment_version;
    char assignment_message[160];
    int connect_error, presence_error;
    char connect_message[160], presence_message[160];
    int member_total;
    DeviceObservedRoomSnapshot last_snapshot;
    char server[512], device[65], bearer[2048], audio[512];
    char room_id[65], room_code[7], session_id[65], wire_room_id[256];
    int64_t version, deadline, next_heartbeat, lease_deadline;
    int64_t ptt_deadline;
    int heartbeat_seconds, lease_seconds;
    _Atomic uint64_t generation;
    uint64_t rtc_generation;
    uint64_t media_generation;
    uint64_t action_generation;
    int media_failure, media_failure_taken, send_failures;
    tirtc_conn_t conn;
    /* queue_lock only: callbacks must not take lock held across SDK sends. */
    tirtc_conn_t terminal_conn;
    uint64_t terminal_generation;
    int terminal_mode; /* 1 error requires close; 2 SDK already completed. */
    int terminal_error; /* queue overflow must not discard the transport cause. */
    const AudioFormat *up, *down;
    SessionArbiter *arbiter;
    SessionLease lease;
    RoomEvent queue[ROOM_QUEUE];
    unsigned head, count;
    RoomAudio audio_queue[XIAOTAI_LIVE_RX_SLOTS];
    unsigned audio_head, audio_count;
    _Atomic int closing;
    cJSON *members;
    /* Control-worker-owned single cleanup slot. Retains the original token
     * request identity until release succeeds or the server retires that epoch. */
    cJSON *cancelled_reservation;
    DeviceMediaSource source;
    int source_open;
};
static RoomState *s_room;
static TIRTCCALLBACKS s_callbacks;
static SdkCallbackGuard s_guard = SDK_CALLBACK_GUARD_INITIALIZER;
/* Assignment controls survive a paused media lease, but never a replacement
 * RoomState after runtime reauthentication. No ARM64 atomic is required. */
static pthread_mutex_t s_action_lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t s_action_serial;
static uint64_t next_action_generation(void) {
    pthread_mutex_lock(&s_action_lock);
    uint64_t value=s_action_serial==UINT64_MAX?0:++s_action_serial;
    pthread_mutex_unlock(&s_action_lock);return value;
}

static int terminal_mode_locked(RoomState *r) {
    pthread_mutex_lock(&r->queue_lock);
    int mode = r->terminal_conn == r->conn && r->terminal_generation == r->generation
                   ? r->terminal_mode : 0;
    pthread_mutex_unlock(&r->queue_lock);
    return mode;
}
static void mark_terminal(RoomState *r,tirtc_conn_t conn,uint64_t generation,int mode,int error) {
    pthread_mutex_lock(&r->queue_lock);
    if (r->terminal_conn == conn && r->terminal_generation == generation &&
        (mode == 2 || r->terminal_mode != 2)) {
        r->terminal_mode = mode;
        if(mode!=2 || !r->terminal_error)r->terminal_error=error;
    }
    pthread_mutex_unlock(&r->queue_lock);
}

static void record_media_failure(RoomState *r, int error, uint64_t business_generation,
                                  uint64_t connection_generation, tirtc_conn_t connection) {
    if (error >= 0 || !business_generation) return;
    pthread_mutex_lock(&r->lock);
    if (!g_stop && !r->closed && !r->closing && r->active && r->joined && r->ptt &&
        r->media_generation == business_generation && r->generation == connection_generation &&
        r->conn == connection && !r->media_failure) {
        r->media_failure = error;
        r->ptt = 0;
    }
    pthread_mutex_unlock(&r->lock);
}

int room_take_media_failure(RoomState *r, uint64_t *generation) {
    if (!generation) return 0;
    *generation = 0;
    if (!r) return 0;
    int error = 0;
    pthread_mutex_lock(&r->lock);
    if (!r->closed && !r->closing && r->active && r->media_failure && !r->media_failure_taken) {
        error = r->media_failure;
        *generation = r->media_generation;
        r->media_failure_taken = 1;
    }
    pthread_mutex_unlock(&r->lock);
    return error;
}

static const char *string_field(const cJSON *root, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsString(item) ? item->valuestring : "";
}
static void room_text(char *out,size_t capacity,const char *text) {
    if(!text)text="";
    size_t n=strlen(text);
    if(n>=capacity) {
        n=capacity-1;
        while(n && ((unsigned char)text[n]&0xc0u)==0x80u)--n;
    }
    memcpy(out,text,n);out[n]=0;
}
/* Control-thread diagnostics contain stages/codes, never tokens or raw RPCs. */
static void connection_failure_locked(RoomState *r,const char *stage,int code,const char *message) {
    r->connect_error=code?code:-EIO;
    snprintf(r->connect_message,sizeof(r->connect_message),"%s（错误码 %d）",message,r->connect_error);
    LOG_W("room-connect stage=%s code=%d generation=%llu rtc_generation=%llu active=%d joined=%d foreground=%d at_ms=%lld",
          stage,r->connect_error,(unsigned long long)r->generation,
          (unsigned long long)r->rtc_generation,r->active,r->joined,(int)r->foreground,(long long)now_ms());
}
/* Only the room control worker publishes snapshots. No observer runs under a
 * room/SDK lock; the borrowed value is bounded and contains no room password. */
static void publish_snapshot(RoomState *r) {
    DeviceObservedRoomSnapshot s={0};
    pthread_mutex_lock(&r->lock);
    s.action_generation=r->action_generation;s.connection_generation=r->generation;
    s.assigned=r->assigned;s.foreground=r->foreground;
    s.connected=r->joined && r->active && r->foreground && !r->pause_pending;
    s.talking=s.connected && r->ptt && now_ms()<r->ptt_deadline;
    s.pending=r->pending;s.operation=r->operation;
    s.error_code=r->operation_error?r->operation_error:r->assignment_error?r->assignment_error:
        r->connect_error?r->connect_error:r->presence_error;
    room_text(s.room_id,sizeof(s.room_id),r->assigned?r->room_id:"");
    room_text(s.room_code,sizeof(s.room_code),r->assigned?r->room_code:"");
    room_text(s.error,sizeof(s.error),r->operation_error?r->operation_message:
        r->assignment_error?r->assignment_message:r->connect_error?r->connect_message:r->presence_message);
    const char *status="尚未加入房间";
    if(s.pending){s.phase=DEVICE_OBS_ROOM_PENDING;status="正在处理房间请求";}
    else if(s.error_code){s.phase=DEVICE_OBS_ROOM_ERROR;status="房间操作未完成";}
    else if(r->sync_pending){s.phase=DEVICE_OBS_ROOM_CONNECTING;status="等待分配通知，可重新打开多人对讲页确认";}
    else if(!r->assignment_confirmed){s.phase=DEVICE_OBS_ROOM_CONNECTING;status="尚未确认房间分配";}
    else if(!s.assigned){s.phase=DEVICE_OBS_ROOM_IDLE;}
    else if(!s.foreground || r->pause_pending || r->suspended) {
        s.phase=DEVICE_OBS_ROOM_PAUSED;
        status=!s.foreground?"房间已暂停，返回此页恢复收听":"其他通话中，房间已暂停";
    }else if(s.connected){s.phase=DEVICE_OBS_ROOM_CONNECTED;status=s.talking?"正在发送语音":"已连接，按住讲话";}
    else if(r->recovering){s.phase=DEVICE_OBS_ROOM_RECOVERING;status="房间连接待恢复";}
    else if(r->active || r->sync_pending){s.phase=DEVICE_OBS_ROOM_CONNECTING;status="正在连接房间";}
    else {s.phase=DEVICE_OBS_ROOM_ASSIGNED;status="已加入，等待连接";}
    room_text(s.status,sizeof(s.status),status);
    s.total_members=r->members?r->member_total:-1;
    if(r->members) {
        const cJSON *member;
        cJSON_ArrayForEach(member,r->members) {
            if(s.member_count==DEVICE_OBS_ROOM_MEMBERS_MAX)break;
            DeviceObservedRoomMember *out=&s.members[s.member_count++];
            const char *pid=string_field(member,"participant_id"),*id=string_field(member,"device_id");
            const char *name=string_field(member,"device_name");
            if(!name[0])name=string_field(member,"display_name");
            if(!name[0])name=string_field(member,"name");
            if(!name[0])name=string_field(member,"nickname");
            if(!name[0])name=id[0]?id:pid;
            room_text(out->participant_id,sizeof(out->participant_id),pid);
            room_text(out->device_id,sizeof(out->device_id),id);
            room_text(out->name,sizeof(out->name),name);
            const cJSON *online=cJSON_GetObjectItemCaseSensitive(member,"online");
            out->online=cJSON_IsBool(online)?cJSON_IsTrue(online):
                !strcmp(string_field(member,"state"),"active")?1:-1;
            out->speaking=!strcmp(string_field(member,"mic_state"),"speaking");
            out->is_self=id[0] && !strcmp(id,r->device);
        }
    }
    s.members_truncated=s.total_members>(int)s.member_count;
    int changed=memcmp(&s,&r->last_snapshot,sizeof(s))!=0;
    if(changed) {
        r->last_snapshot=s;s.revision=++r->snapshot_revision;
    }
    pthread_mutex_unlock(&r->lock);
    if(changed)device_observe_room_snapshot(&s);
}
static int64_t number_field(const cJSON *root, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsNumber(item) ? (int64_t)item->valuedouble : 0;
}
static int random_id(char *out) {
    unsigned char bytes[16];
    if (device_security_random_bytes(bytes, sizeof(bytes)) != 0)
        return -1;
    for (size_t i = 0; i < sizeof(bytes); i++)
        snprintf(out + i * 2, 3, "%02x", bytes[i]);
    return 0;
}
static int enqueue(RoomState *r, int type, tirtc_conn_t conn, int error,
                   uint64_t generation, const char *text) {
    pthread_mutex_lock(&r->queue_lock);
    if (r->closing || r->count == ROOM_QUEUE) {
        pthread_mutex_unlock(&r->queue_lock);
        return -1;
    }
    RoomEvent *event = &r->queue[(r->head + r->count) % ROOM_QUEUE];
    *event =
        (RoomEvent){.type = type, .conn = conn, .error = error, .generation = generation};
    if (text)
        str_copy(event->text, sizeof(event->text), text);
    r->count++;
    pthread_mutex_unlock(&r->queue_lock);
    return 0;
}
static size_t write_response(void *ptr, size_t size, size_t n, void *user) {
    StrBuf *b = user;
    size_t bytes = size * n;
    if (bytes >= b->cap - b->len)
        return 0;
    memcpy(b->buf + b->len, ptr, bytes);
    b->len += bytes;
    b->buf[b->len] = 0;
    return bytes;
}
typedef struct { int code;char message[160]; } RoomRequestError;
static cJSON *request_ex(RoomState *r,const char *path,cJSON *body,RoomRequestError *error) {
    if(error){error->code=-EIO;room_text(error->message,sizeof(error->message),"房间服务请求失败，请重试");}
    CURL *curl = curl_easy_init();
    if (!curl)
        return NULL;
    char url[768], auth[2200], buffer[16384];
    snprintf(url, sizeof(url), "%s/v1/call/group/device/%s", r->server, path);
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", r->bearer);
    struct curl_slist *headers = curl_slist_append(NULL, auth);
    headers = curl_slist_append(headers, "Content-Type: application/json");
    StrBuf response;
    sb_init(&response, buffer, sizeof(buffer));
    char *raw = body ? cJSON_PrintUnformatted(body) : NULL;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    http_tls_apply(curl);
    if (body) {
        if (!raw) {
            curl_slist_free_all(headers);
            curl_easy_cleanup(curl);
            return NULL;
        }
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, raw);
    }
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    free(raw);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK || status != 200) {
        if(error) {
            error->code=rc==CURLE_OPERATION_TIMEDOUT?-ETIMEDOUT:rc!=CURLE_OK?-EIO:(int)status;
            room_text(error->message,sizeof(error->message),rc==CURLE_OPERATION_TIMEDOUT?
                "连接房间服务超时，请重试":"房间服务请求失败，请重试");
            if(rc==CURLE_OK)snprintf(error->message,sizeof(error->message),
                                    "房间服务请求失败（HTTP %ld），请重试",status);
        }
        LOG_W("房间请求失败 operation=%s curl=%d http=%ld",path,(int)rc,status);
        return NULL;
    }
    cJSON *root = cJSON_Parse(buffer);
    int code = (int)number_field(root, "code");
    if (code != 200) {
        LOG_W("房间请求失败 code=%d", code);
        if(error) {
            error->code=code?code:-EPROTO;
            const char *message=string_field(root,"message");
            if(!message[0])message=string_field(root,"msg");
            room_text(error->message,sizeof(error->message),message[0]?message:"房间服务拒绝请求，请重试");
        }
        cJSON_Delete(root);
        return NULL;
    }
    cJSON *data = cJSON_DetachItemFromObjectCaseSensitive(root, "data");
    cJSON_Delete(root);
    if(!data)data=cJSON_CreateObject();
    if(!data) {
        if(error){error->code=-ENOMEM;room_text(error->message,sizeof(error->message),"内存不足，请稍后重试");}
        return NULL;
    }
    if(error){error->code=0;error->message[0]=0;}
    return data;
}
/* These requests run only on the control worker. Keep each failure until that
 * stage succeeds; an unrelated assignment poll must not erase its cause. */
static cJSON *request_observed(RoomState *r,const char *path,cJSON *body,int presence) {
    RoomRequestError error={0};
    cJSON *data=request_ex(r,path,body,&error);
    pthread_mutex_lock(&r->lock);
    int current=!strcmp(string_field(body,"room_id"),r->room_id) &&
        number_field(body,"assignment_version")==r->version &&
        !strcmp(string_field(body,"session_id"),r->session_id);
    if(current) {
        if(presence) {
            r->presence_error=error.code;
            room_text(r->presence_message,sizeof(r->presence_message),error.message);
        }else {
            r->connect_error=error.code;
            room_text(r->connect_message,sizeof(r->connect_message),error.message);
        }
    }
    pthread_mutex_unlock(&r->lock);
    return data;
}
static int release_cancelled_reservation(RoomState *r) {
    cJSON *body=r->cancelled_reservation;
    if(!body)return 0;
    RoomRequestError error={0};
    cJSON *data=NULL;
    if(strcmp(string_field(body,"state"),"connect_failed")) {
        cJSON *state=cJSON_CreateString("connect_failed");
        if(!state || !cJSON_ReplaceItemInObjectCaseSensitive(body,"state",state)) {
            cJSON_Delete(state);error.code=-ENOMEM;
            room_text(error.message,sizeof(error.message),"内存不足，房间连接释放待重试");
        }
    }
    if(!error.code)data=request_ex(r,"presence",body,&error);
    /* A closed room (40400) and a stale lease (40921) both retire this exact
     * reservation. Transient release failures must still precede new tokens. */
    int retired=data!=NULL || error.code==40400 || error.code==40921;
    pthread_mutex_lock(&r->lock);
    int current=!strcmp(string_field(body,"room_id"),r->room_id) &&
        number_field(body,"assignment_version")==r->version &&
        !strcmp(string_field(body,"session_id"),r->session_id);
    if(current) {
        r->presence_error=retired?0:error.code;
        room_text(r->presence_message,sizeof(r->presence_message),retired?"":error.message);
    }
    pthread_mutex_unlock(&r->lock);
    cJSON_Delete(data);
    if(retired){cJSON_Delete(body);r->cancelled_reservation=NULL;}
    return retired?0:-1;
}
static int send_json(tirtc_conn_t conn, cJSON *message) {
    int rc = -1;
    char *raw = cJSON_PrintUnformatted(message);
    if (raw) {
        rc = TiRtcSendCommand(conn, ROOM_CMD, raw, (uint32_t)strlen(raw));
        free(raw);
    }
    cJSON_Delete(message);
    return rc;
}
static cJSON *rpc(const char *method) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", method);
    return root;
}
static cJSON *audio_descriptor(const AudioFormat *format) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "codec",
                            strcmp(format->codec, "alaw") == 0 ? "g711a" : format->codec);
    cJSON_AddNumberToObject(o, "sample_rate", format->sample_rate);
    cJSON_AddNumberToObject(o, "channels", 1);
    return o;
}
static int matches_format(const cJSON *o, const AudioFormat *f) {
    const char *codec = strcmp(f->codec, "alaw") == 0 ? "g711a" : f->codec;
    return strcmp(string_field(o, "codec"), codec) == 0 &&
           number_field(o, "sample_rate") == f->sample_rate &&
           number_field(o, "channels") == 1;
}
static cJSON *presence_locked(RoomState *r, const char *state) {
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "room_id", r->room_id);
    cJSON_AddNumberToObject(body, "assignment_version", (double)r->version);
    cJSON_AddStringToObject(body, "session_id", r->session_id);
    cJSON_AddStringToObject(body, "state", state);
    return body;
}
static void report(RoomState *r, cJSON *body) {
    cJSON *data = request_observed(r,"presence",body,1);
    cJSON_Delete(data);
    cJSON_Delete(body);
}
static int start_service(void *ctx) {
    RoomState *r = ctx;
    pthread_mutex_lock(&r->lock);
    if(!r->foreground || r->pause_pending || r->closed) {
        pthread_mutex_unlock(&r->lock);return -ECANCELED;
    }
    r->rtc_generation = tirtc_runtime_activate(TIRTC_SERVICE_ROOM);
    r->media_generation = device_adapter_session_generation(DEVICE_BUSINESS_ROOM);
    r->media_failure = r->media_failure_taken = 0;
    r->send_failures = 0;
    r->active = r->rtc_generation != 0;
    int ok = r->active;
    pthread_mutex_unlock(&r->lock);
    return ok ? 0 : -1;
}
static void stop_service(void *ctx) {
    RoomState *r = ctx;
    pthread_mutex_lock(&r->lock);
    int terminal = terminal_mode_locked(r);
    pthread_mutex_lock(&r->queue_lock);
    r->terminal_conn = NULL;
    r->terminal_mode = 0;
    r->terminal_error = 0;
    r->audio_count = r->audio_head = 0;
    pthread_mutex_unlock(&r->queue_lock);
    r->generation++;
    r->action_generation=next_action_generation();
    r->active = 0;
    r->ptt = 0;
    r->joined = 0;
    r->wire_room_id[0] = 0;
    tirtc_conn_t conn = r->conn;
    r->conn = NULL;
    uint64_t rtc_generation = r->rtc_generation;
    r->rtc_generation = 0;
    cJSON_Delete(r->members);
    r->members = NULL;
    r->member_total=-1;
    cJSON *p = presence_locked(r, "suspended");
    char *raw = cJSON_PrintUnformatted(p);
    cJSON_Delete(p);
    r->wake = 1;
    pthread_mutex_unlock(&r->lock);
    if (conn && terminal != 2) {
        if (!terminal) send_json(conn, rpc("leave_room"));
        TiRtcDisconnect(conn);
    }
    if (rtc_generation)
        tirtc_runtime_deactivate(TIRTC_SERVICE_ROOM, rtc_generation);
    pthread_mutex_lock(&r->media_lock);
    if (r->source_open) {
        device_media_source_close(&r->source);
        r->source_open = 0;
    }
    device_media_sink_flush(DEVICE_BUSINESS_ROOM,
                            device_adapter_session_generation(DEVICE_BUSINESS_ROOM));
    pthread_mutex_unlock(&r->media_lock);
    if (raw) {
        enqueue(r, 4, NULL, 0, 0, raw);
        free(raw);
    }
}
static void finish(RoomState *r) {
    pthread_mutex_lock(&r->lock);
    SessionLease lease = r->lease;
    pthread_mutex_unlock(&r->lock);
    if (lease.generation)
        session_arbiter_finish_lease(r->arbiter, &lease);
}
static void store_lease(void *ctx, const SessionLease *lease) {
    RoomState *r = ctx;
    pthread_mutex_lock(&r->lock);
    r->lease = *lease;
    pthread_mutex_unlock(&r->lock);
}
static void connected(int error, tirtc_conn_t conn, void *ctx) {
    sdk_callback_enter(&s_guard);
    RoomState *r = s_room;
    if ((!r || enqueue(r, 1, conn, error, (uint64_t)(uintptr_t)ctx, NULL) != 0) && conn &&
        sdk_defer_disconnect(&s_guard, conn) != 0)
        LOG_E("ROOM could not retain the unclaimed connection close owner");
    sdk_callback_leave(&s_guard);
}
static void disconnected(tirtc_conn_t conn) {
    RoomState *r = s_room;
    if (!r)
        return;
    uint64_t gen = r->generation;
    mark_terminal(r,conn,gen,2,-ECONNRESET);
    enqueue(r, 2, conn, -ECONNRESET, gen, NULL);
}
static void conn_error(tirtc_conn_t conn, int error) {
    RoomState *r = s_room;
    if (!r) return;
    uint64_t gen = r->generation;
    mark_terminal(r,conn,gen,1,error?error:-EIO);
    enqueue(r,2,conn,error?error:-EIO,gen,NULL);
}
static void command_cb(tirtc_conn_t conn, uint32_t command, const void *data,
                       uint32_t length) {
    RoomState *r = s_room;
    if (!r || (command & 0xfffeu) != ROOM_CMD || !data || !length || length >= ROOM_JSON_CAP)
        return;
    char text[ROOM_JSON_CAP];
    memcpy(text, data, length);
    text[length] = 0;
    uint64_t gen = r->generation;
    enqueue(r, 3, conn, 0, gen, text);
}
static void audio_cb(tirtc_conn_t conn, const TIRTCFRAMEINFO *frame, void *data) {
    RoomState *r = s_room;
    if (!r || !r->foreground || !frame || !data || !frame->length || frame->length > 8192 ||
        frame->stream_id != 1 || frame->media != r->down->media ||
        frame->flags != r->down->flags)
        return;
    uint32_t received_ms = (uint32_t)now_ms();
    pthread_mutex_lock(&r->queue_lock);
    if (!r->closing && r->foreground && conn && conn == r->terminal_conn &&
        r->generation == r->terminal_generation && !r->terminal_mode) {
        if (r->audio_count == XIAOTAI_LIVE_RX_SLOTS) {
            r->audio_head = (r->audio_head + 1) % XIAOTAI_LIVE_RX_SLOTS;
            --r->audio_count;
        }
        RoomAudio *audio = &r->audio_queue[(r->audio_head + r->audio_count) % XIAOTAI_LIVE_RX_SLOTS];
        audio->received_ms = received_ms;
        audio->generation = r->generation;
        audio->conn = conn;
        audio->frame = *frame;
        memcpy(audio->data, data, frame->length);
        r->audio_count++;
    }
    pthread_mutex_unlock(&r->queue_lock);
}
static int subscribe_audio(tirtc_conn_t conn, uint8_t stream) {
    (void)conn;
    return stream == 1 ? 0 : -1;
}
static void request_members_locked(RoomState *r) {
    if (!r->joined || !r->conn || terminal_mode_locked(r))
        return;
    int rc = send_json(r->conn, rpc("get_room_snapshot"));
    if (rc <= 0)
        LOG_W("成员查询发送失败 code=%d，请输入 room status 重试", rc);
}
static void expire_ptt_locked(RoomState *r,int64_t now) {
    if(!r->ptt || now<r->ptt_deadline)return;
    r->ptt=0;r->ptt_deadline=0;
    if(r->joined && r->conn && !terminal_mode_locked(r)) {
        cJSON *off=rpc("set_mic_state"),*params=cJSON_AddObjectToObject(off,"params");
        cJSON_AddStringToObject(params,"mic_state","off");send_json(r->conn,off);
    }
}
static void print_status_locked(RoomState *r) {
    LOG_I("%s | 房间号：%s | 房间 ID：%s", r->joined ? "已加入" : "未连接",
          r->room_code[0] ? r->room_code : "—", r->room_id[0] ? r->room_id : "—");
    if (!r->joined || !r->members) {
        LOG_I("在线成员：等待房间同步");
        return;
    }
    LOG_I("在线成员（%d）：", cJSON_GetArraySize(r->members));
    for (int i = 0; i < cJSON_GetArraySize(r->members); i++) {
        const cJSON *member = cJSON_GetArrayItem(r->members, i);
        const char *device = string_field(member, "device_id");
        const char *id = device[0] ? device : string_field(member, "participant_id");
        LOG_I("  %d. %.128s%s · %s", i + 1, id,
              device[0] && strcmp(device, r->device) == 0 ? "（本机）" : "",
              strcmp(string_field(member, "mic_state"), "speaking") == 0 ? "正在说话" : "收听中");
    }
}
static int matches_room(RoomState *r, const char *id) {
    if (!id[0] || strcmp(id, r->room_id) == 0)
        return 1;
    if (r->wire_room_id[0])
        return strcmp(id, r->wire_room_id) == 0;
    const char *separator = strchr(id, ':');
    if (separator && separator != id && strlen(id) < sizeof(r->wire_room_id) &&
        strcmp(separator + 1, r->room_id) == 0) {
        str_copy(r->wire_room_id, sizeof(r->wire_room_id), id);
        return 1;
    }
    return 0;
}

static int room_closed_locked(RoomState *r,const char *id,int64_t version) {
    return id[0] && r->closed_assignment_version>=version && !strcmp(id,r->closed_room_id);
}
static void record_room_close_locked(RoomState *r,const char *id,int64_t version) {
    if(version<=0 || !id || !id[0] || strlen(id)>=sizeof(r->closed_room_id))return;
    /* Every valid close advances the device floor. A close for the current
     * room must survive unrelated notices until the worker tears it down. */
    if(version>r->minimum_assignment_version)r->minimum_assignment_version=version;
    int current=r->assigned && version>=r->version && !strcmp(id,r->room_id);
    int pending=r->assigned && room_closed_locked(r,r->room_id,r->version);
    if(pending && !current)return;
    if((current && !pending) || version>r->closed_assignment_version) {
        str_copy(r->closed_room_id,sizeof(r->closed_room_id),id);
        r->closed_assignment_version=version;
    }
}
void room_notify_closed(RoomState *r,const char *id,int64_t version) {
    if(!r)return;
    pthread_mutex_lock(&r->lock);
    record_room_close_locked(r,id,version);
    pthread_mutex_unlock(&r->lock);
}
static int signal_locked(RoomState *r, const cJSON *msg) {
    if (strcmp(string_field(msg, "jsonrpc"), "2.0") != 0)
        return 0;
    if (number_field(msg, "id") == 1 && !r->joined) {
        const cJSON *result = cJSON_GetObjectItemCaseSensitive(msg, "result");
        const cJSON *error=cJSON_GetObjectItemCaseSensitive(msg,"error");
        if(error) {
            connection_failure_locked(r,"join_response",(int)number_field(error,"code"),"房间加入请求被拒绝");
            return -1;
        }
        if (!string_field(result, "session_id")[0] ||
            !matches_format(cJSON_GetObjectItemCaseSensitive(result, "input_audio"),
                            r->up) ||
            !matches_format(cJSON_GetObjectItemCaseSensitive(result, "output_audio"),
                            r->down)) {
            const cJSON *input=cJSON_GetObjectItemCaseSensitive(result,"input_audio");
            const cJSON *output=cJSON_GetObjectItemCaseSensitive(result,"output_audio");
            LOG_W("room-connect stage=join_format session_present=%d input=%.16s/%lld/%lld output=%.16s/%lld/%lld expected=%s/%d/%s/%d",
                  !!string_field(result,"session_id")[0],string_field(input,"codec"),
                  (long long)number_field(input,"sample_rate"),(long long)number_field(input,"channels"),
                  string_field(output,"codec"),(long long)number_field(output,"sample_rate"),
                  (long long)number_field(output,"channels"),r->up->codec,r->up->sample_rate,r->down->codec,r->down->sample_rate);
            connection_failure_locked(r,"join_format",-EPROTO,"房间音频协商结果不匹配");
            return -1;
        }
        r->joined = 1;r->recovering=r->sync_pending=0;
        r->connect_error=0;r->connect_message[0]=0;
        r->ptt = 0;
        r->lease_deadline = now_ms() + r->lease_seconds * 1000;
        r->next_heartbeat = 0;
        cJSON *off = rpc("set_mic_state"),
              *params = cJSON_AddObjectToObject(off, "params");
        cJSON_AddStringToObject(params, "mic_state", "off");
        send_json(r->conn, off);
        request_members_locked(r);
    }
    const char *method = string_field(msg, "method");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(msg, "params");
    const char *room_id = string_field(params, "room_id");
    if (!matches_room(r, room_id))
        return 0;
    if (strcmp(method, "room_closed") == 0) {
        record_room_close_locked(r,r->room_id,r->version);
        return 0;
    }
    if (strcmp(method, "room_snapshot") == 0) {
        const cJSON *members = cJSON_GetObjectItemCaseSensitive(params, "participants");
        if (!cJSON_IsArray(members))
            return -1;
        cJSON *bounded=cJSON_CreateArray();
        if(!bounded)return -1;
        int total=0;
        const cJSON *member;
        cJSON_ArrayForEach(member,members) {
            if(!cJSON_IsObject(member) || !string_field(member,"participant_id")[0])continue;
            if(++total>DEVICE_OBS_ROOM_MEMBERS_MAX)continue;
            cJSON *item=cJSON_Duplicate(member,1);
            if(!item){cJSON_Delete(bounded);return -1;}
            cJSON_AddItemToArray(bounded,item);
        }
        cJSON_Delete(r->members);
        r->members=bounded;r->member_total=total;
    } else if (strcmp(method, "participant_joined") == 0) {
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(params, "participant");
        if (r->members && cJSON_IsObject(p) && string_field(p, "participant_id")[0]) {
            int found = 0;
            for (int i = 0; i < cJSON_GetArraySize(r->members); i++) {
                if (strcmp(
                        string_field(cJSON_GetArrayItem(r->members, i), "participant_id"),
                        string_field(p, "participant_id")) == 0) {
                    cJSON_ReplaceItemInArray(r->members, i, cJSON_Duplicate(p, 1));
                    found = 1;
                    break;
                }
            }
            if (!found && cJSON_GetArraySize(r->members) < 100) {
                cJSON_AddItemToArray(r->members, cJSON_Duplicate(p, 1));
                if(r->member_total>=0)++r->member_total;
            } else if(!found)request_members_locked(r);
        }
    } else if (r->members && (strcmp(method, "participant_left") == 0 ||
                              strcmp(method, "participant_mic_state_changed") == 0)) {
        int found=0;
        for (int i = cJSON_GetArraySize(r->members) - 1; i >= 0; i--) {
            cJSON *p = cJSON_GetArrayItem(r->members, i);
            if (strcmp(string_field(p, "participant_id"),
                       string_field(params, "participant_id")) == 0) {
                found=1;
                if (strcmp(method, "participant_left") == 0) {
                    cJSON_DeleteItemFromArray(r->members, i);
                    if(r->member_total>0)--r->member_total;
                }
                else
                    cJSON_ReplaceItemInObjectCaseSensitive(
                        p, "mic_state",
                        cJSON_CreateString(string_field(params, "mic_state")));
            }
        }
        /* An omitted member may have left a truncated snapshot. Its absence
         * from the bounded cache is not evidence that the room count is zero. */
        if(!found && !strcmp(method,"participant_left") &&
           r->member_total>cJSON_GetArraySize(r->members))request_members_locked(r);
    }
    return 0;
}
typedef struct {
    DeviceObservedRoomOperation kind;
    char code[7], password[5];
} RoomOperation;
static int room_digits(const char *text,size_t n) {
    if(strlen(text)!=n)return 0;
    for(size_t i=0;i<n;++i)if(text[i]<'0'||text[i]>'9')return 0;
    return 1;
}
static int parse_operation(const char *line,RoomOperation *op) {
    char root[16]="",kind[16]="",a[16]="",b[16]="",extra[2]="";
    int n=sscanf(line,"%15s %15s %15s %15s %1s",root,kind,a,b,extra);
    memset(op,0,sizeof(*op));
    if(n<2 || strcmp(root,"room") || n>4)return -EINVAL;
    if(!strcmp(kind,"leave")) {
        if(n!=2)return -EINVAL;
        op->kind=DEVICE_OBS_ROOM_OP_LEAVE;
    } else if(!strcmp(kind,"create")) {
        if(n>3 || (n==3 && !room_digits(a,4)))return -EINVAL;
        op->kind=DEVICE_OBS_ROOM_OP_CREATE;str_copy(op->password,sizeof(op->password),a);
    } else if(!strcmp(kind,"join") || !strcmp(kind,"switch")) {
        if(n<3 || !room_digits(a,6) || (n==4 && !room_digits(b,4)))return -EINVAL;
        op->kind=!strcmp(kind,"switch")?DEVICE_OBS_ROOM_OP_SWITCH:DEVICE_OBS_ROOM_OP_JOIN;
        str_copy(op->code,sizeof(op->code),a);str_copy(op->password,sizeof(op->password),b);
    } else return -EINVAL;
    return 0;
}
static void operation_result(RoomState *r,uint64_t generation,const RoomRequestError *error) {
    pthread_mutex_lock(&r->lock);
    if(r->pending && r->pending_generation==generation) {
        r->pending=0;r->operation_error=error?error->code:0;
        room_text(r->operation_message,sizeof(r->operation_message),error?error->message:"");
        r->wake=1;
    }
    pthread_mutex_unlock(&r->lock);
}
static int clear_assignment_after_leave(RoomState *r,int64_t version) {
    finish(r);
    pthread_mutex_lock(&r->lock);
    r->assigned=r->sync_pending=r->suspended=r->recovering=0;
    r->version=version;
    r->assignment_confirmed=1;
    int current=version>=r->minimum_assignment_version;
    if(current){r->assignment_error=0;r->assignment_message[0]=0;}
    r->room_id[0]=r->room_code[0]=r->session_id[0]=0;
    r->ptt=0;r->ptt_deadline=0;
    r->connect_error=r->presence_error=0;r->connect_message[0]=r->presence_message[0]=0;
    cJSON_Delete(r->members);r->members=NULL;r->member_total=-1;
    pthread_mutex_unlock(&r->lock);
    return current;
}
/* The server accepts {} as an unconditional leave. Only release the
 * relationship the device actually observed, including during a room switch. */
static int64_t request_leave_assignment(RoomState *r,RoomRequestError *error) {
    pthread_mutex_lock(&r->lock);
    int64_t version=r->version;
    if(!r->assigned || !r->room_id[0] || version<=0 || version<r->minimum_assignment_version) {
        pthread_mutex_unlock(&r->lock);
        error->code=-ESTALE;
        room_text(error->message,sizeof(error->message),"房间已变化，请重新打开多人对讲页确认");
        return -1;
    }
    cJSON *body=cJSON_CreateObject();
    int ready=body && cJSON_AddStringToObject(body,"room_id",r->room_id) &&
        cJSON_AddNumberToObject(body,"assignment_version",(double)version);
    pthread_mutex_unlock(&r->lock);
    if(!ready) {
        cJSON_Delete(body);
        error->code=-ENOMEM;room_text(error->message,sizeof(error->message),"内存不足，请稍后重试");
        return -1;
    }
    cJSON *data=request_ex(r,"leave",body,error);cJSON_Delete(body);
    if(!data)return -1;
    int64_t left_version=device_protocol_assignment_version(data);
    const cJSON *id=cJSON_GetObjectItemCaseSensitive(data,"room_id");
    pthread_mutex_lock(&r->lock);
    int left=!strcmp(string_field(data,"desired_state"),"left") && left_version>version &&
        (!id || (cJSON_IsString(id) && (!id->valuestring[0] || !strcmp(id->valuestring,r->room_id))));
    int stale=left_version<r->minimum_assignment_version;
    pthread_mutex_unlock(&r->lock);
    cJSON_Delete(data);
    if(!left) {
        error->code=-EPROTO;
        room_text(error->message,sizeof(error->message),"退出状态尚未确认，请重新打开多人对讲页");
        return -1;
    }
    if(stale) {
        error->code=-ESTALE;
        room_text(error->message,sizeof(error->message),"房间已变化，请重新打开多人对讲页确认");
        return -1;
    }
    return left_version;
}
static int leave_assignment(RoomState *r,RoomRequestError *error,int switching) {
    int64_t version=request_leave_assignment(r,error);
    if(version<0)return -1;
    /* A newer notice during RTC teardown supersedes the pending switch. */
    if(!clear_assignment_after_leave(r,version) && switching) {
        error->code=-ESTALE;
        room_text(error->message,sizeof(error->message),"房间已变化，请重新打开多人对讲页确认");
        return -1;
    }
    return 0;
}
static void record_join_result(RoomState *r,const cJSON *data,RoomRequestError *error) {
    int64_t version=device_protocol_assignment_version(data);
    const char *id=string_field(data,"room_id"), *code=string_field(data,"room_code");
    pthread_mutex_lock(&r->lock);
    int same_room=r->assigned && !strcmp(id,r->room_id) && !strcmp(code,r->room_code);
    if(version<=0 || strcmp(string_field(data,"desired_state"),"joined") ||
       !id[0] || strlen(id)>=sizeof(r->room_id) || !room_digits(code,6) ||
       (r->assignment_confirmed && version==r->version && !same_room)) {
        error->code=-EPROTO;
        room_text(error->message,sizeof(error->message),"加入状态尚未确认，请重新打开多人对讲页");
    } else if(version<r->version || version<r->minimum_assignment_version) {
        error->code=-ESTALE;
        room_text(error->message,sizeof(error->message),"房间已变化，请重新打开多人对讲页确认");
    } else {
        if(version>r->minimum_assignment_version)r->minimum_assignment_version=version;
        /* An idempotent join may emit no new MQTT notice. */
        r->sync_pending=!(same_room && version==r->version && version==r->minimum_assignment_version);
    }
    pthread_mutex_unlock(&r->lock);
}
static int perform_operation(RoomState *r,const RoomEvent *event) {
    RoomOperation op;
    if(parse_operation(event->text,&op))return 0;
    pthread_mutex_lock(&r->lock);
    /* queue_operation stops local capture immediately. The worker sends the
     * remote mic-off before blocking in HTTP, including the leave-failure path.
     * A replacement lease may reuse the SDK handle, so both identities matter. */
    if(event->mic_off_generation && event->mic_off_generation==r->generation &&
       event->conn==r->conn && r->active && r->joined && !r->ptt && !terminal_mode_locked(r)) {
        cJSON *off=rpc("set_mic_state"),*params=cJSON_AddObjectToObject(off,"params");
        cJSON_AddStringToObject(params,"mic_state","off");send_json(r->conn,off);
    }
    int current=r->pending && r->pending_generation==event->generation &&
        r->version==event->assignment_version && !strcmp(r->room_code,event->expected_code);
    int assigned=r->assigned;
    pthread_mutex_unlock(&r->lock);
    if(!current) {
        RoomRequestError changed={.code=-ESTALE};
        room_text(changed.message,sizeof(changed.message),"房间已变化，请刷新后重试");
        operation_result(r,event->generation,&changed);return 0;
    }
    RoomRequestError error={0};
    int left=0;
    if(op.kind==DEVICE_OBS_ROOM_OP_LEAVE || (op.kind==DEVICE_OBS_ROOM_OP_SWITCH && assigned)) {
        if(leave_assignment(r,&error,op.kind==DEVICE_OBS_ROOM_OP_SWITCH)) {
            operation_result(r,event->generation,&error);return 0;
        }
        left=1;
    }
    if(op.kind!=DEVICE_OBS_ROOM_OP_LEAVE) {
        cJSON *body=cJSON_CreateObject();
        if(!body){error.code=-ENOMEM;room_text(error.message,sizeof(error.message),"内存不足，请稍后重试");}
        else {
            cJSON_AddStringToObject(body,"password",op.password);
            const char *kind=op.kind==DEVICE_OBS_ROOM_OP_CREATE?"create":"join";
            if(op.kind!=DEVICE_OBS_ROOM_OP_CREATE)cJSON_AddStringToObject(body,"room_code",op.code);
            cJSON *data=request_ex(r,kind,body,&error);cJSON_Delete(body);
            if(data) {
                record_join_result(r,data,&error);
                cJSON_Delete(data);
            }
        }
        if(error.code && left) {
            char detail[96];room_text(detail,sizeof(detail),error.message);
            snprintf(error.message,sizeof(error.message),"已退出原房间，加入新房间失败：%s",detail);
        }
    }
    operation_result(r,event->generation,error.code?&error:NULL);
    return 0;
}
typedef struct { RoomState *room;const RoomEvent *event;int64_t left_version; } ScopedRoomLeave;
static int scoped_leave_action(void *opaque) {
    ScopedRoomLeave *action=opaque;RoomState *r=action->room;
    pthread_mutex_lock(&r->lock);
    int current=r->action_generation==action->event->generation && r->active &&
        r->lease.generation==action->event->action_lease.generation &&
        !strcmp(r->lease.session_id,action->event->action_lease.session_id);
    if(current)r->action_generation=next_action_generation();
    pthread_mutex_unlock(&r->lock);
    if(!current)return 0;
    RoomRequestError error={0};
    /* run_action owns the arbiter transition lock. HTTP/state intent is scoped
     * here, but lease teardown must wait until run_action releases that lock. */
    action->left_version=request_leave_assignment(r,&error);
    pthread_mutex_lock(&r->lock);
    r->operation=DEVICE_OBS_ROOM_OP_LEAVE;r->operation_error=error.code;
    room_text(r->operation_message,sizeof(r->operation_message),error.message);
    pthread_mutex_unlock(&r->lock);
    return 0;
}
static int process_event(RoomState *r, RoomEvent *event) {
    if(event->type==6) {
        ScopedRoomLeave action={.room=r,.event=event};
        if(r->arbiter)(void)session_arbiter_run_action(r->arbiter,&event->action_lease,scoped_leave_action,&action);
        if(action.left_version>0)clear_assignment_after_leave(r,action.left_version);
        return 0;
    }
    if (event->type == 4) {
        cJSON *p = cJSON_Parse(event->text);
        if (p)report(r,p);
        return 0;
    }
    if(event->type==5)return perform_operation(r,event);
    if(event->type==7) {
        pthread_mutex_lock(&r->lock);request_members_locked(r);pthread_mutex_unlock(&r->lock);
        return 0;
    }
    pthread_mutex_lock(&r->lock);
    if (event->generation != r->generation ||
        (event->type != 1 && event->conn != r->conn)) {
        pthread_mutex_unlock(&r->lock);
        if (event->type == 1 && event->conn)
            TiRtcDisconnect(event->conn);
        return 0;
    }
    int rc = 0,bind_result=0;
    if (event->type == 1) {
        if (event->error || !event->conn || !r->active || !r->foreground || r->pause_pending) {
            if(event->error || !event->conn)
                connection_failure_locked(r,"connect_callback",event->error?event->error:-ENOTCONN,"房间传输连接失败");
            rc = -1;
            if (event->conn)
                TiRtcDisconnect(event->conn);
        } else if ((bind_result=tirtc_runtime_bind_active_connection(TIRTC_SERVICE_ROOM,
                                                        event->conn)) != 0) {
            connection_failure_locked(r,"bind_connection",bind_result,"房间连接所属会话已变化");
            TiRtcDisconnect(event->conn);
            rc = -1;
        } else {
            r->conn = event->conn;
            pthread_mutex_lock(&r->queue_lock);
            r->terminal_conn = r->conn;
            r->terminal_generation = r->generation;
            r->terminal_mode = 0;
            r->terminal_error = 0;
            pthread_mutex_unlock(&r->queue_lock);
            r->deadline = now_ms() + 8000;
            cJSON *join = rpc("join_room");
            cJSON_AddNumberToObject(join, "id", 1);
            cJSON *p = cJSON_AddObjectToObject(join, "params");
            cJSON_AddStringToObject(p, "room_id", r->room_id);
            cJSON_AddStringToObject(p, "device_id", r->device);
            cJSON_AddItemToObject(p, "input_audio", audio_descriptor(r->up));
            cJSON_AddItemToObject(p, "output_audio", audio_descriptor(r->down));
            int sent=send_json(r->conn, join);
            if(sent<0) {
                connection_failure_locked(r,"join_send",sent,"房间加入请求发送失败");
                rc=-1;
            }
        }
    } else if (event->type == 2) {
        connection_failure_locked(r,"transport_end",event->error,"房间传输连接已中断");
        rc = -1;
    }
    else if (event->type == 3 && !terminal_mode_locked(r)) {
        cJSON *msg = cJSON_Parse(event->text);
        if (msg)
            rc = signal_locked(r, msg);
        else LOG_W("room-connect stage=invalid_signal code=%d generation=%llu",-EPROTO,(unsigned long long)r->generation);
        cJSON_Delete(msg);
    }
    pthread_mutex_unlock(&r->lock);
    return rc;
}
typedef struct {
    RoomState *room;
    const char *peer, *token;
    uint64_t view_generation;
} RoomConnect;
static int connect_action(void *ctx) {
    RoomConnect *connect = ctx;
    RoomState *r = connect->room;
    pthread_mutex_lock(&r->lock);
    if(!r->foreground || r->pause_pending || r->closed || r->assignment_requested ||
       r->version<r->minimum_assignment_version || room_closed_locked(r,r->room_id,r->version) ||
       r->view_generation!=connect->view_generation) {
        pthread_mutex_unlock(&r->lock);return -ECANCELED;
    }
    uint64_t gen = ++r->generation;
    r->deadline = now_ms() + 10000;
    pthread_mutex_unlock(&r->lock);
    int rc=TiRtcWhipConnect(connect->peer, connect->token, connected,(void *)(uintptr_t)gen);
    if(rc) {
        pthread_mutex_lock(&r->lock);
        if(r->generation==gen)connection_failure_locked(r,"whip_return",rc,"房间传输连接启动失败");
        pthread_mutex_unlock(&r->lock);
    }
    return rc;
}
static int stale_assignment_locked(RoomState *r,const char *id,int desired,int64_t version) {
    if (version < r->minimum_assignment_version && r->version < r->minimum_assignment_version) {
        r->assignment_error=-EAGAIN;
        room_text(r->assignment_message,sizeof(r->assignment_message),"房间状态尚未同步，请重新打开多人对讲页");
        return 1;
    }
    return version < r->version || (desired && room_closed_locked(r,id,version));
}
static int read_assignment(RoomState *r) {
    RoomRequestError error={0};
    cJSON *a = request_ex(r,"assignment",NULL,&error);
    if (!a) {
        pthread_mutex_lock(&r->lock);
        r->assignment_error=error.code;
        room_text(r->assignment_message,sizeof(r->assignment_message),error.message);
        if(r->sync_pending) {
            r->operation_error=error.code;
            room_text(r->operation_message,sizeof(r->operation_message),"房间请求已受理，请重新打开多人对讲页确认");
        }
        pthread_mutex_unlock(&r->lock);
        return -1;
    }
    const cJSON *state_field = cJSON_GetObjectItemCaseSensitive(a, "desired_state");
    int64_t version = device_protocol_assignment_version(a);
    const cJSON *id_field = cJSON_GetObjectItemCaseSensitive(a, "room_id");
    const cJSON *code_field = cJSON_GetObjectItemCaseSensitive(a, "room_code");
    if (!cJSON_IsObject(a) || !cJSON_IsString(state_field) || version < 0 ||
        (id_field && !cJSON_IsString(id_field)) || (code_field && !cJSON_IsString(code_field)))
        goto invalid;

    const char *state = state_field->valuestring;
    const char *id = string_field(a, "room_id"), *code = string_field(a, "room_code");
    int desired = !strcmp(state, "joined");
    int left = !strcmp(state, "left");
    int never_assigned = !state[0] && version == 0 && id_field && code_field && !id[0] && !code[0];
    if (strlen(id) >= sizeof(r->room_id) ||
        (code[0] && !room_digits(code,6)) || (desired && (!id[0] || !code[0])) ||
        ((desired || left) ? version == 0 : !never_assigned))
        goto invalid;

    pthread_mutex_lock(&r->lock);
    /* Preserve the current room on eventual-consistency reads. A close for
     * that room is processed independently by apply_room_close. */
    if (stale_assignment_locked(r,id,desired,version)) goto done_locked;
    int different_room = desired != r->assigned ||
        (desired && (strcmp(id,r->room_id) || strcmp(code,r->room_code)));
    if (r->assignment_confirmed && version == r->version && different_room) {
        pthread_mutex_unlock(&r->lock);
        goto invalid;
    }
    int changed = version != r->version || different_room;
    if (changed) {
        pthread_mutex_unlock(&r->lock);
        finish(r);
        pthread_mutex_lock(&r->lock);
        /* MQTT may advance the version or close the room while the old
         * media lease is being released. Commit only under this lock. */
        if (stale_assignment_locked(r,id,desired,version)) goto done_locked;
        r->action_generation=next_action_generation();
        r->session_id[0] = 0;
        r->connect_error=r->presence_error=0;r->connect_message[0]=r->presence_message[0]=0;
    }
    r->assignment_confirmed=1;r->assignment_error=0;r->assignment_message[0]=0;
    str_copy(r->room_id, sizeof(r->room_id), desired?id:"");
    str_copy(r->room_code, sizeof(r->room_code), desired?code:"");
    r->assigned=desired;
    if(r->sync_pending) {
        r->sync_pending=0;r->operation_error=0;r->operation_message[0]=0;
        if(!desired && r->operation!=DEVICE_OBS_ROOM_OP_LEAVE) {
            r->operation_error=-EAGAIN;
            room_text(r->operation_message,sizeof(r->operation_message),"尚未查到加入状态，请重新打开多人对讲页");
        }
    }
    if(!desired && r->operation==DEVICE_OBS_ROOM_OP_LEAVE) {
        r->operation_error=0;r->operation_message[0]=0;
    }
    r->version = version;
done_locked:
    pthread_mutex_unlock(&r->lock);
    cJSON_Delete(a);
    return 0;

invalid:
    pthread_mutex_lock(&r->lock);
    r->assignment_error=-EPROTO;
    room_text(r->assignment_message,sizeof(r->assignment_message),"房间状态格式异常，请稍后重试");
    pthread_mutex_unlock(&r->lock);
    cJSON_Delete(a);
    return -1;
}
static void refresh_requested_assignment(RoomState *r) {
    pthread_mutex_lock(&r->lock);
    int requested=r->assignment_requested;
    r->assignment_requested=0;
    pthread_mutex_unlock(&r->lock);
    if(requested)read_assignment(r);
}
static void apply_room_close(RoomState *r) {
    pthread_mutex_lock(&r->lock);
    int closed=r->assigned && room_closed_locked(r,r->room_id,r->version);
    int64_t closed_version=r->closed_assignment_version;
    pthread_mutex_unlock(&r->lock);
    if(!closed)return;
    clear_assignment_after_leave(r,closed_version);
    pthread_mutex_lock(&r->lock);
    r->action_generation=next_action_generation();
    r->connect_error=-ECONNRESET;
    room_text(r->connect_message,sizeof(r->connect_message),"房间已关闭");
    pthread_mutex_unlock(&r->lock);
}
static int reconcile(RoomState *r) {
    /* A cancelled token reservation is released even after the view closes. */
    if(release_cancelled_reservation(r))return -1;
    pthread_mutex_lock(&r->lock);
    int wanted=r->assigned && !r->active && r->foreground && !r->pause_pending &&
        !r->assignment_error && !r->assignment_requested && !r->sync_pending &&
        r->version>=r->minimum_assignment_version &&
        !room_closed_locked(r,r->room_id,r->version);
    uint64_t view_generation=r->view_generation;
    pthread_mutex_unlock(&r->lock);
    if (!wanted)
        return 0;
    if (!audio_format_ai_codec(r->up) || !audio_format_ai_codec(r->down))
        return -1;
    SessionKind current = session_arbiter_current(r->arbiter);
    pthread_mutex_lock(&r->lock);
    r->suspended=current!=SESSION_NONE;
    if ((current == SESSION_NONE || !r->session_id[0]) && random_id(r->session_id) != 0) {
        pthread_mutex_unlock(&r->lock);
        return -1;
    }
    if(current==SESSION_NONE) {
        r->presence_error=0;r->presence_message[0]=0;
    }
    cJSON *p = presence_locked(r, current == SESSION_NONE ? "connecting" : "suspended");
    pthread_mutex_unlock(&r->lock);
    if (current != SESSION_NONE) {
        report(r, p);
        return 0;
    }
    cJSON *token = request_observed(r,"connect-token",p,0);
    if (!token) {
        cJSON_Delete(p);
        return -1;
    }
    const char *peer = string_field(token, "peer_id"),
               *secret = string_field(token, "token");
    if (!peer[0] || strlen(peer) > 255 || !secret[0] || strlen(secret) > 8192) {
        pthread_mutex_lock(&r->lock);r->connect_error=-EPROTO;
        room_text(r->connect_message,sizeof(r->connect_message),"房间连接凭证格式异常，请重试");
        pthread_mutex_unlock(&r->lock);
        cJSON_Delete(p);
        cJSON_Delete(token);
        return -1;
    }
    pthread_mutex_lock(&r->lock);
    wanted=r->foreground && !r->pause_pending && r->view_generation==view_generation &&
        !r->assignment_requested && r->version>=r->minimum_assignment_version &&
        !room_closed_locked(r,r->room_id,r->version);
    pthread_mutex_unlock(&r->lock);
    if(!wanted) {
        /* p is the exact room/version/session used to reserve this token,
         * independent of any later view, assignment or CALL state. */
        r->cancelled_reservation=p;
        cJSON_Delete(token);
        return release_cancelled_reservation(r);
    }
    cJSON_Delete(p);
    if (session_arbiter_begin_id_ex(r->arbiter, SESSION_ROOM, 0, r->session_id, NULL,
                                    store_lease, r) != 0) {
        cJSON_Delete(token);
        pthread_mutex_lock(&r->lock);
        p = presence_locked(r, "connect_failed");
        pthread_mutex_unlock(&r->lock);
        report(r, p);
        return -1;
    }
    pthread_mutex_lock(&r->lock);
    r->generation++;
    r->deadline = now_ms() + 10000;
    r->heartbeat_seconds = (int)number_field(token, "heartbeat_seconds");
    r->lease_seconds = (int)number_field(token, "lease_seconds");
    if (r->heartbeat_seconds < 1)
        r->heartbeat_seconds = 15;
    if (r->lease_seconds < 3)
        r->lease_seconds = 45;
    SessionLease lease = r->lease;
    pthread_mutex_unlock(&r->lock);
    RoomConnect connect = {r, peer, secret,view_generation};
    int rc = session_arbiter_run_action(r->arbiter, &lease, connect_action, &connect);
    cJSON_Delete(token);
    return rc == 0 ? 0 : -1;
}
static void *media_worker(void *ctx) {
    RoomState *r = ctx;
    while (!r->closing && !g_stop) {
        int delay = 10;
        RoomAudio audio;
        pthread_mutex_lock(&r->queue_lock);
        int have_audio = r->audio_count > 0;
        if (have_audio) {
            audio = r->audio_queue[r->audio_head];
            r->audio_head = (r->audio_head + 1) % XIAOTAI_LIVE_RX_SLOTS;
            r->audio_count--;
        }
        pthread_mutex_unlock(&r->queue_lock);
        pthread_mutex_lock(&r->media_lock);
        pthread_mutex_lock(&r->lock);
        int current = have_audio && r->foreground && !r->pause_pending && audio.generation == r->generation &&
                      audio.conn == r->conn && r->joined;
        int speaking = r->foreground && !r->pause_pending && r->active && r->joined && r->ptt && !r->media_failure &&
                       !terminal_mode_locked(r) && now_ms() < r->ptt_deadline;
        uint64_t generation = r->generation;
        uint64_t business_generation = r->media_generation;
        tirtc_conn_t source_connection = r->conn;
        pthread_mutex_unlock(&r->lock);
        if (current && !xiaotai_media_expired((uint32_t)now_ms(), audio.received_ms, XIAOTAI_LIVE_RX_MS)) {
            DeviceDownlinkFrame frame = {
                .business = DEVICE_BUSINESS_ROOM, .generation = business_generation,
                .stream_id = audio.frame.stream_id, .media = audio.frame.media,
                .flags = audio.frame.flags, .timestamp_ms = audio.frame.ts,
                .data = audio.data, .length = audio.frame.length, .received_ms = audio.received_ms
            };
            device_media_sink_submit_frame(&frame);
        }
        if (speaking) {
            if (!r->source_open) {
                DeviceMediaSourceConfig cfg = {.audio_locator = r->audio,
                                               .audio_format = r->up->name,
                                               .audio_packet_ms = 20,
                                               .business = DEVICE_BUSINESS_ROOM};
                int result = device_media_source_open(&r->source, &cfg);
                r->source_open = result == 0;
                if (result != 0)
                    record_media_failure(r, result < 0 ? result : -EIO,
                                          business_generation, generation, source_connection);
            }
            if (r->source_open) {
                DeviceMediaPacket packet;
                int available = device_media_source_next_audio(&r->source, &packet);
                if (available > 0 && packet.length > 8192)
                    available = -EINVAL;
                if (available < 0)
                    record_media_failure(r, available, business_generation,
                                          generation, source_connection);
                pthread_mutex_lock(&r->lock);
                if (available > 0 && packet.length <= 8192 &&
                    generation == r->generation && r->foreground && !r->pause_pending && r->active && r->joined && r->ptt &&
                    !terminal_mode_locked(r) && now_ms() < r->ptt_deadline) {
                    TIRTCFRAMEINFO frame = {0};
                    frame.stream_id = 1;
                    frame.media = r->up->media;
                    frame.flags = r->up->flags;
                    frame.ts = (uint32_t)now_ms();
                    frame.length = (uint32_t)packet.length;
                    int sent = device_tirtc_send_audio(&r->source,r->conn,&frame,packet.data);
                    if (sent >= 0) r->send_failures = 0;
                    else if (sent != TIRTC_E_BUSY) ++r->send_failures;
                    if (sent == TIRTC_E_CONN_TIMEOUTCLOSE ||
                        sent == TIRTC_E_CONN_REMOTECLOSE ||
                        sent == TIRTC_E_CONN_OTHER_ERROR || sent == TIRTC_E_INVALID_HANDLE ||
                        r->send_failures >= 3) {
                        r->ptt = 0;
                        mark_terminal(r,r->conn,generation,sent == TIRTC_E_INVALID_HANDLE ? 2 : 1,sent);
                        enqueue(r, 2, r->conn, sent, generation, NULL);
                    }
                    delay = (int)packet.duration_ms;
                    if (delay < 1 || delay > 100)
                        delay = 20;
                }
                pthread_mutex_unlock(&r->lock);
            }
        } else if (r->source_open) {
            device_media_source_close(&r->source);
            r->source_open = 0;
        }
        pthread_mutex_unlock(&r->media_lock);
        sleep_ms(delay);
    }
    return NULL;
}
static void apply_view_pause(RoomState *r) {
    pthread_mutex_lock(&r->lock);
    int paused=r->pause_pending || (!r->foreground && r->active);
    int active=r->active;uint64_t view_generation=r->view_generation;
    pthread_mutex_unlock(&r->lock);
    if(!paused)return;
    if(active)finish(r);
    pthread_mutex_lock(&r->lock);
    if(view_generation==r->view_generation)r->pause_pending=0;
    if(!r->foreground)r->recovering=0;
    pthread_mutex_unlock(&r->lock);
}
static int backoff_interrupted(RoomState *r,uint64_t wake_serial) {
    pthread_mutex_lock(&r->lock);
    int interrupted=r->closed || r->pause_pending || r->wake_serial!=wake_serial;
    pthread_mutex_unlock(&r->lock);return interrupted;
}
static int synchronization_due(RoomState *r,int wake,int64_t now,int64_t next_sync,
                                int64_t retry_not_before,uint64_t retry_wake_serial) {
    /* Teardown's queued presence report and wake flag must not bypass retry
     * pacing. Explicit UI/MQTT intent still interrupts it through wake_serial. */
    return (wake || now>=next_sync) &&
        (now>=retry_not_before || backoff_interrupted(r,retry_wake_serial));
}
static void *control_worker(void *ctx) {
    RoomState *r=ctx;
    int64_t next_sync=0;
    int64_t retry_not_before=0;
    uint64_t retry_wake_serial=0;
    char observed_id[7]="";
    int observed_members=-1,observed_talking=-1,retry=1;
    RoomEvent storage,*event=&storage;
    for(;;) {
        pthread_mutex_lock(&r->lock);
        int closed=r->closed,wake=r->wake;r->wake=0;
        uint64_t wake_serial=r->wake_serial;
        pthread_mutex_lock(&r->queue_lock);
        int has_event=r->count>0;
        if(has_event){*event=r->queue[r->head];r->head=(r->head+1)%ROOM_QUEUE;--r->count;}
        pthread_mutex_unlock(&r->queue_lock);pthread_mutex_unlock(&r->lock);
        if(closed)break;
        apply_view_pause(r);
        pthread_mutex_lock(&r->lock);
        expire_ptt_locked(r,now_ms());
        char current_id[7];str_copy(current_id,sizeof(current_id),r->joined&&r->foreground?r->room_code:"");
        int members=r->joined&&r->members?cJSON_GetArraySize(r->members):0;
        int talking=r->foreground&&r->joined&&r->ptt&&now_ms()<r->ptt_deadline;
        pthread_mutex_unlock(&r->lock);
        if(strcmp(current_id,observed_id)||members!=observed_members||talking!=observed_talking) {
            str_copy(observed_id,sizeof(observed_id),current_id);observed_members=members;observed_talking=talking;
            device_observe_room(current_id,members,talking);
        }
        publish_snapshot(r);
        if(has_event)sdk_callback_wait_idle(&s_guard);
        int rc=has_event?process_event(r,event):0;
        apply_room_close(r);
        pthread_mutex_lock(&r->lock);
        int64_t now=now_ms();
        int terminal=terminal_mode_locked(r);
        int expired=r->active&&(terminal||(!r->joined&&now>=r->deadline)||
                                (r->joined&&now>=r->lease_deadline));
        if(expired && !rc) {
            int code=-ETIMEDOUT;
            if(terminal) {
                pthread_mutex_lock(&r->queue_lock);code=r->terminal_error?r->terminal_error:-ECONNRESET;
                pthread_mutex_unlock(&r->queue_lock);
            }
            connection_failure_locked(r,terminal?"terminal":r->joined?"lease_timeout":"connect_timeout",code,
                terminal?"房间传输连接已中断":r->joined?"房间在线状态续期超时":"房间连接确认超时");
        }
        int heartbeat=r->foreground&&!r->pause_pending&&r->joined&&now>=r->next_heartbeat;
        cJSON *p=heartbeat?presence_locked(r,"joined"):NULL;
        wake|=r->wake;r->wake=0;
        pthread_mutex_unlock(&r->lock);
        if(expired)rc=-1;
        if(p) {
            cJSON *data=request_observed(r,"presence",p,1);cJSON_Delete(p);
            if(!data)rc=-1;
            else {
                pthread_mutex_lock(&r->lock);
                r->next_heartbeat=now_ms()+r->heartbeat_seconds*1000;
                r->lease_deadline=now_ms()+r->lease_seconds*1000;
                pthread_mutex_unlock(&r->lock);
            }
            cJSON_Delete(data);
        }
        refresh_requested_assignment(r);
        if(!rc && synchronization_due(r,wake,now,next_sync,retry_not_before,retry_wake_serial)) {
            retry_not_before=0;
            rc=reconcile(r);
            pthread_mutex_lock(&r->lock);int foreground=r->foreground;pthread_mutex_unlock(&r->lock);
            next_sync=now_ms()+(foreground?3000:30000);
        }
        if(rc) {
            finish(r);
            pthread_mutex_lock(&r->lock);r->recovering=r->assigned&&r->foreground;pthread_mutex_unlock(&r->lock);
            LOG_W("房间连接待恢复");publish_snapshot(r);
            next_sync=retry_not_before=now_ms()+retry*1000;
            retry_wake_serial=wake_serial;
            retry=retry<15?retry*2:30;
        }else {
            pthread_mutex_lock(&r->lock);if(r->joined){retry=1;retry_not_before=0;}pthread_mutex_unlock(&r->lock);
        }
        publish_snapshot(r);sleep_ms(10);
    }
    return NULL;
}
RoomState *room_create(const char *server, const char *device, const char *bearer,
                       const char *audio, const char *up, const char *down) {
    if (!server || strlen(server) >= 512 || !device || strlen(device) > 64 || !bearer ||
        strlen(bearer) >= 2048 || !audio || strlen(audio) >= 512)
        return NULL;
    RoomState *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->action_generation=next_action_generation();
    if(!r->action_generation){free(r);return NULL;}
    r->member_total=-1;r->view_generation=1;
    r->up = audio_format_find(up);
    r->down = audio_format_find(down);
    if (!r->up || !r->down) {
        free(r);
        return NULL;
    }
    pthread_mutex_init(&r->lock, NULL);
    pthread_mutex_init(&r->queue_lock, NULL);
    pthread_mutex_init(&r->media_lock, NULL);
    str_copy(r->server, sizeof(r->server), server);
    str_copy(r->device, sizeof(r->device), device);
    str_copy(r->bearer, sizeof(r->bearer), bearer);
    str_copy(r->audio, sizeof(r->audio), audio);
    return r;
}
int room_register(RoomState *r) {
    s_room = r;
    memset(&s_callbacks, 0, sizeof(s_callbacks));
    s_callbacks.on_conn_error = conn_error;
    s_callbacks.on_disconnected = disconnected;
    s_callbacks.on_command = command_cb;
    s_callbacks.on_audio = audio_cb;
    s_callbacks.on_subscribe_audio = subscribe_audio;
    return tirtc_runtime_register_service(TIRTC_SERVICE_ROOM, &s_callbacks, &s_guard);
}
int room_start(RoomState *r, SessionArbiter *arbiter, SessionCoordinator *coordinator) {
    r->arbiter = arbiter;
    coordinator->adapters[SESSION_ROOM] =
        (SessionAdapter){start_service, stop_service, r};
    if (pthread_create(&r->worker, NULL, control_worker, r) != 0)
        return -1;
    r->started = 1;
    if (pthread_create(&r->media_worker, NULL, media_worker, r) != 0) {
        room_shutdown(r);
        return -1;
    }
    r->media_started = 1;
    return 0;
}
void room_sync(RoomState *r,int64_t version) {
    if (!r || version<=0) return;
    pthread_mutex_lock(&r->lock);
    int retry_current=version==r->version && (r->assignment_error || r->sync_pending);
    if ((version>r->version || retry_current) && version>=r->minimum_assignment_version) {
        r->minimum_assignment_version=version;
        r->assignment_requested=1;
        r->wake=1;++r->wake_serial;
    }
    pthread_mutex_unlock(&r->lock);
}
uint64_t room_action_generation(RoomState *r) {
    if(!r)return 0;
    pthread_mutex_lock(&r->lock);uint64_t generation=r->action_generation;
    pthread_mutex_unlock(&r->lock);return generation;
}
int room_ptt_checked(RoomState *r,uint64_t generation,int pressed) {
    if (!r)return -EINVAL;
    pthread_mutex_lock(&r->lock);
    if(pressed && generation && generation!=r->action_generation){pthread_mutex_unlock(&r->lock);return -ESTALE;}
    int previous = r->ptt;
    int ready=r->foreground && !r->pause_pending && !r->closed && !r->closing &&
        r->joined && !r->pending && !r->media_failure;
    r->ptt = pressed && ready;
    r->ptt_deadline = r->ptt ? now_ms() + 1000 : 0;
    if (r->conn && !terminal_mode_locked(r) && r->ptt != previous) {
        cJSON *msg = rpc("set_mic_state");
        cJSON *p = cJSON_AddObjectToObject(msg, "params");
        cJSON_AddStringToObject(p, "mic_state", r->ptt ? "speaking" : "off");
        send_json(r->conn, msg);
    }
    pthread_mutex_unlock(&r->lock);
    return pressed&&!ready?-EAGAIN:0;
}
void room_ptt(RoomState *r,int pressed){(void)room_ptt_checked(r,0,pressed);}
int room_leave_checked(RoomState *r,const SessionLease *lease,uint64_t generation) {
    if(!r||!lease||!generation||lease->kind!=SESSION_ROOM)return -1;
    pthread_mutex_lock(&r->lock);
    int match=r->active && r->action_generation==generation && r->lease.generation==lease->generation &&
        !strcmp(r->lease.session_id,lease->session_id);
    pthread_mutex_lock(&r->queue_lock);
    if(match && !r->closing && r->count<ROOM_QUEUE) {
        RoomEvent *event=&r->queue[(r->head+r->count++)%ROOM_QUEUE];
        memset(event,0,sizeof(*event));event->type=6;event->generation=generation;event->action_lease=*lease;
    } else match=0;
    pthread_mutex_unlock(&r->queue_lock);pthread_mutex_unlock(&r->lock);return match?0:-1;
}
int room_is_connected(RoomState *r) {
    if(!r) return 0;
    pthread_mutex_lock(&r->lock);int connected=r->conn && r->joined && !r->closed &&
        r->foreground && !r->pause_pending;
    pthread_mutex_unlock(&r->lock);return connected;
}
int room_set_foreground(RoomState *r,int foreground,int page_entered) {
    if(!r)return -EINVAL;
    foreground=!!foreground;
    pthread_mutex_lock(&r->lock);
    if(r->closed || r->closing){pthread_mutex_unlock(&r->lock);return -ESHUTDOWN;}
    /* Runtime/MQTT restoration carries visibility only. An explicit revisit
     * can be coalesced with a rapid page exit by the UI action queue. */
    if(foreground && page_entered)r->assignment_requested=1;
    if(r->foreground!=foreground) {
        r->foreground=foreground;++r->view_generation;
        r->action_generation=next_action_generation();
        if(!foreground) {
            r->pause_pending=1;r->ptt=0;r->ptt_deadline=0;
            /* A not-yet-returned connect result belongs to the old view. With
             * a bound handle, preserve its terminal ownership until stop. */
            if(!r->conn)++r->generation;
        }
    }
    /* Idempotent view-off must also interrupt reconnect backoff. */
    r->wake=1;++r->wake_serial;
    if(!foreground) {
        pthread_mutex_lock(&r->queue_lock);r->audio_count=r->audio_head=0;
        pthread_mutex_unlock(&r->queue_lock);
    }
    pthread_mutex_unlock(&r->lock);return 0;
}
static int queue_operation(RoomState *r,const char *line,int checked,
                           uint64_t expected_generation,const char *expected_code) {
    if(!r || !line)return -EINVAL;
    RoomOperation op;
    if(parse_operation(line,&op))return -EINVAL;
    if(checked && (!expected_generation || !expected_code ||
                  (expected_code[0] && !room_digits(expected_code,6))))return -EINVAL;
    pthread_mutex_lock(&r->lock);
    int error=0;
    if(r->closed || r->closing)error=-ESHUTDOWN;
    else if(checked && (r->action_generation!=expected_generation ||
                       strcmp(r->assigned?r->room_code:"",expected_code)))error=-ESTALE;
    else if(r->pending || r->sync_pending)error=-EBUSY;
    else if(r->assigned && (op.kind==DEVICE_OBS_ROOM_OP_CREATE ||
             (op.kind==DEVICE_OBS_ROOM_OP_JOIN && strcmp(op.code,r->room_code))))error=-EBUSY;
    if(error){pthread_mutex_unlock(&r->lock);return error;}
    pthread_mutex_lock(&r->queue_lock);
    if(r->count==ROOM_QUEUE)error=-ENOSPC;
    uint64_t generation=error?0:next_action_generation();
    if(!error && !generation)error=-EOVERFLOW;
    if(!error) {
        RoomEvent *event=&r->queue[(r->head+r->count++)%ROOM_QUEUE];
        memset(event,0,sizeof(*event));event->type=5;event->generation=generation;
        event->assignment_version=r->version;
        str_copy(event->expected_code,sizeof(event->expected_code),r->room_code);
        str_copy(event->text,sizeof(event->text),line);
        if(r->ptt && r->conn) {
            event->conn=r->conn;event->mic_off_generation=r->generation;
        }
        r->action_generation=r->pending_generation=generation;
        r->pending=1;r->operation=op.kind;r->operation_error=0;r->operation_message[0]=0;
        r->ptt=0;r->ptt_deadline=0;r->wake=1;++r->wake_serial;
    }
    pthread_mutex_unlock(&r->queue_lock);pthread_mutex_unlock(&r->lock);
    return error;
}
int room_command_checked(RoomState *r,const char *line,uint64_t action_generation,
                          const char *room_code) {
    int result=queue_operation(r,line,1,action_generation,room_code);
    if(result==-ENOSPC || result==-EOVERFLOW) {
        pthread_mutex_lock(&r->lock);
        /* A queue admission failure is visible only for the intent still on
         * screen. Never overwrite a newer assignment/pending action's state. */
        if(!r->closed && !r->closing && !r->pending && !r->sync_pending &&
           r->action_generation==action_generation &&
           !strcmp(r->assigned?r->room_code:"",room_code)) {
            r->operation_error=result;
            room_text(r->operation_message,sizeof(r->operation_message),result==-ENOSPC?
                "房间请求队列已满，请稍后重试":"房间操作序号已耗尽，请重新连接服务");
            r->wake=1;++r->wake_serial;
        }
        pthread_mutex_unlock(&r->lock);
    }
    return result;
}
static int refresh_room(RoomState *r) {
    pthread_mutex_lock(&r->lock);
    if(r->closed || r->closing){pthread_mutex_unlock(&r->lock);return -ESHUTDOWN;}
    if(!r->pending) {
        r->operation=DEVICE_OBS_ROOM_OP_REFRESH;r->operation_error=0;r->operation_message[0]=0;
    }
    r->wake=1;++r->wake_serial;
    pthread_mutex_lock(&r->queue_lock);
    int error=r->count==ROOM_QUEUE?-ENOSPC:0;
    if(!error) {
        RoomEvent *event=&r->queue[(r->head+r->count++)%ROOM_QUEUE];
        memset(event,0,sizeof(*event));event->type=7;
    }
    pthread_mutex_unlock(&r->queue_lock);pthread_mutex_unlock(&r->lock);return error;
}
int room_command(RoomState *r, const char *line) {
    if (!r || !line || strncmp(line, "room ", 5) != 0)
        return 0;
    int rc=0;
    if (strcmp(line, "room ptt down") == 0)
        room_ptt(r, 1);
    else if (strcmp(line, "room ptt up") == 0)
        room_ptt(r, 0);
    else if(!strcmp(line,"room view on"))rc=room_set_foreground(r,1,1);
    else if(!strcmp(line,"room view restore"))rc=room_set_foreground(r,1,0);
    else if(!strcmp(line,"room view off"))rc=room_set_foreground(r,0,0);
    else if(!strcmp(line,"room refresh"))rc=refresh_room(r);
    else if (strcmp(line, "room status") == 0) {
        pthread_mutex_lock(&r->lock);
        print_status_locked(r);
        pthread_mutex_unlock(&r->lock);
        rc=refresh_room(r);
    } else {
        RoomOperation op;
        if(parse_operation(line,&op))return 0;
        rc=queue_operation(r,line,0,0,NULL);
    }
    if(rc)LOG_W("房间操作未提交 code=%d",rc);
    return 1;
}
void room_shutdown(RoomState *r) {
    if (!r)
        return;
    pthread_mutex_lock(&r->lock);
    r->closed = 1;
    r->closing = 1;
    r->ptt = 0;
    pthread_mutex_unlock(&r->lock);
    if (r->started) {
        pthread_join(r->worker, NULL);
        r->started = 0;
    }
    if (r->media_started) {
        pthread_join(r->media_worker, NULL);
        r->media_started = 0;
    }
    if (r->arbiter)
        finish(r);
    /* The control worker is stopped; release directly outside adapter locks. */
    pthread_mutex_lock(&r->lock);
    cJSON *final_presence = r->session_id[0] && r->room_id[0] && r->version > 0
                                ? presence_locked(r, "suspended") : NULL;
    pthread_mutex_unlock(&r->lock);
    if (final_presence)
        report(r, final_presence);
}
void room_destroy(RoomState *r) {
    if (!r)
        return;
    room_shutdown(r);
    if (s_room == r)
        s_room = NULL;
    cJSON_Delete(r->members);
    cJSON_Delete(r->cancelled_reservation);
    pthread_mutex_destroy(&r->lock);
    pthread_mutex_destroy(&r->queue_lock);
    pthread_mutex_destroy(&r->media_lock);
    memset(r, 0, sizeof(*r));
    free(r);
}
