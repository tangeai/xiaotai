/* Offline diagnostics only. No uploads, no calls, no stored microphone samples. */
#if !AIR_SELFTEST || AIR_ONLINE
#error bad mode
#endif
#include "air_port.h"
#include "liot_os.h"
#include "audio_device.h"
#include "opus_codec.h"
#include "g711_codec.h"
#include "xt_pcm.h"
#include "xt_system.h"
#include "tirtc_video.h"
#include "tiRTC.h"
enum { TRIAL=0x23571 };
static volatile bool cancelled,done;
static int result=-1;
#define LOG(k,n) xt->report("diag." k,n)
#define NOW() xt->now_ms()
#define delay liot_rtos_task_sleep_ms
static int action(const tirtc_ui_action_t *a,void *ctx){
    (void)ctx;
    if(a&&(a->type==TIRTC_ACTION_HANGUP||a->type==TIRTC_ACTION_SET_VIDEO_ENABLED))cancelled=true;
    return 0;
}
bool air_local_loop(uint32_t gen){return gen==TRIAL;}
static int crypto(void){
    extern int __wrap_sha256_hmac(const unsigned char *,size_t,const unsigned char *,size_t,unsigned char *);
    static const unsigned char want[]={0xb0,0x34,0x4c,0x61,0xd8,0xdb,0x38,0x53,0x5c,0xa8,0xaf,0xce,0xaf,0x0b,0xf1,0x2b,
        0x88,0x1d,0xc2,0x00,0xc9,0x83,0x3d,0xa7,0x26,0xe9,0x37,0x6c,0x2e,0x32,0xcf,0xf7};
    unsigned char key[20],mac[32];
    memset(key,11,sizeof(key));
    int rc=__wrap_sha256_hmac(key,sizeof(key),(const unsigned char *)"Hi There",8,mac);
    return rc?rc:memcmp(want,mac,sizeof(want))?-1:0;
}
/* The descriptor phase and the scheduler make a fixed delay unreliable.
 * Observe both the software queue and the TX drain counter. Never flush:
 * a stalled or lossy DMA must still fail the test. */
