/* HM media leases mapped to the Air mono 16 kHz ES8311 service. The IRQ
 * belongs to the base. No callbacks from DMA into application flash. */
#include "air_port.h"
#include "xt_pcm.h"
#include "wx_voice.h"
#include "audio_device.h"
#include "liot_audio2.h"
#include "liot_os.h"
#include "echo.h"
#include "ai_residual.h"
static int16_t aligned_render[320];
static uint32_t last_sample;
static unsigned echo_frames,echo_pairs,echo_restarts,echo_max,echo_over,echo_time;
static bool echo_invalid;
static unsigned echo_g711_frames;
static void echo_report(unsigned kind){
    if(!air_echo_bytes()&&!air_echo_faults())return;
    xt->report("live.aec.owner",kind);
    if(kind==DEMO_AI_AUDIO_OWNER_WECHAT)xt->report("live.aec.g711",echo_g711_frames);
    xt->report("live.aec.bytes",air_echo_bytes());
    xt->report("live.aec.frames",echo_frames);
    xt->report("live.aec.offset",air_echo_delay());
    xt->report("live.aec.paired",echo_pairs);
    xt->report("live.aec.max_ms",echo_max);
    xt->report("live.aec.time_ms",echo_time);
    xt->report("live.aec.over20",echo_over);
    xt->report("live.aec.resets",echo_restarts);
    xt->report("live.aec.errors",air_echo_faults());
    if(kind==DEMO_AI_AUDIO_OWNER_AI){
        const ai_residual_stats_t *z=ai_residual_stats();
        unsigned n=z->frames?z->frames:1u;
        xt->report("live.aec.ai_far",z->far);
        xt->report("live.aec.ai_tail",z->tail);
        xt->report("live.aec.ai_suppressed",z->suppressed);
        xt->report("live.aec.ai_near",z->near);
        xt->report("live.aec.ai_opens",z->opens);
        xt->report("live.aec.ai_matched",z->matched);
        xt->report("live.aec.ai_ref",z->reference/n);
        xt->report("live.aec.ai_raw",z->before/n);
        xt->report("live.aec.ai_post",z->after/n);
        xt->report("live.aec.ai_sent",z->uplink/n);
        xt->report("live.aec.ai_peak",z->max_level);
    }
}
static bool video_focus;
enum { CTRL=1, CAP=2, PLAY=4 };
static demo_ai_audio_lease_t owner;
static uint32_t epoch;
static unsigned busy;
static bool running,unmuted;
static uint8_t speaker=8,mic=10;
static uint32_t discarded_ms;
static const uint8_t volume[]={0,30,33,37,40,43,47,50,53,57,60};
/* On this board the acoustic return rose sharply at 60. Keep the user's
 * setting unchanged, but limit AI playback to the former level 7 (50).
 * Other owners have their own unchanged output curves. */
static const uint8_t ai_out[]={0,30,33,36,39,41,43,45,47,49,50};
/* Match HM Pro's calibrated register codes. Values are not percentages. */
static const uint8_t gain_code[]={0,7,7,7,8,8,8,8,9,9,9};
static const uint8_t adc_code[]={0,160,164,169,173,177,182,186,190,195,199};
static const uint8_t device_out[]={0,38,41,46,50,53,57,61,64,69,72};
static unsigned meter_n,meter_peak,meter_limit,meter_abs,meter_changes,meter_active;
static uint32_t meter_start;
/* Retain only numbers for the last session. No PCM, no ASR or contact data. */
static volatile unsigned session_peak,session_clips,session_frames,session_stale,session_level;
void air_call_mic(uint32_t *out,uint32_t *peak,uint32_t *stale){
    *out=session_frames;*peak=session_peak;*stale=session_stale;
}
void air_mic_summary(void){
    if(!session_frames)return;
    xt->report("live.input.level",session_level);
    xt->report("live.input.peak",session_peak);
    xt->report("live.input.clips",session_clips);
    xt->report("live.input.frames",session_frames);
    xt->report("live.input.stale",session_stale);
}
/* One capture lease at a time. LIVE uses the same G.711 post-AEC
 * speech curve as WeChat, without inheriting its capture scheduler.
 * Never change the microphone setting shared with other applications. */
