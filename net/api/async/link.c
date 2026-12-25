// SPDX-License-Identifier: MIT
/* Only the pump calls the transport or borrows a media frame. Native callbacks
 * are drained by backend.poll. A separate, joined worker handles the blocking
 * status-only service API. The business task chooses which invitations to use. */
#include "terminal_link.h"
#include "xiaotai/media_frame.h"
#include "access_store.h"
#include "ai_prefix.h"
#include "xiaotai/port/worker.h"
#include "xiaotai/port/os.h"
#include <stdatomic.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_rtc_conn_t Conn;
typedef struct {
    Conn handle;
    uint32_t ticket, generation;
    int64_t deadline;
    bool ready, closing, audio, video, key, confirmed;
    unsigned audio_failures,video_failures;
    char confirmation[256];
    size_t confirmation_size;
} Peer;
typedef struct {
    uint32_t epoch;
    XtInvite invite;
    xiaotai_cloud_service_voip_reason reason;
} Service;
typedef struct {
    uint32_t generation, pending, round;
    XtSessionKind kind;
    XtSessionMessageKind pending_end;
    bool ended;
    bool video,failed,closing,blocked,defer_ai_start,awaiting_cut;
    int64_t close_deadline;
    char room[128],role[65],session[128],request[24];
} Route;

static struct {
    const xiaotai_rtc_backend_ops_t *ops;
    void *self;
    xiaotai_registration_source_t registration;
    xt_worker_t *worker,*service;
    xiaotai_queue_t jobs,events,services;
    atomic_bool quit,stop_service;
    atomic_uint overflow;
    uint32_t epoch,tickets,dials;
    bool initialized,online,stopped,draining,terminal_opus;
    int64_t retry_stop;
    char device[65];
    Route route;
    AiPrefix prefix;
    Peer peers[XIAOTAI_RTC_LINKS_MAX];
} link;
static int64_t now_ms(void) { return xiaotai_time_us()/1000; }
static uint32_t next_id(uint32_t *counter) { if (!++*counter) ++*counter; return *counter; }
static void deliver(const XtLinkEvent *event)
{
    if (!xiaotai_queue_send(&link.events,event,0)) atomic_store(&link.overflow,event->epoch);
}
static void signal_event(XtLinkEventType type,int error,uint32_t ticket)
{
    XtLinkEvent e={.epoch=link.epoch,.generation=link.route.generation,.type=type,.ticket=ticket,.error=error};
    if (type==XT_LE_INBOUND) e.generation=0;
    if (type==XT_LE_READY || type==XT_LE_SUBSCRIPTION) {
        for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
            Peer *p=&link.peers[i];
            if (p->generation!=e.generation || !p->ready || p->closing) continue;
            e.audio|=p->audio;
            e.video|=p->video && link.route.video;
        }
    }
    deliver(&e);
}
static void failed(int error)
{
    if (link.route.failed || link.route.closing) return;
    prefix_clear(&link.prefix);
    link.route.failed=true;
    signal_event(XT_LE_FAILED,error?error:-EIO,0);
}
static Peer *find(Conn handle)
{
    if (link.draining || !handle) return NULL;
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i)
        if (link.peers[i].handle==handle) return &link.peers[i];
    return NULL;
}
static Peer *reserve(Conn handle)
{
    if (!handle || find(handle)) return NULL;
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
        Peer *p=&link.peers[i];
        if (!p->handle) {
            *p=(Peer){.handle=handle,.ticket=next_id(&link.tickets),.key=true,.deadline=now_ms()+15000};
            return p;
        }
    }
    return NULL;
}
static bool owned(const Peer *p)
{
    return p && p->handle && p->generation && p->generation==link.route.generation;
}
static bool another_peer(void)
{
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) if (owned(&link.peers[i])) return true;
    return false;
}
static void release_if_closed(void)
{
    if (!link.route.closing || another_peer()) return;
    signal_event(XT_LE_RELEASED,0,0);
    link.route=(Route){0};
}
static void disconnect_peer(Peer *p)
{
    if (!p || !p->handle || p->closing) return;
    int detail=0;
    p->closing=true;
    p->deadline=now_ms()+2500;
    if (link.ops->disconnect(link.self,p->handle,&detail)==XIAOTAI_ERR_INVALID_STATE)
        *p=(Peer){0};
}
static XtWireStart current(void)
{
    return (XtWireStart){.kind=link.route.kind,.request=link.route.request,.device=link.device,
        .room=link.route.room,.role=link.route.role,.session=link.route.session};
}
static int control(Peer *p,XtSessionAction action,const XtSessionMessage *reply)
{
    XtWireStart cfg=current();
    char body[2048];
    int n=xt_wire_control(&cfg,action,reply,body,sizeof(body)),detail=0;
    if (n<=0) return n ? n : -EINVAL;
    uint32_t word=cfg.kind==XT_W_AI?0x2100:cfg.kind==XT_W_ROOM?0x2200:
        cfg.kind==XT_W_WECHAT?0x2001:0x2000;
    return link.ops->command(link.self,p->handle,word,(const uint8_t *)body,(size_t)n,&detail);
}
/* Call and viewer uplinks share 10/11. WeChat is a service channel,
 * with its own confirmation and 0/1 in both directions. */
