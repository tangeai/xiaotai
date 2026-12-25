// SPDX-License-Identifier: MIT
/* Black-box link tests. The fake emits only from poll, just like the backend. */
#include "terminal_link.h"
#include "xiaotai/media_frame.h"
#include "access_store.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <assert.h>
#include <errno.h>

static const char *expected_client;
static int registration_step;
static int registration(const void *source,char *id,size_t cap)
{
    assert(source==&registration_step && cap==65);
    assert(!id[0]);
    switch (registration_step) {
    case 1: strcpy(id,"registered-station"); return 0;
    case 2: memset(id,'b',cap-1); id[cap-1]=0; return 0;
    case 3: id[0]=0; return 0;
    case 4: memset(id,'x',cap); return 0;
    default: return -EIO;
    }
}

static xiaotai_rtc_upcalls_t up;
static atomic_int next,connected,dials,commands,closed,frames,tx,available,requests;
static uint32_t pending;
static xiaotai_rtc_conn_t closing;
static atomic_int wx_audio,wx_video,wx_rx_audio,wx_rx_video,wx_tx_audio,wx_tx_video;
static atomic_int wx_packet,wx_result,wx_send_rc;
static atomic_bool wx_ack;
static xiaotai_rtc_caps_t caps={.name="fixture",.services=true,.video=true};
static const xiaotai_rtc_caps_t *cap(void *ctx) { (void)ctx; return &caps; }
static int start(void *ctx,const xiaotai_rtc_start_t *s,const xiaotai_rtc_upcalls_t *cb,int *detail)
{
    (void)ctx; (void)detail;
    assert(s->device_id && s->links==4);
    if (expected_client) assert(s->client_id && !strcmp(s->client_id,expected_client));
    else assert(s->client_id==NULL);
    up=*cb;
    atomic_store(&connected,1);
    return 0;
}
static atomic_int stop_calls,uninit_calls;
static atomic_bool hold_stop,deny_stop;
static bool confirmed_stop;
static int stop(void *ctx,int *detail)
{
    (void)ctx; (void)detail;
    ++stop_calls;
    if (deny_stop) return -EIO;
    if (!hold_stop) atomic_store(&connected,-1);
    return 0;
}
static void off(void *ctx)
{
    (void)ctx;
    assert(confirmed_stop);
    confirmed_stop=false;
    ++uninit_calls;
}
static int dial(void *ctx,const char *peer,const char *token,uint32_t n,int *detail)
{
    (void)ctx; (void)detail;
    assert(peer[0] && token[0] && n);
    pending=n;
    ++dials;
    return 0;
}
static int close_link(void *ctx,xiaotai_rtc_conn_t c,int *detail)
{
    (void)ctx;(void)detail;
    closing=c;
    ++closed;
    return 0;
}
static int send(void *ctx,xiaotai_rtc_conn_t c,const xiaotai_rtc_frame_t *f,const uint8_t *data,size_t n,int *d)
{
    (void)ctx;(void)d;
    if (c==71) {
        assert(wx_ack && data && n);
        if (f->media==XIAOTAI_RTC_MEDIA_AUDIO) {
            assert(f->stream==0 && !f->key && f->codec==XIAOTAI_RTC_AUDIO_PCMA_8K);
            ++wx_tx_audio;
        } else {
            assert(f->stream==1 && f->key && f->codec==XIAOTAI_RTC_VIDEO_H264);
            ++wx_tx_video;
        }
        return wx_send_rc;
    }
    assert(c==99 && f->stream==1 && data[0]==3 && n==1);
    assert(f->media==XIAOTAI_RTC_MEDIA_AUDIO && f->codec==XIAOTAI_RTC_AUDIO_OPUS_16K && f->timestamp_ms==39);
    ++tx;
    return 0;
}
static int cmd(void *ctx,xiaotai_rtc_conn_t c,uint32_t word,const uint8_t *data,size_t n,int *d)
{
    (void)ctx;(void)d;
    assert(c==99 && word==0x2100 && data && n);
    ++commands;
    return 0;
}
static int sub(void *ctx,xiaotai_rtc_conn_t c,uint8_t stream,bool on,int *d)
{
    (void)ctx;(void)d;
    if (c==71) {
        assert(wx_ack && stream==0 && on);
        ++wx_audio;
    }
    return 0;
}
static int sub_video(void *ctx,xiaotai_rtc_conn_t c,uint8_t stream,bool on,int *d)
{
    (void)ctx;(void)d;
    if (c==71) {
        assert(wx_ack && stream==1 && on);
        ++wx_video;
    }
    return 0;
}
static int service(void *ctx,const char *body,const char *token,uint8_t reason,int *detail)
{
    (void)ctx;(void)detail;
    assert(!strcmp(token,"t") && reason==XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED &&
           strstr(body,"wx_session_token") && strstr(body,"\"hangup_reason\":7"));
    ++requests;
    return 0;
}
static atomic_int tries,polls;
static atomic_bool stalled,waiting_for_start,prefix_sent;
static void incoming(xiaotai_rtc_conn_t conn,uint8_t id)
{
    uint8_t data[]={id};
    xiaotai_rtc_frame_t f={.stream=1,.media=XIAOTAI_RTC_MEDIA_AUDIO,.codec=XIAOTAI_RTC_AUDIO_OPUS_16K};
    f.timestamp_ms=125+id;
    up.on_frame(up.ctx,conn,&f,data,1);
    data[0]=0; /* The backend immediately recycles its packet. */
}
static unsigned pump(void *arg)
{
    (void)arg;
    ++polls;
    int system=atomic_exchange(&connected,0);
    if (system<0) confirmed_stop=true;
    if (system) up.on_system(up.ctx,system>0 ? XIAOTAI_RTC_SYSTEM_STARTED : XIAOTAI_RTC_SYSTEM_STOPPED,0);
    if (closing) {
        xiaotai_rtc_conn_t c=closing; closing=0;
        up.on_closed(up.ctx,c);
    }
    int action=atomic_exchange(&next,0);
    if (action==1) {
        up.on_connected(up.ctx,pending,99,XIAOTAI_RTC_END_NONE,0);
        incoming(99,0); /* No start_session yet. */
        waiting_for_start=true;
    } else if (action==12) {
        incoming(99,4);
        incoming(99,5);
        prefix_sent=true;
    } else if (action==13) {
        up.on_connected(up.ctx,pending,99,XIAOTAI_RTC_END_NONE,0);
    } else if (action==2) {
        const char *reply="{\"jsonrpc\":\"2.0\",\"id\":\"9\",\"result\":{\"session_id\":\"s\","
            "\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1},"
            "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}";
        up.on_command(up.ctx,99,0x2100,(const uint8_t *)reply,strlen(reply));
        const char *caption="{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":{"
            "\"session_id\":\"s\",\"caption_type\":1,\"mode\":1,\"seq_num\":42,"
            "\"utterance_id\":9,\"is_final\":false,\"text\":\"欸，诶\\ud83d\\ude0a\"}}";
        up.on_command(up.ctx,99,0x2100,(const uint8_t *)caption,strlen(caption));
        incoming(98,0);
        incoming(99,6);
    } else if (action==3) {
        up.on_inbound(up.ctx,12);
        up.on_subscription(up.ctx,12,XIAOTAI_RTC_MEDIA_VIDEO,11,true,true);
    } else if (action==4) {
        const char *bad="{\"room_id\":\"wrong\"}";
        up.on_command(up.ctx,12,0x2000,(const uint8_t *)bad,strlen(bad));
    } else if (action==5) {
        up.on_connected(up.ctx,pending,43,XIAOTAI_RTC_END_NONE,0);
        incoming(43,0);
    } else if (action==6) {
        up.on_inbound(up.ctx,14);
        up.on_subscription(up.ctx,14,XIAOTAI_RTC_MEDIA_VIDEO,11,false,true);
    } else if (action==7) {
        up.on_subscription(up.ctx,14,XIAOTAI_RTC_MEDIA_AUDIO,10,false,true);
        up.on_subscription(up.ctx,14,XIAOTAI_RTC_MEDIA_VIDEO,11,true,true);
    } else if (action==8) {
        up.on_subscription(up.ctx,14,XIAOTAI_RTC_MEDIA_VIDEO,11,true,false);
    } else if (action==9) {
        incoming(99,7);
    } else if (action==10) {
        const char *round="{\"jsonrpc\":\"2.0\",\"method\":\"round_start\",\"params\":{\"session_id\":\"s\"}}";
        incoming(99,0); /* Still blocked. */
        up.on_command(up.ctx,99,0x2100,(const uint8_t *)round,strlen(round));
        incoming(99,7);
    } else if (action==11) {
        incoming(99,9);
    } else if (action==16) {
        wx_ack=false;
        up.on_connected(up.ctx,pending,71,XIAOTAI_RTC_END_NONE,0);
        wx_ack=true;
        up.on_command(up.ctx,71,0x2000,NULL,0);
        up.on_command(up.ctx,71,0x2000,NULL,0); /* confirmation can repeat */
    } else if (action==17) {
        const uint8_t data[]={1};
        xiaotai_rtc_frame_t f={.media=XIAOTAI_RTC_MEDIA_AUDIO,.codec=XIAOTAI_RTC_AUDIO_PCMA_8K};
        up.on_frame(up.ctx,71,&f,data,1);
        f.stream=10;
        up.on_frame(up.ctx,71,&f,data,1);
        f=(xiaotai_rtc_frame_t){.media=XIAOTAI_RTC_MEDIA_VIDEO,.codec=XIAOTAI_RTC_VIDEO_MJPEG,.stream=1,.key=true};
        up.on_frame(up.ctx,71,&f,data,1);
        f.stream=11;
        up.on_frame(up.ctx,71,&f,data,1);
        up.on_key_request(up.ctx,71,11);
        up.on_key_request(up.ctx,71,1);
    } else if (action==14 || action==15) {
        const char *cut="{\"jsonrpc\":\"2.0\",\"method\":\"interrupt\",\"params\":{\"session_id\":\"s\"}}";
        const char *round="{\"jsonrpc\":\"2.0\",\"method\":\"round_start\",\"params\":{\"session_id\":\"s\"}}";
        up.on_command(up.ctx,99,0x2100,(const uint8_t *)cut,strlen(cut));
        incoming(99,0);
        up.on_command(up.ctx,99,0x2100,(const uint8_t *)round,strlen(round));
        incoming(99,action==14?8:9);
        if (action==15) {
            const char *end="{\"jsonrpc\":\"2.0\",\"method\":\"end_session\",\"params\":{\"session_id\":\"s\"}}";
            up.on_command(up.ctx,99,0x2100,(const uint8_t *)end,strlen(end));
        }
    }
    return 0;
}
xiaotai_frame_result_t xiaotai_media_take(uint64_t generation,xiaotai_frame_kind_t kind,xiaotai_frame_sink_t sink)
{
    static const uint8_t bytes[]={3};
    if (generation==17 && wx_packet==(kind==XIAOTAI_FRAME_VIDEO?2:1)) {
        static const uint8_t data[XIAOTAI_PCMA_UP_BYTES]={1};
        bool video=kind==XIAOTAI_FRAME_VIDEO;
        xiaotai_media_frame_t packet={.data=data,.size=sizeof data,.key=video,
            .format=video?XIAOTAI_FRAME_H264:XIAOTAI_FRAME_PCMA};
        if (!video) {
            xiaotai_media_frame_t wrong=packet;
            wrong.format=XIAOTAI_FRAME_OPUS_16K;
            assert(sink(generation,&wrong)==XIAOTAI_FRAME_INVALID);
        }
        xiaotai_frame_result_t result=sink(generation,&packet);
        wx_result=result;
        wx_packet=0;
        return result;
    }
    if (kind!=XIAOTAI_FRAME_AUDIO || !available) return XIAOTAI_FRAME_AGAIN;
    assert(generation==9 && sink);
    xiaotai_media_frame_t f={.format=XIAOTAI_FRAME_OPUS_16K,.data=bytes,.size=1,.timestamp_ms=39};
    assert(sink(generation+1,&f)==XIAOTAI_FRAME_INACTIVE);
    static const uint8_t pcma[XIAOTAI_PCMA_UP_BYTES]={0};
    assert(sink(generation,&(xiaotai_media_frame_t){.format=XIAOTAI_FRAME_PCMA,
        .data=pcma,.size=sizeof pcma})==XIAOTAI_FRAME_INVALID);
    assert(sink(generation,&f)==XIAOTAI_FRAME_OK);
    --available;
    return XIAOTAI_FRAME_OK;
}
xiaotai_frame_result_t xiaotai_media_submit(uint64_t generation,const xiaotai_media_frame_t *f)
{
    if (generation==17) {
        if (f->format==XIAOTAI_FRAME_PCMA) ++wx_rx_audio;
        else { assert(f->format==XIAOTAI_FRAME_MJPEG); ++wx_rx_video; }
        return XIAOTAI_FRAME_OK;
    }
    assert(generation==9 && f->format==XIAOTAI_FRAME_OPUS_16K && f->size==1);
    assert(f->data[0]==4+frames && !f->key && f->timestamp_ms==(unsigned)(129+frames));
    ++tries;
    if (stalled) return XIAOTAI_FRAME_AGAIN;
    ++frames;
    return XIAOTAI_FRAME_OK;
}
#define WAIT(condition) do { int64_t end=xiaotai_time_us()+5000000; \
    while (!(condition)) { assert(xiaotai_time_us()<end); xiaotai_delay_ms(5); } } while (0)
