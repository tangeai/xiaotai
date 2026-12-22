/* BR28 193D1. Never gate these boot totals on XBB bank ownership, net
 * snapshots, or delivery of the CPU1 -> CPU0 summary semaphore. */
#if ((XIAOTAI_DIAG_PROFILE < 193 || XIAOTAI_DIAG_PROFILE > 209)) || !XIAOTAI_XBB_SUMMARY_TASK
#error 193D1 requires the 193 audio baseline and summary worker
#endif
#ifdef XIAOTAI_WX196
/* Written only by the RTC audio owner. The existing XBB7 session gate
 * resets these before publishing an owner, then detaches it at x4_end. */
static xbb_word dq196[9];
extern unsigned x196_round(void);
#endif
static atomic_uint d193_push[4] XBB_STORAGE;
static atomic_uint d193_uart XBB_STORAGE;
static xbb_word d193_id XBB_STORAGE, d193_zero XBB_STORAGE;
static xbb_word d193_exit XBB_STORAGE, d193_worker XBB_STORAGE, d193_done XBB_STORAGE;
static xbb_word d193_post XBB_STORAGE, d193_drop XBB_STORAGE;
static xbb_word d193_checks XBB_STORAGE, d193_wait_result XBB_STORAGE;
static struct {
    unsigned at,gen,sent,retx,rx,wr,valid;
    unsigned reported,id,active,last,slow,total,ans_due;
} d193; /* control-task only after boot */
#ifdef XBB_NATIVE
extern int x193_ans_snapshot(char *line, unsigned capacity, unsigned ms);
#endif
static void d193_init(void)
{
    for(unsigned i=0;i<4;i++)atomic_init(&d193_push[i],0);
    atomic_init(&d193_uart,0);
#ifdef XIAOTAI_195D1
    extern void x195d_init(void);
    x195d_init();
#endif
    xbb_word_init(&d193_id,0);xbb_word_init(&d193_zero,0);
    xbb_word_init(&d193_exit,0);xbb_word_init(&d193_worker,0);
    xbb_word_init(&d193_done,0);xbb_word_init(&d193_drop,0);
    xbb_word_init(&d193_post,UINT32_MAX);
    xbb_word_init(&d193_checks,0);xbb_word_init(&d193_wait_result,UINT32_MAX);
}
static void d193_result(int rc)
{
    unsigned bin=rc==0?0U:rc==-3?1U:rc==-2?2U:3U;
    atomic_fetch_add_explicit(&d193_push[bin],1,memory_order_relaxed);
}
static void d193_net(unsigned now,unsigned gen,int rc,const unsigned *v)
{
    d193.valid=!rc && v && gen;
    if(!d193.valid)return;
    d193.at=now;d193.gen=gen;d193.sent=v[20];d193.retx=v[21];d193.rx=v[0];d193.wr=v[19];
}
static int d193_claim(void)
{
    unsigned free=0;
    return atomic_compare_exchange_strong_explicit(&d193_uart,&free,1,
        memory_order_acquire,memory_order_relaxed);
}
static void d193_release(void){atomic_store_explicit(&d193_uart,0,memory_order_release);}
#ifdef XIAOTAI_195D1
/* Task transitions only. Skip a busy UART and never wait on its owner. */
void x195d_note(const char *line)
{
    if(!d193_claim())return;
    xbb_raw_output(line);
    d193_release();
}
#endif
static void d193_emit(char *s,int n,unsigned size)
{
    if(n>0 && (unsigned)n<size)xbb_raw_output(s);
}
#ifdef XIAOTAI_202D1
#include "xiaotai_handoff202.inc"
#endif
/* Once per existing control poll second. Only the control task and the
 * summary worker can own the diagnostic UART. Never block for the worker. */
