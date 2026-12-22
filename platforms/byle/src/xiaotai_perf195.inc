/* 195. Only the dialogue owner changes clock requests and affinity.
 * Keep the SDK worker, stack, semaphore, priority and KWS lifecycle. */
static volatile struct {
    unsigned before,base,after,low,high,exit_hz,released,samples,below;
    unsigned oldcore,bound,restored,core[2],valid,invalid,wall,cpu,callback;
    unsigned peak_wall,peak_cpu,late,preempted;
#ifdef XIAOTAI_PACE206
    unsigned peak_end_ms,long_calls;
#endif
} p195;
#ifdef XIAOTAI_195D1
static unsigned held195 XBB_STORAGE;
/* The SDK packages .data separately and clears .bss. Spinlock RAM is
 * outside both ranges and must be initialized even after warm reset. */
void x195d_init(void){__atomic_store_n(&held195,0U,__ATOMIC_RELEASE);}
#else
static unsigned held195;
#endif
unsigned x195_held(void){return __atomic_load_n(&held195,__ATOMIC_ACQUIRE);}
#ifndef XIAOTAI_195D1
static volatile struct {
    unsigned owner,away,off,paused;
} sched195 XBB_STORAGE;
static struct {
    unsigned begin,initial,prd,cb_start,cb_off,cb_cpu,cb_seen,err;
} span195;
#else
static struct { unsigned begin,prd; } span195;
#endif

static unsigned x195_hz(void)
{
    int hz=clk_get("sys");
    return hz>0?(unsigned)hz:0;
}
#ifndef XIAOTAI_195D1
static unsigned x195_affinity(void)
{
    /* Pinned system_br28.a: os_task_get_handle returns OSGetTaskTcb.
     * OS_CoreAffinitySet itself dereferences the TCB without a null check.
     * No deletion is allowed between keep_ans and KWS restart. */
    CPU_CRITICAL_ENTER();
    struct os_tcb *t=os_task_get_handle("byle_ans");
    unsigned c=t?t->OSCoreAffinity:9U;
    CPU_CRITICAL_EXIT();
    return c;
}
#endif
static void x195_begin(unsigned before)
{
    if(x195_held())return;
    memset((void *)&p195,0,sizeof(p195));
#ifndef XIAOTAI_195D1
    memset((void *)&sched195,0,sizeof(sched195));
#endif
    memset(&span195,0,sizeof(span195));
    p195.before=before;
    p195.base=x195_hz();
    /* exit_keep_ans has removed the SDK's KWS request. Reclaim it only
     * for the AI lease, before starting either audio device. */
    clock_add_set(KWS_CLK);
    __atomic_store_n(&held195,1U,__ATOMIC_RELEASE);
    p195.after=x195_hz();
    p195.restored=9;
#ifdef XIAOTAI_195D1
    /* No TCB lookup, writes or rescheduling. Use actual per-block CPU. */
    p195.oldcore=p195.bound=9;
#else
    p195.oldcore=x195_affinity();
    if(p195.oldcore==0)OS_CoreAffinitySet("byle_ans",1);
    p195.bound=x195_affinity();
#endif
}
static void x195_end(void)
{
    if(!x195_held())return;
#ifndef XIAOTAI_195D1
    if(p195.oldcore==0 && x195_affinity()==1)
        OS_CoreAffinitySet("byle_ans",0);
    p195.restored=x195_affinity();
#endif
    p195.exit_hz=x195_hz();
    clock_remove_set(KWS_CLK);
    p195.released=x195_hz();
    __atomic_store_n(&held195,0U,__ATOMIC_RELEASE);
}
#ifndef XIAOTAI_195D1
/* Called only on switches to/from the currently measured TCB.
 * The elapsed interval includes IRQ work on that task. */
static inline __attribute__((always_inline)) void x195_switch(unsigned c,unsigned prev,
                                                             unsigned next,unsigned now)
{
    unsigned owner=sched195.owner;
    if(!owner || c>1 || prev==next)return;
    if(prev==owner){
        sched195.away=now;sched195.paused=1;
    }else if(next==owner && sched195.paused){
        sched195.off+=now-sched195.away;
        sched195.paused=0;
    }
}
static unsigned x195_stamp(unsigned *off)
{
    /* Read the timestamp and off-task time as a pair across preemption. */
    unsigned v=sched195.off,t=d3_clock();
    if(v!=sched195.off){
        v=sched195.off;t=d3_clock();
        if(v!=sched195.off)span195.err=1;
    }
    *off=v;
    return t;
}
#endif
/* Algorithm task only. 0/3 bound the official ansA wrapper. 1/2
 * delimit the synchronous PCM callback inside that call. */
