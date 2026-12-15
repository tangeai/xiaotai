#include "tirtc_media_send.h"
#include "device_flow.h"
/** \file tirtc_ai.c
 * \brief TiRTC AI conversation module — WHIP + JSON-RPC + encoded audio push.
 *
 * Runs the AI start_session handshake, delivers captions and routes audio
 * through the product media adapter.
 */

#include "tirtc_ai.h"
#include "device_observer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>

#include <curl/curl.h>
#include <cjson/cJSON.h>
#include <openssl/sha.h>

#include "tirtc/tiRTC.h"
#define LOG_MODULE "ai"
#include "common.h"
#include "device_adapter.h"
#include "http_tls.h"
#include "media_format.h"
#include "sdk_callback_guard.h"
#include "tirtc_runtime.h"
#include "stream_media_timeline.h"
#include "xiaotai_ai_protocol.h"

extern volatile sig_atomic_t g_stop;

/* ── Local HTTP helper ───────────────────────────────────────────────────── */

typedef struct {
    CURL *curl;
    char url[512];
    unsigned char bearer_sha256[SHA256_DIGEST_LENGTH];
} AiHttpThread;
static pthread_once_t s_ai_http_once=PTHREAD_ONCE_INIT;
static pthread_key_t s_ai_http_key;
static int s_ai_http_key_error;

static void _ai_http_erase(void *data,size_t length) {
    volatile unsigned char *p=data;
    while(length--)*p++=0;
}
static void _ai_http_invalidate(AiHttpThread *thread) {
    if(!thread)return;
    if(thread->curl)curl_easy_cleanup(thread->curl);
    thread->curl=NULL;
    _ai_http_erase(thread->url,sizeof(thread->url));
    _ai_http_erase(thread->bearer_sha256,sizeof(thread->bearer_sha256));
}
static void _ai_http_destroy(void *opaque) {
    AiHttpThread *thread=opaque;if(!thread)return;
    _ai_http_invalidate(thread);_ai_http_erase(thread,sizeof(*thread));free(thread);
}
static void _ai_http_make_key(void) {
    s_ai_http_key_error=pthread_key_create(&s_ai_http_key,_ai_http_destroy);
}
/* A handle is never shared with another thread or cleaned up by a different
 * thread. Runtime command-thread exit releases its cache through the key
 * destructor, including exits during normal runtime restart/unbind. */
static AiHttpThread *_ai_http_thread(const char *url,const char *bearer) {
    if(pthread_once(&s_ai_http_once,_ai_http_make_key) || s_ai_http_key_error)return NULL;
    AiHttpThread *thread=pthread_getspecific(s_ai_http_key);
    if(!thread) {
        thread=calloc(1,sizeof(*thread));if(!thread)return NULL;
        if(pthread_setspecific(s_ai_http_key,thread)){free(thread);return NULL;}
    }
    unsigned char digest[SHA256_DIGEST_LENGTH];
    if(!SHA256((const unsigned char *)bearer,strlen(bearer),digest)) {
        _ai_http_erase(digest,sizeof(digest));_ai_http_invalidate(thread);return NULL;
    }
    if(thread->curl && (strcmp(thread->url,url) ||
       memcmp(thread->bearer_sha256,digest,sizeof(digest))))_ai_http_invalidate(thread);
    if(!thread->curl) {
        thread->curl=curl_easy_init();
        if(thread->curl) {
            str_copy(thread->url,sizeof(thread->url),url);
            memcpy(thread->bearer_sha256,digest,sizeof(digest));
        }
    }
    _ai_http_erase(digest,sizeof(digest));
    return thread->curl?thread:NULL;
}
static void _ai_http_invalidate_current(void) {
    if(!pthread_once(&s_ai_http_once,_ai_http_make_key) && !s_ai_http_key_error)
        _ai_http_invalidate(pthread_getspecific(s_ai_http_key));
}
static void _ai_http_thread_cleanup(void) {
    if(pthread_once(&s_ai_http_once,_ai_http_make_key) || s_ai_http_key_error)return;
    AiHttpThread *thread=pthread_getspecific(s_ai_http_key);
    if(!thread)return;
    /* A failed detach must not leave a destructor holding a freed pointer. */
    if(pthread_setspecific(s_ai_http_key,NULL))_ai_http_invalidate(thread);
    else _ai_http_destroy(thread);
}

static size_t _ai_write_cb(void *ptr, size_t sz, size_t nmemb, void *user) {
    StrBuf *sb = (StrBuf *)user;
    size_t total = sz * nmemb;
    if (sb->len + total >= sb->cap) return 0;
    memcpy(sb->buf + sb->len, ptr, total);
    sb->len += total;
    sb->buf[sb->len] = '\0';
    return total;
}

static int _ai_http_get(const char *url, const char *bearer,
                        char *body_buf, size_t body_cap, long *http_code) {
    char auth[600]={0};
    if(!url || !bearer || !body_buf || !body_cap || !http_code ||
       strlen(url)>=512 || strlen(bearer)>sizeof(auth)-sizeof("Authorization: Bearer "))return -1;
    *http_code=0;
    AiHttpThread *thread=_ai_http_thread(url,bearer);if(!thread)return -1;
    CURL *curl=thread->curl;
    /* reset preserves only transport/DNS/TLS caches; no response token is
     * cached. Every request sets a fresh authorization and destination. */
    curl_easy_reset(curl);
    StrBuf sb; sb_init(&sb, body_buf, body_cap);
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", bearer);
    struct curl_slist *hdrs = curl_slist_append(NULL, auth);
    CURLcode res=hdrs?CURLE_OK:CURLE_OUT_OF_MEMORY;
#define AI_HTTP_OPTION(option,value) do { \
    if(res==CURLE_OK)res=curl_easy_setopt(curl,option,value); \
} while(0)
    AI_HTTP_OPTION(CURLOPT_URL,url);
    AI_HTTP_OPTION(CURLOPT_TIMEOUT,10L);
    AI_HTTP_OPTION(CURLOPT_NOSIGNAL,1L);
    AI_HTTP_OPTION(CURLOPT_FOLLOWLOCATION,0L);
    AI_HTTP_OPTION(CURLOPT_COOKIEFILE,(const char *)NULL);
    AI_HTTP_OPTION(CURLOPT_COOKIEJAR,(const char *)NULL);
#if LIBCURL_VERSION_NUM >= 0x074100
    AI_HTTP_OPTION(CURLOPT_MAXAGE_CONN,30L);
#endif
    AI_HTTP_OPTION(CURLOPT_HTTPHEADER,hdrs);
    AI_HTTP_OPTION(CURLOPT_WRITEFUNCTION,_ai_write_cb);
    AI_HTTP_OPTION(CURLOPT_WRITEDATA,&sb);
#undef AI_HTTP_OPTION
    http_tls_apply(curl);

    long response_code=0;
    if(res==CURLE_OK) {
        res=curl_easy_perform(curl);
        if(res==CURLE_OK)(void)curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&response_code);
    }
    /* Detach every stack/header pointer before erasing/freeing it. The
     * connection cache is the only useful retained state between requests. */
    curl_easy_reset(curl);
    _ai_http_erase(auth,sizeof(auth));
    for(struct curl_slist *header=hdrs;header;header=header->next)
        if(header->data)_ai_http_erase(header->data,strlen(header->data));
    curl_slist_free_all(hdrs);
    if (res != CURLE_OK) {
        LOG_E("AI token HTTP request failed: %s",curl_easy_strerror(res));
        _ai_http_invalidate(thread);
        return -1;
    }
    *http_code=response_code;
    if (*http_code == 401) device_auth_request_restart();
    if(*http_code!=200)_ai_http_invalidate(thread);
    LOG_D("GET %s -> HTTP %ld", url, *http_code);
    return 0;
}

/* ── AI state ────────────────────────────────────────────────────────────── */

#define AI_CONNECT_TIMEOUT_MS        10000
#define AI_END_ARRIVAL_MS             1500
#define AI_END_TIMEOUT_MS             5000
#define AI_CLOSED_TIMEOUT_MS          3000
#define AI_START_RESPONSE_TIMEOUT_MS 10000
#define AI_HEARTBEAT_INTERVAL_MS     30000
#define AI_START_AUDIO_PACKETS       256u
#define AI_START_AUDIO_BYTES         4096u
#define AI_START_AUDIO_STORAGE       (32u * AI_START_AUDIO_BYTES)
#define AI_START_AUDIO_MAX_AGE_MS     1000
#define AI_START_AUDIO_DRAIN_BATCH    8u
#define AI_START_AUDIO_CONTROL_BATCH  64u

typedef struct {
    TIRTCFRAMEINFO frame;
    uint64_t generation, media_generation, received_order;
    int64_t received_ms;
} AiStartAudio;

struct AiState {
    char ai_server[256];
    char device_id[64];
    char mqtt_token[512];
    char ai_audio[512];
    const AudioFormat *up_audio_format;
    const AudioFormat *down_audio_format;

    pthread_mutex_t lock;
    /* Serialize cleanup across the control thread and deferred error worker.
     * SDK callbacks only take lock, never this potentially blocking barrier. */
    pthread_mutex_t close_lock;
    SessionState    session_state;
    int             active;
    tirtc_conn_t    hconn;
    uint64_t        connect_generation;
    uint64_t        media_generation;
    xiaotai_ai_end_drain_t end_drain;
    int             end_notified;
    tirtc_conn_t    terminal_hconn;
    uint64_t        terminal_generation;
    int             terminal_pending; /* 1 error/close owner, 2 SDK already closed */
    int64_t         connect_deadline_ms;
    int64_t         start_response_deadline_ms;
    int64_t         heartbeat_deadline_ms;
    char            start_request_id[33];
    char            session_id[128];
    int             rx_blocked;
    int             command_overflow;
    int             producer_failed;
    char            commands[8][SDK_CALLBACK_COPY_CAPACITY + 1];
    size_t          command_length[8];
    uint64_t        command_order[8], received_order, rx_reopen_after;
    uint32_t        command_audio_pts[8], received_audio_pts;
    uint64_t        command_media_generation[8];
    unsigned        command_head, command_count;
    DeviceAiCaptionState captions;
    int64_t         session_started_ms;
    /* Handshake-prefix storage only. No audio is played until the exact
     * start_session reply is validated. After validation, the control thread
     * and receive callbacks drain the same FIFO under lock. Callback work is
     * bounded to one copy and AI_START_AUDIO_DRAIN_BATCH nonblocking submits. */
    AiStartAudio    startup_audio[AI_START_AUDIO_PACKETS];
    unsigned        startup_audio_head, startup_audio_count;
    /* Keep the original 128 KiB payload budget, but pack encoded packets.
     * A greeting may arrive as 80/160 small Opus packets before the control
     * poll validates an already-queued reply; 32 fixed 4 KiB slots fail while
     * almost all their reserved bytes remain unused. Both bounds still apply. */
    unsigned char   startup_audio_data[AI_START_AUDIO_STORAGE];
    unsigned        startup_audio_data_head, startup_audio_data_used;
    int             startup_audio_gate, startup_audio_error;
    uint64_t        startup_audio_generation;
    AiCallRequest   tool;
    int             tool_state; /* 0 free, 1 queued, 2 handed to coordinator */
    struct { AiCallRequest request; char reply[768]; } replay[8];
    unsigned        replay_next;