__attribute__((noinline)) void x193_poll(unsigned now)
{
    unsigned active=xbb_load(&bb_playing),id=xbb_load(&d193_id);
    unsigned push[4],total=0;
    for(unsigned i=0;i<4;i++){
        push[i]=atomic_load_explicit(&d193_push[i],memory_order_relaxed);
        total+=push[i];
    }
#ifdef XIAOTAI_195D1
    /* Capture KWS before an early first wake, without a new timer. */
    extern unsigned x195d_boot_hz(void);
    static unsigned boot_seen;
    if(!boot_seen && now>=8000U && !active && d193_claim()){
        boot_seen=1;
        char boot[68];
        int n=snprintf(boot,sizeof(boot),"[X195K] %u %d %d %u\n",now,
            xiaotai_wake_kws_running(),xiaotai_wake_mic_open(),x195d_boot_hz());
        d193_emit(boot,n,sizeof(boot));
        d193_release();
    }
#endif
    unsigned changed=!d193.reported || id!=d193.id || active!=d193.active;
#ifdef XIAOTAI_LEAN205
    /* Session edges and a single fallback line every 15 s. */
    unsigned slow=0;
    unsigned due=changed || (active && now-d193.last>=15000U);
#else
    unsigned slow=!active && (!d193.reported || now-d193.slow>=30000U);
    unsigned due=changed || slow || ((active || total!=d193.total) && now-d193.last>=5000U);
#endif
    /* Control is the only formatter. Avoid a large temporary on its stack.
     * Stagger the ansA record so active polls never send two lines at once. */
    static char line[160];
#if defined(XIAOTAI_AEC194) && defined(XBB_NATIVE)
    extern int x194_format(char *,unsigned,unsigned,unsigned);
    static unsigned reported194;
#ifndef XIAOTAI_LEAN205
    static unsigned next194,part194;
#endif
#ifdef XIAOTAI_PERF195
    extern unsigned x195_seq(void);
    extern unsigned x195_held(void);
#endif
    extern unsigned x194_finished(void);
    unsigned finished=x194_finished();
#ifdef XIAOTAI_PERF195
    /* The SSP closes before the DAC. Re-emit after the clock is released. */
    if(x195_held())finished=0;
#endif
    if(!active && finished && finished!=reported194)due=slow=1;
#ifndef XIAOTAI_LEAN205
    if(!due && active && (int32_t)(now-next194)>=0 && d193_claim()){
        int len;
#ifdef XIAOTAI_PERF195
        if(part194>=3)
            len=x195_format(line,sizeof(line),now,x195_seq(),part194-3,s_audio.overflows);
        else
#endif
            len=x194_format(line,sizeof(line),now,part194);
        d193_emit(line,len,sizeof(line));
        d193_release();
#ifdef XIAOTAI_PERF195
        part194=(part194+1)%5;
#else
        part194=(part194+1)%3;
#endif
        next194=now+3000U;
        return;
    }
#endif
#endif
    if(!due){
#if defined(XBB_NATIVE) && !defined(XIAOTAI_LEAN205)
        if(active && (int32_t)(now-d193.ans_due)>=0 && d193_claim()){
            int length=x193_ans_snapshot(line,sizeof(line),now);
            d193_emit(line,length,sizeof(line));
            d193.ans_due=now+15000U;
            d193_release();
        }
#endif
        return;
    }
    if(!d193_claim())return;
    char net[64]="NA";
    if(active && d193.valid && now-d193.at<1000U){
        int n=snprintf(net,sizeof(net),"%u:%u:%u:%u:%u",d193.gen,d193.sent,d193.retx,d193.rx,d193.wr);
        if(n<1 || (unsigned)n>=sizeof(net))strcpy(net,"NA");
    }
    int n=snprintf(line,sizeof(line),"[X193U] %u %u %u %u:%u:%u:%u %s %u\n",
        now,id,active,push[0],push[1],push[2],push[3],net,xbb_load(&d193_zero));
    d193_emit(line,n,sizeof(line));
    if(slow || (changed && !active)){
        n=snprintf(line,sizeof(line),"[X193S] %u %d %u:%u:%u:%u:%u:%u:%u:%u\n",
             now,bb_summary_rc,xbb_load(&d193_exit),xbb_load(&bb_summary_state),
             xbb_load(&d193_post),xbb_load(&d193_worker),xbb_load(&d193_done),xbb_load(&d193_drop),
             xbb_load(&d193_checks),xbb_load(&d193_wait_result));
        d193_emit(line,n,sizeof(line));
#if defined(XIAOTAI_AEC194) && defined(XBB_NATIVE)
        for(unsigned i=0;i<4;i++){
            int len=x194_format(line,sizeof(line),now,i);
            d193_emit(line,len,sizeof(line));
        }
#ifdef XIAOTAI_PERF195
        for(unsigned i=0;i<2;i++){
            int len=x195_format(line,sizeof(line),now,x195_seq(),i,s_audio.overflows);
            d193_emit(line,len,sizeof(line));
        }
#endif
#ifdef XIAOTAI_195D2
        /* Only stopped sessions, after capture has joined and the clock is released. */
        if(finished && finished!=reported194){
#ifdef XIAOTAI_ECHO208
            extern int x208_format(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<2;i++)
                d193_emit(line,x208_format(line,sizeof(line),now,finished,i),sizeof(line));
#endif
#if !defined(XIAOTAI_UDP205) && !defined(XIAOTAI_LEAN205)
/* Preserve 205REC flash layout by omitting old WeChat-only report formatting. */
#ifdef XIAOTAI_WX196
            if(xbb_load(dq196)==finished){
                int len=snprintf(line,sizeof(line),"[X196D] %u %u %u %u %u:%u:%u:%u:%u\n",
                    now,finished,xbb_load(dq196+1),xbb_load(dq196+3),
                    xbb_load(dq196+4),xbb_load(dq196+5),xbb_load(dq196+6),
                    xbb_load(dq196+7),xbb_load(dq196+8));
                d193_emit(line,len,sizeof(line));
            }
            extern int x196_format(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<8;i++){
                int len=x196_format(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
#ifdef XIAOTAI_WX197
            extern int br28_format197(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<12;i++){
                int len=br28_format197(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
            #ifdef XIAOTAI_WX198
            extern int br28_format198(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<6;i++){
                int len=br28_format198(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
            #ifdef XIAOTAI_WX199
            extern int br28_format199(char *,unsigned,unsigned,unsigned,unsigned);
            extern int phone199_format(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<7;i++){
                int len=br28_format199(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
            for(unsigned i=0;i<2;i++){
                int len=phone199_format(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
#endif /* legacy WeChat reports */
#ifdef XIAOTAI_199D1
            extern int br28_formatD1(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<15;i++){
                int len=br28_formatD1(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
#ifdef XIAOTAI_WX200
            extern int br28_format200(char *,unsigned,unsigned,unsigned,unsigned);
            extern int phone200_format(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<4;i++){
                int len=phone200_format(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
                len=br28_format200(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
#ifdef XIAOTAI_WX201
            extern int br28_format201(char *,unsigned,unsigned,unsigned,unsigned);
            extern int phone201_format(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<4;i++){
                int len=phone201_format(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
                len=br28_format201(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
    #ifdef XIAOTAI_WX202
        extern int br28_format202(char *,unsigned,unsigned,unsigned,unsigned);
        extern int phone202_format(char *,unsigned,unsigned,unsigned,unsigned);
        for(unsigned i=0;i<2;i++){
            int len=phone202_format(line,sizeof(line),now,finished,i);
            d193_emit(line,len,sizeof(line));
            len=br28_format202(line,sizeof(line),now,finished,i);
            d193_emit(line,len,sizeof(line));
        }
#endif
#ifdef XIAOTAI_WX203
#ifdef XIAOTAI_PACE206
        extern int br28_format206(char *,unsigned,unsigned,unsigned,unsigned);
        extern int br28_format197(char *,unsigned,unsigned,unsigned,unsigned);
        extern int x196_format(char *,unsigned,unsigned,unsigned,unsigned);
        for(unsigned i=0;i<4;i++)
            d193_emit(line,br28_format206(line,sizeof(line),now,finished,i),sizeof(line));
        for(unsigned i=2;i<=6;i++)
            d193_emit(line,x196_format(line,sizeof(line),now,finished,i),sizeof(line));
        for(unsigned i=0;i<=6;i++)
            if(i<=2 || i==6)d193_emit(line,br28_format197(line,sizeof(line),now,finished,i),sizeof(line));
        d193_emit(line,x195_format(line,sizeof(line),now,finished,2,s_audio.overflows),sizeof(line));
#endif
        extern int br28_format203(char *,unsigned,unsigned,unsigned,unsigned);
        extern int phone203_format(char *,unsigned,unsigned,unsigned);
        for(unsigned i=0;i<8;i++){
            int len=br28_format203(line,sizeof(line),now,finished,i);
            d193_emit(line,len,sizeof(line));
        }
        d193_emit(line,phone203_format(line,sizeof(line),now,finished),sizeof(line));
#endif
#ifdef XIAOTAI_VOICE204
        extern int x204_format(char *,unsigned,unsigned,unsigned);
        d193_emit(line,x204_format(line,sizeof(line),now,finished),sizeof(line));
#endif
#ifndef XIAOTAI_LEAN205
        extern int x195q_format(char *,unsigned,unsigned,unsigned,unsigned);
            for(unsigned i=0;i<13;i++){
                int len=x195q_format(line,sizeof(line),now,finished,i);
                d193_emit(line,len,sizeof(line));
            }
#endif
        }
#endif
        reported194=finished;
#endif
        d193.slow=now;
    }
#ifdef XBB_NATIVE
    if(changed && active)d193.ans_due=now+2000U;
    if(!active && (slow || changed)){
        n=x193_ans_snapshot(line,sizeof(line),now);
        d193_emit(line,n,sizeof(line));
    }
#endif
    d193.reported=1;d193.last=now;d193.total=total;d193.id=id;d193.active=active;
    d193_release();
}
