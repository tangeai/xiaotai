/* Numeric diagnostics. The media path only updates RAM counters. Replay
 * is gated to idle time so a temporary USB disconnect loses no summary. */
#include "air_port.h"
#include "tirtc_calls.h"
#include "tirtc_video.h"
#include "xt_pcm.h"
#include <stdint.h>
#include <string.h>
#include "liot_os.h"

/* The integer stamp follows the pixel buffer under the same GUI lock.
 * The video worker is the only stamp writer. The two GUI callbacks never
 * call into the modem or allocate memory. */
typedef struct {uint32_t received,start,decoded,posted,valid;} mark_t;
typedef struct {
    uint32_t lcd,first,last,gap,over_200,over_300;
    uint32_t direct,panel_work,panel_max,wait_work,wait_max,measured;
    uint32_t worst_src,worst_remain,worst_before,worst_q,worst_dec,worst_pack,worst_ui,worst_lcd;
} screen_t;
typedef struct {
    uint32_t id,stop,index;
    air_video_totals_t media;
    screen_t screen;
} session_t;
static session_t history[2];
static uint32_t serial;
static mark_t producing,mailbox,current_frame,previous_frame;
static uint32_t panel_start,panel_time;
static screen_t live;
void air_video_stamp(uint32_t received,uint32_t start,uint32_t decoded,uint32_t posted){
    producing=(mark_t){received,start,decoded,posted,1};
}
void air_video_latch(bool native){mailbox=native?producing:(mark_t){0};}
void air_video_consume(void){current_frame=mailbox;}
void air_video_drawn(uint32_t began,uint32_t end){
    panel_start=began;panel_time=end-began;
    live.direct++;live.panel_work+=panel_time;
    if(panel_time>live.panel_max)live.panel_max=panel_time;
}

typedef struct {
    uint32_t stage,elapsed,tx,rx,lcd,up,down,play,drop;
    uint32_t mic_blocks,mic_peak,stale,overflow,underflow;
    uint32_t max_lcd_gap,tx_wait,queue_peak,late,dropped;
} quality_t;
/* 32-bit observations read independently by the status worker. */
static volatile uint32_t displayed,display_gap;
static unsigned active,last_slot,post;
static uint32_t started,ended;
static quality_t info;