    /* Encoded uplink audio and downlink delivery. */
    pthread_t       push_thread;
    int             push_thread_created;
    int             push_running;
    char            push_audio_path[512];
    pthread_t       video_thread;
    int             video_thread_created, video_running;
    uint64_t        video_media_generation;
    uint64_t        video_last_pts;

    /* Session params */
    char            role_id[64];

    /* start_session deferred send (polled by cmd loop) */
    int             start_pending;
    int64_t         start_send_at_ms;

    /* push thread start deferred (polled by cmd loop, avoids pthread_create in SDK cb) */
    int             push_needed;

    ai_session_end_cb on_session_end;
    void             *on_session_end_user;
};

/* Active AI business state selected by the process runtime. */
static AiState     *s_active_ai = NULL;
static pthread_mutex_t s_ai_mtx = PTHREAD_MUTEX_INITIALIZER;

AiState *ai_create_ex(const char *ai_server, const char *device_id,
                      const char *mqtt_token, const char *ai_audio,
                      const char *up_audio_format,
                      const char *down_audio_format) {
    AiState *as = (AiState *)calloc(1, sizeof(AiState));
    if (!as) return NULL;
    STR_COPY(as->ai_server, ai_server); STR_COPY(as->device_id, device_id);
    STR_COPY(as->mqtt_token, mqtt_token); STR_COPY(as->ai_audio, ai_audio);
    as->up_audio_format = audio_format_find(up_audio_format);
    as->down_audio_format = audio_format_find(down_audio_format);
    if (!as->up_audio_format || !as->down_audio_format ||
        !audio_format_ai_codec(as->up_audio_format) ||
        !audio_format_ai_codec(as->down_audio_format) ||
        as->up_audio_format->sample_rate != 16000 ||
        as->down_audio_format->sample_rate != 16000 ||
        strcmp(as->up_audio_format->codec,"amr") == 0 ||
        strcmp(as->down_audio_format->codec,"amr") == 0) {
        free(as);
        return NULL;
    }
    pthread_mutex_init(&as->lock, NULL);
    pthread_mutex_init(&as->close_lock, NULL);
    as->session_state = SESS_IDLE;
    return as;
}

AiState *ai_create(const char *ai_server, const char *device_id,
                   const char *mqtt_token, const char *ai_audio,
                   const char *down_audio_format) {
    return ai_create_ex(ai_server, device_id, mqtt_token, ai_audio,
                        "opus_16khz", down_audio_format);
}

void ai_destroy(AiState *as) {
    if (!as) return;
    _ai_http_thread_cleanup();
    ai_stop_session(as);
    pthread_mutex_lock(&s_ai_mtx);
    if (s_active_ai == as) s_active_ai = NULL;
    pthread_mutex_unlock(&s_ai_mtx);
    pthread_mutex_destroy(&as->lock);
    pthread_mutex_destroy(&as->close_lock);
    free(as);
}

void ai_set_session_end_callback(AiState *as, ai_session_end_cb cb, void *user) {
    if (!as) return;
    pthread_mutex_lock(&as->lock);
    as->on_session_end = cb;
    as->on_session_end_user = user;
    pthread_mutex_unlock(&as->lock);
}

/* ── Process-runtime callbacks ───────────────────────────────────────────── */

static SdkCallbackGuard s_ai_callback_guard = SDK_CALLBACK_GUARD_INITIALIZER;

/* Forward declarations */
static void _ai_handle_message(AiState *as, tirtc_conn_t hconn, const char *json_str,
                               uint64_t received_order,
                               uint64_t media_generation,uint32_t audio_pts);
static int _ai_stop_owned(AiState *as,tirtc_conn_t expected_hconn,
                          uint64_t expected_generation,int close_mode);
static void *_ai_push_thread(void *arg);
static void _ai_send_deferred_start(AiState *as);

static AiState *_active_ai(void) {
    pthread_mutex_lock(&s_ai_mtx);
    AiState *as = s_active_ai;
    pthread_mutex_unlock(&s_ai_mtx);
    return as;
}

/* Caller owns as->lock. This is used by control-owned lifecycle operations,
 * never to erase a large prefix from the SDK receive callback. */
static void _ai_start_audio_clear_locked(AiState *as) {
    memset(as->startup_audio,0,sizeof(as->startup_audio));
    memset(as->startup_audio_data,0,sizeof(as->startup_audio_data));
    as->startup_audio_head=as->startup_audio_count=0;
    as->startup_audio_data_head=as->startup_audio_data_used=0;
    as->startup_audio_gate=as->startup_audio_error=0;
    as->startup_audio_generation=0;
}
static int _ai_submit_audio_locked(const TIRTCFRAMEINFO *fi,const void *data) {
    int rc=device_media_sink_submit(DEVICE_BUSINESS_AI,0,
        fi->stream_id,fi->media,fi->flags,fi->ts,data,fi->length);
    if (rc == DEVICE_ADAPTER_NOT_HANDLED) return -ENOTSUP;
    return rc;
}
static void _ai_start_audio_enqueue_locked(AiState *as,const TIRTCFRAMEINFO *fi,
                                           const void *data) {
    if(as->startup_audio_error)return;
    if(!as->startup_audio_gate) {
        as->startup_audio_gate=1;
        as->startup_audio_generation=as->connect_generation;
    }
    if(as->startup_audio_generation!=as->connect_generation) {
        as->startup_audio_error=-ESTALE;return;
    }
    if(as->startup_audio_count==AI_START_AUDIO_PACKETS ||
       fi->length>AI_START_AUDIO_STORAGE-as->startup_audio_data_used) {
        as->startup_audio_error=-ENOBUFS;return;
    }
    unsigned at=(as->startup_audio_head+as->startup_audio_count)%AI_START_AUDIO_PACKETS;
    AiStartAudio *item=&as->startup_audio[at];
    item->frame=*fi;item->generation=as->connect_generation;
    item->media_generation=device_adapter_session_generation(DEVICE_BUSINESS_AI);
    item->received_order=as->received_order;item->received_ms=now_ms();
    unsigned offset=(as->startup_audio_data_head+as->startup_audio_data_used)%AI_START_AUDIO_STORAGE;
    unsigned first=AI_START_AUDIO_STORAGE-offset;
    if(first>fi->length)first=fi->length;
    memcpy(as->startup_audio_data+offset,data,first);
    if(first<fi->length)memcpy(as->startup_audio_data,(const unsigned char *)data+first,fi->length-first);
    as->startup_audio_data_used+=fi->length;
    ++as->startup_audio_count;
}
static int _ai_start_audio_temporary(int rc) {
    return rc==-EAGAIN || rc==-EWOULDBLOCK || rc==-ENOBUFS || rc==-EBUSY || rc==-ENODEV;
}
static int _ai_start_audio_check_locked(AiState *as) {
    if(g_stop && as->startup_audio_count)as->startup_audio_error=-ECANCELED;
    if(!as->startup_audio_error && as->startup_audio_count) {
        AiStartAudio *head=&as->startup_audio[as->startup_audio_head];
        int64_t now=now_ms();
        if(now<head->received_ms || now-head->received_ms>AI_START_AUDIO_MAX_AGE_MS)
            as->startup_audio_error=-ETIMEDOUT;
    }
    return as->startup_audio_error;
}
/* Caller owns as->lock. Until this FIFO is empty, no new packet may bypass its
 * head. Both callers have a fixed submission budget; submit only performs the
 * same bounded sink copy already used by the ordinary receive callback. A
 * busy sink retains the exact packet and PTS for a later callback or poll. */
static int _ai_start_audio_drain_locked(AiState *as) {
    unsigned char wrapped_packet[AI_START_AUDIO_BYTES];
    int result=_ai_start_audio_check_locked(as);
    if(result || !as->active || as->rx_blocked || as->session_state!=SESS_IN_CALL ||
       !as->startup_audio_gate) {
        return result;
    }
    for(unsigned n=0;n<AI_START_AUDIO_DRAIN_BATCH && as->startup_audio_count;++n) {
        AiStartAudio *item=&as->startup_audio[as->startup_audio_head];
        int64_t now=now_ms();
        if(item->generation!=as->connect_generation ||
           item->media_generation!=device_adapter_session_generation(DEVICE_BUSINESS_AI)) {
            result=as->startup_audio_error=-ESTALE;break;
        }
        if(now<item->received_ms || now-item->received_ms>AI_START_AUDIO_MAX_AGE_MS) {
            result=as->startup_audio_error=-ETIMEDOUT;break;
        }
        const unsigned char *data=as->startup_audio_data+as->startup_audio_data_head;
        unsigned first=AI_START_AUDIO_STORAGE-as->startup_audio_data_head;
        if(first<item->frame.length) {
            memcpy(wrapped_packet,data,first);
            memcpy(wrapped_packet+first,as->startup_audio_data,item->frame.length-first);
            data=wrapped_packet;
        }
        int rc=_ai_submit_audio_locked(&item->frame,data);
        if(_ai_start_audio_temporary(rc))break;
        if(rc<0){result=as->startup_audio_error=rc;break;}
        as->startup_audio_data_head=(as->startup_audio_data_head+item->frame.length)%AI_START_AUDIO_STORAGE;
        as->startup_audio_data_used-=item->frame.length;
        memset(item,0,sizeof(*item));
        as->startup_audio_head=(as->startup_audio_head+1)%AI_START_AUDIO_PACKETS;
        --as->startup_audio_count;
        /* Keep a new gate open until its first real packet reaches the sink.
         * An approved session can have no audio yet, or a still-cold sink. */
        if(!as->startup_audio_count)as->startup_audio_gate=0;
    }
    return result;
}
static int _ai_start_audio_drain(AiState *as) {
    pthread_mutex_lock(&as->lock);
    int result=0;
    /* A preapproval burst may have no later receive callback to help drain.
     * Keep the callback budget at eight, but let the control thread transfer
     * up to 64 packets per poll so a healthy prefix cannot age out waiting
     * behind our own 100 ms polling interval. Stop immediately on backpressure. */
    for(unsigned n=0;n<AI_START_AUDIO_CONTROL_BATCH;n+=AI_START_AUDIO_DRAIN_BATCH) {
        unsigned before=as->startup_audio_count;
        result=_ai_start_audio_drain_locked(as);
        if(result || !as->startup_audio_count ||
           before-as->startup_audio_count<AI_START_AUDIO_DRAIN_BATCH)break;
    }
    pthread_mutex_unlock(&as->lock);
    return result;
}