void x195_mark(unsigned event)
{
    if(event==0){
        unsigned c=d191_cpu();
        if(((p195.core[0]+p195.core[1])&63U)==0){
            unsigned hz=x195_hz();
            p195.samples++;
            if(!p195.low || hz<p195.low)p195.low=hz;
            if(hz>p195.high)p195.high=hz;
            if(hz!=192000000U)p195.below++;
        }
        p195.core[c]++;
        span195.prd=D191_PRD+1U;
#ifdef XIAOTAI_195D1
        span195.begin=d3_clock();
#else
        span195.cb_seen=span195.err=span195.cb_cpu=0;
        sched195.off=sched195.paused=0;
        sched195.owner=X7_SELF();
        unsigned off;
        unsigned start=x195_stamp(&off);
        span195.begin=start;
        span195.initial=off;
        if(!sched195.owner)span195.err=1;
#endif
        return;
    }
#ifdef XIAOTAI_195D1
    if(event!=3)return;
    unsigned elapsed=d3_clock()-span195.begin,prd=span195.prd;
    if(prd<10000U || D191_PRD+1U!=prd || elapsed>prd*200U){
        p195.invalid++;return;
    }
#else
    unsigned off,t=x195_stamp(&off);
    off-=span195.initial;
    if(event==1){
        span195.cb_start=t;
        span195.cb_off=off;
        span195.cb_seen++;
        return;
    }
    if(event==2){
        unsigned elapsed=t-span195.cb_start,away=off-span195.cb_off;
        if(away>elapsed)span195.err=1;
        else span195.cb_cpu=elapsed-away;
        return;
    }
    sched195.owner=0;
    unsigned elapsed=t-span195.begin,prd=span195.prd;
    if(span195.err || span195.cb_seen!=1 || prd<10000U || D191_PRD+1U!=prd ||
       elapsed>prd*200U || off>elapsed || span195.cb_cpu>elapsed-off){
        p195.invalid++;return;
    }
#endif
    /* TTMR is the 10 ms tick timer. Use its live period, independent
     * of SYS frequency. The SDK uses integral ticks per microsecond. */
    unsigned ticks=prd/10000U;
    if(prd%10000U){p195.invalid++;return;}
    unsigned wall=elapsed/ticks;
    p195.valid++;p195.wall+=wall;
#ifdef XIAOTAI_PACE206
    if(wall>p195.peak_wall)p195.peak_end_ms=XBB_CLOCK();
    if(wall>=40000U)++p195.long_calls;
#endif
    if(wall>p195.peak_wall)p195.peak_wall=wall;
    if(wall>=16000U)p195.late++;
#ifndef XIAOTAI_195D1
    unsigned cpu=(elapsed-off)/ticks;
    p195.cpu+=cpu;p195.callback+=span195.cb_cpu/ticks;
    if(cpu>p195.peak_cpu)p195.peak_cpu=cpu;
    if(off)p195.preempted++;
#endif
}
static int x195_format(char *line,unsigned size,unsigned now,unsigned seq,
                       unsigned part,unsigned overflow)
{
    if(!seq)return 0;
#ifdef XIAOTAI_PACE206
    if(part==2)return snprintf(line,size,"[X206W] %u %u %u:%u:%u\n",
        now,seq,p195.peak_wall,p195.peak_end_ms,p195.long_calls);
#endif
    if(part==0)return snprintf(line,size,
        "[X195F] %u %u %u:%u:%u %u:%u:%u:%u %u:%u %u:%u:%u %u:%u\n",
        now,seq,p195.before,p195.base,p195.after,p195.low,p195.high,
        p195.samples,p195.below,p195.exit_hz,p195.released,
        p195.oldcore,p195.bound,p195.restored,p195.core[0],p195.core[1]);
#ifdef XIAOTAI_195D1
    return snprintf(line,size,"[X195W] %u %u %u:%u %u:%u %u %u %u\n",
        now,seq,p195.valid,p195.invalid,p195.wall,p195.peak_wall,
        p195.late,overflow,span195.prd);
#else
    return snprintf(line,size,"[X195T] %u %u %u:%u %u:%u:%u %u:%u %u:%u %u %u\n",
        now,seq,p195.valid,p195.invalid,p195.wall,p195.cpu,p195.callback,
        p195.peak_wall,p195.peak_cpu,p195.late,p195.preempted,overflow,span195.prd);
#endif
}
