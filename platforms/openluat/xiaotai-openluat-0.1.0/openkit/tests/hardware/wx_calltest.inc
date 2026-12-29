/* Local integration fixture. Included only by the separately staged calltest
 * build of tirtc_calls.c. The production controller, callbacks, control actions,
 * capture and playback tasks run unmodified. No outbound connection is made. */
#if !AIR_CALLTEST || AIR_ONLINE || AIR_SELFTEST
#error calltest must be isolated
#endif
#include "air_port.h"
#include "xt_pcm.h"
#include "xt_system.h"
#include "bench_frames.inc"
#define CT(k,v) xt->report("live.ct." k,(int32_t)(v))
#define CT_SLEEP(n) liot_rtos_task_sleep_ms(n)
static volatile bool ct_active,ct_cancel,ct_done;
static volatile uint32_t ct_av,ct_aa,ct_in,ct_ia,ct_bad,ct_late,ct_lost;
static uint32_t ct_trial,ct_previous,ct_last_ts,ct_audio_ts,ct_last_audio,ct_last_video;
static int ct_result;
static unsigned ct_stage;
static volatile uint32_t ct_draw_count,ct_draw_ms,ct_write_ms,ct_draw_peak,ct_draw_begin,ct_draw_gap;
void air_ct_lcd_mark(unsigned total,unsigned write){
    if(!ct_active)return;
    uint32_t t=tick();
    if(ct_draw_count&&t-ct_draw_begin>ct_draw_gap)ct_draw_gap=t-ct_draw_begin;
    ct_draw_begin=t;
    ct_draw_count++;ct_draw_ms+=total;ct_write_ms+=write;
    if(ct_draw_peak<total)ct_draw_peak=total;
}
static volatile uint32_t ct_tone_samples,ct_out_samples;
static volatile uint32_t ct_source,ct_alaw,ct_source_error,ct_tx_octets,ct_gap_a,ct_gap_40;
void ct_fresh_pcm(int16_t *dst,unsigned size){
    /* Outside a board calltest, retain the separate multi-level PCM
     * fixture used by the ARM audio regression. */
    if(!ct_active)return;
    /* Only deterministic samples may reach the local test stream. */
    for(unsigned k=0;k<size;++k)dst[k]=(k&16u)?-1888:1888;
    if(ct_active&&size==320)ct_source++;
}
/* Inspect only aggregate zero crossings in the known synthetic signal
 * delivered to the muted DAC queue. Never record a sample. */
void air_ct_rendered(const int16_t *data,unsigned count){
    if(!ct_active||!data||count<16)return;
    int low=0,high=0;
    unsigned crossings=0;
    for(unsigned i=0;i<count;i++){
        int v=data[i];
        if(v>high)high=v;
        if(v<low)low=v;
        if(i&&(data[i-1]<0)!=(v<0))crossings++;
    }
    ct_out_samples+=count;
    if(low<=-100&&high>=100&&crossings>=count/14&&crossings<=count/5)
        ct_tone_samples+=count;
}
static void ct_set_video(int enabled){
    tirtc_ui_action_t a={.type=TIRTC_ACTION_SET_VIDEO_ENABLED,.value=enabled};
    snprintf(a.extra,sizeof(a.extra),"%lu",(unsigned long)s_session);
    if(tirtc_calls_action(&a))++ct_bad;
}
static const char *const ct_guard="wx_local_" XT_VERSION;
static bool ct_match(demo_tirtc_owner_e o,uint32_t g){
    return ct_active&&o==DEMO_TIRTC_OWNER_WECHAT&&g==s_generation&&g;
}
extern void air_call_counts(uint32_t *);
static int32_t ct_write(unsigned stage){
    uint8_t n[4]={0xc7,0x18,(uint8_t)ct_trial,(uint8_t)stage};
    void *fd=xt_store_open(ct_guard,"wb");if(!fd)return -1;
    int rc=(xt_store_write(fd,n,4)==4&&!xt_store_sync(fd))?0:-2;
    if(xt_store_close(fd))rc=-3;
    return rc;
}
void air_ct_mark(unsigned stage){
    if(!ct_active||stage<=ct_stage)return;
    ct_stage=stage;
    CT("part",stage);
    /* Keep a crash guard, but never write flash with media running.
     * A single erase could otherwise delay audio and LCD for hundreds of ms. */
    if(stage==1u||stage==19u)if(ct_write(stage))++ct_bad;
}
/* Controlled runs use the same cadence and jitter, and change only
 * the SOF geometry and/or scan window. 9 tests the extra rotation. */