static uint8_t audio_stream(XtSessionKind kind)
{
    if (kind==XT_W_WECHAT) return 0;
    return kind==XT_W_AI || kind==XT_W_ROOM?1:10;
}
static uint8_t video_stream(XtSessionKind kind)
{
    return kind==XT_W_WECHAT?1:kind==XT_W_AI?0:11;
}
static int subscribe(Peer *p,bool viewer)
{
    int detail=0;
    XtSessionKind kind=link.route.kind;
    if (!link.ops->subscribe_audio ||
        link.ops->subscribe_audio(link.self,p->handle,viewer?14:audio_stream(kind),true,&detail)) return -EIO;
    if (!viewer && link.route.video && (!link.ops->subscribe_video ||
        link.ops->subscribe_video(link.self,p->handle,video_stream(kind),true,&detail))) return -EIO;
    return 0;
}
static void ready(Peer *p)
{
    if (p->ready || p->closing || link.route.failed || link.route.closing) return;
    if (link.route.kind==XT_W_AI || link.route.kind==XT_W_WECHAT || link.route.kind==XT_W_ROOM) {
        p->audio=true;
        p->video=link.route.video;
    }
    p->deadline=0;
    p->ready=true;
    signal_event(XT_LE_READY,0,p->ticket);
}
static void command(void *ctx,Conn handle,uint32_t word,const uint8_t *data,size_t n)
{
    (void)ctx;
    Peer *p=find(handle);
    if (!p || p->closing || link.route.closing || link.route.failed) return;
    if (!owned(p)) {
        if (word==0x2000 && data && n && n<=sizeof(p->confirmation)) {
            memcpy(p->confirmation,data,n);
            p->confirmation_size=n;
            p->confirmed=true;
        }
        return;
    }
    if (link.route.defer_ai_start || link.route.ended) return;
    XtWireStart cfg=current();
    XtLinkEvent e={.epoch=link.epoch,.type=XT_LE_MESSAGE,.generation=p->generation,.ticket=p->ticket};
    int error=xt_wire_read(&cfg,word,data,n,&e.wire);
    if (error) {
        if (!p->ready && cfg.kind==XT_W_CALL && word==0x2000) failed(-EPROTO);
        return;
    }
    if (e.wire.type==XT_W_INVALID) { if (!p->ready) failed(-EPROTO); return; }
    if (e.wire.type==XT_W_READY) {
        if (p->ready) return;
        if (cfg.kind==XT_W_WECHAT && subscribe(p,false)) { failed(-EIO); return; }
        memcpy(link.route.session,e.wire.session,sizeof(link.route.session));
        if (cfg.kind==XT_W_ROOM && control(p,XT_WC_LISTEN,NULL)) { failed(-EIO); return; }
        ready(p);
        return;
    }
    if (!p->ready && e.wire.type!=XT_W_ENDED) return;
    if (!p->ready && e.wire.type==XT_W_ENDED) {
        link.route.blocked=true;
        prefix_clear(&link.prefix);
    }
    if (e.wire.type==XT_W_INTERRUPT) {
        prefix_clear(&link.prefix);
        link.route.pending_end=XT_W_INVALID;
        link.route.blocked=true;
        ++link.route.round;
        link.route.awaiting_cut=true;
        if (e.wire.request[0] && control(p,XT_WC_ACK,&e.wire)) { failed(-EIO); return; }
    }
    if (e.wire.type==XT_W_BEGIN) {
        link.route.pending_end=XT_W_INVALID;
        link.route.blocked=false;
    }
    if (cfg.kind==XT_W_AI && (e.wire.type==XT_W_END || e.wire.type==XT_W_ENDED)) {
        /* The business owner only sees media that has reached its queue.
         * Do not let a drain hint overtake audio still held by this pump.
         * A terminal end supersedes a pending round end. */
        if (e.wire.type==XT_W_ENDED) link.route.ended=true;
        if (link.prefix.count) {
            link.route.pending_end=e.wire.type;
            return;
        }
    }
    e.round=link.route.round;
    deliver(&e);
}
static void inbound(void *ctx,Conn handle)
{
    (void)ctx;
    if (link.draining) return;
    Peer *p=reserve(handle);
    if (p) signal_event(XT_LE_INBOUND,0,p->ticket);
    else if (handle && !find(handle)) {
        int d=0;
        (void)link.ops->disconnect(link.self,handle,&d);
    }
}
static void connected(void *ctx,uint32_t request,Conn conn,xiaotai_rtc_end_t reason,int detail)
{
    (void)ctx;
    if (link.draining) return;
    Route *r=&link.route;
    if (!request || request!=r->pending || !r->generation || r->closing || r->failed) {
        if (conn && !find(conn)) {
            int d=0;
            (void)link.ops->disconnect(link.self,conn,&d);
        }
        return;
    }
    r->pending=0;
    if (reason!=XIAOTAI_RTC_END_NONE || !conn) { failed(detail); return; }
    Peer *p=reserve(conn);
    if (!p) {
        if (!find(conn)) (void)link.ops->disconnect(link.self,conn,&detail);
        failed(-ENOSPC);
        return;
    }
    p->generation=r->generation;
    if (r->kind==XT_W_CALL && subscribe(p,false)) { failed(-EIO); return; }
    if (r->kind!=XT_W_WECHAT && !r->defer_ai_start && control(p,XT_WC_START,NULL)) { failed(-EIO); return; }
    if (r->kind==XT_W_CALL) ready(p);
}
static void ended(void *ctx,Conn h,xiaotai_rtc_end_t reason,int detail)
{
    (void)ctx; (void)reason;
    Peer *p=find(h);
    if (!p) return;
    if (owned(p) && link.route.kind!=XT_W_VIEW) failed(detail);
    disconnect_peer(p);
}
static void closed(void *ctx,Conn h)
{
    (void)ctx;
    Peer *p=find(h);
    if (!p) return;
    bool active=owned(p);
    *p=(Peer){0};
    if (!active) return;
    if (link.route.closing) release_if_closed();
    else if (!another_peer()) failed(-ECONNRESET);
    else signal_event(XT_LE_SUBSCRIPTION,0,0);
}
static void system_event(void *ctx,xiaotai_rtc_system_t state,int detail)
{
    (void)ctx;
    if (state==XIAOTAI_RTC_SYSTEM_STARTED) {
        if (link.draining || link.stopped) return;
        link.online=!detail;
        signal_event(detail?XT_LE_FAILED:XT_LE_ONLINE,detail,0);
    } else if (state==XIAOTAI_RTC_SYSTEM_STOPPED) {
        link.stopped=true;
        link.online=false;
    }
}
static void subscription(void *ctx,Conn h,xiaotai_rtc_media_t media,uint8_t stream,bool remote,bool on)
{
    (void)ctx;
    /* A local receive request never authorizes a transmit stream. */
    if (!remote) return;
    Peer *p=find(h);
    if (!p || p->closing) return;
    /* Inbound P2P subscriptions may precede adoption. Never interpret
     * those as subscriptions for the current service connection. */
    XtSessionKind kind=owned(p)?link.route.kind:XT_W_CALL;
    if (kind!=XT_W_CALL && kind!=XT_W_VIEW && kind!=XT_W_WECHAT) return;
    if (media==XIAOTAI_RTC_MEDIA_AUDIO && stream==audio_stream(kind)) p->audio=on;
    else if (media==XIAOTAI_RTC_MEDIA_VIDEO && stream==video_stream(kind)) { p->video=on; p->key=true; }
    else return;
    if (owned(p) && p->ready) {
        signal_event(XT_LE_SUBSCRIPTION,0,p->ticket);
        if (p->video && p->key) signal_event(XT_LE_KEY,0,p->ticket);
    }
}
static void request_key(void *ctx,Conn h,uint8_t stream)
{
    (void)ctx;
    Peer *p=find(h);
    if (owned(p) && link.route.video && stream==video_stream(link.route.kind) && p->ready && !p->closing) {
        p->key=true;
        signal_event(XT_LE_KEY,0,p->ticket);
    }
}
static void incoming_frame(void *ctx,Conn h,const xiaotai_rtc_frame_t *f,const uint8_t *data,size_t n)
{
    (void)ctx;
    Peer *p=find(h);
    Route *r=&link.route;
    if (!owned(p) || p->closing || r->failed || r->closing || r->blocked || !f || !data || !n) return;
    if (r->ended || r->defer_ai_start || (!p->ready && r->kind!=XT_W_AI)) return;
    bool video=f->media==XIAOTAI_RTC_MEDIA_VIDEO;
    bool opus=!video && f->codec==XIAOTAI_RTC_AUDIO_OPUS_16K;
    if (video) {
        if (!r->video || f->codec!=XIAOTAI_RTC_VIDEO_MJPEG ||
            (r->kind!=XT_W_WECHAT && r->kind!=XT_W_CALL) || f->stream!=video_stream(r->kind)) return;
    } else {
        if (f->media!=XIAOTAI_RTC_MEDIA_AUDIO || f->key) return;
        if (opus && (!link.terminal_opus || r->kind==XT_W_WECHAT)) return;
        if (f->stream!=(r->kind==XT_W_VIEW?14:audio_stream(r->kind))) return;
        if ((r->kind==XT_W_AI || r->kind==XT_W_ROOM) && !opus) return;
    }
    if (!video && !opus && f->codec!=XIAOTAI_RTC_AUDIO_PCMA_8K) return;
    const xiaotai_media_frame_t frame={
        .format=video?XIAOTAI_FRAME_MJPEG:opus?XIAOTAI_FRAME_OPUS_16K:XIAOTAI_FRAME_PCMA,
        .data=data,.size=n,.timestamp_ms=f->timestamp_ms,.key=video
    };
    if (r->kind!=XT_W_AI) {
        /* A live endpoint may be busy or already closing. Retrying those
         * packets would reintroduce latency. Surface a processing fault. */
        if (xiaotai_media_submit(p->generation,&frame)==XIAOTAI_FRAME_FAILED) failed(-EIO);
        return;
    }
    /* Only a confirmed peer with no older packet may take the fast path. */
    if (p->ready && !r->awaiting_cut && !link.prefix.count) {
        xiaotai_frame_result_t result=xiaotai_media_submit(p->generation,&frame);
        if (result==XIAOTAI_FRAME_FAILED) failed(-EIO);
        if (result==XIAOTAI_FRAME_OK) link.prefix.admitted=true;
        /* Once the turn is playing, AGAIN is a counted media rejection.
         * Do not build a second queue or start a negotiation timer. */
        if (result!=XIAOTAI_FRAME_AGAIN || link.prefix.admitted) return;
    }
    int rc=prefix_hold(&link.prefix,p->generation,p->ticket,&frame,now_ms());
    if (rc && rc!=-ENOBUFS) failed(rc);
}
static void emit_pending_end(const Peer *p)
{
    Route *r=&link.route;
    if (!r->pending_end || r->closing || r->failed) return;
    deliver(&(XtLinkEvent){.epoch=link.epoch,.generation=p->generation,.ticket=p->ticket,
        .type=XT_LE_MESSAGE,.round=r->round,.wire={.type=r->pending_end}});
    r->pending_end=XT_W_INVALID;
}
static void retry_prefix(void)
{
    AiPrefix *q=&link.prefix;
    if (!q->count) return;
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
        const Peer *p=&link.peers[i];
        if (!owned(p) || p->closing || p->ticket!=q->ticket || p->generation!=q->generation) continue;
        int rc=prefix_drain(q,p->ready && !link.route.awaiting_cut,now_ms());
        if (rc) failed(rc);
        else if (!q->count) emit_pending_end(p);
        return;
    }
    prefix_clear(q);
}
static const xiaotai_rtc_upcalls_t callbacks={
    .on_system=system_event,.on_connected=connected,.on_ended=ended,.on_closed=closed,
    .on_inbound=inbound,.on_subscription=subscription,.on_frame=incoming_frame,
    .on_command=command,.on_key_request=request_key
};