static void wait_tx(xt_pcm_stats_t *state,const char *name){
    uint32_t start=NOW();
    for(;;){
        xt_pcm_state(state);
        if(!state->queued||cancelled||NOW()-start>=240u)break;
        delay(2);
    }
    xt->report(name,NOW()-start);
}
static int audio_test(void){
    uint8_t data[1275];
    int16_t src[320],dst[320],mic[320];
    static const int16_t tone[16]={0,765,1414,1847,2000,1847,1414,765,0,-765,-1414,-1847,-2000,-1847,-1414,-765};
    for(unsigned i=0;i<320;i++)src[i]=tone[i&15];
    if(demo_g711_alaw_encode(src,data,160)!=160||demo_g711_alaw_decode(data,dst,160)!=160)return -1;
    for(unsigned i=0;i<160;i++)if(abs((int)src[i]-dst[i])>64)return -2;
    LOG("g711",160);
    int rc=demo_ai_opus_init();
    LOG("opus.init",rc);
    if(rc)return rc;
    unsigned frames=0,max=0,magnitude=0;
    unsigned encode_ms=0,decode_ms=0;
    unsigned start=NOW();
    while(frames<75&&!cancelled){
        unsigned tick=NOW();
        int bytes=demo_ai_opus_encode_20ms(src,data,sizeof(data));
        unsigned mid=NOW();encode_ms+=mid-tick;
        if(bytes<=0||demo_ai_opus_packet_samples(data,bytes)!=320||demo_ai_opus_decode(data,bytes,dst,320)!=320){rc=-3;break;}
        decode_ms+=NOW()-mid;
        for(int i=0;i<320;i++)magnitude+=abs((int)dst[i]);
        unsigned ms=NOW()-tick;if(ms>max)max=ms;
        ++frames;
        if(!(frames%8))delay(1);
    }
    LOG("opus.frames",frames);LOG("opus.ms",NOW()-start);
    LOG("opus.encode_ms",encode_ms);LOG("opus.decode_ms",decode_ms);
    LOG("opus.maxms",max);LOG("opus.signal",magnitude>200000);
    demo_ai_opus_deinit();
    if(rc||!magnitude||cancelled)return rc?rc:-4;
    demo_ai_audio_lease_t lease=DEMO_AI_AUDIO_LEASE_INIT,other=DEMO_AI_AUDIO_LEASE_INIT;
    rc=demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_AI,&lease);
    if(rc)return rc;
    bool blocked=demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_WECHAT,&other)!=0;
    LOG("lease.exclusive",blocked);
    /* Keep the PA off. Never copy the microphone into playback. */
    rc=demo_ai_audio_prepare_session(&lease,0,8);
    unsigned count=0;
    if(!rc){
        start=NOW();
        while(!cancelled&&count<100&&NOW()-start<2600){
            rc=demo_ai_audio_record_20ms(&lease,mic);
            memset(mic,0,sizeof(mic));
            if(rc)break;
            /* PA disabled. Inject synthetic output and check DMA submission separately. */
            if(xt_pcm_push(dst,320)){rc=-9;break;}
            count++;
        }
        xt_pcm_stats_t pcm;wait_tx(&pcm,"diag.pcm.drain_ms");
        LOG("pcm.frames",count);LOG("pcm.ms",NOW()-start);
        LOG("pcm.rx",pcm.input);LOG("pcm.tx",pcm.output);LOG("pcm.drop",pcm.overflows);
        LOG("pcm.submitted",pcm.submitted);LOG("pcm.queued",pcm.queued);
        if(!rc&&(count!=100||!pcm.output||pcm.overflows||!blocked||pcm.submitted!=32000||pcm.queued))rc=-5;
    }
    int stop=demo_ai_audio_stop(&lease);
    int release=demo_ai_audio_release(&lease);
    LOG("pcm.stop",stop);LOG("pcm.release",release);
    return rc?rc:(stop?stop:release);
}
static int video_test(void){
    int rc=tirtc_video_start_service();
    if(rc||cancelled)return -10;
    tirtc_ui_call_t ui={.state=TIRTC_CALL_CONNECTED,.type=TIRTC_CALL_VIDEO,.session_id=TRIAL,.incoming=true,.wechat=true,.video_enabled=true,.revision=1};
    strcpy(ui.peer_name,"本机测试");strcpy(ui.message,"本机测试");
    tirtc_ui_publish_call(&ui);
    tirtc_ui_request_page(TIRTC_PAGE_CALL);
    tirtc_ui_notify("本地视频测试，未联网");
    delay(5000);
    demo_ai_audio_lease_t lease=DEMO_AI_AUDIO_LEASE_INIT;
    int pcm_open=demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_WECHAT,&lease);
    if(!pcm_open)pcm_open=demo_ai_audio_prepare_session(&lease,0,8);
    LOG("duplex.open",pcm_open);
    /* Mirror the production answer sequence: first audio, then camera. */
    if(!pcm_open)demo_ai_audio_set_av_focus(&lease,true);
    rc=tirtc_video_start(DEMO_TIRTC_OWNER_WECHAT,TRIAL,true,true);
    LOG("video.start",rc);
    unsigned t=NOW(),audio_blocks=0,skips=0;
    int16_t mic[320],sig[160],plc[320];
    uint8_t alaw[160];
    for(int i=0;i<160;i++)sig[i]=(i%16<8?1024:-1024);
    xt_load_t begin,end;xt->video->load(&begin);
    while(!rc&&!cancelled&&NOW()-t<15000&&!tirtc_video_is_stopped(TRIAL)){
        if(pcm_open){delay(20);continue;}
        uint32_t at=0;
        if(demo_ai_audio_record_wechat_20ms(&lease,mic,&at)){skips++;continue;}
        memset(mic,0,sizeof(mic));
        /* Exercise G.711 and conversion with synthetic data. No near-end audio is returned. */
        if(demo_g711_alaw_encode(sig,alaw,160)!=160||demo_g711_alaw_decode(alaw,plc,160)!=160){skips++;continue;}
        for(int k=159;k>=0;k--){int16_t y=plc[k];plc[k*2]=plc[k*2+1]=y;}
        if(xt_pcm_push(plc,320)){skips++;continue;}
        ++audio_blocks;
    }
    xt->video->load(&end);
    LOG("duplex.ms",NOW()-t);LOG("duplex.frames",audio_blocks);LOG("duplex.skip",skips);
    LOG("duplex.ticks",end.ticks-begin.ticks);LOG("duplex.idle",end.idle-begin.idle);
    LOG("duplex.mhz",end.clock_hz/1000000);
    if(!pcm_open){
        xt_pcm_stats_t ps;wait_tx(&ps,"diag.duplex.drain_ms");LOG("duplex.queued",ps.queued);LOG("duplex.samples",ps.submitted);
        LOG("duplex.drop",ps.overflows);
        if(ps.submitted!=audio_blocks*320u||ps.overflows||ps.queued||audio_blocks<660||skips>5)rc=-18;
    }else rc=-19;
    if(lease.generation){demo_ai_audio_stop(&lease);demo_ai_audio_release(&lease);}
    tirtc_video_stop(TRIAL);
    for(unsigned i=0;i<120&&!tirtc_video_is_stopped(TRIAL);i++)delay(25);
    tirtc_video_snapshot_t s={0};tirtc_video_get_snapshot(&s);
    tirtc_ui_video_stats_t u={0};tirtc_ui_video_stats(&u);
    LOG("video.tx",s.tx_frames);LOG("video.rx",s.rx_frames);LOG("video.lcd",u.lcd_frames);
    LOG("video.error",s.error);LOG("video.ms",NOW()-t);
    memset(&ui,0,sizeof(ui));ui.revision=2;tirtc_ui_publish_call(&ui);
    tirtc_ui_request_page(TIRTC_PAGE_HOME);
    return rc?rc:s.error?s.error:s.active||s.rx_frames<50||u.lcd_frames<50?-11:0;
}
static void bench(void *ctx){
    (void)ctx;
    tirtc_ui_set_backend(action,NULL);tirtc_ui_notify("本地音频测试");
    LOG("boot",1);
    int auth=crypto();LOG("hmac",auth);
    const char *s=TiRtcGetVersion();LOG("rtc263",s&&strstr(s,"2.6.3")!=NULL);
    int init=TiRtcInit();LOG("rtc.init",init);
    if(!init)TiRtcUninit();
    int audio=audio_test();LOG("audio",audio);
    int video=0;
    for(unsigned i=0;i<3&&!cancelled&&!video;i++){
        xt->report("live.trial",i+1);
        video=video_test();
        xt->report("live.trial.result",video);
        if(i!=2)delay(800);
    }
    LOG("video",video);
    if(cancelled)video=-20;
    result=auth||init||audio||video?-1:0;
    tirtc_ui_set_backend(NULL,NULL);tirtc_ui_notify("本地测试结束");
    __atomic_store_n(&done,true,__ATOMIC_RELEASE);
    liot_rtos_task_delete(NULL);
}
int air_diagnostics(void){
    /* A failed power-on self-test must never cause an endless reboot loop.
     * Private one-byte sentinel only, cleared after the trial or a retry. */
    const char *guard="bench_cam_" XT_VERSION;
    uint32_t size=0;
    if(xt_store_stat(guard,&size)==0){
        xt_store_remove(guard);
        xt->report("diag.interrupted",xt_reset_reason());
        tirtc_ui_notify("本地测试中断");
        return -96;
    }
    if(xt_reset_reason()==225 || xt_reset_reason()==8)return -97;
    void *file=xt_store_open(guard,"wb");
    if(!file)return -98;
    int saved=xt_store_write(file,"1",1)==1&&xt_store_sync(file)==0;
    if(xt_store_close(file)||!saved){xt_store_remove(guard);return -99;}
    void *t=NULL;
    if(liot_rtos_task_create(&t,96*1024,8,"bench",bench,NULL)){xt_store_remove(guard);return -2;}
    while(!__atomic_load_n(&done,__ATOMIC_ACQUIRE))delay(30);
    xt_store_remove(guard);
    xt->report("live.diag.result",result);
    return result;
}