unsigned air_ct_view_width(void){
    if(ct_trial==5u)return 240;
    if(ct_trial==6u||ct_trial==10u)return 256;
    if(ct_trial==8u||ct_trial==11u)return 320;
    return 288;
}
bool air_ct_view_turn(void){return ct_trial==9u;}
#ifndef AIR_CT_VIDEO_SECONDS
#define AIR_CT_VIDEO_SECONDS 24
#endif
#ifndef AIR_CT_LOOPS
#define AIR_CT_LOOPS 10
#endif
#include "local_whip.inc"
bool __wrap_demo_binding_service_context_current(const demo_binding_service_context_t *ctx){return ctx==&s_context&&ct_active;}
bool __wrap_demo_tirtc_is_ready(void){return ct_active;}

static int ct_action(const tirtc_ui_action_t *a,void *ctx){
    (void)ctx;
    if(a&&(a->type==TIRTC_ACTION_HANGUP||a->type==TIRTC_ACTION_REJECT_CALL))ct_cancel=true;
    return 0;
}
static void ct_dispatch(tirtc_ui_action_type_t type){
    tirtc_ui_action_t a={.type=type,.value=(int32_t)s_session};
    if(tirtc_calls_action(&a))++ct_bad;
}
/* Simulated remote peer runs independently from the 5 ms call control tick.
 * 40 ms G.711 blocks and 15 QVGA pictures/s match the observed incoming traffic. */
static volatile bool ct_rx,ct_peer_busy;
static uint8_t ct_pcm[320];
/* Exercise fragmentation and reassembly at a larger incoming frame size
 * in the last round. The local JPEG remains a decodable diagnostic chart. */
static uint8_t ct_stress_packet[13312];
static unsigned ct_incoming(unsigned i,const uint8_t **buf){
    if(ct_trial>=5u){*buf=ct_rx192;return sizeof(ct_rx192);}
    unsigned size=ct_sizes[i];
    *buf=ct_patterns[i];
    if(ct_trial!=4u||size+4>sizeof(ct_stress_packet))return size;
    uint8_t *b=ct_stress_packet;
    unsigned n=6144u+512u*i;
    if(size+4u>n)return size;
    unsigned len=n-size-2u;
    b[0]=0xff;b[1]=0xd8;b[2]=0xff;b[3]=0xfe;b[4]=len>>8;b[5]=len;
    memset(b+6,1,len-2u);
    memcpy(b+4+len,ct_patterns[i]+2,size-2u);
    *buf=b;
    return n;
}
static void ct_peer(void *arg){
    (void)arg;
    /* G.711 A-law: 1 kHz test signal at 8 kHz. PA is forced off. */
    for(unsigned k=0;k<sizeof(ct_pcm);k++)ct_pcm[k]=(k&4u)?0x7a:0xfa;
    for(;;){
        liot_rtos_enter_critical();
        bool work=ct_rx;
        ct_peer_busy=work;
        liot_rtos_exit_critical();
        if(work){
            ct_deliver();
            uint32_t t=tick();
            if((int32_t)(t-ct_last_audio)>=0){
                TIRTCFRAMEINFO f={.stream_id=0,.media=TIRTC_AUDIO_ALAW,.flags=TIRTC_AUDIOSAMPLE_8K16B1C,.ts=ct_last_audio,.length=320};
                if(ct_right&&TiRtcSendAudioStream(ct_right,&f,ct_pcm)>0)ct_audio_sent++;else ct_send_err++;
                ct_last_audio+=40;ct_ia++;
            }
            /* Vary release times but keep the original 15 fps timestamps.
         * In round 3 the second of each pair can follow after 15 ms. */
        uint32_t wait_v=ct_trial==3u&&!(ct_in&1u)?52u:0u;
        /* 9.43 unique pictures per second, with a 265 ms hold
         * every 17 frames followed by a burst. Audio comes first. */
        if(ct_trial>=5u && ct_in%17u==7u)wait_v=265u;
        if(s_ui.type==TIRTC_CALL_VIDEO&&(int32_t)(t-ct_last_video-wait_v)>=0){
                unsigned i=(ct_in/3)%4u;
                const uint8_t *buf;
                unsigned len=ct_incoming(i,&buf);
                TIRTCFRAMEINFO f={.stream_id=1,.media=TIRTC_VIDEO_JPEG,.flags=1,.ts=ct_last_video,.length=len};
                if(ct_right&&TiRtcSendVideoStream(ct_right,&f,(void*)buf)>0)ct_picture_sent++;else ct_send_err++;
                ct_last_video+=ct_trial>=5u?106u:67u;ct_in++;
            }
            ct_peer_busy=false;
        }
        CT_SLEEP(4);
    }
}

