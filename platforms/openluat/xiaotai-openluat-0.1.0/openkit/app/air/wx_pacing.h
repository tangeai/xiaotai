#ifndef AIR_WX_PACING_H
#define AIR_WX_PACING_H
#include <stdint.h>
#include <stdbool.h>

/* One instance per WeChat session, owned by the video task. Rates are
 * targets over time. Neither a late slot nor a skipped frame is a job. */
enum { WX_JPEG_FOCUS=7440, WX_JPEG_CLEAR=6900, WX_JPEG_GOAL=4960, WX_JPEG_DETAIL=6080, WX_JPEG_MID=5560, WX_Q_INITIAL=18, WX_Q_MIN=9, WX_Q_MAX=32,
       WX_OBSERVE=12, WX_MAX_RECONFIG=24, WX_RX_PERIOD=125, WX_RX_MIN=95 };
typedef struct {
    uint32_t q, goal, changes, failed, fallback, max_update_ms;
    uint32_t n, sum, rejects, high, calm, q_at, min_q, max_q;
    uint32_t band, over, total, count, encoded_max;
    uint32_t detailed, at_min, q_sum, reductions, upgrades;
    uint32_t waits, last_waits, speech, last_speech, limit, clear_run;
    uint32_t reduced, at_9fps, q20, changes_fps;
    uint32_t rx_first, rx_started, last_rx, rx_max, rx_slow, rx_age_max, rx_age_sum;
    uint32_t tx_fast, tx_slow, tx_floor, tx_prev, tx_started;
    uint32_t last_held, empty_run;
} wx_budget_t;
static inline void wx_budget_init(wx_budget_t *b,uint32_t now){
    *b=(wx_budget_t){.q=WX_Q_INITIAL,.goal=WX_JPEG_FOCUS,.q_at=now,
                     .min_q=WX_Q_INITIAL,.max_q=WX_Q_INITIAL};
}
static inline void wx_admitted(wx_budget_t *b,uint32_t t){
    if(b->tx_started){
        uint32_t dt=t-b->tx_prev;
        if(dt<b->tx_floor||!b->tx_floor)b->tx_floor=dt;
        if(dt<50u)b->tx_fast++;
        if(dt>=165u)b->tx_slow++;
    }
    b->tx_prev=t;b->tx_started=1;
}
/* Sample every complete compressed picture, including those discarded
 * after encoding. Protect speech on a persistent backlog. A fixed queue
 * floor alone is not evidence that the link has stopped draining. */