typedef struct {
    AiState *as;
    tirtc_conn_t hconn;
    uint64_t generation; /* Per WHIP attempt, not merely the service lifetime. */
    int mode;
} AiDisconnectEvent;
static void _ai_disconnect_deferred(void *opaque,const void *data,size_t length) {
    (void)opaque;
    if(!data || length!=sizeof(AiDisconnectEvent)) return;
    const AiDisconnectEvent *event=data;
    (void)_ai_stop_owned(event->as,event->hconn,event->generation,event->mode);
}
static void _ai_schedule_terminal(const AiDisconnectEvent *event) {
    if(sdk_defer_copy_action(&s_ai_callback_guard,_ai_disconnect_deferred,NULL,
                             event,sizeof(*event))!=0)
        LOG_W("AI cleanup queue full; control loop retains the close request");
}
/* as->lock held. No waits, SDK operations or board callbacks here.
 * A second terminal event must never restart an accepted drain window. */
static void _ai_begin_end_locked(AiState *as,int transport_closed) {
    if(as->end_drain.accepted)return;
    as->push_running=as->push_needed=as->video_running=0;
    as->heartbeat_deadline_ms=0;
    as->tool_state=as->command_count=as->command_overflow=0;
    xiaotai_ai_end_drain_begin(&as->end_drain,(uint32_t)as->connect_generation,
        (uint32_t)now_ms(),transport_closed?0:AI_END_ARRIVAL_MS,
        transport_closed?AI_CLOSED_TIMEOUT_MS:AI_END_TIMEOUT_MS);
}

static void _ai_queue_terminal(tirtc_conn_t hconn,int mode,int remote_close) {
    AiState *as=_active_ai();
    if(!as || !hconn) return;
    pthread_mutex_lock(&as->lock);
    int owned=as->hconn==hconn && as->session_state!=SESS_IDLE &&
        as->session_state!=SESS_DISCONNECTING;
    AiDisconnectEvent event={as,hconn,as->connect_generation,mode};
    /* Preserve normal completion when an error races an accepted end.
     * A failed handshake or unexpected transport error still tears down now. */
    uint32_t generation=(uint32_t)as->connect_generation;
    int drain=owned && as->session_state==SESS_IN_CALL &&
        (xiaotai_ai_end_drain_accepts_remote_close(&as->end_drain,generation) ||
         (remote_close && !as->terminal_pending &&
          xiaotai_ai_remote_close_is_normal(&as->end_drain,generation,as->active)));
    if(owned) {
        if(drain)_ai_begin_end_locked(as,1);
        else as->rx_blocked=1;
        as->push_running=0;
        as->heartbeat_deadline_ms=0;
        as->terminal_hconn=hconn; as->terminal_generation=event.generation;
        /* Once SDK completion has been observed, an earlier error must never
         * upgrade this same pending cleanup back into a Disconnect call. */
        if(mode==2 || as->terminal_pending!=2) as->terminal_pending=mode;
        event.mode=as->terminal_pending;
    }
    pthread_mutex_unlock(&as->lock);
    if(!owned || drain) return;
    _ai_schedule_terminal(&event);
}

static void _a_on_conn_error(tirtc_conn_t hconn, int error) {
    sdk_callback_enter(&s_ai_callback_guard);
    LOG_E("on_conn_error: %s", TiRtcGetErrorStr(error));
    _ai_queue_terminal(hconn,1,error==0 || error==TIRTC_E_CONN_REMOTECLOSE);
    sdk_callback_leave(&s_ai_callback_guard);
}

static void _a_on_disconnected(tirtc_conn_t hconn) {
    sdk_callback_enter(&s_ai_callback_guard);
    LOG_D("on_disconnected");
    _ai_queue_terminal(hconn,2,1);
    sdk_callback_leave(&s_ai_callback_guard);
}

static void _a_on_audio(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data) {
    sdk_callback_enter(&s_ai_callback_guard);
    AiState *as = _active_ai();
    if (as && fi && data && fi->length && fi->length <= AI_START_AUDIO_BYTES) {
        pthread_mutex_lock(&as->lock);
        int matched=!g_stop && as->hconn==hconn && !as->terminal_pending &&
           as->media_generation==device_adapter_session_generation(DEVICE_BUSINESS_AI) &&
           as->session_state!=SESS_IDLE && as->session_state!=SESS_DISCONNECTING &&
           fi->stream_id==STREAM_ID_AI &&
           fi->media==as->down_audio_format->media && fi->flags==as->down_audio_format->flags;
        if(matched)as->received_audio_pts=fi->ts;
        int connecting_prefix=matched && as->session_state==SESS_CONNECTING &&
            as->start_request_id[0] && as->start_response_deadline_ms>0;
        if(connecting_prefix)
            _ai_start_audio_enqueue_locked(as,fi,data);
        else if(matched && as->active && !as->rx_blocked) {
            if(as->startup_audio_gate) {
                /* A validated greeting can arrive in a burst much faster
                 * than the 100ms control poll. Let each callback assist the
                 * bounded nonblocking drain, instead of putting all healthy
                 * audio behind an artificial eight-packets-per-poll limit.
                 * A full FIFO drains before copying the new arrival; with
                 * space, copy first so an empty startup gate can immediately
                 * submit the first packet. At most one batch runs here. */
                if(as->startup_audio_count==AI_START_AUDIO_PACKETS ||
                   fi->length>AI_START_AUDIO_STORAGE-as->startup_audio_data_used) {
                    (void)_ai_start_audio_drain_locked(as);
                    _ai_start_audio_enqueue_locked(as,fi,data);
                } else {
                    _ai_start_audio_enqueue_locked(as,fi,data);
                    (void)_ai_start_audio_drain_locked(as);
                }
            } else (void)_ai_submit_audio_locked(fi,data);
        }
        pthread_mutex_unlock(&as->lock);
    }
    sdk_callback_leave(&s_ai_callback_guard);
}

/* No display/video decoder is advertised for AI. */
static void _a_on_video(tirtc_conn_t h, const TIRTCFRAMEINFO *f, void *d) {
    (void)h; (void)f; (void)d;
}

static void _a_on_command(tirtc_conn_t hconn, uint32_t cmdw,
                           const void *data, uint32_t len) {
    sdk_callback_enter(&s_ai_callback_guard);
    AiState *as = _active_ai();
    if (as && cmdw == CMD_AI && data && len) {
        pthread_mutex_lock(&as->lock);
        if (as->hconn == hconn && as->session_state != SESS_IDLE && !as->end_drain.accepted) {
            if (len > SDK_CALLBACK_COPY_CAPACITY || as->command_count == 8 ||
                as->received_order == UINT64_MAX)
                as->command_overflow = 1;
            else {
                unsigned index=(as->command_head+as->command_count)%8;
                as->command_order[index]=++as->received_order;
                as->command_audio_pts[index]=as->received_audio_pts;
                as->command_media_generation[index]=device_adapter_session_generation(DEVICE_BUSINESS_AI);
                memcpy(as->commands[index],data,len);
                as->commands[index][len]=0;
                as->command_length[index]=len;
                as->command_count++;
            }
        }
        pthread_mutex_unlock(&as->lock);
    }
    sdk_callback_leave(&s_ai_callback_guard);
}

static void _a_nop_4(tirtc_conn_t h, const TIRTCFRAMEINFO *f, void *d) {
    sdk_callback_enter(&s_ai_callback_guard);
    (void)h;(void)f;(void)d;
    sdk_callback_leave(&s_ai_callback_guard);
}
static void _a_nop_unsub(tirtc_conn_t h, uint8_t s) {
    sdk_callback_enter(&s_ai_callback_guard);
    (void)h;(void)s;
    sdk_callback_leave(&s_ai_callback_guard);
}
static int _a_ret0(tirtc_conn_t h, uint8_t s) {
    sdk_callback_enter(&s_ai_callback_guard);
    (void)h;(void)s;
    sdk_callback_leave(&s_ai_callback_guard);
    return 0;
}

int ai_service_register(void) {
    TIRTCCALLBACKS cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_conn_error        = _a_on_conn_error;
    cbs.on_disconnected      = _a_on_disconnected;
    cbs.on_audio             = _a_on_audio;
    cbs.on_video             = _a_on_video;
    cbs.on_message           = _a_nop_4;
    cbs.on_command           = _a_on_command;
    cbs.on_request_key_frame = _a_nop_unsub;
    cbs.on_subscribe_video   = _a_ret0;
    cbs.on_unsubscribe_video = _a_nop_unsub;
    cbs.on_subscribe_audio   = _a_ret0;
    cbs.on_unsubscribe_audio = _a_nop_unsub;
    return tirtc_runtime_register_service(
        TIRTC_SERVICE_AI, &cbs, &s_ai_callback_guard);
}

int ai_service_start(AiState *as) {
    if (!as) return -1;
    pthread_mutex_lock(&s_ai_mtx);
    s_active_ai = as;
    pthread_mutex_unlock(&s_ai_mtx);
    LOG_I("AI 业务已就绪");
    return 0;
}

