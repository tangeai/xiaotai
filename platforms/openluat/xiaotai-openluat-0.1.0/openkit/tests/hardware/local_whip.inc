/* Two independent TiRTC connections. Exchange only offer/answer in memory,
 * then let libTiRTC.a send both directions over the board's own lwIP stack.
 * This file is NEVER part of the online image. */
#include "local_udp.inc"
static tirtc_conn_t volatile ct_left,ct_right;
static volatile int ct_sdp_len,ct_right_rc,ct_error,ct_online,ct_closed;
static volatile unsigned ct_audio_rx,ct_picture_rx,ct_audio_sent,ct_picture_sent,ct_rx_invalid,ct_send_err;
static struct {TIRTCCONNECTCALLBACK cb;void *arg;} ct_pending_cb;
static char ct_answer[8192];
static uint8_t ct_probe_audio[320];
extern void *My_malloc(size_t);
static void ct_answer_cb(const char *s,int n,void *user){
    if(!s||user!=&ct_right_rc||n<=0||n>=(int)sizeof(ct_answer)){
        __atomic_store_n(&ct_sdp_len,-1,__ATOMIC_RELEASE);return;
    }
    memcpy(ct_answer,s,n);ct_answer[n]=0;
    __atomic_store_n(&ct_sdp_len,n,__ATOMIC_RELEASE);
}
static void ct_accept_cb(int err,tirtc_conn_t c,void *user){
    if(user!=&ct_right_rc)return;
    if(!err&&c)ct_right=c;
    ct_right_rc=err?err:c?0:-208;
}
static void ct_dial_cb(int err,tirtc_conn_t c,void *user){
    if(user==ct_pending_cb.arg&&ct_pending_cb.cb){
        if(!err&&c)ct_left=c;
        ct_pending_cb.cb(err,c,user);
    }
}
int __real_tgtrp_connection_whip_create_offer_sdp(tgtrp_connection,void (*)(tgtrp_connection,void *,const char *,int),void *);
int __wrap_tgtrp_connection_whip_create_offer_sdp(tgtrp_connection pc,void (*cb)(tgtrp_connection,void *,const char *,int),void *arg){
    tgtrp_connection_whip_set_candidate_ip(pc,"127.0.0.1");
    return __real_tgtrp_connection_whip_create_offer_sdp(pc,cb,arg);
}
/* The offline SDK transport test pins the service adapter ABI of EC71x
 * v2.6.3. All public SDK calls on either side remain unmodified. */
int __wrap_svc_connect_whip_offer(const char *base,const char *token,const char *id,const char *offer,int olen,
                                  char **answer,int *alen,char **addr,char **auth){
    (void)base;
    if(!ct_active||!token||strcmp(token,"fixture")||!id||strcmp(id,"local")||
       !offer||olen<1||!answer||!alen||!addr||!auth)return -210;
    *answer=*addr=*auth=NULL;*alen=0;
    ct_sdp_len=0;
    CT("offer",olen);
    int rc=TiRtcWhipAccept(offer,olen,"127.0.0.1",ct_answer_cb,ct_accept_cb,(void*)&ct_right_rc);
    CT("accept",rc);
    if(rc)return -211;
    for(unsigned k=0;k<1000&&!__atomic_load_n(&ct_sdp_len,__ATOMIC_ACQUIRE);k++)CT_SLEEP(5);
    int n=__atomic_load_n(&ct_sdp_len,__ATOMIC_ACQUIRE);
    CT("answer",n);
    if(n<1||n>=(int)sizeof(ct_answer))return -212;
    char *p=My_malloc((unsigned)n+1);
    if(!p)return -213;
    memcpy(p,ct_answer,n+1);memset(ct_answer,0,sizeof(ct_answer));*answer=p;*alen=n;
    return 0;
}
static void ct_event(int e,const void *p,int n){
    (void)p;(void)n;
    if(e==TIRTC_EVENT_SYS_STARTED)ct_online=1;
    if(e==TIRTC_EVENT_SYS_STOPPED)ct_online=0;
}
static void ct_down(tirtc_conn_t c){
    if(c&&c==ct_left){ct_left=NULL;ct_closed++;}
    if(c&&c==ct_right){ct_right=NULL;ct_closed++;}
}
static void ct_failure(tirtc_conn_t c,int e){
    if(c&&ct_active&&(c==ct_left||c==ct_right)&&s_phase!=C_CLOSING&&s_phase!=C_IDLE){
        ct_error=e?e:-214;
        if(c==ct_left)connection_error(c,e);
    }
}
static void ct_rec_audio(tirtc_conn_t c,const TIRTCFRAMEINFO *f,void *p){
    if(c&&c==ct_right){
        if(f&&p&&f->stream_id==0&&f->media==TIRTC_AUDIO_ALAW&&(f->length==160||f->length==320)&&!memcmp(p,ct_probe_audio,f->length))
            ct_audio_rx+=f->length/160;
        else ct_rx_invalid++;
    }else if(c&&c==ct_left)audio_received(c,f,p);
}
static volatile uint32_t ct_chart_ok,ct_chart_fail,ct_jpeg_probes,ct_jpeg_broken;
/* The on-board sender emits four alternating diagnostic charts. Check every
 * byte after TiRTC reassembly, including the varying COM padding. A valid
 * SOI/EOI pair alone cannot catch fragments from adjacent frames. */