static inline unsigned wx_measure(wx_budget_t *b,uint32_t bytes,uint32_t level,uint32_t holds,uint32_t now){
    b->count++;b->total+=bytes;b->q_sum+=b->q;
    if(b->goal==WX_JPEG_FOCUS)b->detailed++;
    if(b->limit)b->reduced++;
    if(b->limit==9u)b->at_9fps++;
    if(b->q>=20u)b->q20++;
    if(b->q<=WX_Q_MIN)b->at_min++;
    if(bytes>=4000u&&bytes<=5800u)b->band++;
    if(bytes>6000u)b->over++;
    if(bytes>b->encoded_max)b->encoded_max=bytes;
    b->sum+=bytes;
    if(level>22528u)b->high++;
    if(level<1024u && holds==b->last_held){
        if(b->empty_run<6u)++b->empty_run;
    }else b->empty_run=0;
    b->last_held=holds;
    if(++b->n<WX_OBSERVE)return 0;
    uint32_t mean=(b->sum+WX_OBSERVE/2u)/WX_OBSERVE;
    /* At QVGA, continuously reducing quality to Q9 costs most of the
     * fine detail. If short stalls recur, space new captures before
     * taking detail away. A constant queue offset is not a stall.
     * Audio deferrals and persistent pressure still shed bytes first. */
    uint32_t skipped=holds-b->rejects,waited=b->waits-b->last_waits;
    uint32_t speech=b->speech-b->last_speech;
    /* Do not throttle a fully drained queue because of a single old
     * outage at the start of this sample. Retain pressure if it recurs,
     * speech yielded, or the send buffer stayed high. */
    if(b->empty_run>=5u&&!waited&&!speech&&b->high<3u)skipped=0;
    bool hard=b->high>=6u || skipped>=4u || speech>=2u;
    bool tight=b->high>=3u || skipped>=2u || speech!=0u;
    /* A successful short drain did not lose a frame. Only dense
     * rechecks justify one step. Reduce further for actual missed
     * pictures, speech priority, or sustained high queue occupancy. */
    bool transient=waited>=4u;
    bool quiet=waited<=3u && !tight;
    uint32_t target=b->goal, limit=b->limit;
    b->rejects=holds;b->last_waits=b->waits;b->last_speech=b->speech;
    b->n=b->sum=b->high=0;
    if(hard){
        limit=9u;
        target=target>WX_JPEG_DETAIL?WX_JPEG_DETAIL:
               target>WX_JPEG_GOAL?WX_JPEG_GOAL:target>4560u?4560u:4280u;
    }else if(tight){
        /* Two missed slots reduce capture by one step. Shrink the
         * payload when reduced cadence alone fails to clear the queue. */
        if(speech||b->high>=3u)limit=9u;
        else limit=!limit?11u:limit>9u?limit-1u:9u;
        if((b->limit && b->limit<=10u) || speech || b->high>=3u){
            target=target>WX_JPEG_CLEAR?WX_JPEG_CLEAR:
                   target>WX_JPEG_DETAIL?WX_JPEG_DETAIL:
                   target>WX_JPEG_MID?WX_JPEG_MID:
                   target>WX_JPEG_GOAL?WX_JPEG_GOAL:
                   target>4560u?4560u:4280u;
        }
    }else if(transient&&!limit){
        limit=11u;
    }
    if(!quiet)b->clear_run=0;
    else{
        if(b->clear_run<5u)b->clear_run++;
        /* Two windows of timely drainage suffice for a rate probe.
         * Keep a longer hold for quality to avoid codec churn. */
        if(b->clear_run>=2u&&limit)limit=limit>=11u?0u:limit+1u;
        if(b->clear_run>=4u&&target<WX_JPEG_FOCUS){
            target=target<WX_JPEG_GOAL?WX_JPEG_GOAL:
                   target<WX_JPEG_DETAIL?WX_JPEG_DETAIL:
                   target<WX_JPEG_CLEAR?WX_JPEG_CLEAR:WX_JPEG_FOCUS;
            b->clear_run=2;
        }
    }
    if(limit!=b->limit)b->changes_fps++;
    if(target<b->goal)b->reductions++;
    if(target>b->goal)b->upgrades++;
    b->goal=target;b->limit=limit;
    if(tight)b->calm=0;
    else if(b->calm<5u)b->calm++;
    if(b->failed||b->changes>=WX_MAX_RECONFIG)return 0;
    /* Bounded, asymmetric dead band. The lower threshold avoids a
     * quality increase during blockage. One bad frame cannot retrigger
     * reconfiguration, and there is never a second encode of a frame. */
    uint32_t quality=b->q;
    if(mean>b->goal+240u){
        if(b->changes&&now-b->q_at<1650u)return 0;
        uint32_t delta=(mean-b->goal)*quality*3u/(2u*mean);
        if(!delta)delta=1;
        if(delta>7u)delta=7u;
        quality=quality>WX_Q_MIN+delta?quality-delta:WX_Q_MIN;
    }else if(mean+370u<b->goal&&b->calm>=3u&&!skipped&&now-b->q_at>=3400u){
        uint32_t delta=(b->goal-mean)*quality*3u/(2u*b->goal);
        if(!delta)delta=1;
        if(delta>5u)delta=5u;
        quality=quality+delta<WX_Q_MAX?quality+delta:WX_Q_MAX;
    }
    return quality==b->q?0u:quality;
}
/* The earlier deadline tracks phase. The later of that deadline and
 * the minimum frame interval is the next actual wakeup. Reclaim at most
 * 30 ms per picture following a short stall. Reset after long pauses. */
static inline uint32_t wx_receive_next(wx_budget_t *b,uint32_t *phase,uint32_t actual,uint32_t age){
    uint32_t elapsed=actual-b->last_rx;
    if(!b->rx_started||elapsed>445u)*phase=actual;
    if(!b->rx_started)b->rx_first=actual;
    else{
        if(elapsed>b->rx_max)b->rx_max=elapsed;
        if(elapsed>=250u)b->rx_slow++;
    }
    if(age>b->rx_age_max)b->rx_age_max=age;
    b->rx_age_sum+=age;
    if((int32_t)(actual-*phase)>205)*phase=actual-205u;
    b->last_rx=actual;b->rx_started=1;
    *phase+=WX_RX_PERIOD;
    return (int32_t)(*phase-actual)<WX_RX_MIN?actual+WX_RX_MIN:*phase;
}
#endif