void ai_service_stop(AiState *as) {
    if (!as) return;
    ai_stop_session(as);
    sdk_callback_wait_all(&s_ai_callback_guard);
    pthread_mutex_lock(&s_ai_mtx);
    if (s_active_ai == as) s_active_ai = NULL;
    pthread_mutex_unlock(&s_ai_mtx);
    LOG_I("AI 业务已停止");
}

/* ── AI token ────────────────────────────────────────────────────────────── */

int ai_get_token(const char *ai_server, const char *mqtt_token,
                 const char *device_id,
                 char *peer_id_out, size_t pid_size,
                 char *token_out, size_t tok_size,
                 char *role_id_out, size_t rid_size) {
    (void)device_id;  /* used only for context, token endpoint doesn't require it as param */
    char url[512];
    snprintf(url, sizeof(url), "%s/v1/ai/token", ai_server);

    char body_buf[4096];
    long http_code = 0;
    if (_ai_http_get(url, mqtt_token, body_buf, sizeof(body_buf), &http_code) != 0) {
        LOG_D("GET %s -> HTTP %ld", url, http_code);
        LOG_E("AI token 请求失败");
        return -1;
    }

    cJSON *root = device_protocol_parse(body_buf,strlen(body_buf));
    if (http_code != 200 || !root) {
        _ai_http_invalidate_current();
        cJSON_Delete(root); LOG_E("AI token HTTP/JSON validation failed"); return -1;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!code || !cJSON_IsNumber(code) || code->valueint != 200) {
        _ai_http_invalidate_current();
        cJSON *msg = cJSON_GetObjectItem(root, "msg");
        LOG_D("GET %s -> HTTP %ld", url, http_code);
        LOG_E("AI token 获取失败 code=%d msg=%s",
              code ? code->valueint : -1,
              (msg && cJSON_IsString(msg)) ? msg->valuestring : "?");
        cJSON_Delete(root);
        return -1;
    }

    cJSON *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    cJSON *pid=cJSON_GetObjectItemCaseSensitive(data,"peer_id");
    cJSON *tok=cJSON_GetObjectItemCaseSensitive(data,"token");
    cJSON *rid=cJSON_GetObjectItemCaseSensitive(data,"role_id");
    if(!cJSON_IsString(pid) || !cJSON_IsString(tok) || !cJSON_IsString(rid) ||
       !pid->valuestring[0] || !tok->valuestring[0] || !rid->valuestring[0] ||
       strlen(pid->valuestring)>=pid_size || strlen(tok->valuestring)>=tok_size ||
       strlen(rid->valuestring)>=rid_size) { _ai_http_invalidate_current();cJSON_Delete(root); return -1; }
    str_copy(peer_id_out,pid_size,pid->valuestring);
    str_copy(token_out,tok_size,tok->valuestring);
    str_copy(role_id_out,rid_size,rid->valuestring);
    LOG_D("GET %s -> HTTP %ld", url, http_code);
    cJSON_Delete(root);
    LOG_I("AI token 获取成功");
    return 0;
}

/* ── AI message handling ─────────────────────────────────────────────────── */

static int _ai_reply(AiState *as, tirtc_conn_t hconn,
                     const AiCallRequest *request, const char *error,
                     const char *contact_type, int cache) {
    cJSON *reply=cJSON_CreateObject(), *result=cJSON_CreateObject();
    cJSON *id=cJSON_Parse(request->id_json);
    if (!reply || !result || !id) {
        cJSON_Delete(reply); cJSON_Delete(result); cJSON_Delete(id); return -1;
    }
    cJSON_AddStringToObject(reply,"jsonrpc","2.0");
    cJSON_AddItemToObject(reply,"id",id);
    cJSON_AddStringToObject(result,"status",error?"rejected":"accepted");
    if (error) cJSON_AddStringToObject(result,"reason",error);
    else {
        cJSON_AddStringToObject(result,"target",request->target);
        cJSON_AddStringToObject(result,"contact_type",contact_type?contact_type:"");
        cJSON_AddStringToObject(result,"call_type",request->call_type);
    }
    cJSON_AddItemToObject(reply,"result",result);
    char *json=cJSON_PrintUnformatted(reply);
    cJSON_Delete(reply);
    if (!json) return -1;
    if (cache) {
        unsigned slot=as->replay_next++%8;
        as->replay[slot].request=*request;
        str_copy(as->replay[slot].reply,sizeof(as->replay[slot].reply),json);
    }
    int rc=TiRtcSendCommand(hconn,CMD_AI,json,(uint32_t)strlen(json));
    free(json);
    return rc<0?-1:0;
}

/* Zero selects a local interruption's receive boundary. A server interrupt
 * uses its own queue order, so later notifications already queued can reopen
 * playback. Never wrap orders: the existing overflow path ends the session. */
static int _ai_flush(AiState *as, uint64_t received_order) {
    pthread_mutex_lock(&as->lock);
    as->rx_blocked=1;
    _ai_start_audio_clear_locked(as);
    uint64_t boundary=received_order?received_order:as->received_order;
    if(boundary>as->rx_reopen_after) as->rx_reopen_after=boundary;
    /* A response interrupted in the middle cannot merge with the next reply.
     * Keep the monotonically assigned segment/history to avoid ID reuse. */
    as->captions.group[1].final=1;
    as->captions.group[1].last_fingerprint=0;
    int exhausted=as->received_order==UINT64_MAX;
    if(exhausted) as->command_overflow=1;
    pthread_mutex_unlock(&as->lock);
    device_media_sink_flush(DEVICE_BUSINESS_AI,
        device_adapter_session_generation(DEVICE_BUSINESS_AI));
    return exhausted?-1:0;
}

int ai_interrupt_session(AiState *as) {
    if (!as) return -1;
    pthread_mutex_lock(&as->lock);
    tirtc_conn_t h=as->active && !as->end_drain.accepted?as->hconn:NULL;
    char sid[128]; STR_COPY(sid,as->session_id);
    pthread_mutex_unlock(&as->lock);
    if (!h) return -1;
    if (_ai_flush(as,0) != 0) return -1;
    cJSON *msg=cJSON_CreateObject(), *params=cJSON_CreateObject();
    if(!msg || !params) { cJSON_Delete(msg); cJSON_Delete(params); return -1; }
    cJSON_AddStringToObject(msg,"jsonrpc","2.0");
    cJSON_AddStringToObject(msg,"method","interrupt");
    cJSON_AddStringToObject(params,"session_id",sid);
    cJSON_AddItemToObject(msg,"params",params);
    char *json=cJSON_PrintUnformatted(msg); cJSON_Delete(msg);
    if(!json) return -1;
    int rc=TiRtcSendCommand(h,CMD_AI,json,(uint32_t)strlen(json)); free(json);
    if (rc >= 0) LOG_I("AI interrupt command submitted; playback gated until next round_start");
    else LOG_W("AI interrupt command submission failed: %d", rc);
    return rc<0?-1:0;
}

int ai_take_call_request(AiState *as, AiCallRequest *out) {
    if (!as || !out) return 0;
    pthread_mutex_lock(&as->lock);
    int found=as->active && as->tool_state==1;
    if(found) { *out=as->tool; as->tool_state=2; }
    pthread_mutex_unlock(&as->lock);
    return found;
}
int ai_complete_call_request(AiState *as, const AiCallRequest *req,
                             const char *error, const char *contact_type) {
    if (!as || !req) return -1;
    pthread_mutex_lock(&as->lock);
    int valid=as->active && as->hconn && as->tool_state==2 &&
        as->connect_generation==req->generation &&
        !strcmp(as->tool.id_json,req->id_json);
    tirtc_conn_t h=as->hconn;
    if(valid) as->tool_state=0;
    pthread_mutex_unlock(&as->lock);
    return valid?_ai_reply(as,h,req,error,contact_type,1):-1;
}
int ai_call_request_is_current(AiState *as, const AiCallRequest *request) {
    if(!as || !request) return 0;
    pthread_mutex_lock(&as->lock);
    int current=as->active && !as->end_drain.accepted && as->connect_generation==request->generation;
    pthread_mutex_unlock(&as->lock);
    return current;
}

