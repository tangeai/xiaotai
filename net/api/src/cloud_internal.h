// SPDX-License-Identifier: MIT
#pragma once
#include "feature_defaults.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_hw_ctrl.h"
#include "xiaotai/api.h"
#include "../../discovery/include/xiaotai/discovery.h"
#include "../../signaling/internal/presence_frame.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/atomic.h"
#include <string.h>

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_service_identity Identity;
typedef xiaotai_cloud_service_bind_reason Reason;
typedef xiaotai_cloud_service_delivery Delivery;
typedef xiaotai_cloud_service_grant_ref Grant;
typedef struct Binding Binding;
enum discovery_state { DISCOVERY_NEW, DISCOVERY_FAILED, DISCOVERY_READY };
enum admission { BUSINESS = 1, REJECT = 2, EXCLUSIVE = 4, DRAINING = 8, TICK = 16,
                 OTA_REQUEST = 32, OTA_CONTROL = 64 };
typedef struct {
    char server[257], payload[513];
    xiaotai_api_ai_t access;
} InvitationData;
typedef struct {
    uint64_t id, attempt;
    bool strict_call_id_only;
    uint8_t video_dir; /* Outgoing request, or bound direction tied to a bridge profile. */
    char call[65], openid[65], room[129], app[65], model[65];
    InvitationData *data;
} Invitation;
typedef struct {
    uint16_t size;
    uint8_t kind;
    char data[PRESENCE_SIGNAL_MAX];
} EarlySignal;
enum { EARLY_SIGNAL_SLOTS = 2 };
_Static_assert(EARLY_SIGNAL_SLOTS * sizeof(EarlySignal) <= 2 * (PRESENCE_SIGNAL_MAX + 1U) + sizeof(size_t),
               "early signal budget");
typedef struct {
    Invitation incoming, secondary, outgoing;
    uint64_t next, last_attempt;
    uint64_t rtc_invitation; /* Cleared by a matching peer terminal signal, preserved on local cancel. */
    char closed_room[64];
    struct {
        char call[65], room[129];
        bool bound;
    } cancelled[8];
    unsigned cancel_next;
    xiaotai_cloud_service_voip_signal *after_answer; /* Borrowed only under signal_lock during replay. */
    EarlySignal *early; /* Borrowed under signal_lock while an outgoing call awaits its HTTP reply. */
    xiaotai_cloud_service_room room;
    int64_t version;
    bool version_known;
    uint8_t bridge_up, bridge_down; /* Published for this online generation, under signal_lock. */
} Signals;
typedef struct {
    int64_t until;
    char openid[65];
} PendingCancel;
enum { CLOUD_WECHAT_CACHE_CAP = 64 };
typedef struct {
    xiaotai_cloud_service_voip_contact contact;
    bool video_capable, offer_absent;
    xiaotai_cloud_service_peer_video peer_video;
} WechatCacheEntry;
typedef struct {
    bool known;
    uint32_t remaining_ms;
    int64_t expires_at_unix_s;
} CloudBindExpiry;
typedef struct {
    bool stream, call, voip;
} CloudNoVideo;
typedef struct {
    /* Pure-data payload in XIAOTAI_MEM_BULK (no kernel sync primitives). */
    PendingCancel ambiguous[4];
    Signals signals;
    char access_room[64];
    xiaotai_cloud_service_session_options opts;
    char url[256], device[65], token[1024];
    CloudNoVideo no_video; /* Explicit scene withdrawals for this login, under BUSINESS. */
    xiaotai_discovery_t services;
    char device_secret[257], rtc_client_id[65];
    xiaotai_api_ai_t access;
    xiaotai_cloud_service_link joined;
    /* Dial data of the last contact refresh, in a block of its own sized to
     * the contacts; NULL when there are none. */
    WechatCacheEntry *wechat_cache;
    uint16_t wechat_cache_count;
} SessionData;
/* Authentication shared by parallel requests. A detached operation borrows
 * only this cell until joined. Never hold its mutex across HTTP. */
typedef struct {
    xiaotai_mutex_t mutex;
    uint64_t version;
    const char *base, *device, *key;
    char fingerprint[XIAOTAI_API_FINGERPRINT_MAX];
    char *token;
} CloudTicket;
struct xiaotai_cloud_service_session {
    /* Control header in XIAOTAI_MEM_INTERNAL: keeps kernel sync primitives
     * (timer, tick) and hot atomics in internal RAM while pure-data buffers
     * live in *data (XIAOTAI_MEM_BULK). */
    SessionData *data;
    CloudTicket ticket;
    int64_t overflow_until;
    xiaotai_mutex_t signal_mutex;
    /* Short state transitions only. Never hold across transport or user code. */
    xiaotai_mutex_t gate_mutex;
    struct GateWait *waiters;
    xiaotai_signal_t wake; /* Exclusive online startup, then scheduler shutdown. */
    enum { ONLINE_IDLE, ONLINE_STARTING, ONLINE_CANCEL } startup;
    uint64_t voip_access_id;
    // Only READY publishes services. Once published the table is immutable.
    atomic_uint discovery;
    atomic_uint gate;
    uint32_t serial, grant_generation;
    uint64_t access_generation, last_rtc;
    bool device_access, ai_access, online_ready, online_stopped;
    uint32_t online_epoch;
    atomic_bool receiving;
    bool ota_trusted;
    atomic_uint bind_close_epoch;
    struct CloudRtc *rtc;
    /* Framework owner only. Queued jobs never borrow the handler or its context. */
    xiaotai_cloud_hw_ctrl_handler_fn_t hw_handler;
    void *hw_ctx;
    bool hw_dispatching;
    uint64_t login_generation, room_generation;
    uint64_t contacts_generation, wechat_cache_gen;
    struct Renewal *renewal;
    xiaotai_presence_t *online;
    int64_t next_online, next_room;
    uint32_t heartbeat_s, joined_interval_s, online_count;
    xiaotai_task_t timer;
    xiaotai_signal_t tick;
    atomic_bool quit;
    Binding *binding;
    /* Guarded by signal_lock. Only a listening binding is published. */
    struct {
        Binding *waiting;
        xiaotai_http_t *client;
        xiaotai_err_t revoked;
        bool active;
    } tts;
    struct CloudOta *ota;
};
static inline void erase(void *p, size_t n)
{
    volatile unsigned char *b = p;
    while (n--)
        *b++ = 0;
}
/* The signal lock (or exclusive session teardown) protects the three slots. */
static inline void cloud_clear_invitation(Invitation *v)
{
    if (v->data) {
        erase(v->data, sizeof *v->data);
        xiaotai_mem_free(v->data);
    }
    erase(v, sizeof *v);
}