static bool ct_correct_chart(const uint8_t *b,unsigned len,unsigned seq){
    unsigned ix=seq%4u,n=ct_sizes[ix];
    if(len==n)return memcmp(b,ct_patterns[ix],n)==0;
    if(len<n+4u||b[2]!=255||b[3]!=254)return false;
    unsigned l=len-n-2u;
    if((((unsigned)b[4]<<8)|b[5])!=l)return false;
    for(unsigned i=6;i<4u+l;i++)if(b[i]!=(seq&127u))return false;
    return memcmp(b+4u+l,ct_patterns[ix]+2,n-2u)==0;
}
static void ct_rec_video(tirtc_conn_t c,const TIRTCFRAMEINFO *f,void *p){
    if(c&&c==ct_right){
        const uint8_t *b=p;
        if(f&&b&&f->stream_id==1&&f->media==TIRTC_VIDEO_JPEG&&f->length>=32&&f->length<=49152&&
           b[0]==255&&b[1]==216&&b[f->length-2]==255&&b[f->length-1]==217)
        {
            if(ct_correct_chart(b,f->length,ct_picture_rx))ct_chart_ok++;
            else ct_chart_fail++;
            ct_picture_rx++;
        }
        else ct_rx_invalid++;
    }else if(c&&c==ct_left)video_received(c,f,p);
}
static int ct_sub_audio(tirtc_conn_t c,uint8_t stream){return c==ct_left?subscribe_audio(c,stream):stream==0?0:-1;}
static int ct_sub_video(tirtc_conn_t c,uint8_t stream){return c==ct_left?subscribe_video(c,stream):stream==1?0:-1;}
static void ct_command(tirtc_conn_t c,uint32_t cmd,const void *data,uint32_t n){
    if(c==ct_left)command_received(c,cmd,data,n);
}
static const TIRTCCALLBACKS ct_callbacks={
    .on_event=ct_event,.on_conn_error=ct_failure,.on_disconnected=ct_down,
    .on_audio=ct_rec_audio,.on_video=ct_rec_video,.on_command=ct_command,
    .on_subscribe_audio=ct_sub_audio,.on_subscribe_video=ct_sub_video
};
#include "air_sim.h"
static int ct_setup(void){
    int rc=ct_loop_check();
    xt->report("diag.ct_loop",rc);
    ct_report_net();
    if(rc)return rc;
    uint32_t send=128*1024;
    int count=2,radio=TIRTC_NETCONN_4G,restricted=AIR_TIRTC_RESTRICTED_SIM;
    for(unsigned i=0;i<sizeof(ct_probe_audio);i++)ct_probe_audio[i]=(i&8u)?0x68:0xe8;
    TiRtcLogSetLevel(0);tgtrp_set_log_level(0);
    rc=TiRtcSetOption(TIRTC_OPT_MAX_SEND_BUFFER,&send,sizeof(send));
    if(!rc)rc=TiRtcInit();
    if(rc)return rc;
    rc=TiRtcSetOption(TIRTC_OPT_MAX_CONNECTIONS,&count,sizeof(count));
    if(!rc)rc=TiRtcSetOption(TIRTC_OPT_NETWORK_TYPE,&radio,sizeof(radio));
    if(!rc){
        rc=TiRtcSetOption(TIRTC_OPT_RESTRICTED_NETWORK,&restricted,sizeof(restricted));
        air_report_sim_policy(restricted,rc);
    }
    if(!rc)rc=TiRtcStart(NULL,&ct_callbacks);
    if(!rc&&!ct_online)rc=-215;
    return rc;
}
static void ct_hangup(void){
    tirtc_conn_t l=ct_left,r=ct_right;
    if(l)(void)TiRtcDisconnect(l);
    if(r)(void)TiRtcDisconnect(r);
    for(unsigned i=0;i<400&&(ct_left||ct_right);i++)CT_SLEEP(5);
}
static void ct_net_stats(void){
    ct_report_net();CT("peer_audio",ct_audio_rx);CT("peer_video",ct_picture_rx);
    CT("peer_send_a",ct_audio_sent);CT("peer_send_v",ct_picture_sent);
    CT("rx_invalid",ct_rx_invalid);CT("sdk_error",ct_error);CT("right_rc",ct_right_rc);
    CT("send_err",ct_send_err);CT("closed",ct_closed);
}
int __wrap_demo_tirtc_send_audio(demo_tirtc_owner_e o,uint32_t g,const TIRTCFRAMEINFO *f,const void *d){
    if(!ct_match(o,g)||!ct_left)return -1;
    if(!d||!f||f->media!=TIRTC_AUDIO_ALAW||f->stream_id||f->flags!=TIRTC_AUDIOSAMPLE_8K16B1C||
       (f->length!=160&&f->length!=320)){ct_bad++;return -1;}
    if(ct_aa&&(int32_t)(f->ts-ct_audio_ts)<=0)ct_late++;
    if(ct_aa){
        unsigned diff=f->ts-ct_audio_ts;
        if(diff>ct_gap_a)ct_gap_a=diff;
        if(diff>50u)ct_gap_40++;
    }
    ct_audio_ts=f->ts;
    /* Verify the actual resampler and G.711 encoder, never send mic data. */
    if(memcmp(d,ct_probe_audio,f->length)){ct_source_error++;return -1;}
    ct_alaw+=f->length/160u;
    int rc=TiRtcSendAudioStream(ct_left,f,ct_probe_audio);
    if(rc>0)ct_aa+=f->length/160;else ct_send_err++;
    return rc;
}
int __wrap_demo_tirtc_send_video(demo_tirtc_owner_e o,uint32_t g,const TIRTCFRAMEINFO *f,const void *d){
    const uint8_t *j=d;
    if(!ct_match(o,g)||!ct_left)return -1;
    if(!j||!f||f->media!=TIRTC_VIDEO_JPEG||f->stream_id!=1||!(f->flags&1)||f->length<32||
       f->length>49152||j[0]!=0xff||j[1]!=0xd8){ct_bad++;return -1;}
    if(ct_av&&(int32_t)(f->ts-ct_last_ts)<=0)ct_late++;
    ct_last_ts=f->ts;
    /* Probe the local camera JPEG before substitution. This runs on the
     * sole codec task between inbound frames. Only counters leave RAM. */
    extern int air_ct_probe(const uint8_t *,unsigned,bool);
    if(ct_av%24u==0)ct_jpeg_probes++;
    if(air_ct_probe(j,f->length,ct_av%24u==0))ct_jpeg_broken++;
    /* Use the actual frame size but substitute a lab JPEG and a COM
     * segment. No captured pixels, PCM, SDP or keys are logged. */
    unsigned ix=ct_av%4u,n=ct_sizes[ix],target=f->length>=n+4u?f->length:n;
    /* In the last two video calls impose a consistent bandwidth floor
     * even when a dark scene produces very small JPEGs on the camera. */
    if((ct_trial==3u||ct_trial==4u)&&target<8704u+(ct_av%4u)*384u)
        target=8704u+(ct_av%4u)*384u;
    TIRTCFRAMEINFO frame=*f;
    uint8_t *buf=liot_rtos_malloc(target);
    if(!buf){ct_lost++;return -1;}
    if(target==n)memcpy(buf,ct_patterns[ix],n);
    else{
        unsigned l=target-n-2u;
        buf[0]=255;buf[1]=216;buf[2]=255;buf[3]=254;buf[4]=l>>8;buf[5]=(uint8_t)l;
        memset(buf+6,(int)(ct_av&127),l-2u);
        memcpy(buf+4+l,ct_patterns[ix]+2,n-2u);
    }
    frame.length=target;
    int rc=TiRtcSendVideoStream(ct_left,&frame,buf);
    liot_rtos_free(buf);
    if(rc>0){ct_av++;ct_tx_octets+=target;}else ct_send_err++;
    return rc;
}
int __wrap_demo_tirtc_get_send_buffer_used(demo_tirtc_owner_e o,uint32_t g,size_t *n){
    if(!n||!ct_match(o,g)||!ct_left)return -1;
    *n=TiRtcGetSendBufferUsed(ct_left);
    /* Reproduce the observed used-byte floor without faking any payload,
     * audio callback or link. The underlying sockets still use loopback. */
    if(ct_trial==4u && *n<19501u)*n=19501u;
    return 0;
}
int __wrap_demo_tirtc_subscribe_audio(demo_tirtc_owner_e o,uint32_t g,uint8_t id){
    return ct_match(o,g)&&!id&&ct_left?TiRtcSubscribeAudio(ct_left,id):-1;
}
int __wrap_demo_tirtc_subscribe_video(demo_tirtc_owner_e o,uint32_t g,uint8_t id){
    return ct_match(o,g)&&id==1&&ct_left?TiRtcSubscribeVideo(ct_left,id):-1;
}
int __wrap_demo_tirtc_send_command(demo_tirtc_owner_e o,uint32_t g,uint32_t c,const void *data,uint32_t n){
    return ct_match(o,g)&&data&&n&&ct_left?TiRtcSendCommand(ct_left,c,data,n):-1;
}
int __wrap_demo_tirtc_disconnect(demo_tirtc_owner_e o,uint32_t g){
    if(!ct_match(o,g))return -1;
    if(s_ui.type==TIRTC_CALL_VIDEO)air_ct_mark(18);
    ct_hangup();return 0;
}
int __wrap_demo_tirtc_cancel_expected_incoming(demo_tirtc_owner_e o,uint32_t g){return ct_match(o,g)?0:-1;}
int __wrap_demo_tirtc_session_release(demo_tirtc_owner_e o,uint32_t g){
    if(!ct_match(o,g))return -1;
    if(ct_left||ct_right)ct_hangup();
    return ct_left||ct_right?-1:0;
}
int __wrap_demo_tirtc_whip_connect(demo_tirtc_owner_e o,uint32_t g,const char *peer,const char *token,TIRTCCONNECTCALLBACK cb,void *arg){
    (void)peer;(void)token;
    if(!ct_match(o,g)||!cb||ct_left||ct_right)return -1;
    ct_pending_cb.cb=cb;ct_pending_cb.arg=arg;
    int rc=TiRtcWhipConnect("local","fixture",ct_dial_cb,arg);
    CT("dial",rc);return rc;
}