static int _ai_same_tool(const AiCallRequest *a, const AiCallRequest *b) {
    return !strcmp(a->target,b->target) && !strcmp(a->contact_type,b->contact_type) &&
           !strcmp(a->call_type,b->call_type);
}
static void _ai_handle_message(AiState *as, tirtc_conn_t hconn, const char *json_str,
                               uint64_t received_order,
                               uint64_t media_generation,uint32_t audio_pts) {
    cJSON *msg=device_protocol_parse(json_str,strlen(json_str));
    if(!msg) { LOG_W("Rejected malformed AI JSON"); return; }
    cJSON *method=cJSON_GetObjectItemCaseSensitive(msg,"method");
    if(!method) {
        char session[128]="";
        pthread_mutex_lock(&as->lock);
        int reply=as->hconn==hconn && !as->terminal_pending && as->session_state==SESS_CONNECTING?
            device_protocol_start_reply(msg,as->start_request_id,
                as->up_audio_format->codec,as->down_audio_format->codec,16000,
                session,sizeof(session)):0;
        if(reply==1) {
            STR_COPY(as->session_id,session);
            as->start_response_deadline_ms=0;
            as->active=1; as->rx_blocked=0; as->session_state=SESS_IN_CALL;
            as->heartbeat_deadline_ms=now_ms()+AI_HEARTBEAT_INTERVAL_MS;
            as->push_running=1; as->push_needed=1;
            STR_COPY(as->push_audio_path,as->ai_audio);
        }
        pthread_mutex_unlock(&as->lock);
        cJSON_Delete(msg);
        if(reply<0) { LOG_W("AI handshake rejected: session/format/error mismatch"); ai_stop_session(as); }
        else if(reply==1) {
            LOG_I("AI handshake validated: mono 16kHz, 20ms uplink");
            device_observe_ai_text("连接成功，可以开始说话");
        }
        return;
    }
    if(!device_protocol_rpc(msg) || !cJSON_IsString(method)) { cJSON_Delete(msg); return; }
    const char *m=method->valuestring;
    const cJSON *params=cJSON_GetObjectItemCaseSensitive(msg,"params");
    const cJSON *sid=cJSON_GetObjectItemCaseSensitive(params,"session_id");
    pthread_mutex_lock(&as->lock);
    int valid=as->active && as->hconn==hconn && !as->end_drain.accepted &&
        as->media_generation==media_generation &&
        (!sid || (cJSON_IsString(sid) && !strcmp(sid->valuestring,as->session_id)));
    pthread_mutex_unlock(&as->lock);
    if(!valid) {
        cJSON_Delete(msg); return;
    }
    if(!strcmp(m,"caption")) {
        int type=0; const char *text=NULL;
        pthread_mutex_lock(&as->lock);
        /* The observer only copies data and cannot re-enter the SDK. Keep the
         * session lock through publication so stop cannot clear the model and
         * then receive one final stale paragraph from this session. */
        const cJSON *caption_type=cJSON_GetObjectItemCaseSensitive(params,"caption_type");
        int old_reply=cJSON_IsNumber(caption_type) && caption_type->valuedouble==1 &&
                      received_order<=as->rx_reopen_after;
        int result=0;
        if (!old_reply && as->active && as->hconn == hconn)
            result = device_protocol_caption(msg, &as->captions, &type, &text);
        if(result==1) {
            DeviceObservedAiCaption caption={.media_generation=media_generation,
                .audio_pts=audio_pts,.has_audio_pts=type==1 && media_generation!=0,
                .segment=as->captions.group[type].segment,.is_final=as->captions.group[type].final};
            device_observe_ai_caption(type==0?DEVICE_OBS_AI_USER:DEVICE_OBS_AI_ASSISTANT,text,&caption);
        }
        pthread_mutex_unlock(&as->lock);
    } else if(!strcmp(m,"interrupt")) {
        char idbuf[128];
        const cJSON *id=cJSON_GetObjectItemCaseSensitive(msg,"id");
        if(!id || device_protocol_id(msg,idbuf,sizeof(idbuf))) {
            (void)_ai_flush(as,received_order);
            LOG_I("AI server interrupt received; playback flushed");
            device_observe_ai_text("正在聆听");
            if(id) {
                char response[256];
                snprintf(response,sizeof(response),"{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{}}",idbuf);
                TiRtcSendCommand(hconn,CMD_AI,response,(uint32_t)strlen(response));
            }
        }
    } else if(!strcmp(m,"round_start") || !strcmp(m,"round_end")) {
        int ended = !strcmp(m,"round_end");
        pthread_mutex_lock(&as->lock);
        if (as->active && as->hconn == hconn && received_order > as->rx_reopen_after) {
            if (!ended) as->rx_blocked = 0;
            if (!as->rx_blocked) device_media_ai_round(media_generation, ended);
        }
        pthread_mutex_unlock(&as->lock);
    } else if(!strcmp(m,"end_session")) {
        pthread_mutex_lock(&as->lock);
        if(as->active && as->hconn==hconn && as->media_generation==media_generation)
            _ai_begin_end_locked(as,0);
        pthread_mutex_unlock(&as->lock);
    } else if(!strcmp(m,"device_action")) {
        AiCallRequest request;
        const char *error=device_protocol_call_request(msg,&request);
        request.generation=as->connect_generation;
        if(!request.id_json[0]) { cJSON_Delete(msg); return; }
        /* Cache the complete request, not only its ID: conflicting reuse is rejected. */
        for(unsigned i=0;i<8;i++) {
            if(as->replay[i].reply[0] && !strcmp(as->replay[i].request.id_json,request.id_json)) {
                if(!error && _ai_same_tool(&as->replay[i].request,&request))
                    TiRtcSendCommand(hconn,CMD_AI,as->replay[i].reply,(uint32_t)strlen(as->replay[i].reply));
                else _ai_reply(as,hconn,&request,"request_id_conflict",NULL,0);
                cJSON_Delete(msg); return;
            }
        }
        if(as->tool_state && !strcmp(as->tool.id_json,request.id_json)) {
            if(error || !_ai_same_tool(&as->tool,&request))
                _ai_reply(as,hconn,&request,"request_id_conflict",NULL,0);
        } else if(error || as->tool_state) {
            _ai_reply(as,hconn,&request,error?error:"busy",NULL,1);
        } else {
            pthread_mutex_lock(&as->lock);
            as->tool=request; as->tool_state=1;
            pthread_mutex_unlock(&as->lock);
        }
    }
    cJSON_Delete(msg);
}

/* ── Encoded file-audio push thread ─────────────────────────────────────── */

/* Match the upstream P4 AI application heartbeat, distinct from MQTT and
 * transport keepalives. Only the existing producer calls this function.
 * Never wait for close_lock: stop owns it while joining this same producer.
 * Holding it through SDK submission prevents a local close from publishing
 * DISCONNECTING between our owner check and the heartbeat submission. SDK
 * callbacks take only as->lock and defer terminal cleanup outside callbacks. */
static void _ai_maybe_heartbeat(AiState *as,tirtc_conn_t hconn,uint64_t generation) {
    if(pthread_mutex_trylock(&as->close_lock)!=0) return;
    pthread_mutex_lock(&as->lock);
    int64_t now=now_ms();
    int due=!g_stop && as->push_running && as->active &&
        as->session_state==SESS_IN_CALL && as->hconn==hconn && hconn &&
        as->connect_generation==generation && !as->terminal_pending &&
        as->heartbeat_deadline_ms>0 && now>=as->heartbeat_deadline_ms;
    /* A stalled source or a failed/busy send gets one attempt, not a burst.
     * A heartbeat failure alone never restarts or ends the AI session. */
    if(due) as->heartbeat_deadline_ms=now+AI_HEARTBEAT_INTERVAL_MS;
    pthread_mutex_unlock(&as->lock);
    if(due) {
        static const char message[]="{\"jsonrpc\":\"2.0\",\"method\":\"heartbeat\"}";
        int rc=TiRtcSendCommand(hconn,CMD_AI,message,(uint32_t)(sizeof(message)-1));
        if(rc<0) LOG_W("AI heartbeat send failed: rc=%d",rc);
    }
    pthread_mutex_unlock(&as->close_lock);
}

static void *_ai_push_thread(void *arg) {
    AiState *as = (AiState *)arg;
    char audio_path[512];
    const AudioFormat *audio_format;
    pthread_mutex_lock(&as->lock);
    STR_COPY(audio_path, as->push_audio_path);
    audio_format = as->up_audio_format;
    uint64_t generation=as->connect_generation;
    pthread_mutex_unlock(&as->lock);

    LOG_D("AI 上行音频线程启动: %s (%s)", audio_path, audio_format->name);
    DeviceMediaSource source;
    DeviceMediaSourceConfig media_config = {
        .audio_locator = audio_path,
        .audio_format = audio_format->name,
        .video_locator = "",
        .video_format = "",
        .audio_packet_ms = AUDIO_PKT_MS_AI,
        .business = DEVICE_BUSINESS_AI,
    };
    int source_open_result=device_media_source_open(&source, &media_config);
    if (source_open_result != 0) {
        LOG_E("无法打开 AI 上行音频源: %s", audio_path);
        pthread_mutex_lock(&as->lock);
        as->producer_failed = 1;
        pthread_mutex_unlock(&as->lock);
        return NULL;
    }

    double pts_ms = 0.0;
    int64_t wall_start = now_ms();

    while (!g_stop) {
        pthread_mutex_lock(&as->lock);
        int running = as->push_running && as->connect_generation==generation;
        tirtc_conn_t hconn = as->hconn;
        pthread_mutex_unlock(&as->lock);
        if (!running || !hconn) break;
        DeviceMediaPacket packet;
        int source_result = device_media_source_next_audio(&source, &packet);
        if (source_result <= 0) {
            if (source_result == 0)
                LOG_I("AI 上行音频源发送完毕，等待服务端 VAD");
            else
                LOG_E("AI 上行音频源读取失败: %d", source_result);
            break;
        }
        if (!packet.data || !packet.length || packet.length > 4096 ||
            packet.duration_ms != 20) {
            LOG_E("AI source violated negotiated 20ms packet contract");
            break;
        }
        /* Pacing */
        int64_t elapsed = now_ms() - wall_start;
        (void)stream_media_timeline_rebase_after_read(&pts_ms,NULL,1,0,elapsed);
        int64_t wait_ms = (int64_t)pts_ms - elapsed;
        if (wait_ms > 2) {
            sleep_ms((int)(wait_ms > 50 ? 50 : wait_ms));
            pthread_mutex_lock(&as->lock);
            running = as->push_running && as->connect_generation==generation;
            pthread_mutex_unlock(&as->lock);
            if (!running || g_stop) break;
        }

        _ai_maybe_heartbeat(as,hconn,generation);
        pthread_mutex_lock(&as->lock);
        running=as->push_running && as->hconn==hconn &&
            as->connect_generation==generation;
        pthread_mutex_unlock(&as->lock);
        if(!running || g_stop) break;

        TIRTCFRAMEINFO fi;
        memset(&fi, 0, sizeof(fi));
        fi.stream_id = STREAM_ID_AI;
        fi.media = audio_format->media;
        fi.flags = audio_format->flags;
        fi.ts = (uint32_t)pts_ms;
        fi.length = (uint32_t)packet.length;

        int rc=device_tirtc_send_audio(&source,hconn,&fi,packet.data);
        if (rc == TIRTC_E_CONN_TIMEOUTCLOSE || rc == TIRTC_E_CONN_REMOTECLOSE ||
            rc == TIRTC_E_CONN_OTHER_ERROR) {
            LOG_D("连接已关闭，退出推流");
            break;
        } else if (rc == TIRTC_E_INVALID_HANDLE) {
            /* The SDK no longer owns this handle. Preserve a terminal owner
             * for the control loop; never spin forever or Disconnect it again. */
            _ai_queue_terminal(hconn,2,0);
            break;
        }
        pts_ms += packet.duration_ms;
    }

    device_media_source_close(&source);
    pthread_mutex_lock(&as->lock);
    if (as->push_running && as->active && !g_stop) as->producer_failed=1;
    pthread_mutex_unlock(&as->lock);
    LOG_D("音频推流线程退出");
    return NULL;
}

/* Vision is a separate source/worker, but shares the negotiated AI connection.
 * It never consumes audio. close_lock serializes consent changes and transport
 * teardown; the worker must only TRY that lock because stop joins it while
 * holding the barrier. No SDK call is made under as->lock. */