/* Takes ownership of entries. The previous ones are wiped and freed. */
static inline void cloud_set_wechat_cache(Session *s, WechatCacheEntry *entries, uint16_t count)
{
    if (s->data->wechat_cache) {
        erase(s->data->wechat_cache, s->data->wechat_cache_count * sizeof *s->data->wechat_cache);
        xiaotai_mem_free(s->data->wechat_cache);
    }
    s->data->wechat_cache = entries;
    s->data->wechat_cache_count = count;
}
static inline xiaotai_err_t field(const char *p, size_t cap, bool required)
{
    if (!p)
        return XIAOTAI_ERR_INVALID_ARG;
    if (strnlen(p, cap) == cap)
        return XIAOTAI_ERR_INVALID_SIZE;
    return required && !*p ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_OK;
}
static inline int64_t after_ms(uint32_t ms)
{
    return xiaotai_time_us() + 1000LL * ms;
}
static inline uint32_t left_ms(int64_t end)
{
    int64_t us = end - xiaotai_time_us();
    return us <= 0 ? 0 : (uint32_t)((us + 999) / 1000);
}
static inline const char *service(Session *s, const char *name)
{
    return xiaotai_discovery_find(&s->data->services, name);
}
xiaotai_err_t cloud_enter(Session *s, enum admission mode);
xiaotai_err_t cloud_leave(Session *s, enum admission mode, xiaotai_err_t result);
static inline xiaotai_err_t revocation_result(xiaotai_err_t e, const xiaotai_api_result_t *r)
{
    return e == XIAOTAI_ERR_NOT_FOUND && !r->transport && r->status == 410 && r->has_code &&
           r->code == XIAOTAI_API_CODE_UNBOUND ? XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND : e;
}
uint64_t cloud_token_copy(Session *s, char out[XIAOTAI_API_TOKEN_MAX]);
typedef struct {
    xiaotai_http_t *client;
    const char *token_url;
    bool (*cancelled)(void *ctx);
    void *ctx;
} CloudRefreshHttp;
xiaotai_err_t cloud_http_auth_result(CloudTicket *ticket, uint64_t version, int64_t deadline,
                                      const xiaotai_http_response_t *reply, CloudRefreshHttp *http);
xiaotai_err_t cloud_session_result(Session *s, uint64_t version, int64_t deadline, xiaotai_err_t e,
                                    const xiaotai_api_result_t *r, bool *retry);
xiaotai_err_t cloud_session_request(Session *s, xiaotai_api_t *api, const char *base, const char *path,
                                     const char *json, size_t len, xiaotai_api_result_t *result);
xiaotai_err_t cloud_auth(Session *s, const Identity *id, const char *fingerprint, uint32_t ms,
                         xiaotai_api_binding_t *report, CloudBindExpiry *expiry_out);
xiaotai_err_t cloud_release_binding(Session *s);
bool cloud_tts_drain(Session *s);

static inline void invalidate_access(Session *s)
{
    s->voip_access_id = 0;
    s->data->access_room[0] = 0;
    s->ai_access = false;
    erase(&s->data->access, sizeof s->data->access);
    ++s->access_generation;
}
static inline void signal_lock(Session *s)
{
    (void)xiaotai_mutex_lock(&s->signal_mutex, XIAOTAI_WAIT_FOREVER);
}
static inline bool signal_try_lock(Session *s) { return xiaotai_mutex_lock(&s->signal_mutex, 0); }
static inline void signal_unlock(Session *s) { xiaotai_mutex_unlock(&s->signal_mutex); }
#if XIAOTAI_FEATURE_WECHAT
#define CLOUD_REJECT_PATH "/v1/wxvoip/reject"
xiaotai_err_t cloud_reject_invite(Session *s, const char *body);
#endif
#if XIAOTAI_FEATURE_ROOM
xiaotai_err_t cloud_enter_renewal(Session *s, int64_t deadline);
bool cloud_collect_room(Session *s);
void cloud_repeat_room(Session *s);
#else
static inline bool cloud_collect_room(Session *s)
{
    (void)s;
    return true;
}
#endif
#if XIAOTAI_FEATURE_LIVE_VIEW
void cloud_rtc_request_view_stop(Session *s);
#endif
bool cloud_rtc_drain(Session *s);
void cloud_rtc_collect(Session *s);
static inline uint64_t online_generation(const Session *s)
{
    return ((uint64_t)s->serial << 32) | s->online_epoch;
}
xiaotai_err_t cloud_signal(void *ctx, presence_source_t source, const char *data, size_t size);