/* Runs synchronously on the transport owner. No borrowed bytes escape the
 * sink, even when a peer disconnects or a second peer rejects an IDR. */
static xiaotai_frame_result_t send_frame(uint64_t generation,const xiaotai_media_frame_t *f)
{
    const Route *r=&link.route;
    if (!generation || generation!=r->generation || r->closing || r->failed) return XIAOTAI_FRAME_INACTIVE;
    if (!f || !f->data || !f->size) return XIAOTAI_FRAME_INVALID;
    const bool video=f->format==XIAOTAI_FRAME_H264;
    const bool opus=f->format==XIAOTAI_FRAME_OPUS_16K;
    if (!video && (opus!=(r->kind==XT_W_AI) || (opus && !link.terminal_opus))) return XIAOTAI_FRAME_INVALID;
    if (!video && ((!opus && (f->format!=XIAOTAI_FRAME_PCMA || f->size!=XIAOTAI_PCMA_UP_BYTES)) || f->key))
        return XIAOTAI_FRAME_INVALID;
    const xiaotai_rtc_frame_t desc={.media=video?XIAOTAI_RTC_MEDIA_VIDEO:XIAOTAI_RTC_MEDIA_AUDIO,
        .key=f->key,.timestamp_ms=f->timestamp_ms,
        .stream=video?video_stream(r->kind):audio_stream(r->kind),
        .codec=video?XIAOTAI_RTC_VIDEO_H264:opus?XIAOTAI_RTC_AUDIO_OPUS_16K:XIAOTAI_RTC_AUDIO_PCMA_8K};
    bool sent=false,transient=false,fault=false,need_key=false;
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
        Peer *p=&link.peers[i];
        if (!owned(p) || !p->ready || p->closing || !(video?p->video:p->audio)) continue;
        if (video && p->key && !f->key) continue;
        int detail=0;
        int rc=link.ops->send(link.self,p->handle,&desc,f->data,f->size,&detail);
        unsigned *failures=video?&p->video_failures:&p->audio_failures;
        if (!rc) {
            sent=true;
            *failures=0;
            if (video) p->key=false;
            continue;
        }
        if (video) p->key=need_key=true;
        /* A congested transport retires this frame without changing the
         * hard-error streak of either lane. Audio still gets its budget. */
        if (rc==XIAOTAI_ERR_BUSY || rc==XIAOTAI_ERR_TIMEOUT) { transient=true; continue; }
        fault=true;
        if (rc==XIAOTAI_ERR_INVALID_STATE || ++*failures>=3) disconnect_peer(p);
    }
    /* On a total loss the media source automatically requests a key.
     * Partial delivery still needs a fresh key for the lagging viewer. */
    if (sent && need_key) signal_event(XT_LE_KEY,0,0);
    if (sent) return XIAOTAI_FRAME_OK;
    if (fault && !another_peer()) failed(-ECONNRESET);
    return transient && !fault?XIAOTAI_FRAME_AGAIN:XIAOTAI_FRAME_FAILED;
}