static int _ai_video_owned(AiState *as,uint64_t generation,uint64_t media_generation) {
    return !g_stop && as->video_running && as->active &&
        as->session_state==SESS_IN_CALL && as->hconn && !as->terminal_pending &&
        as->connect_generation==generation && as->video_media_generation==media_generation &&
        device_adapter_session_generation(DEVICE_BUSINESS_AI)==media_generation;
}
static void *_ai_video_thread(void *arg) {
    AiState *as=arg;
    pthread_mutex_lock(&as->lock);
    uint64_t generation=as->connect_generation, media_generation=as->video_media_generation;
    const char *audio_format=as->up_audio_format->name;
    pthread_mutex_unlock(&as->lock);
    DeviceMediaSource source;
    DeviceMediaSourceConfig config={.audio_locator="rkmpi://microphone-ai",
        .audio_format=audio_format,.audio_packet_ms=20,.video_locator="rkmpi://camera0",
        .video_format="h264",.business=DEVICE_BUSINESS_AI};
    uint64_t sent_frames=0,sent_bytes=0,busy_frames=0,key_wait_frames=0;
    const char *error="";
    int opened=device_media_source_open(&source,&config)==0;
    if(!opened) { error="摄像头暂不可用"; goto done; }
    int need_key=1, failures=0, published=0;
    int64_t next_frame_at=0;
    while(!g_stop) {
        pthread_mutex_lock(&as->lock);
        int owned=_ai_video_owned(as,generation,media_generation);
        pthread_mutex_unlock(&as->lock);
        if(!owned) break;
        int64_t delay=next_frame_at-now_ms();
        if(delay>0) { sleep_ms((int)(delay>20?20:delay)); continue; }
        DeviceMediaPacket packet={0};
        int rc=device_media_source_next_video(&source,need_key,&packet);
        if(rc<=0) { error="摄像头采集已暂停"; break; }
        if(!packet.data || !packet.length || packet.length>2u*1024u*1024u) {
            error="摄像头画面不可用";break;
        }
        /* Source capture normally paces itself; never catch up with a burst
         * after a slow read, and avoid a busy loop for file/test sources. */
        unsigned duration=packet.duration_ms?packet.duration_ms:40;
        if(duration>1000)duration=1000;
        next_frame_at=now_ms()+duration;
        if(need_key && !packet.key_frame){++key_wait_frames;continue;}
        if(pthread_mutex_trylock(&as->close_lock)!=0) { need_key=1;continue; }
        pthread_mutex_lock(&as->lock);
        owned=_ai_video_owned(as,generation,media_generation);
        tirtc_conn_t hconn=as->hconn;
        uint64_t pts=now_ms()>as->session_started_ms?(uint64_t)(now_ms()-as->session_started_ms):0;
        if(pts<=as->video_last_pts)pts=as->video_last_pts+1;
        if(owned)as->video_last_pts=pts;
        pthread_mutex_unlock(&as->lock);
        if(!owned) { pthread_mutex_unlock(&as->close_lock);break; }
        TIRTCFRAMEINFO frame={0};
        frame.stream_id=0;frame.media=TIRTC_VIDEO_H264;
        frame.flags=packet.key_frame?TIRTC_FRAME_FLAG_KEY_FRAME:0;
        frame.ts=(uint32_t)pts;frame.length=(uint32_t)packet.length;
        int attempted=0;
        rc=device_tirtc_send_video_traced(&source,hconn,&frame,packet.data,&attempted);
        if(attempted && rc>0){++sent_frames;sent_bytes+=frame.length;}
        if(attempted && rc==TIRTC_E_BUSY)++busy_frames;
        if(attempted && rc>0 && !published) {
            published=1;
            LOG_I("AI vision sending: stream=0 h264 key=%d bytes=%u ts=%u",
                packet.key_frame,frame.length,frame.ts);
        }
        pthread_mutex_unlock(&as->close_lock);
        if(!attempted || rc==TIRTC_E_BUSY || rc==0) {
            need_key=1;continue;
        }
        if(rc<0) {
            need_key=1;
            if(++failures>=5 || rc==TIRTC_E_INVALID_HANDLE || rc==TIRTC_E_CONN_TIMEOUTCLOSE ||
               rc==TIRTC_E_CONN_REMOTECLOSE || rc==TIRTC_E_CONN_OTHER_ERROR) {
                error="画面发送暂不可用";break;
            }
        } else { failures=0;need_key=0; }
    }
done:
    if(opened)device_media_source_close(&source);
    LOG_I("AI vision stopped: frames=%llu bytes=%llu busy=%llu key_wait=%llu failed=%d",
        (unsigned long long)sent_frames,(unsigned long long)sent_bytes,
        (unsigned long long)busy_frames,(unsigned long long)key_wait_frames,error[0]!=0);
    pthread_mutex_lock(&as->lock);
    /* A local disable/stop publishes its own state after joining us. Only a
     * still-owned worker failure may report an error to the current session. */
    if(as->video_running && as->connect_generation==generation &&
       as->video_media_generation==media_generation) {
        as->video_running=0;
        device_observe_ai_vision(media_generation,0,error);
    }
    pthread_mutex_unlock(&as->lock);
    return NULL;
}

int ai_set_video_enabled(AiState *as,int enabled) {
    if(!as || (enabled!=0 && enabled!=1))return -EINVAL;
    pthread_mutex_lock(&as->close_lock);
    pthread_mutex_lock(&as->lock);
    uint64_t media_generation=device_adapter_session_generation(DEVICE_BUSINESS_AI);
    if(!as->active || as->session_state!=SESS_IN_CALL || !as->hconn ||
       as->terminal_pending || as->end_drain.accepted || !media_generation) {
        pthread_mutex_unlock(&as->lock);pthread_mutex_unlock(&as->close_lock);return -ENOTCONN;
    }
    if(enabled && as->video_running) {
        pthread_mutex_unlock(&as->lock);pthread_mutex_unlock(&as->close_lock);return 0;
    }
    as->video_running=0;
    int join=as->video_thread_created;
    pthread_t thread=as->video_thread;
    as->video_thread_created=0;
    pthread_mutex_unlock(&as->lock);
    if(join)pthread_join(thread,NULL);
    pthread_mutex_lock(&as->lock);
    int rc=0;
    if(enabled && (!as->active || as->session_state!=SESS_IN_CALL || !as->hconn ||
       as->terminal_pending || as->end_drain.accepted ||
       device_adapter_session_generation(DEVICE_BUSINESS_AI)!=media_generation)) {
        pthread_mutex_unlock(&as->lock);pthread_mutex_unlock(&as->close_lock);return -ENOTCONN;
    }
    if(enabled) {
        as->video_running=1;as->video_media_generation=media_generation;
        rc=pthread_create(&as->video_thread,NULL,_ai_video_thread,as);
        if(rc)as->video_running=0;
        else {
            as->video_thread_created=1;
            /* Consent/capture ON is independent of first-frame delivery. The
             * user must be able to turn it OFF during camera startup or BUSY. */
            device_observe_ai_vision(media_generation,1,"");
        }
    }
    if(!enabled || rc)device_observe_ai_vision(media_generation,0,rc?"摄像头启动失败":"");
    pthread_mutex_unlock(&as->lock);
    pthread_mutex_unlock(&as->close_lock);
    return rc?-rc:0;
}

/* ── Session management ──────────────────────────────────────────────────── */

typedef struct {
    AiState *as;
    uint64_t generation;
} AiConnectContext;

static void _ai_disconnect_orphan(void *opaque,tirtc_conn_t hconn,uint64_t generation) {
    AiState *as=opaque;
    pthread_mutex_lock(&as->close_lock);
    pthread_mutex_lock(&as->lock);
    int published=as->hconn==hconn;
    uint64_t current=as->connect_generation;
    pthread_mutex_unlock(&as->lock);
    if (!published) TiRtcDisconnect(hconn);
    else LOG_W("AI ignored an obsolete unclaimed close: result_generation=%llu current_generation=%llu",
               (unsigned long long)generation,(unsigned long long)current);
    pthread_mutex_unlock(&as->close_lock);
}

static void _ai_connect_cb(int error, tirtc_conn_t hconn, void *user_data) {
    sdk_callback_enter(&s_ai_callback_guard);
    AiConnectContext *context = user_data;
    AiState *as = context->as;
    uint64_t generation = context->generation;
    free(context);

    pthread_mutex_lock(&as->lock);
    int current = as->connect_generation == generation &&
                  as->session_state == SESS_CONNECTING;
    if (!current) {
        pthread_mutex_unlock(&as->lock);
        if (error == 0 && hconn &&
            sdk_defer_disconnect_owned(&s_ai_callback_guard,hconn,generation,
                                        _ai_disconnect_orphan,as) != 0)
            LOG_E("无法延后断开过期 AI 连接");
        sdk_callback_leave(&s_ai_callback_guard);
        return;
    }
    if (error != 0 || !hconn) {
        LOG_E("TiRtcWhipConnect 失败: rc=%d %s", error, TiRtcGetErrorStr(error));
        as->hconn = NULL;
        as->start_pending = 0;
        as->connect_deadline_ms = 0;
        as->start_response_deadline_ms = 0;
        /* Keep CONNECTING until one control owner publishes completion.
         * IDLE here would admit a new start before the old lease is finished;
         * a full defer queue must not lose that completion either. */
        as->terminal_hconn = NULL;
        as->terminal_generation = generation;
        as->terminal_pending = 2; /* No SDK handle was delivered. */
        as->heartbeat_deadline_ms = 0;
        AiDisconnectEvent event = {as, NULL, generation, 2};
        pthread_mutex_unlock(&as->lock);
        _ai_schedule_terminal(&event);
        sdk_callback_leave(&s_ai_callback_guard);
        return;
    }

    if (tirtc_runtime_bind_active_connection(TIRTC_SERVICE_AI, hconn) != 0) {
        /* Runtime rejected it, but the SDK delivered a live handle. Its
         * generation-bearing terminal owner closes it outside this callback. */
        as->hconn = hconn;
        as->start_pending = 0;
        as->connect_deadline_ms = 0;
        as->start_response_deadline_ms = 0;
        as->heartbeat_deadline_ms = 0;
        as->terminal_hconn = hconn;
        as->terminal_generation = generation;
        as->terminal_pending = 1;
        AiDisconnectEvent event = {as, hconn, generation, 1};
        pthread_mutex_unlock(&as->lock);
        LOG_W("AI runtime rejected the WHIP connection; control cleanup retained");
        _ai_schedule_terminal(&event);
        sdk_callback_leave(&s_ai_callback_guard);
        return;
    }
    LOG_I("WHIP 连接成功");
    as->hconn = hconn;
    as->connect_deadline_ms = 0;
    as->start_response_deadline_ms = 0;
    as->heartbeat_deadline_ms = 0;
    as->start_pending = 1;
    as->start_send_at_ms = now_ms() + 300;  /* KCP handshake delay */
    pthread_mutex_unlock(&as->lock);
    sdk_callback_leave(&s_ai_callback_guard);
}