extern void air_call_counts(uint32_t *);
void air_call_screen_reset(void){
    liot_rtos_enter_critical();
    displayed=display_gap=0;
    live=(screen_t){0};
    previous_frame=current_frame=mailbox=producing=(mark_t){0};
    liot_rtos_exit_critical();
}
unsigned air_call_screen_count(void){return displayed;}
void air_call_screen_update(uint32_t at){
    const mark_t m=current_frame;
    uint32_t dt=at-live.last;
    uint32_t wait=panel_start-m.posted;
    if(m.valid){
        live.measured++;
        live.wait_work+=wait;
        if(wait>live.wait_max)live.wait_max=wait;
    }
    if(!live.lcd)live.first=at;
    else{
        if(dt>live.gap){
            display_gap=live.gap=dt;
            if(m.valid&&previous_frame.valid){
                /* Source spacing includes intentional frame selection.
                 * Compare it to the maximum gap across ALL callbacks. */
                live.worst_src=m.received-previous_frame.received;
                live.worst_before=live.last-previous_frame.received;
                live.worst_remain=at-m.received;
                live.worst_q=m.start-m.received;
                live.worst_dec=m.decoded-m.start;
                live.worst_pack=m.posted-m.decoded;
                live.worst_ui=wait;
                live.worst_lcd=panel_time;
            }
        }
        if(dt>=200u)live.over_200++;
        if(dt>=300u)live.over_300++;
    }
    previous_frame=m;
    live.last=at;displayed=++live.lcd;
}
void air_call_screen_stats(uint32_t since){
    xt->report("live.video.direct",live.direct);
    xt->report("live.video.panel_work",live.panel_work);
    xt->report("live.video.panel_max",live.panel_max);
    if(live.lcd){
        xt->report("live.video.first_lcd",live.first-since);
        xt->report("live.video.lcd_window",live.last-live.first);
        xt->report("live.video.lcd_gap",live.gap);
        xt->report("live.video.lcd_200",live.over_200);
        xt->report("live.video.lcd_300",live.over_300);
    }
}
void air_video_finish(const air_video_totals_t *totals,uint32_t since){
    uint32_t now=xt->now_ms();
    liot_rtos_enter_critical();
    if(!++serial)++serial;
    session_t *s=&history[serial&1u];
    *s=(session_t){.id=serial,.stop=now,.media=*totals,.screen=live};
    /* Convert timestamps at capture, not when USB becomes available. */
    if(s->screen.lcd){
        s->screen.last-=s->screen.first;
        s->screen.first-=since;
    }
    liot_rtos_exit_critical();
}
static void emit_video(const session_t *s){
    const screen_t *p=&s->screen;
    const air_video_totals_t *v=&s->media;
#define R(name,val) xt->report("live.view." name,(int32_t)(val))
#define V(name) R(#name,v->name)
    R("id",s->id);V(incoming);V(ms);V(tx);V(in);V(rx);R("lcd",p->lcd);
    V(first_w);V(first_h);V(first_in);V(first_take);V(first_dec);V(first_post);
    R("first_lcd",p->first);R("lcd_window",p->last);R("lcd_gap",p->gap);
    R("lcd_200",p->over_200);R("lcd_300",p->over_300);
    V(net_gap);V(net_stalls);V(net_burst);V(stale);V(expired);V(rx_err);V(rx_bytes);
    V(tx_gap);V(tx_work);V(tx_skip);V(tx_peak);V(tx_late);V(tx_err);V(tx_send_ms);
    V(rx_gap);V(rx_work);V(dec_work);V(pack_work);
#define S(name) R(#name,p->name)
    S(direct);S(panel_work);S(panel_max);S(wait_work);S(wait_max);S(measured);
    S(worst_src);S(worst_before);S(worst_remain);S(worst_q);S(worst_dec);
    S(worst_pack);S(worst_ui);S(worst_lcd);R("done",s->id);
#undef S
#undef V
#undef R
}
void air_video_replay_idle(void){
    static const uint32_t after[]={5000,15000,37000,73000,121000,240000};
    tirtc_calls_snapshot_t state={0};
    tirtc_calls_get_snapshot(&state);
    if(state.state!=TIRTC_CALL_IDLE && state.state<TIRTC_CALL_ENDED)return;
    uint32_t t=xt->now_ms();
    session_t copy={0};
    liot_rtos_enter_critical();
    for(unsigned i=0;i<2;i++){
        session_t *s=&history[(serial-i)&1u];
        unsigned n=s->index;
        if(!s->id || n>=sizeof(after)/sizeof(*after) || t-s->stop<after[n])continue;
        copy=*s;
        do{n++;}while(n<sizeof(after)/sizeof(*after)&&t-s->stop>=after[n]);
        s->index=n;
        break;
    }
    liot_rtos_exit_critical();
    if(copy.id && !air_reporting_video)emit_video(&copy);
}
static void emit(const quality_t *p){
#define ROW(k,m) xt->report("live.end." k,(int32_t)p->m)
    ROW("stage",stage);ROW("ms",elapsed);
    ROW("up",up);ROW("down",down);ROW("play",play);ROW("drop",drop);
    ROW("mic",mic_blocks);ROW("peak",mic_peak);ROW("stale",stale);
    ROW("full",overflow);ROW("empty",underflow);
    if(p->stage==2u||p->stage==4u){
        ROW("tx",tx);ROW("rx",rx);ROW("lcd",lcd);
        ROW("display_gap",max_lcd_gap);ROW("send_gap",tx_wait);
        ROW("bytes_queued",queue_peak);ROW("late",late);ROW("skips",dropped);
    }
#undef ROW
}
/* Called by one worker. The camera and GUI only update scalar counters. */
void air_call_watch(void){
    tirtc_calls_snapshot_t call={0};
    tirtc_calls_get_snapshot(&call);
    uint32_t t=xt->now_ms();
    unsigned kind=call.wechat&&call.state==TIRTC_CALL_CONNECTED?
                  (call.type==TIRTC_CALL_VIDEO?2u:1u):0u;
    if(!kind && call.state==TIRTC_CALL_CONNECTED)post=0;
    if(active&&(!kind||active!=kind||last_slot!=call.session_id)){
        info.stage=active+2u;active=0;ended=t;
        emit(&info);post=1;
    }
    if(!kind){
        /* Some USB hosts briefly close the VUART during camera use.
         * Replay the same numeric summary for late log reattachment.
         * Clear at the next call so an old call cannot contaminate it. */
        static const uint32_t retry_ms[]={0,12000u,36000u,90000u};
        if(post&&t-ended>=retry_ms[post]){
            emit(&info);
            post=post==3u?0u:post+1u;
        }
        return;
    }
    if(!active){
        memset(&info,0,sizeof(info));info.stage=kind;
        started=t;last_slot=call.session_id;active=kind;post=0;
    }
    info.elapsed=t-started;
    uint32_t audio[4]={0};air_call_counts(audio);
    info.up=audio[0];info.down=audio[1];info.play=audio[2];info.drop=audio[3];
    xt_pcm_stats_t p={0};xt_pcm_state(&p);
    info.overflow=p.overflows;info.underflow=p.underruns;
    air_call_mic(&info.mic_blocks,&info.mic_peak,&info.stale);
    if(kind==2u){
        tirtc_video_snapshot_t video={0};tirtc_video_get_snapshot(&video);
        info.tx=video.tx_frames;info.rx=video.rx_frames;
        info.lcd=displayed;info.max_lcd_gap=display_gap;
        air_call_tx_quality(&info.tx_wait,&info.queue_peak,&info.late,&info.dropped);
    }
}