static void publish(bool video)
{
    const Route *r=&link.route;
    if (!r->generation || r->closing || r->failed || r->ended) return;
    bool wanted=false;
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
        Peer *p=&link.peers[i];
        if (owned(p) && p->ready && !p->closing && (video?p->video:p->audio)) wanted=true;
    }
    if (!wanted) return;
    (void)xiaotai_media_take(r->generation,video?XIAOTAI_FRAME_VIDEO:XIAOTAI_FRAME_AUDIO,send_frame);
}

static void service_worker(void *arg)
{
    (void)arg;
    Service request;
    while (!atomic_load(&link.stop_service)) {
        if (!xiaotai_queue_receive(&link.services,&request,50)) continue;
        /* Keep service credentials out of both queues. The worker consumes
         * the invitation once and only borrows the backend until logout. */
        XtTransportSecret auth;
        char body[4096];
        int detail=0;
        int rc=xt_access_take(request.epoch,request.invite.access,XT_W_WECHAT,request.invite.room,&auth);
        if (!rc && xt_wire_reject(&request.invite,&auth,request.reason,body,sizeof body)<0) rc=-EINVAL;
        if (!rc) rc=link.ops->reject_service(link.self,body,auth.token,request.reason,&detail);
        xt_secret_clear(&auth);
        volatile char *p=body;
        for (size_t i=0;i<sizeof body;++i) p[i]=0;
        if (rc) deliver(&(XtLinkEvent){.type=XT_LE_SERVICE_ERROR,.epoch=request.epoch,.error=rc});
        memset(&request,0,sizeof(request));
    }
}
/* All downcalls and upcalls run on the pump. A timed-out stop closes the
 * logical media route, but the backend, callback table and video pool remain
 * live. Only a confirmed STOPPED, outside poll(), permits uninit and reuse. */