int ai_start_session(AiState *as, const char *peer_id, const char *token,
                     const char *audio_path, const char *device_id,
                     const char *role_id) {
    if (!as || !peer_id || !*peer_id || !token || !*token ||
        !audio_path || !device_id || !role_id || !*role_id ||
        strlen(audio_path) >= sizeof(as->ai_audio) ||
        strlen(device_id) >= sizeof(as->device_id) ||
        strlen(role_id) >= sizeof(as->role_id)) return -1;
    if (!device_media_sink_is_enabled(DEVICE_BUSINESS_AI, 0)) {
        LOG_E("AI playback adapter is unavailable");
        return -ENOTSUP;
    }
    pthread_mutex_lock(&as->lock);
    if (as->session_state != SESS_IDLE) {
        LOG_E("Already in a session");
        pthread_mutex_unlock(&as->lock);
        return -1;
    }

    STR_COPY(as->ai_audio, audio_path); STR_COPY(as->device_id, device_id);
    STR_COPY(as->role_id, role_id);
    as->hconn = NULL;
    as->start_pending = 0;
    as->push_needed = 0;
    as->connect_deadline_ms = 0;
    as->start_response_deadline_ms = 0;
    as->heartbeat_deadline_ms = 0;
    as->start_request_id[0] = as->session_id[0] = 0;
    as->rx_blocked = 1;
    _ai_start_audio_clear_locked(as);
    as->command_head = as->command_count = 0;
    as->received_order = as->rx_reopen_after = 0;
    as->received_audio_pts=0;
    as->media_generation=device_adapter_session_generation(DEVICE_BUSINESS_AI);
    as->session_started_ms = now_ms();
    as->command_overflow = as->tool_state = 0;
    as->producer_failed = 0;
    as->video_running = 0;
    as->video_media_generation = as->video_last_pts = 0;
    memset(as->replay,0,sizeof(as->replay));
    memset(&as->captions,0,sizeof(as->captions));
    device_observe_ai_transcript(DEVICE_OBS_AI_NONE,"");
    as->replay_next = 0;
    as->connect_generation++;
    uint64_t generation = as->connect_generation;
    as->session_state = SESS_CONNECTING;
    pthread_mutex_unlock(&as->lock);

    LOG_I("Starting AI session device_id=%s role_id=%s", device_id, role_id);
    pthread_mutex_lock(&s_ai_mtx);
    s_active_ai = as;
    pthread_mutex_unlock(&s_ai_mtx);

    AiConnectContext *context = calloc(1, sizeof(*context));
    if (!context) {
        pthread_mutex_lock(&as->lock);
        as->session_state = SESS_IDLE;
        pthread_mutex_unlock(&as->lock);
        return -1;
    }
    context->as = as;
    context->generation = generation;
    int rc = TiRtcWhipConnect(peer_id, token, _ai_connect_cb, context);
    if (rc != 0) {
        LOG_E("TiRtcWhipConnect 调用失败: rc=%d %s", rc, TiRtcGetErrorStr(rc));
        free(context);
        pthread_mutex_lock(&as->lock);
        if (as->connect_generation == generation)
            as->session_state = SESS_IDLE;
        pthread_mutex_unlock(&as->lock);
        if (as->on_session_end) as->on_session_end(as->on_session_end_user);
        return -1;
    }
    pthread_mutex_lock(&as->lock);
    if (as->connect_generation == generation &&
        as->session_state == SESS_CONNECTING && !as->hconn)
        as->connect_deadline_ms = now_ms() + AI_CONNECT_TIMEOUT_MS;
    pthread_mutex_unlock(&as->lock);

    /* start_session will be sent from ai_cmd_loop when start_pending fires.
     * See _ai_connect_cb and _ai_poll_start_session below. */
    return 0;
}

/* mode 0: local hangup; 1: disconnect without sending; 2: SDK already
 * completed Disconnect. A generation-bearing deferred request never acquires
 * a new connection merely because the allocator reused its old pointer. */
static int _ai_stop_owned(AiState *as,tirtc_conn_t expected_hconn,
                          uint64_t expected_generation,int close_mode) {
    if (!as) return 0;
    pthread_mutex_lock(&as->close_lock);
    pthread_mutex_lock(&as->lock);
    if(expected_generation && (as->connect_generation!=expected_generation ||
       as->hconn!=expected_hconn || as->session_state==SESS_IDLE ||
       as->session_state==SESS_DISCONNECTING)) {
        pthread_mutex_unlock(&as->lock);
        pthread_mutex_unlock(&as->close_lock);
        return 0;
    }
    int had_session=as->session_state!=SESS_IDLE;
    tirtc_conn_t h=as->hconn;
    /* The single owner takes the handle before any blocking cleanup. Other
     * hangups and queued errors observe NULL/a changed connection generation. */
    if(as->terminal_hconn==h && as->terminal_generation==as->connect_generation) {
        if(as->terminal_pending==2) close_mode=2;
        else if(!close_mode && as->terminal_pending==1) close_mode=1;
    }
    uint64_t media_generation=as->media_generation;
    xiaotai_ai_end_drain_cancel(&as->end_drain);
    as->end_notified=0;
    ++as->connect_generation;
    as->hconn=NULL;
    as->terminal_hconn=NULL; as->terminal_pending=0; as->terminal_generation=0;
    as->push_running=0; as->rx_blocked=1; as->tool_state=0; as->command_count=0;
    _ai_start_audio_clear_locked(as);
    as->video_running=0;
    int join_video=as->video_thread_created;
    pthread_t video_thread=as->video_thread;
    as->video_thread_created=0;
    uint64_t video_media_generation=as->video_media_generation;
    memset(&as->captions,0,sizeof(as->captions));
    device_observe_ai_transcript(DEVICE_OBS_AI_NONE,"");
    int join_push=as->push_thread_created;
    pthread_t push_thread=as->push_thread;
    as->push_thread_created=0;
    as->active=0;
    as->session_state=SESS_DISCONNECTING;
    as->start_pending=0; as->push_needed=0;
    as->connect_deadline_ms=as->start_response_deadline_ms=0;
    as->heartbeat_deadline_ms=0;
    ai_session_end_cb callback=had_session?as->on_session_end:NULL;
    void *callback_user=as->on_session_end_user;
    pthread_mutex_unlock(&as->lock);
    if(had_session)device_media_sink_flush(DEVICE_BUSINESS_AI,media_generation);
    /* A producer can have cached h before the close was claimed. No SDK
     * Disconnect is submitted until that producer has returned. */
    if(join_push && !pthread_equal(pthread_self(),push_thread))
        pthread_join(push_thread,NULL);
    if(join_video && !pthread_equal(pthread_self(),video_thread))
        pthread_join(video_thread,NULL);
    if(video_media_generation)device_observe_ai_vision(video_media_generation,0,"");
    if(h && close_mode!=2) {
        if(close_mode==0) {
            LOG_I("发送 end_session");
            const char *end_msg="{\"jsonrpc\":\"2.0\",\"method\":\"end_session\"}";
            TiRtcSendCommand(h,CMD_AI,end_msg,(uint32_t)strlen(end_msg));
        }
        TiRtcDisconnect(h);
    }
    /* Keep DISCONNECTING until the old lease's completion is published; a new
     * start cannot make this old completion finish a newly acquired lease. */
    if(callback) callback(callback_user);
    pthread_mutex_lock(&as->lock);
    as->session_state=SESS_IDLE;
    pthread_mutex_unlock(&as->lock);
    pthread_mutex_unlock(&as->close_lock);
    LOG_I("会话已停止");
    return 1;
}
void ai_stop_session(AiState *as) {
    (void)_ai_stop_owned(as,NULL,0,0);
}

int ai_is_connected(const AiState *as) {
    if (!as) return 0;
    AiState *mutable_as = (AiState *)as;
    pthread_mutex_lock(&mutable_as->lock);
    int connected = mutable_as->session_state == SESS_IN_CALL;
    pthread_mutex_unlock(&mutable_as->lock);
    return connected;
}
int ai_is_active(const AiState *as) {
    if (!as) return 0;
    AiState *mutable_as = (AiState *)as;
    pthread_mutex_lock(&mutable_as->lock);
    int active = mutable_as->session_state != SESS_IDLE;
    pthread_mutex_unlock(&mutable_as->lock);
    return active;
}

/* Serialize the final empty check with _a_on_audio. Claim the RX boundary
 * before unlocking, then close only this handle and its full 64-bit generation. */
static int _ai_poll_end(AiState *as) {
    pthread_mutex_lock(&as->lock);
    if(!as->end_drain.pending) {
        pthread_mutex_unlock(&as->lock);
        return 0;
    }
    uint64_t generation=as->connect_generation;
    tirtc_conn_t h=as->hconn;
    uint64_t media_generation=as->media_generation;
    if(!as->end_notified) {
        as->end_notified=1;
        device_media_ai_round(media_generation,1);
        if(as->video_media_generation)device_observe_ai_vision(media_generation,0,"");
    }
    int drained=!as->startup_audio_count && device_media_ai_drained(media_generation);
    int done=xiaotai_ai_end_drain_step(&as->end_drain,(uint32_t)generation,
        (uint32_t)now_ms(),drained)==XIAOTAI_AI_END_DRAIN_DISCONNECT;
    if(done)as->rx_blocked=1;
    pthread_mutex_unlock(&as->lock);
    if(done)(void)_ai_stop_owned(as,h,generation,1);
    return 1;
}