static XtLinkEvent event;
static void expect(XtLinkEventType type)
{
    WAIT(xt_link_next(&event));
    if (type!=event.type) fprintf(stderr,"link got %u expected %u detail %d\n",event.type,type,event.error);
    assert(type==event.type && event.epoch==5);
}
static XtLinkJob job;
static void submit(XtLinkOp op) { job.op=op; assert(!xt_link_submit(&job)); }
static void offer(bool video,int rc,int expected)
{
    wx_send_rc=rc;
    wx_packet=video?2:1;
    WAIT(!wx_packet);
    assert(wx_result==expected);
}
static void wechat(XtTransportSecret *auth)
{
    int calls=dials,closes=closed;
    for (int video=0;video<=1;video++) {
        job=(XtLinkJob){.kind=XT_W_WECHAT,.generation=16+video,.epoch=5,.video=video,.remote=true};
        assert(!xt_access_issue(1,5,XT_W_WECHAT,"",auth,&job.access));
        submit(XT_LINK_OPEN);
        ++calls;
        WAIT(dials==calls);
        next=16;
        expect(XT_LE_READY);
        assert(event.audio && event.video==video);
        assert(wx_audio==1+video && wx_video==video);
        if (!video) {
            submit(XT_LINK_CLOSE);
            expect(XT_LE_RELEASED);
            ++closes;
        }
    }
    next=17;
    expect(XT_LE_KEY);
    assert(wx_rx_audio==1 && wx_rx_video==1);
    offer(false,0,XIAOTAI_FRAME_OK);
    offer(true,0,XIAOTAI_FRAME_OK);
    for (int i=0;i<4;i++) offer(true,XIAOTAI_ERR_BUSY,XIAOTAI_FRAME_AGAIN);
    offer(true,XIAOTAI_ERR_TIMEOUT,XIAOTAI_FRAME_AGAIN);
    assert(closed==closes && wx_tx_video==6 && wx_tx_audio==1);
    offer(true,0,XIAOTAI_FRAME_OK);
    for (int i=0;i<3;i++) {
        offer(false,0,XIAOTAI_FRAME_OK);
        offer(true,XIAOTAI_FAIL,XIAOTAI_FRAME_FAILED);
        if (i!=2) assert(closed==closes);
    }
    WAIT(closed==closes+1);
    do { WAIT(xt_link_next(&event)); } while (event.type==XT_LE_KEY);
    assert(event.type==XT_LE_FAILED && event.generation==17);
    submit(XT_LINK_CLOSE);
    expect(XT_LE_RELEASED);
    puts("link: WeChat 0/1 after confirmation, transient pressure and independent send errors passed");
}
int main(void)
{
    static const xiaotai_rtc_backend_ops_t ops={.caps=cap,.start=start,.stop=stop,.uninit=off,.connect=dial,
        .connect_service=dial,.send=send,.disconnect=close_link,.poll=pump,.command=cmd,
        .subscribe_audio=sub,.subscribe_video=sub_video,.reject_service=service};
    assert(!xt_link_start(&(XtLinkConfig){.backend={.ops=&ops}}));
    assert(xt_link_submit(&(XtLinkJob){.op=XT_LINK_OPEN,.kind=XT_W_AI,.epoch=5})==-ENOTSUP);
    assert(xt_link_submit(&(XtLinkJob){.op=XT_LINK_OPEN,.kind=XT_W_ROOM,.epoch=5})==-ENOTSUP);
    assert(!xt_link_stop());
    caps.terminal_opus_16k=true;
    assert(!xt_link_start(&(XtLinkConfig){.backend={.ops=&ops}}));
    job.epoch=5;
    XtTransportSecret auth={.identity={.device_id="d",.device_key="k"},
        .peer="p",.token="t",.role="role",.server="s"};
    assert(!xt_access_issue(1,5,XT_W_NONE,"",&auth,&job.access));
    submit(XT_LINK_LOGIN);
    expect(XT_LE_ONLINE);
    job.generation=9;
    job.kind=XT_W_AI;
    job.defer_ai_start=true;
    assert(!xt_access_issue(1,5,XT_W_AI,"",&auth,&job.access));
    submit(XT_LINK_OPEN);
    WAIT(dials==1);
    next=1;
    WAIT(waiting_for_start);
    assert(!commands && !tries);
    job.action=XT_WC_START;
    job.generation=8;
    submit(XT_LINK_CONTROL);
    xiaotai_delay_ms(30);
    assert(!commands && !tries);
    job.generation=9;
    submit(XT_LINK_CONTROL);
    submit(XT_LINK_CONTROL);
    WAIT(commands==1);
    next=12;
    WAIT(prefix_sent);
    available=1;
    xiaotai_delay_ms(30);
    assert(!tx && !frames && !tries);
    stalled=true;
    next=2;
    expect(XT_LE_READY);
    assert(event.generation==9 && event.audio);
    expect(XT_LE_MESSAGE);
    assert(event.generation==9 && event.wire.type==XT_W_CAPTION && event.wire.speaker==1 && event.wire.append &&
           event.wire.sequence==42 && !strcmp(event.wire.text,"欸，诶😊"));
    WAIT(tries>=2);
    assert(!frames);
    stalled=false;
    /* There are no more callbacks to help drain the greeting. */
    WAIT(frames==3 && tx==1 && !available);
    puts("link: AI pre-ack packets held, then retried in order with owned data");
    job.action=XT_WC_DIAL_OK;
    strcpy(job.request,"dial-1");
    strcpy(job.source,"device");
    strcpy(job.target,"friend");
    submit(XT_LINK_CONTROL);
    expect(XT_LE_DIAL_REPLY_SENT);
    assert(event.generation==9 && !strcmp(event.wire.request,"dial-1") && commands==2);
    job.invite=(XtInvite){.wx=true,.room="r",.app="a",.model="m"};
    assert(!xt_access_issue(1,5,XT_W_WECHAT,"r",&auth,&job.invite.access));
    job.reason=XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED;
    submit(XT_LINK_REJECT);
    WAIT(requests==1);
    int attempts=tries;
    stalled=true;
    next=9;
    WAIT(tries>attempts);
    job.action=XT_WC_INTERRUPT;
    submit(XT_LINK_CONTROL);
    WAIT(commands==3);
    stalled=false;
    next=10;
    expect(XT_LE_MESSAGE);
    assert(event.wire.type==XT_W_BEGIN && event.round==1);
    WAIT(frames==4);
    next=14;
    expect(XT_LE_MESSAGE);
    assert(event.wire.type==XT_W_INTERRUPT && event.round==2);
    expect(XT_LE_MESSAGE);
    assert(event.wire.type==XT_W_BEGIN && event.round==2);
    job.round=1;
    submit(XT_LINK_ROUND_APPLIED);
    xiaotai_delay_ms(25);
    assert(frames==4);
    job.round=2;
    submit(XT_LINK_ROUND_APPLIED);
    WAIT(frames==5);
    attempts=tries;
    stalled=true;
    next=11;
    WAIT(tries>attempts);
    /* Established queue pressure must not become a handshake timeout. */
    xiaotai_delay_ms(1100);
    assert(!xt_link_next(&event));
    assert(tries==attempts+1 && frames==5);
    stalled=false;
    next=15; /* peer cut, start, first audio and end_session in one poll */
    expect(XT_LE_MESSAGE);
    assert(event.wire.type==XT_W_INTERRUPT && event.round==3);
    expect(XT_LE_MESSAGE);
    assert(event.wire.type==XT_W_BEGIN && event.round==3);
    submit(XT_LINK_ROUND_APPLIED); /* stale ACK for the preceding turn */
    xiaotai_delay_ms(25);
    assert(!xt_link_next(&event) && frames==5);
    job.round=3;
    submit(XT_LINK_ROUND_APPLIED);
    expect(XT_LE_MESSAGE);
    assert(event.wire.type==XT_W_ENDED && event.round==3 && frames==6);
    /* Offer microphone audio after end_session, then cross two complete polls. */
    available=1;
    int after_end=polls;
    WAIT(polls>=after_end+2);
    assert(available==1 && tx==1);
    available=0;
    puts("link: overflow is nonfatal and a same-poll end follows the first admitted packet");
    submit(XT_LINK_CLOSE);
    expect(XT_LE_RELEASED);
    assert(closed==1);
    stalled=false;
    /* Reverse the race. START may precede the dial result, but even two
     * START jobs must issue just one request to the current peer. */
    job.generation=13;
    int prior=commands;
    assert(!xt_access_issue(1,5,XT_W_AI,"",&auth,&job.access));
    submit(XT_LINK_OPEN);
    WAIT(dials==2);
    job.action=XT_WC_START;
    submit(XT_LINK_CONTROL);
    submit(XT_LINK_CONTROL);
    xiaotai_delay_ms(40);
    assert(commands==prior);
    next=13;
    WAIT(commands==prior+1);
    submit(XT_LINK_CLOSE);
    expect(XT_LE_RELEASED);
    assert(closed==2);
    puts("link: dial and audio readiness in either order issue one AI start");
    job.generation=10;
    job.kind=XT_W_WECHAT;
    job.defer_ai_start=false;
    assert(!xt_access_issue(1,5,XT_W_WECHAT,"",&auth,&job.access));
    xt_secret_clear(&auth);
    submit(XT_LINK_OPEN);
    WAIT(dials==3);
    submit(XT_LINK_CLOSE);
    expect(XT_LE_RELEASED);
    next=5;
    WAIT(closed==3);
    assert(frames==6);
    puts("link: interrupt and close discard pending AI packets");
    next=3;
    expect(XT_LE_INBOUND);
    job.ticket=event.ticket;
    job.generation=11;
    job.kind=XT_W_CALL;
    strcpy(job.room,"expected");
    job.video=true;
    submit(XT_LINK_ADOPT);
    next=4;
    expect(XT_LE_FAILED);
    submit(XT_LINK_CLOSE);
    expect(XT_LE_RELEASED);
    assert(closed==4);

    /* A receive-side acknowledgement does not request our microphone or camera. */
    next=6;
    expect(XT_LE_INBOUND);
    job.ticket=event.ticket;
    job.generation=12;
    job.kind=XT_W_VIEW;
    submit(XT_LINK_ADOPT);
    expect(XT_LE_READY);
    assert(!event.video && !event.audio);
    next=7;
    expect(XT_LE_SUBSCRIPTION);
    assert(event.video && !event.audio);
    expect(XT_LE_KEY);
    next=8;
    expect(XT_LE_SUBSCRIPTION);
    assert(!event.video && !event.audio);
    submit(XT_LINK_CLOSE);
    expect(XT_LE_RELEASED);
    assert(closed==5);
    strcpy(auth.peer,"p");
    strcpy(auth.token,"t");
    wechat(&auth);
    xt_secret_clear(&auth);
    submit(XT_LINK_LOGOUT);
    expect(XT_LE_OFFLINE);
    assert(!xt_link_stop());
    assert(!xt_link_stop());

    /* The registered identifier is optional and per login. Device identity
     * alone must not supply it. Malformed or failed reads fail closed. */
    XtLinkConfig cfg={.backend={.ops=&ops},.registration={&registration_step,registration}};
    assert(!xt_link_start(&cfg));
    char limit[65];
    memset(limit,'b',64);
    limit[64]=0;
    job=(XtLinkJob){.epoch=5};
    strcpy(auth.identity.device_id,"d");
    strcpy(auth.identity.device_key,"k");
    for (registration_step=1;registration_step<=5;++registration_step) {
        expected_client=registration_step==1?"registered-station":registration_step==2?limit:NULL;
        assert(!xt_access_issue(1,5,XT_W_NONE,"",&auth,&job.access));
        submit(XT_LINK_LOGIN);
        if (registration_step<4) expect(XT_LE_ONLINE);
        else {
            expect(XT_LE_FAILED);
            assert(event.error==(registration_step==4?-EOVERFLOW:-EIO));
        }
        submit(XT_LINK_LOGOUT);
        expect(XT_LE_OFFLINE);
    }
    registration_step=3;
    for (int rejected=0; rejected<=1; ++rejected) {
        assert(!xt_access_issue(1,5,XT_W_NONE,"",&auth,&job.access));
        submit(XT_LINK_LOGIN);
        expect(XT_LE_ONLINE);
        int releases=uninit_calls, requests=stop_calls;
        hold_stop=true;
        deny_stop=rejected;
        submit(XT_LINK_LOGOUT);
        expect(XT_LE_OFFLINE);
        assert(event.error==(rejected?-EIO:-ETIMEDOUT));
        assert(uninit_calls==releases && stop_calls==requests+1);
        /* A new login and an obsolete STARTED cannot revive the old run. */
        connected=1;
        assert(!xt_access_issue(1,5,XT_W_NONE,"",&auth,&job.access));
        submit(XT_LINK_LOGIN);
        expect(XT_LE_FAILED);
        assert(event.error==-EBUSY && !event.generation);
        assert(uninit_calls==releases);
        deny_stop=false;
        hold_stop=false;
        if (!rejected) connected=-1; /* An accepted stop is never reissued. */
        WAIT(uninit_calls==releases+1);
        assert(stop_calls==requests+1+rejected);
    }
    assert(!xt_access_issue(1,5,XT_W_NONE,"",&auth,&job.access));
    submit(XT_LINK_LOGIN);
    expect(XT_LE_ONLINE);
    xt_secret_clear(&auth);
    int releases=uninit_calls, requests=stop_calls;
    int64_t begin=xiaotai_time_us();
    hold_stop=true;
    assert(xt_link_stop()==-ETIMEDOUT);
    assert(xt_link_stop()==-ETIMEDOUT);
    assert(xiaotai_time_us()-begin<5000000);
    assert(uninit_calls==releases && stop_calls==requests+1);
    assert(xt_link_start(&cfg)==-EBUSY);
    puts("link: stop rejection, delayed STOPPED, quarantine and bounded shutdown passed");
    puts("link: handshake, frame fences, close ack, late dial, wrong room, remote-only subscriptions passed");
}