static void finish_stop(void)
{
    if (!link.stopped) return;
    link.ops->uninit(link.self);
    link.initialized=link.online=link.stopped=link.draining=false;
    link.retry_stop=0;
    memset(link.peers,0,sizeof(link.peers));
    link.route=(Route){0};
    memset(link.device,0,sizeof(link.device));
}
static int request_stop(void)
{
    int detail=0;
    int rc=link.ops->stop(link.self,&detail);
    /* Only a rejected request can be retried. */
    link.retry_stop=rc?now_ms()+250:0;
    return rc;
}
static int logout(void)
{
    if (!link.initialized) return 0;
    if (link.draining) return -EBUSY;
    link.draining=true;
    link.online=false;
    link.route.closing=true;
    prefix_clear(&link.prefix);
    atomic_store(&link.stop_service,true);
    xt_worker_join(&link.service);
    xiaotai_queue_reset(&link.services);
    if (!link.stopped) {
        int rc=request_stop();
        if (rc && !link.stopped) return rc;
        int64_t end=now_ms()+2500;
        while (!link.stopped && now_ms()<end) {
            link.ops->poll(link.self);
            if (!link.stopped) xiaotai_delay_ms(5);
        }
    }
    if (!link.stopped) return -ETIMEDOUT;
    finish_stop();
    return 0;
}
static void login(const XtLinkJob *j)
{
    int error=logout();
    if (error) {
        deliver(&(XtLinkEvent){.type=XT_LE_FAILED,.epoch=j->epoch,.error=error});
        return;
    }
    link.epoch=j->epoch;
    XtTransportSecret auth;
    if (xt_access_take(j->epoch,j->access,XT_W_NONE,"",&auth)) {
        signal_event(XT_LE_FAILED,-ESTALE,0);
        return;
    }
    /* Only this attempt borrows the board's registered identifier. Never
     * keep it across a logout, retry or failed read. */
    char registered[65]={0};
    int detail=0, rc=0;
    if (link.registration.read) {
        rc=link.registration.read(link.registration.context,registered,sizeof registered);
        if (!rc && !memchr(registered,0,sizeof registered)) rc=-EOVERFLOW;
    }
    if (!rc) {
        xiaotai_rtc_start_t start={.device_id=auth.identity.device_id,
            .device_secret=auth.identity.device_key,.endpoint=auth.endpoint,
            .links=XIAOTAI_RTC_LINKS_MAX,.client_id=registered[0]?registered:NULL};
        rc=link.ops->start(link.self,&start,&callbacks,&detail);
        if (!rc) memcpy(link.device,auth.identity.device_id,sizeof(link.device));
    }
    volatile char *p=registered;
    for (size_t i=0;i<sizeof registered;++i) p[i]=0;
    xt_secret_clear(&auth);
    if (rc) { signal_event(XT_LE_FAILED,detail?detail:rc,0); return; }
    link.initialized=true;
    atomic_store(&link.stop_service,false);
    if (link.ops->reject_service && xt_worker_start(&link.service,service_worker,NULL,256*1024,XT_WORKER_NORMAL))
        signal_event(XT_LE_SERVICE_ERROR,-ENOMEM,0);
}
static void routing(const XtLinkJob *j)
{
    prefix_clear(&link.prefix);
    link.route=(Route){.generation=j->generation,.kind=j->kind,.video=j->video};
    snprintf(link.route.request,sizeof(link.route.request),"%u",j->generation);
    memcpy(link.route.room,j->room,sizeof(j->room));
}
static void adopt(const XtLinkJob *j)
{
    Peer *p=NULL;
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
        Peer *candidate=&link.peers[i];
        if (candidate->handle && candidate->ticket==j->ticket) p=candidate;
    }
    if (!p || p->closing || p->generation) {
        if (j->op==XT_LINK_ADOPT && !link.route.generation)
            deliver(&(XtLinkEvent){.type=XT_LE_FAILED,.epoch=j->epoch,.generation=j->generation,.error=-ESTALE});
        return;
    }
    if (j->op==XT_LINK_REFUSE || !j->generation ||
        (link.route.generation && (link.route.kind!=XT_W_VIEW || j->kind!=XT_W_VIEW ||
          j->generation!=link.route.generation || link.route.closing))) { disconnect_peer(p); return; }
    if (!link.route.generation) routing(j);
    p->generation=j->generation;
    if (j->kind==XT_W_VIEW && p->confirmed) { failed(-EPROTO); return; }
    if (subscribe(p,j->kind==XT_W_VIEW)) { failed(-EIO); return; }
    if (j->kind==XT_W_VIEW) ready(p);
    else if (p->confirmed) command(NULL,p->handle,0x2000,(uint8_t *)p->confirmation,p->confirmation_size);
}
static void process(const XtLinkJob *j)
{
    if (j->op==XT_LINK_LOGIN) { login(j); return; }
    if (j->op==XT_LINK_LOGOUT) {
        int error=link.draining?0:logout();
        link.epoch=j->epoch;
        deliver(&(XtLinkEvent){.type=XT_LE_OFFLINE,.epoch=j->epoch,.error=error});
        return;
    }
    if (j->epoch!=link.epoch) return;
    if (link.draining) {
        deliver(&(XtLinkEvent){.type=XT_LE_OFFLINE,.epoch=j->epoch,.error=-EBUSY});
        return;
    }
    Route *r=&link.route;
    if (j->op==XT_LINK_CLOSE) {
        if (r->generation!=j->generation) {
            deliver(&(XtLinkEvent){.type=XT_LE_RELEASED,.generation=j->generation,.epoch=j->epoch});
            return;
        }
        if (r->closing) return;
        prefix_clear(&link.prefix);
        r->closing=true;
        r->pending=0;
        r->close_deadline=now_ms()+2800;
        for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
            Peer *p=&link.peers[i];
            if (!owned(p)) continue;
            if (!j->remote && !r->defer_ai_start && !p->closing && r->kind!=XT_W_CALL && r->kind!=XT_W_VIEW)
                (void)control(p,XT_WC_STOP,NULL);
            disconnect_peer(p);
        }
        release_if_closed();
        return;
    }
    if (!link.online) {
        deliver(&(XtLinkEvent){.type=XT_LE_FAILED,.epoch=j->epoch,.generation=j->generation,.error=-ENOTCONN});
        return;
    }
    if (j->op==XT_LINK_ROUND_APPLIED) {
        if (r->kind==XT_W_AI && r->generation==j->generation && r->round==j->round)
            r->awaiting_cut=false;
        return;
    }
    if (j->op==XT_LINK_REJECT) {
        Service request={.epoch=j->epoch,.invite=j->invite,.reason=j->reason};
        if (!link.service || !xiaotai_queue_send(&link.services,&request,0)) signal_event(XT_LE_SERVICE_ERROR,-EIO,0);
    } else if (j->op==XT_LINK_OPEN) {
        if (r->generation || !j->generation) {
            deliver(&(XtLinkEvent){.type=XT_LE_FAILED,.epoch=j->epoch,.generation=j->generation,.error=-EBUSY});
            return;
        }
        XtTransportSecret auth;
        if (xt_access_take(j->epoch,j->access,j->kind,j->room,&auth)) {
            deliver(&(XtLinkEvent){.type=XT_LE_FAILED,.epoch=j->epoch,.generation=j->generation,.error=-ESTALE});
            return;
        }
        routing(j);
        r->defer_ai_start=j->kind==XT_W_AI && j->defer_ai_start;
        memcpy(r->role,auth.role,sizeof(r->role));
        int detail=0;
        r->pending=next_id(&link.dials);
        int rc=j->kind==XT_W_CALL ? link.ops->connect(link.self,auth.peer,auth.token,r->pending,&detail) :
            link.ops->connect_service(link.self,auth.peer,auth.token,r->pending,&detail);
        xt_secret_clear(&auth);
        if (rc) { r->pending=0; failed(detail?detail:rc); }
    } else if (j->op==XT_LINK_ADOPT || j->op==XT_LINK_REFUSE) adopt(j);
    else if (j->op==XT_LINK_CONTROL && j->generation==r->generation && !r->closing) {
        if (r->failed) return;
        if (r->kind==XT_W_AI && j->action==XT_WC_START) {
            if (!r->defer_ai_start) return;
            r->defer_ai_start=false;
            /* If dialing is still pending, connected() will issue START.
             * Otherwise this is the only place that can release it. */
            if (r->pending) return;
            for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
                Peer *p=&link.peers[i];
                if (!owned(p) || p->closing) continue;
                if (control(p,XT_WC_START,NULL)) failed(-EIO);
                return;
            }
            failed(-ENOTCONN);
            return;
        }
        XtSessionMessage reply={.number_id=j->number_id,.video=j->video};
        memcpy(reply.request,j->request,sizeof(reply.request));
        memcpy(reply.target,j->target,sizeof(reply.target));
        memcpy(reply.source,j->source,sizeof(reply.source));
        if (j->action==XT_WC_INTERRUPT) {
            if (r->ended) return;
            prefix_clear(&link.prefix);
            r->pending_end=XT_W_INVALID;
            r->blocked=true;
            r->awaiting_cut=false; /* Local playout was cut before submission. */
            ++r->round;
        }
        bool sent=false;
        for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
            Peer *p=&link.peers[i];
            if (!owned(p) || !p->ready || p->closing) continue;
            if (control(p,j->action,&reply)) { failed(-EIO); return; }
            sent=true;
        }
        if (j->action==XT_WC_INTERRUPT && !sent) { failed(-ENOTCONN); return; }
        /* Successful submission to the SDK, not a receipt from the peer. */
        if (j->action==XT_WC_DIAL_OK) {
            if (!sent) { failed(-ENOTCONN); return; }
            XtLinkEvent done={.epoch=j->epoch,.generation=j->generation,.type=XT_LE_DIAL_REPLY_SENT};
            memcpy(done.wire.request,j->request,sizeof(done.wire.request));
            deliver(&done);
        }
    }
}
static void deadlines(void)
{
    int64_t now=now_ms();
    bool reset=link.stopped || (link.route.closing && now>=link.route.close_deadline);
    for (unsigned i=0;i<XIAOTAI_RTC_LINKS_MAX;++i) {
        Peer *p=&link.peers[i];
        if (!p->handle || !p->deadline || p->deadline>now) continue;
        if (p->closing) reset=true;
        else if (owned(p)) { failed(-ETIMEDOUT); disconnect_peer(p); }
        else disconnect_peer(p);
    }
    if (reset) {
        uint32_t generation=link.route.generation;
        int error=logout();
        if (!error && generation) deliver(&(XtLinkEvent){.type=XT_LE_RELEASED,.epoch=link.epoch,.generation=generation});
        signal_event(XT_LE_OFFLINE,error?error:-ETIMEDOUT,0);
    }
}
static void owner(void *arg)
{
    (void)arg;
    XtLinkJob job;
    while (!atomic_load(&link.quit)) {
        if (xiaotai_queue_receive(&link.jobs,&job,link.initialized && !link.draining?2:50)) {
            process(&job);
            memset(&job,0,sizeof(job));
        }
        if (link.initialized) {
            link.ops->poll(link.self);
            if (link.draining) {
                if (!link.stopped && link.retry_stop && now_ms()>=link.retry_stop) (void)request_stop();
                finish_stop();
                continue;
            }
            deadlines();
            retry_prefix();
            publish(false);
            publish(true);
        }
    }
    if (!link.draining) (void)logout();
}
int xt_link_start(const XtLinkConfig *config)
{
    if (!config || link.worker) return -EINVAL;
    if (link.initialized) return -EBUSY; /* Unconfirmed shutdown: process restart required. */
    const xiaotai_rtc_backend_ops_t *ops=config->backend.ops;
    if (!ops || !ops->start || !ops->uninit || !ops->stop || !ops->poll || !ops->connect ||
        !ops->connect_service || !ops->disconnect || !ops->command || !ops->send) return -EINVAL;
    const xiaotai_rtc_caps_t *caps=ops->caps?ops->caps(config->backend.self):NULL;
    link.terminal_opus=caps && caps->terminal_opus_16k;
    link.ops=ops;
    link.self=config->backend.self;
    atomic_store(&link.quit,false);
    atomic_store(&link.overflow,0);
    int rc=xiaotai_queue_init(&link.jobs,10,sizeof(XtLinkJob),XIAOTAI_MEM_BULK);
    if (rc) return rc;
    rc=xiaotai_queue_init(&link.events,12,sizeof(XtLinkEvent),XIAOTAI_MEM_BULK);
    if (!rc) {
        rc=xiaotai_queue_init(&link.services,4,sizeof(Service),XIAOTAI_MEM_BULK);
        if (!rc) {
            link.registration=config->registration;
            rc=xt_worker_start(&link.worker,owner,NULL,512*1024,XT_WORKER_HIGH);
            if (!rc) return 0;
            link.registration=(xiaotai_registration_source_t){0};
            xiaotai_queue_deinit(&link.services);
        }
        xiaotai_queue_deinit(&link.events);
    }
    xiaotai_queue_deinit(&link.jobs);
    return rc;
}
int xt_link_submit(const XtLinkJob *j)
{
    if (!j || !j->epoch || !link.worker) return -EINVAL;
    if (j->op==XT_LINK_OPEN && (j->kind==XT_W_AI || j->kind==XT_W_ROOM) && !link.terminal_opus)
        return -ENOTSUP;
    if (j->op!=XT_LINK_CLOSE && j->op!=XT_LINK_LOGOUT && xiaotai_queue_count(&link.jobs)>=8) return -EBUSY;
    return xiaotai_queue_send(&link.jobs,j,0)?0:-EBUSY;
}
bool xt_link_next(XtLinkEvent *out)
{
    if (!out || !link.worker) return false;
    uint32_t overflow=atomic_exchange(&link.overflow,0);
    if (overflow) {
        *out=(XtLinkEvent){.type=XT_LE_FAILED,.epoch=overflow,.error=-ENOBUFS};
        return true;
    }
    return xiaotai_queue_receive(&link.events,out,0);
}
int xt_link_stop(void)
{
    if (!link.worker) return link.initialized?-ETIMEDOUT:0;
    atomic_store(&link.quit,true);
    xt_worker_join(&link.worker);
    link.registration=(xiaotai_registration_source_t){0};
    if (link.initialized) return -ETIMEDOUT; /* Keep callback storage through process exit. */
    xiaotai_queue_deinit(&link.services);
    xiaotai_queue_deinit(&link.events);
    xiaotai_queue_deinit(&link.jobs);
    return 0;
}