void ai_poll(AiState *as) {
    if (!as) return;
    pthread_mutex_lock(&as->lock);
    AiDisconnectEvent terminal={as,as->terminal_hconn,as->terminal_generation,
        as->end_drain.accepted ? 0 : as->terminal_pending};
    pthread_mutex_unlock(&as->lock);
    if(terminal.mode) {
        (void)_ai_stop_owned(as,terminal.hconn,terminal.generation,terminal.mode);
        return;
    }
    pthread_mutex_lock(&as->lock);
    int prefix_error=_ai_start_audio_check_locked(as);
    pthread_mutex_unlock(&as->lock);
    if(prefix_error<0) {
        LOG_W("AI startup audio prefix overflow/expiry/failure; ending session without clipping its head");
        ai_stop_session(as);return;
    }
    /* All JSON-RPC handlers and tool dispatch run on this control thread.
     * SDK callbacks only copy into a bounded queue. */
    for (unsigned count=0; count<8; ++count) {
        char command[SDK_CALLBACK_COPY_CAPACITY+1];
        pthread_mutex_lock(&as->lock);
        int overflow=as->command_overflow;
        int available=as->command_count>0;
        tirtc_conn_t h=as->hconn;
        size_t length=0;
        uint64_t received_order=0,media_generation=0;uint32_t audio_pts=0;
        if(available) {
            unsigned i=as->command_head;
            length=as->command_length[i];
            received_order=as->command_order[i];
            media_generation=as->command_media_generation[i];audio_pts=as->command_audio_pts[i];
            memcpy(command,as->commands[i],length+1);
            as->command_head=(i+1)%8;
            --as->command_count;
        }
        pthread_mutex_unlock(&as->lock);
        if(overflow) { LOG_W("AI control queue overflow; stopping session"); ai_stop_session(as); return; }
        if(!available) break;
        if(h && !memchr(command,0,length)) _ai_handle_message(as,h,command,received_order,media_generation,audio_pts);
    }
    if(_ai_start_audio_drain(as)<0) {
        LOG_W("AI startup audio prefix could not be delivered safely; ending session");
        ai_stop_session(as);return;
    }
    if(_ai_poll_end(as))return;
    pthread_mutex_lock(&as->lock);
    int producer_failed=as->producer_failed && as->active && !as->end_drain.accepted;
    int64_t now = now_ms();
    int connect_expired =
        as->session_state == SESS_CONNECTING && !as->hconn &&
        as->connect_deadline_ms > 0 && now >= as->connect_deadline_ms;
    int response_expired =
        as->session_state == SESS_CONNECTING && as->hconn &&
        !as->start_pending && as->start_response_deadline_ms > 0 &&
        now >= as->start_response_deadline_ms;
    int send_start = as->session_state == SESS_CONNECTING &&
                     as->start_pending &&
                     now >= as->start_send_at_ms;
    pthread_mutex_unlock(&as->lock);
    if(producer_failed) {
        LOG_W("AI capture/send worker stopped unexpectedly; ending session");
        ai_stop_session(as);
        return;
    }
    if (connect_expired || response_expired) {
        LOG_W("%s超时，结束 AI 会话",
              connect_expired ? "等待 WHIP 连接回调" :
                                "等待 start_session 响应");
        ai_stop_session(as);
        return;
    }
    if (send_start)
        _ai_send_deferred_start(as);
    pthread_mutex_lock(&as->lock);
    int start_push = as->session_state == SESS_IN_CALL &&
                     as->push_needed;
    int create_rc = 0;
    if (start_push) {
        as->push_needed = 0;
        create_rc = pthread_create(&as->push_thread, NULL,
                                   _ai_push_thread, as);
        if (create_rc == 0)
            as->push_thread_created = 1;
    }
    pthread_mutex_unlock(&as->lock);
    if (start_push && create_rc == 0)
        LOG_I("AI 会话建立，开始推流");
    else if (start_push) {
        LOG_E("无法创建 AI 音频推流线程");
        ai_stop_session(as);
    }
}


/* ── Deferred start_session sender ──────────────────────────────────────── */

static char *_ai_build_start_session_json(AiState *as,
                                          const char *request_id) {
    if (!as || !request_id) return NULL;
    const char *input_codec =
        audio_format_ai_codec(as->up_audio_format);
    const char *output_codec =
        audio_format_ai_codec(as->down_audio_format);
    if (!input_codec || !output_codec) return NULL;

    cJSON *params = cJSON_CreateObject();
    cJSON *in_audio = cJSON_CreateObject();
    cJSON *out_audio = cJSON_CreateObject();
    cJSON *envelope = cJSON_CreateObject();
    if (!params || !in_audio || !out_audio || !envelope ||
        !cJSON_AddStringToObject(params, "device_id", as->device_id) ||
        !cJSON_AddStringToObject(params, "role_id", as->role_id) ||
        !cJSON_AddStringToObject(in_audio, "codec", input_codec) ||
        !cJSON_AddNumberToObject(in_audio, "sample_rate",
                                 as->up_audio_format->sample_rate) ||
        !cJSON_AddNumberToObject(in_audio, "channels", 1) ||
        !cJSON_AddStringToObject(out_audio, "codec", output_codec) ||
        !cJSON_AddNumberToObject(out_audio, "sample_rate",
                                 as->down_audio_format->sample_rate) ||
        !cJSON_AddNumberToObject(out_audio, "channels", 1) ||
        !cJSON_AddStringToObject(envelope, "jsonrpc", "2.0") ||
        !cJSON_AddStringToObject(envelope, "id", request_id) ||
        !cJSON_AddStringToObject(envelope, "method", "start_session")) {
        cJSON_Delete(in_audio);
        cJSON_Delete(out_audio);
        cJSON_Delete(params);
        cJSON_Delete(envelope);
        return NULL;
    }
    cJSON_AddItemToObject(params, "input_audio", in_audio);
    cJSON_AddItemToObject(params, "output_audio", out_audio);
    cJSON_AddItemToObject(envelope, "params", params);

    char *json = cJSON_PrintUnformatted(envelope);
    cJSON_Delete(envelope);
    return json;
}

/* Called from ai_cmd_loop when start_pending fires and KCP delay elapsed.
 * Runs in the cmd thread context — the only context that can call TiRtcSendCommand. */
static void _ai_send_deferred_start(AiState *as) {
    tirtc_conn_t hconn;

    pthread_mutex_lock(&as->lock);
    hconn = as->hconn;
    as->start_pending = 0;
    pthread_mutex_unlock(&as->lock);

    if (!hconn) return;

    char req_id[33];
    if (rand_hex(req_id, 16) != 0) {
        LOG_E("无法生成 AI request_id");
        ai_stop_session(as);
        return;
    }

    char *json_str = _ai_build_start_session_json(as, req_id);
    if (!json_str) {
        LOG_W("AI start_session JSON 构造失败");
        ai_stop_session(as);
        return;
    }
    pthread_mutex_lock(&as->lock);
    if(as->hconn != hconn || as->session_state != SESS_CONNECTING) {
        pthread_mutex_unlock(&as->lock); free(json_str); return;
    }
    STR_COPY(as->start_request_id,req_id);
    as->startup_audio_gate=1;
    as->startup_audio_generation=as->connect_generation;
    as->start_response_deadline_ms=now_ms()+AI_START_RESPONSE_TIMEOUT_MS;
    pthread_mutex_unlock(&as->lock);
    LOG_D("Sending start_session with explicit audio formats");
    int rc = TiRtcSendCommand(hconn, CMD_AI, json_str,
                              (uint32_t)strlen(json_str));
    free(json_str);

    if (rc < 0) {
        LOG_E("发送 start_session 失败: %s", TiRtcGetErrorStr(rc));
        ai_stop_session(as);
        return;
    }

    pthread_mutex_lock(&as->lock);
    if (as->hconn == hconn && as->session_state == SESS_CONNECTING)
        as->start_response_deadline_ms =
            now_ms() + AI_START_RESPONSE_TIMEOUT_MS;
    pthread_mutex_unlock(&as->lock);
    LOG_I("等待 start_session 响应后开始推流…");
}


/* ── Command input loop ──────────────────────────────────────────────────── */

void ai_cmd_loop(AiState *as) {
    PHASE_TITLE("AI 命令已就绪");
    CMD_HINT("aicall  - 发起 AI 对话");
    CMD_HINT("hangup  - 结束对话");
    CMD_HINT("exit    - 退出程序");

    char *line = NULL;
    size_t linecap = 0;

    while (!g_stop) {
        /* Check deferred start_session (set by WHIP callback) */
        ai_poll(as);

        /* Use select() to poll stdin every 100ms instead of blocking in getline */
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        struct timeval tv = { 0, 100000 };  /* 100ms */
        if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0)
            continue;

        errno = 0;
        ssize_t n = getline(&line, &linecap, stdin);
        if (n <= 0) { sleep_ms(100); continue; }
        if (n > 0 && line[n-1] == '\n') line[--n] = '\0';
        if (n == 0) continue;

        if (strcmp(line, "aicall") == 0) {
            if (ai_is_active(as)) {
                LOG_W("Already in a conversation");
                continue;
            }

            LOG_D("获取 AI token  GET %s/v1/ai/token", as->ai_server);
            char peer_id[512] = "", token[1024] = "", role_id[64] = "";
            if (ai_get_token(as->ai_server, as->mqtt_token, as->device_id,
                             peer_id, sizeof(peer_id),
                             token, sizeof(token),
                             role_id, sizeof(role_id)) != 0) {
                LOG_W("获取 AI token 失败");
                continue;
            }
            LOG_I("正在连接 AI 服务…");
            ai_start_session(as, peer_id, token, as->ai_audio, as->device_id, role_id);
        }
        else if (strcmp(line, "hangup") == 0) {
            if (!ai_is_active(as)) {
                LOG_W("没有进行中的对话");
                continue;
            }
            ai_stop_session(as);
            LOG_I("对话已结束");
        }
        else if (strcmp(line, "exit") == 0) {
            LOG_I("正在退出…");
            if (ai_is_active(as)) ai_stop_session(as);
            g_stop = 1;
            break;
        }
        else {
            LOG_W("未知命令: %s (可用: aicall / hangup / exit)", line);
        }
    }
    free(line);
}