static bool voice_leveling(demo_ai_audio_owner_e kind){
    return kind==DEMO_AI_AUDIO_OWNER_WECHAT||kind==DEMO_AI_AUDIO_OWNER_LIVE;
}
static void web_voice_report(void){
    wx_voice_stats_t v;
    wx_voice_stats(&v);
    xt->report("live.webmic.blocks",v.blocks);
    xt->report("live.webmic.active",v.speech);
    xt->report("live.webmic.boost",v.boosted);
    xt->report("live.webmic.limited",v.limited);
    xt->report("live.webmic.clipped",v.clipped);
    xt->report("live.webmic.in_avg",v.speech?v.before/v.speech:0);
    xt->report("live.webmic.out_avg",v.speech?v.after/v.speech:0);
    xt->report("live.webmic.out_peak",v.out_peak);
    xt->report("live.webmic.far",v.far);
    xt->report("live.webmic.protected",v.protected_blocks);
}
static void wx_voice_report(void){
    wx_voice_stats_t v;
    wx_voice_stats(&v);
    if(!v.blocks)return;
    xt->report("live.wxmic.blocks",v.blocks);
    xt->report("live.wxmic.active",v.speech);
    xt->report("live.wxmic.far",v.far);
    xt->report("live.wxmic.boost",v.boosted);
    xt->report("live.wxmic.limited",v.limited);
    xt->report("live.wxmic.clipped",v.clipped);
    xt->report("live.wxmic.protected",v.protected_blocks);
    xt->report("live.wxmic.matched",v.matched);
    xt->report("live.wxmic.mix",v.mix);
    xt->report("live.wxmic.mix_in",v.mix?v.mix_in/v.mix:0);
    xt->report("live.wxmic.mix_out",v.mix?v.mix_out/v.mix:0);
    xt->report("live.wxmic.solo",v.solo);
    xt->report("live.wxmic.solo_in",v.solo?v.solo_in/v.solo:0);
    xt->report("live.wxmic.solo_out",v.solo?v.solo_out/v.solo:0);
    xt->report("live.wxmic.in_peak",v.in_peak);
    xt->report("live.wxmic.out_peak",v.out_peak);
    xt->report("live.wxmic.in_avg",v.speech?v.before/v.speech:0);
    xt->report("live.wxmic.out_avg",v.speech?v.after/v.speech:0);
}
static void reset_meter(void){
    meter_n=meter_peak=meter_limit=meter_abs=meter_changes=meter_active=0;
    meter_start=xt->now_ms();
}
/* Report only aggregate input quality, never individual samples. */
static void measure(const int16_t *samples){
    unsigned peak=0,total=0,clips=0,changes=0;
    for(int i=0;i<320;i++){
        int s=samples[i];unsigned a=(unsigned)(s<0?-s:s);
        if(a>peak)peak=a;
        total+=a;clips+=a>=32500;
        changes+=i&&((s<0)!=(samples[i-1]<0));
    }
    if(peak>session_peak)session_peak=peak;
    session_clips+=clips;session_frames++;
    meter_n++;
    if(peak>meter_peak)meter_peak=peak;
    meter_abs+=total;meter_limit+=clips;meter_changes+=changes;meter_active+=peak>1200;
    if(xt->now_ms()-meter_start>=1700u||meter_n>=100u){
        if(air_reporting_video){reset_meter();return;}
        xt->report("live.mic.frames",meter_n);
        xt->report("live.mic.peak",meter_peak);
        xt->report("live.mic.abs",meter_abs/(320u*meter_n));
        xt->report("live.mic.clips",meter_limit);
        xt->report("live.mic.cross",meter_changes/meter_n);
        xt->report("live.mic.active",meter_active);
        reset_meter();
    }
}
static bool valid(const demo_ai_audio_lease_t *s){
    return s&&s->owner&&s->generation&&s->owner==owner.owner&&s->generation==owner.generation;
}
static int begin(const demo_ai_audio_lease_t *lease,unsigned op){
    liot_rtos_enter_critical();
    int rc=0;
    if(!valid(lease))rc=DEMO_AI_AUDIO_ERR_INVALID_LEASE;
    else if((op==CTRL&&busy)||(busy&(op|CTRL)))rc=DEMO_AI_AUDIO_ERR_BUSY;
    else if(op!=CTRL&&!running)rc=-1;
    else busy|=op;
    liot_rtos_exit_critical();return rc;
}
static void end(unsigned op){liot_rtos_enter_critical();busy&=~op;liot_rtos_exit_critical();}
bool demo_ai_audio_lease_is_valid(const demo_ai_audio_lease_t *s){
    liot_rtos_enter_critical();bool v=valid(s);liot_rtos_exit_critical();return v;
}
int demo_ai_audio_acquire(demo_ai_audio_owner_e kind,demo_ai_audio_lease_t *out){
    if(!out||!kind||kind>=DEMO_AI_AUDIO_OWNER_COUNT)return -1;
    int rc=0;
    liot_rtos_enter_critical();
    if(owner.owner||busy||running)rc=DEMO_AI_AUDIO_ERR_BUSY;
    else {
        if(!++epoch)++epoch;
        owner=(demo_ai_audio_lease_t){kind,epoch};*out=owner;
        discarded_ms=0;
    }
    liot_rtos_exit_critical();
    if(!rc)xt->report("live.audio.owner",kind);
    return rc;
}
int demo_ai_audio_release(demo_ai_audio_lease_t *lease){
    liot_rtos_enter_critical();
    int rc=!valid(lease)?DEMO_AI_AUDIO_ERR_INVALID_LEASE:((busy||running)?DEMO_AI_AUDIO_ERR_BUSY:0);
    if(!rc){owner=(demo_ai_audio_lease_t)DEMO_AI_AUDIO_LEASE_INIT;*lease=owner;}
    liot_rtos_exit_critical();return rc;
}
int Liot_AudioGetVolume(int *level){if(!level)return -1;*level=speaker;return 0;}
static int silence(void){
    const xiaotai_board_audio_adapter_t *a=xt->audio;
    int rc=unmuted?a->set_muted(a->context,true):0;
    unmuted=false;xt_pcm_flush();return rc;
}
static int apply(uint8_t sp,uint8_t gain){
    if(sp>10||gain>10)return -1;
    if(running){
        int rc=!sp?silence():0;
        if(!rc){
            unsigned output=(owner.owner==DEMO_AI_AUDIO_OWNER_DEVICE||owner.owner==DEMO_AI_AUDIO_OWNER_GROUP_ROOM)?device_out[sp]:volume[sp];
            if(owner.owner==DEMO_AI_AUDIO_OWNER_AI)output=ai_out[sp];
            rc=xt_pcm_gain(output,gain_code[gain],adc_code[gain]);
            if(!rc&&owner.owner==DEMO_AI_AUDIO_OWNER_AI){
                xt->report("live.aec.ai_spk",sp);
                xt->report("live.aec.ai_output",output);
            }
        }
        if(!rc){
            session_level=gain;
            xt->report("live.mic.level",gain);
            reset_meter();
        }
        if(rc)return rc;
        if(gain!=mic)discarded_ms+=20u*(unsigned)xt_pcm_drain_input();
        /* An unsubscribed VIEW can stop capture entirely. A muted block
         * is not guaranteed to arrive before the next subscription. */
        if(owner.owner==DEMO_AI_AUDIO_OWNER_LIVE&&
           (mic!=gain||(!speaker)!=(!sp)))wx_voice_realign();
    }
    /* Never adapt the new signal level against a stale playback history. */
    if((!speaker)!=(!sp)||(!mic)!=(!gain)||
       (owner.owner==DEMO_AI_AUDIO_OWNER_AI&&(speaker!=sp||gain!=mic)))echo_invalid=true;
    speaker=sp;mic=gain;return 0;
}
int demo_ai_audio_set_levels(const demo_ai_audio_lease_t *s,uint8_t sp,uint8_t gain){
    int rc=begin(s,CTRL);if(rc)return rc;
    if(sp!=speaker||gain!=mic)rc=apply(sp,gain);
    end(CTRL);return rc;
}
int demo_ai_audio_get_levels(const demo_ai_audio_lease_t *s,uint8_t *sp,uint8_t *gain){
    liot_rtos_enter_critical();int rc=valid(s)?0:DEMO_AI_AUDIO_ERR_INVALID_LEASE;
    if(!rc&&sp)*sp=speaker;
    if(!rc&&gain)*gain=mic;
    liot_rtos_exit_critical();return rc;
}
int demo_ai_audio_apply_levels(const demo_ai_audio_lease_t *s){
    int rc=begin(s,CTRL);if(rc)return rc;
    rc=apply(speaker,mic);end(CTRL);return rc;
}
int demo_ai_audio_prepare_session(const demo_ai_audio_lease_t *s,uint8_t sp,uint8_t gain){
    if(sp>10||gain>10)return -1;
    int rc=begin(s,CTRL);if(rc)return rc;
    const xiaotai_board_audio_adapter_t *a=xt->audio;
    if(!running){
        rc=a->start(a->context);
        if(!rc)running=true;
    }
    if(!rc)rc=silence();
    if(!rc)rc=apply(sp,gain);
    if(!rc&&s->owner!=DEMO_AI_AUDIO_OWNER_RECORDER)
        rc=s->owner==DEMO_AI_AUDIO_OWNER_AI?air_echo_reset_ai():air_echo_reset();
    if(!rc){
        session_frames=session_peak=session_clips=session_stale=0;
        reset_meter();last_sample=0;video_focus=false;
        echo_g711_frames=echo_frames=echo_pairs=echo_restarts=echo_max=echo_time=echo_over=0;
        echo_invalid=false;
        xt->report("live.aec.speex",s->owner!=DEMO_AI_AUDIO_OWNER_RECORDER);
        if(voice_leveling(s->owner))wx_voice_reset();
        if(s->owner==DEMO_AI_AUDIO_OWNER_AI)ai_residual_begin();
        xt_pcm_seal(0);
        xt_pcm_drain_input();
        discarded_ms=0;
    }else if(running){
        air_echo_close();a->stop(a->context);running=false;unmuted=false;
    }
    end(CTRL);xt->report("live.audio.init",rc);return rc;
}
int demo_ai_audio_init(const demo_ai_audio_lease_t *s){
    return demo_ai_audio_is_ready(s)?0:demo_ai_audio_prepare_session(s,speaker,mic);
}
bool demo_ai_audio_is_ready(const demo_ai_audio_lease_t *s){
    liot_rtos_enter_critical();bool ok=valid(s)&&running;liot_rtos_exit_critical();return ok;
}
int demo_ai_audio_stop(const demo_ai_audio_lease_t *s){
    int rc=begin(s,CTRL);if(rc)return rc;
    if(running){
        const xiaotai_board_audio_adapter_t *a=xt->audio;
        xt_pcm_stats_t n;xt_pcm_state(&n);
        silence();a->request_stop(a->context);rc=a->stop(a->context);
        running=false;unmuted=false;discarded_ms=0;video_focus=false;
        if(s->owner!=DEMO_AI_AUDIO_OWNER_RECORDER)echo_report(s->owner);
        if(s->owner==DEMO_AI_AUDIO_OWNER_AI)ai_residual_begin();
        air_echo_close();memset(aligned_render,0,sizeof(aligned_render));
        air_mic_summary();
        if(voice_leveling(s->owner)){
            if(s->owner==DEMO_AI_AUDIO_OWNER_LIVE)web_voice_report();
            else wx_voice_report();
            wx_voice_reset();
        }
        xt->report("live.audio.rx",n.input);xt->report("live.audio.tx",n.output);
        xt->report("live.audio.out.samples",n.submitted);
        xt->report("live.audio.drops",n.overflows);
        xt->report("live.audio.gaps",n.underruns);
    }
    end(CTRL);return rc;
}
static int record(const demo_ai_audio_lease_t *s,int16_t pcm[320],uint32_t *time_ms){
    if(!pcm)return -1;
    int rc=begin(s,CAP);if(rc)return rc;
    uint32_t t=xt->now_ms(),at=0;
    do{
        rc=xt_pcm_read_pair(pcm,aligned_render,&at);
        if(rc==1){liot_rtos_task_sleep_ms(2);continue;}
        if(rc||s->owner==DEMO_AI_AUDIO_OWNER_RECORDER)break;
        /* Keep unbounded call latency out of the 128-slot voice recorder ring. */
        if(xt->now_ms()-at<=(video_focus?70u:95u))break;
        ++session_stale;discarded_ms+=20u;
        rc=1;
    }while(xt->now_ms()-t<100u);
    if(rc==1)rc=DEMO_AI_AUDIO_ERR_CAPTURE_TIMEOUT;
    if(!mic||rc)memset(pcm,0,640);
    else if(speaker&&s->owner!=DEMO_AI_AUDIO_OWNER_RECORDER){
        uint32_t started=xt->now_ms();
        /* One serialized DSP. AI and G.711 video use independent rate
         * adapters around the same speech-band filter. */
        bool narrow=s->owner==DEMO_AI_AUDIO_OWNER_WECHAT && video_focus && air_reporting_video;
        bool gap=echo_invalid||(echo_frames&&at-last_sample>35u);
        bool ai=s->owner==DEMO_AI_AUDIO_OWNER_AI;
        if(gap||narrow!=air_echo_g711()||ai!=air_echo_ai()){
            if(gap)++echo_restarts;
            rc=ai?air_echo_reset_ai():(narrow?air_echo_reset_g711():air_echo_reset());
            if(s->owner==DEMO_AI_AUDIO_OWNER_AI)ai_residual_reset_path();
            if(voice_leveling(s->owner))wx_voice_realign();
            echo_invalid=false;
        }
        if(!rc&&voice_leveling(s->owner))wx_voice_before_aec(pcm);
        if(!rc&&s->owner==DEMO_AI_AUDIO_OWNER_AI)ai_residual_input(pcm);
        if(!rc)air_echo_apply(pcm,aligned_render);
        if(!rc&&narrow)++echo_g711_frames;
        if(air_echo_faults())rc=-41;
        if(rc){memset(pcm,0,640);end(CAP);return rc;}
        if(s->owner==DEMO_AI_AUDIO_OWNER_AI)ai_residual_process(pcm,aligned_render,mic);
        last_sample=at;
        unsigned took=xt->now_ms()-started;
        if(took>echo_max)echo_max=took;
        echo_over+=took>=20u;echo_time+=took;
        echo_pairs+=(unsigned)air_echo_paired();++echo_frames;
    }
    if(mic&&!rc&&s->owner!=DEMO_AI_AUDIO_OWNER_RECORDER)measure(pcm);
    /* Apply once after the shared echo canceller, before G.711. */
    if(!rc&&voice_leveling(s->owner))
        wx_voice_process(pcm,speaker?aligned_render:NULL,mic);
    if(time_ms)*time_ms=at;
    end(CAP);return rc;
}
int demo_ai_audio_record_20ms(const demo_ai_audio_lease_t *s,int16_t pcm[320]){
    return record(s,pcm,NULL);
}
int demo_ai_audio_record_wechat_20ms(const demo_ai_audio_lease_t *s,int16_t pcm[320],uint32_t *ms){
    return s&&s->owner==DEMO_AI_AUDIO_OWNER_WECHAT&&ms?record(s,pcm,ms):-1;
}
int demo_ai_audio_record_device_video_20ms(const demo_ai_audio_lease_t *s,int16_t pcm[320],uint32_t *ms){
    return s&&s->owner==DEMO_AI_AUDIO_OWNER_DEVICE&&ms?record(s,pcm,ms):-1;
}
int demo_ai_audio_discard_playback(const demo_ai_audio_lease_t *s){
    int rc=begin(s,PLAY);if(rc)return rc;
    xt_pcm_flush();end(PLAY);return 0;
}
int demo_ai_audio_set_av_focus(const demo_ai_audio_lease_t *s,bool on){
    liot_rtos_enter_critical();int rc=valid(s)?0:DEMO_AI_AUDIO_ERR_INVALID_LEASE;
    if(!rc)video_focus=on;
    liot_rtos_exit_critical();return rc;
}
int demo_ai_audio_discard_capture_timed(const demo_ai_audio_lease_t *s,uint32_t *ms){
    int rc=begin(s,CAP);if(rc)return rc;
    uint32_t elapsed=discarded_ms+20u*(unsigned)xt_pcm_drain_input();
    if(ms)*ms=elapsed;
    discarded_ms=0;end(CAP);return 0;
}
int demo_ai_audio_discard_capture(const demo_ai_audio_lease_t *s){return demo_ai_audio_discard_capture_timed(s,NULL);}
int demo_ai_audio_play(const demo_ai_audio_lease_t *s,const int16_t *p,uint32_t n){
    if(!p||!n||n>1920)return -1;
    int rc=begin(s,PLAY);if(rc)return rc;
    if(speaker){
        if(!unmuted){
            const xiaotai_board_audio_adapter_t *a=xt->audio;
            rc=a->set_muted(a->context,false);
            unmuted=!rc;
        }
        if(!rc){
            rc=xt_pcm_push(p,n);
            if(rc==1)rc=DEMO_AI_AUDIO_ERR_PLAY_BUSY;
        }
    }
    end(PLAY);return rc;
}
int demo_ai_audio_prewarm_session(const demo_ai_audio_lease_t *s,uint32_t *ms){
    if(!ms)return -1;
    *ms=0; /* DMA already runs silence. No queue delay before a first packet. */
    return demo_ai_audio_is_ready(s)?0:DEMO_AI_AUDIO_ERR_INVALID_LEASE;
}
int demo_ai_audio_play_warm(const demo_ai_audio_lease_t *s,const int16_t *pcm,uint32_t n,uint32_t *ms){
    if(!ms)return -1;
    *ms=0;return demo_ai_audio_play(s,pcm,n);
}
bool demo_ai_audio_play_done(const demo_ai_audio_lease_t *s){
    if(!demo_ai_audio_is_ready(s))return true;
    xt_pcm_stats_t st;xt_pcm_state(&st);return st.queued==0;
}
#if TIRTC_RECORDER
static demo_ai_audio_lease_t deferred;
uint32_t demo_ai_audio_recorder_seal_locked(void){
    if(owner.owner!=DEMO_AI_AUDIO_OWNER_RECORDER||!running)return 0;
    return xt_pcm_seal(1);
}
void demo_ai_audio_defer_recorder(const demo_ai_audio_lease_t *s){
    liot_rtos_enter_critical();
    if(valid(s)&&s->owner==DEMO_AI_AUDIO_OWNER_RECORDER)deferred=*s;
    liot_rtos_exit_critical();
}
void demo_ai_audio_retry_recorder(void){
    liot_rtos_enter_critical();demo_ai_audio_lease_t s=deferred;liot_rtos_exit_critical();
    if(!s.generation)return;
    uint32_t saved=s.generation;
    if(demo_ai_audio_lease_is_valid(&s)&&(demo_ai_audio_stop(&s)||demo_ai_audio_release(&s)))return;
    liot_rtos_enter_critical();if(deferred.generation==saved)deferred=(demo_ai_audio_lease_t)DEMO_AI_AUDIO_LEASE_INIT;liot_rtos_exit_critical();
}
bool demo_ai_audio_settle_recorder(void){
    demo_ai_audio_retry_recorder();
    liot_rtos_enter_critical();bool ok=owner.owner!=DEMO_AI_AUDIO_OWNER_RECORDER;liot_rtos_exit_critical();
    return ok;
}
uint32_t demo_ai_audio_recorder_lost(const demo_ai_audio_lease_t *s){
    if(!demo_ai_audio_lease_is_valid(s))return 0;
    xt_pcm_stats_t n;xt_pcm_state(&n);return n.overflows;
}
#endif