/* Observe an attached cellular modem without treating it as proof
 * of LTE packet delivery. We still limit all test traffic to loopback. */
static void ct_lte_status(void){
    xt_cell_t signal={0};
    int rc=xt_cell_get(&signal);
    CT("modem_rc",rc);
    if(!rc){CT("lte_reg",signal.reg);CT("lte_ip",signal.online);CT("lte_rsrp",signal.rsrp);}
    memset(&signal,0,sizeof(signal));
}
static int ct_run(unsigned n,bool video){
    int rc=0;uint32_t counts[4]={0},start,elapsed;
    tirtc_ui_video_stats_t before={0},after={0};
    tirtc_video_snapshot_t snap={0};
    xt_load_t load1={0},load2={0};
    xt_pcm_stats_t pcm={0};
    ct_latency_start(0);
    ct_trial=n;ct_av=ct_aa=ct_ia=ct_in=ct_bad=ct_late=ct_lost=0;
    ct_previous=ct_last_ts=ct_audio_ts=0;
    ct_chart_ok=ct_chart_fail=ct_jpeg_probes=ct_jpeg_broken=0;
    ct_stage=0;ct_draw_count=ct_draw_ms=ct_write_ms=ct_draw_peak=ct_draw_begin=ct_draw_gap=0;
    ct_audio_rx=ct_picture_rx=ct_audio_sent=ct_picture_sent=ct_rx_invalid=ct_send_err=0;
    ct_error=ct_closed=0;ct_right_rc=-1;
    ct_tone_samples=ct_out_samples=0;
    ct_source=ct_alaw=ct_source_error=ct_tx_octets=ct_gap_a=ct_gap_40=0;
    ct_active=true;
    CT("round",n);CT("video",video);
    if(video){CT("view",air_ct_view_width());CT("turn",air_ct_view_turn());}
    ct_lte_status();
    air_ct_mark(1);
    /* Stand in for an authenticated incoming invitation only. */
    s_owner=DEMO_TIRTC_OWNER_WECHAT;s_generation=0x6100u+n;s_session=s_generation;
    s_owned=true;s_callbacks=true;s_connect_done=false;s_peer_answered=true;
    s_lost=s_connect_error=s_final_error=0;s_connection=NULL;
    s_stop_requested=s_accept_requested=s_video_dirty=false;
    s_end_pending=s_end_queued=s_remote_end=s_hangup_sent=false;
    memset(&s_ui,0,sizeof(s_ui));s_ui.session_id=s_session;s_ui.revision=n*1024;
    s_ui.incoming=s_ui.wechat=true;s_ui.video_enabled=video;
    s_ui.type=video?TIRTC_CALL_VIDEO:TIRTC_CALL_AUDIO;
    copy(s_ui.peer_name,sizeof(s_ui.peer_name),"本机自测");
    set_phase(C_RING);publish(TIRTC_CALL_INCOMING,"本机自测",0);
    tirtc_ui_request_page(TIRTC_PAGE_CALL);
    CT_SLEEP(850);
    tirtc_ui_video_stats(&before);
    ct_dispatch(TIRTC_ACTION_ACCEPT_CALL);
    air_ct_mark(2);
    for(int i=0;i<1800&&s_phase!=C_ACTIVE&&s_phase!=C_CLOSING;++i){step();CT_SLEEP(5);}
    for(int i=0;i<800&&s_phase==C_ACTIVE&&!ct_right&&!ct_error;i++)CT_SLEEP(5);
    CT("state",s_phase);CT("conn_err",s_connect_error);CT("last_err",s_final_error);
    if(s_phase!=C_ACTIVE||!ct_left||!ct_right){
        ct_net_stats();ct_hangup();ct_active=false;return -100;
    }
    int asub=TiRtcSubscribeAudio(ct_right,0);
    int vsub=video?TiRtcSubscribeVideo(ct_right,1):0;
    CT("sub_audio",asub);CT("sub_video",vsub);
    air_ct_mark(3);
    ct_latency_start(n);
    start=tick();ct_last_video=start;ct_last_audio=start;
    xt->video->load(&load1);
    liot_rtos_enter_critical();ct_rx=true;liot_rtos_exit_critical();
    const uint32_t target=video?1000ul*AIR_CT_VIDEO_SECONDS:8000ul;
    unsigned toggle=0,paused_tx=0,paused_audio=0,paused_lcd=0;
    while(s_phase==C_ACTIVE&&!ct_cancel&&(uint32_t)(tick()-start)<target){
        step();
        uint32_t t=tick();
        uint32_t since=t-start;
        if(video&&n==3u&&target>=20000u){
            if(!toggle&&since>=7800){
                ct_set_video(0);toggle=1;
            }else if(toggle==1&&since>=9100){
                tirtc_ui_video_stats_t u={0};
                tirtc_ui_video_stats(&u);
                paused_tx=ct_av;paused_audio=ct_aa;paused_lcd=u.lcd_frames;
                toggle=2;
            }else if(toggle==2&&since>=12000){
                tirtc_ui_video_stats_t u={0};
                tirtc_ui_video_stats(&u);
                CT("paused_tx",ct_av-paused_tx);CT("paused_audio",ct_aa-paused_audio);
                CT("paused_lcd",u.lcd_frames-paused_lcd);
                if(ct_av!=paused_tx||ct_aa<paused_audio+110||u.lcd_frames<paused_lcd+10)ct_bad++;
                ct_set_video(1);toggle=3;
            }else if(toggle==3&&since>=15500){
                CT("resumed_tx",ct_av-paused_tx);
                if(ct_av<paused_tx+20)ct_bad++;
                toggle=4;
            }
        }
        if((uint32_t)(t-ct_previous)>=3000u){
            ct_previous=t;
            air_call_watch();
            air_call_counts(counts);
            CT("ms",t-start);CT("audio_tx",counts[0]);CT("audio_rx",counts[1]);
            if(video){tirtc_ui_video_stats_t u={0};tirtc_ui_video_stats(&u);CT("shown",u.lcd_frames-before.lcd_frames);}
            CT("max_block",liot_xPortGetMaximumFreeBlockSize());
            if(!video||t-start<6500u){
                CT("packets",ct_packets);
                CT("peer_audio",ct_audio_rx);CT("peer_video",ct_picture_rx);
            }
        }
        CT_SLEEP(5);
    }
    elapsed=tick()-start;
    liot_rtos_enter_critical();ct_rx=false;liot_rtos_exit_critical();
    for(unsigned i=0;ct_peer_busy&&i<100;++i)CT_SLEEP(2);
    xt->video->load(&load2);
    xt_pcm_state(&pcm);air_call_counts(counts);
    tirtc_ui_video_stats(&after);
    if(video)tirtc_video_get_snapshot(&snap);
    air_call_watch();
    if(s_phase==C_ACTIVE){
        if(video)air_ct_mark(17);
        ct_dispatch(TIRTC_ACTION_HANGUP);step();
    }
    for(unsigned i=0;i<800&&s_phase!=C_IDLE;++i){step();CT_SLEEP(10);}
    if(video&&s_phase==C_IDLE)air_ct_mark(19);
    air_call_watch();
    if(s_phase!=C_IDLE||s_owned||s_audio_started||s_video_started||s_final_error)rc=-101;
    if(xt->now_ms()<=start||elapsed<target||ct_bad||ct_lost||pcm.overflows||counts[3])rc=-102;
    if(ct_aa<elapsed/23||ct_ia<elapsed/44||counts[1]+2<ct_ia||counts[2]<elapsed/23)rc=-103;
    if(video&&(snap.error||snap.tx_frames<target/200||snap.rx_frames<target/180||
       after.lcd_frames<before.lcd_frames+target/180||ct_av<target/200||ct_in<target/(n>=5u?110u:85u)))rc=-104;
    if(ct_rx_invalid||ct_error||ct_send_err||ct_closed!=2||ct_left||ct_right||
       ct_audio_rx+5<ct_aa||ct_audio_sent!=ct_ia||ct_picture_rx+2<ct_av||ct_picture_sent!=ct_in||asub<0||vsub<0)rc=-110;
    if(ct_tone_samples<elapsed*14u||ct_tone_samples>ct_out_samples)rc=-111;
    if(video&&n==3u&&target>=20000u&&toggle!=4)rc=-112;
    if(ct_late||pcm.underruns)rc=-113;
    if(!ct_latency_pass())rc=-119;
    if(ct_source_error||ct_alaw!=ct_aa||ct_source<ct_alaw||ct_source>ct_alaw+6u||
       ct_gap_a>100u)rc=-114;
    if(video&&(!ct_jpeg_probes||ct_jpeg_broken||ct_chart_fail||ct_chart_ok!=ct_picture_rx))rc=-115;
    if(ct_cancel)rc=-105;
    CT("charts",ct_chart_ok);CT("chart_err",ct_chart_fail);
    CT("probes",ct_jpeg_probes);CT("probe_err",ct_jpeg_broken);
    CT("fresh",ct_source);CT("alaw",ct_alaw);CT("alaw_bad",ct_source_error);
    CT("up_bytes",ct_tx_octets);CT("max_audio_ms",ct_gap_a);CT("audio_gaps",ct_gap_40);
    CT("tone_samples",ct_tone_samples);CT("out_samples",ct_out_samples);CT("toggle",toggle);
    ct_net_stats();
    CT("direct",ct_draw_count);CT("paint_ms",ct_draw_ms);CT("write_ms",ct_write_ms);
    CT("draw_peak",ct_draw_peak);CT("draw_gap",ct_draw_gap);CT("hz",load2.clock_hz);
    CT("last_enc_ms",snap.encode_ms);CT("last_dec_ms",snap.decode_ms);
    CT("round_done",n);CT("length",elapsed);CT("audio_20ms",ct_aa);CT("audio_tx",counts[0]);
    CT("audio_in",ct_ia);CT("audio_rx",counts[1]);CT("audio_out",counts[2]);CT("audio_drop",counts[3]);
    CT("pcm_full",pcm.overflows);CT("pcm_samples",pcm.submitted);CT("pcm_empty",pcm.underruns);
    CT("tx",ct_av);CT("in",ct_in);CT("rx",snap.rx_frames);CT("lcd",after.lcd_frames-before.lcd_frames);
    CT("bad",ct_bad);CT("late",ct_late);CT("lost",ct_lost);CT("phase",s_phase);
    CT("idle",load2.idle-load1.idle);CT("ticks",load2.ticks-load1.ticks);
    CT("free",liot_xPortGetFreeHeapSize());CT("result",rc);
    ct_active=false;
    tirtc_ui_request_page(TIRTC_PAGE_HOME);
    /* Exercise a quick return to voice before the diagnostic USB drain. */
    CT_SLEEP(video?(n==4u?1500:8500):900);
    return rc;
}
static void ct_owner(void *arg){
    (void)arg;
    liot_rtos_task_get_current_ref(&s_task);
    liot_task_t peer=NULL;
    int rc=ct_setup();
    CT("rtc_init",rc);
    if(!rc)rc=calls_audio_start_service();
    if(!rc)rc=tirtc_video_start_service();
    if(!rc)rc=liot_rtos_task_create(&peer,16384,16,"ct_peer",ct_peer,NULL);
    tirtc_ui_set_backend(ct_action,NULL);
    tirtc_calls_set_audio_config(8,8,true,true);
    CT_SLEEP(12000); /* receive the start of round 1 after USB enumerates */
    const uint8_t sequence[]={1,5,6,7,8,9,10,11,2,3,4,12};
    _Static_assert(AIR_CT_LOOPS+2u==sizeof(sequence),"bench order");
    for(unsigned i=0;!rc&&i<sizeof(sequence)&&!ct_cancel;++i)
        rc=ct_run(sequence[i],i>0&&i<=AIR_CT_LOOPS);
    ct_rx=false;ct_active=false;
    if(ct_cancel)rc=-105;
    if(peer&&!ct_peer_busy)liot_rtos_task_delete(peer);
    if(ct_online){
        (void)TiRtcStop();
        for(unsigned n=0;n<1000&&ct_online;++n)CT_SLEEP(5);
        if(!ct_online)TiRtcUninit();
        else if(!rc)rc=-216;
    }
    ct_report_net();
    tirtc_ui_set_backend(NULL,NULL);
    tirtc_ui_notify(rc?"本机测试失败":"本机测试通过");
    s_task=NULL;
    ct_result=rc;
    __atomic_store_n(&ct_done,true,__ATOMIC_RELEASE);
    liot_rtos_task_delete(NULL);
}
int air_call_selftest(void){
    uint32_t n=0;
    if(xt_store_stat(ct_guard,&n)==0){
        uint8_t val[4]={0};void *fd=xt_store_open(ct_guard,"rb");
        if(fd){
            if(xt_store_read(fd,val,4)==4&&val[0]==0xc7&&val[1]==0x18){
                xt->report("diag.ct_round",val[2]);xt->report("diag.ct_stage",val[3]);
            }
            xt_store_close(fd);
        }
        xt_store_remove(ct_guard);
        return -96;
    }
    if(xt_reset_reason()==225)return -97;
    if(ct_write(0))return -98;
    liot_task_t owner=NULL;
    if(liot_rtos_task_create(&owner,CALLS_AUDIO_CONTROL_STACK_BYTES+16384,10,"ct_owner",ct_owner,NULL))return -99;
    while(!__atomic_load_n(&ct_done,__ATOMIC_ACQUIRE))CT_SLEEP(60);
    xt_store_remove(ct_guard);
    xt->report("live.ct.done",ct_result);
    return ct_result;
}
