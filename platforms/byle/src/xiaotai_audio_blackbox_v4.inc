/* RAM-only observer. A nonblocking diagnostic lock never governs media.
 * All callers are tasks; the DAC IRQ and its publication stay unchanged.
 * One bank is frozen for the summary worker, avoiding a second 16 KB copy. */
#ifdef XIAOTAI_LEAN205
/* Short tail only. Full-session totals are independent of these rings. */
#define X4_TICKS 20U
#define X4_SECONDS 8U
#else
#ifdef XIAOTAI_DIAG191
/* D3 trades 100 ms history for task and phase timing. Keep 60 one-second bins. */
#define X4_TICKS 80U
#else
#define X4_TICKS 600U
#endif
#define X4_SECONDS 60U
#endif
typedef struct {
    unsigned ms,generation;
    int rc;
    unsigned values[20];
} x5_snapshot;
typedef struct {
    uint32_t tick;
    uint16_t callbacks,admitted,audio_q,gap_ms,ts_gap_q,full,busy,unknown,clip,gap_seen;
} x4_rx_bin;
typedef struct {
    uint32_t second,rx_q,write_ms;
    uint16_t qmin,qmax,zeros,empty_ms,busy_ms,gate_ms,empty_n,busy_n,gate_n,clip;
} x4_sec_bin;
_Static_assert(sizeof(x4_rx_bin)==24,"100ms record ABI");
_Static_assert(sizeof(x4_sec_bin)==32,"1s record ABI");
static struct {
    unsigned id,codec,start,end,last_tick,last_second,have_rx,last_rx;
    unsigned have_ts,last_ts,last_audio_q,pending,concurrent,ts_back,ts_overlap;
    unsigned wait_reason,wait_at,recover_mask,miss_base,miss_end,late_end;
    unsigned failures[4],wait_ms[4],recoveries[4],unavailable,saturated;
    x4_rx_bin rx[X4_TICKS];
    x4_sec_bin sec[X4_SECONDS];
    x5_snapshot trp[X4_SECONDS];
#if XBB6_ENABLED
    x6_row net[X6_CAP];
#endif
    unsigned snapshots;
} x4 XBB_STORAGE;
static xbb_word x4_active XBB_STORAGE;
#if XBB7_ENABLED
#include "xiaotai_xbb7.inc"
#endif
static xbb_word x4_bank XBB_STORAGE; /* 0 free, 1 recording/frozen, 2 printing */
static xbb_word x4_abandoned XBB_STORAGE;
static xbb_word x4_owner XBB_STORAGE;
static xbb_word x4_wait_valid XBB_STORAGE,x4_take_reason XBB_STORAGE;
static atomic_uint x4_lock XBB_STORAGE, x4_misses XBB_STORAGE, x4_late XBB_STORAGE;

static int x4_enter(void)
{
    unsigned empty=0;
    if(atomic_compare_exchange_strong_explicit(&x4_lock,&empty,1,
            memory_order_acquire,memory_order_relaxed))return 1;
    atomic_fetch_add_explicit(&x4_misses,1,memory_order_relaxed);return 0;
}
static void x4_leave(void){atomic_store_explicit(&x4_lock,0,memory_order_release);}
static void x4_init(void)
{
    atomic_init(&x4_lock,0);atomic_init(&x4_misses,0);atomic_init(&x4_late,0);
    xbb_word_init(&x4_active,0);xbb_word_init(&x4_bank,0);xbb_word_init(&x4_abandoned,0);
    xbb_word_init(&x4_owner,0);
    xbb_word_init(&x4_wait_valid,0);xbb_word_init(&x4_take_reason,0);
}
static void x4_begin(unsigned id,unsigned codec,unsigned at)
{
    xbb_store(&x4_active,0);
    xbb_store(&x4_wait_valid,0);
    if(!x4_enter())return;
    if(xbb_load(&x4_bank) && !xbb_load(&x4_abandoned)){x4_leave();return;}
    memset(&x4,0,sizeof(x4));x4.id=id;x4.codec=codec;x4.start=at;
#if XBB7_ENABLED
    x7_begin();
#endif
    x4.miss_base=atomic_load_explicit(&x4_misses,memory_order_relaxed);
    xbb_store(&x4_owner,id);xbb_store(&x4_abandoned,0);xbb_store(&x4_bank,1);xbb_store(&x4_active,id);
    x4_leave();
}
static void x4_u16(uint16_t *p,unsigned n,uint16_t *clip,unsigned bit)
{
    if(n>65535U-*p){*p=65535U;*clip|=(uint16_t)(1U<<bit);++x4.saturated;}
    else *p=(uint16_t)(*p+n);
}
static unsigned x4_index(unsigned at,unsigned divisor)
{
    unsigned delta=at-x4.start;
    if(delta>0x7fffffffU)return UINT32_MAX;
    return delta/divisor;
}
/* Use the frozen v4 bank and its lock. No additional timer or transport reads. */
void xbb_transport(unsigned at,unsigned generation,int rc,const unsigned *values)
{
#ifdef XIAOTAI_DIAG193
    d193_net(at,generation,rc,values);
#endif
    unsigned id=xbb_load(&x4_active);
    if(!id || !x4_enter())return;
    unsigned ms=x4_index(at,1);
    if(id==xbb_load(&x4_active) && ms!=UINT32_MAX && (rc || values)){
#if XBB6_ENABLED
        x6_sample(&x4.net[x4.snapshots%X6_CAP],at,ms);
#if XBB7_ENABLED
        x7_sample(id,x4.snapshots%X6_CAP,generation,rc?NULL:values+20);
#ifdef XIAOTAI_DIAG191
        d191_sample(ms);
#endif
#endif
#endif
        x5_snapshot *p=&x4.trp[x4.snapshots++%X4_SECONDS];
        p->ms=ms;p->generation=generation;p->rc=rc;
        if(!rc)memcpy(p->values,values,sizeof(p->values));
    }
    x4_leave();
}
static x4_rx_bin *x4_rx(unsigned at)
{
    unsigned tick=x4_index(at,100);if(tick==UINT32_MAX)return NULL;
    if(tick>x4.last_tick)x4.last_tick=tick;
    if(x4.last_tick-tick>=X4_TICKS)return NULL;
    x4_rx_bin *b=&x4.rx[tick%X4_TICKS];
    if(b->tick!=tick+1){memset(b,0,sizeof(*b));b->tick=tick+1;}
    return b;
}
static x4_sec_bin *x4_sec(unsigned at)
{
    unsigned sec=x4_index(at,1000);if(sec==UINT32_MAX)return NULL;
    if(sec>x4.last_second)x4.last_second=sec;
    if(x4.last_second-sec>=X4_SECONDS)return NULL;
    x4_sec_bin *b=&x4.sec[sec%X4_SECONDS];
    if(b->second!=sec+1){memset(b,0,sizeof(*b));b->second=sec+1;b->qmin=UINT16_MAX;}
    return b;
}
static void x4_depth(x4_sec_bin *b,int depth)
{
    if(!b || depth<0)return;
    if((unsigned)depth<b->qmin)b->qmin=(uint16_t)depth;
    if((unsigned)depth>b->qmax)b->qmax=(uint16_t)depth;
}
unsigned xbb_rx_enter(unsigned codec,uint32_t at,uint32_t ts)
{
    (void)ts;
    unsigned id=xbb_load(&x4_active);if(!id || !x4_enter())return 0;
    if(id!=xbb_load(&x4_active) || codec!=x4.codec){x4_leave();return 0;}
#if XBB7_ENABLED
    x7_audio(id);
#if XIAOTAI_DIAG_PROFILE == 189
    if(at-x4.start>=7000U && at-x4.start<0x80000000U && ++x8_rx==300)
        xbb_store(&x8_arm,at);
#endif
#endif
    x4_rx_bin *b=x4_rx(at);
#ifdef XIAOTAI_DIAG191
    unsigned slot=x4_index(at,100)-160u;
    if(slot<200){
        uint16_t *g=d191_gaps[slot];
        if(g[0]<65535)++g[0];
        unsigned dt=at-x4.last_rx;
        if(x4.have_rx&&dt>g[1])g[1]=dt>65535?65535:(uint16_t)dt;
    }
#endif
    if(b){
        x4_u16(&b->callbacks,1,&b->clip,0);
        if(x4.have_rx){
            b->gap_seen|=1;
            unsigned gap=at-x4.last_rx;
            if(gap>65535U){b->gap_ms=65535;b->clip|=8U;++x4.saturated;}
            else if(gap>b->gap_ms)b->gap_ms=(uint16_t)gap;
        }
    }
    if(x4.pending)++x4.concurrent;
    ++x4.pending;x4.have_rx=1;x4.last_rx=at;x4_leave();return id;
}
void xbb_rx_done(unsigned id,uint32_t at,uint32_t ts,
                 unsigned samples,unsigned rate,unsigned outcome,int depth)
{
    if(!id)return;
    if(!x4_enter())return;
    if(id!=xbb_load(&x4_active)){
        atomic_fetch_add_explicit(&x4_late,1,memory_order_relaxed);x4_leave();return;
    }
    if(x4.pending)--x4.pending;
    x4_rx_bin *b=x4_rx(at);x4_sec_bin *s=x4_sec(at);x4_depth(s,depth);
    unsigned q=rate==16000?samples/8U:rate==8000?samples/4U:0;
    if(b){
        if(!rate)x4_u16(&b->unknown,1,&b->clip,7);
        else x4_u16(&b->audio_q,q,&b->clip,2);
        if(outcome==0)x4_u16(&b->admitted,1,&b->clip,1);
        if(outcome==1)x4_u16(&b->full,1,&b->clip,5);
        if(outcome==2)x4_u16(&b->busy,1,&b->clip,6);
        if(ts!=UINT32_MAX && rate && x4.have_ts){
            unsigned delta=ts-x4.last_ts;
            if(delta>0x7fffffffU)++x4.ts_back;
            else if(delta>0x7fffffffU/2U || delta*2U>x4.last_audio_q){
                unsigned gap=delta>0x7fffffffU/2U?UINT32_MAX:delta*2U-x4.last_audio_q;
                x4_u16(&b->ts_gap_q,gap,&b->clip,4);
            }else if(delta*2U<x4.last_audio_q)++x4.ts_overlap;
        }
        if(ts!=UINT32_MAX && rate)b->gap_seen|=2;
    }
    if(s){s->rx_q+=q;if(!rate)s->clip|=128U;}
    if(ts!=UINT32_MAX && rate){x4.have_ts=1;x4.last_ts=ts;x4.last_audio_q=q;}
    else x4.have_ts=0;
    x4_leave();
}
void xbb_take(unsigned reason,uint32_t at,int depth)
{
    xbb_store(&x4_take_reason,reason);
    if(!xbb_load(&x4_active) || !x4_enter())return;
    if(!xbb_load(&x4_active)){x4_leave();return;}
    x4_sec_bin *s=x4_sec(at);x4_depth(s,depth);x4.wait_reason=reason;
    if(reason>=1 && reason<=3){
        ++x4.failures[reason];x4.recover_mask|=1U<<reason;
        if(s){uint16_t *p=reason==1?&s->empty_n:reason==2?&s->busy_n:&s->gate_n;
            x4_u16(p,1,&s->clip,reason+3);}
    }else if(!reason){
        for(unsigned r=1;r<=3;++r)if(x4.recover_mask&(1U<<r))++x4.recoveries[r];
        x4.recover_mask=0;
    }else ++x4.unavailable;
    x4_leave();
}
void xbb_take_sleep_before(uint32_t at)
{
    xbb_store(&x4_wait_valid,0);
    if(!xbb_load(&x4_active) || !x4_enter())return;
    if(xbb_load(&x4_active)){x4.wait_at=at;xbb_store(&x4_wait_valid,1);}
    x4_leave();
}
void xbb_take_sleep_after(uint32_t at)
{
    if(!xbb_load(&x4_wait_valid))return;
    xbb_store(&x4_wait_valid,0);
    if(!xbb_load(&x4_active) || !x4_enter())return;
    if(!xbb_load(&x4_active)){x4_leave();return;}
    unsigned r=xbb_load(&x4_take_reason),from=x4.wait_at,total=at-from;
    if(r>=1 && r<=3 && total<=0x7fffffffU){
        x4.wait_ms[r]+=total;
        if(total>60000U)from=at-60000U;
        /* Split a real scheduler sleep across second boundaries. */
        while(from!=at){
            unsigned elapsed=from-x4.start,part=1000U-elapsed%1000U;
            if(part>at-from)part=at-from;
            x4_sec_bin *s=x4_sec(from);
            if(s){uint16_t *p=r==1?&s->empty_ms:r==2?&s->busy_ms:&s->gate_ms;
                x4_u16(p,part,&s->clip,r);}
            from+=part;
        }
    }
    x4_leave();
}
void xbb_written(uint32_t at,unsigned duration)
{
    if(!xbb_load(&x4_active) || !x4_enter())return;
    if(xbb_load(&x4_active)){x4_sec_bin *s=x4_sec(at);if(s)s->write_ms+=duration;}
    x4_leave();
}
static void x4_zero(unsigned at)
{
    if(!xbb_load(&x4_active) || !x4_enter())return;
    if(xbb_load(&x4_active)){x4_sec_bin *s=x4_sec(at);if(s)x4_u16(&s->zeros,1,&s->clip,0);}
    x4_leave();
}
static void x4_end(unsigned id)
{
    if(xbb_load(&x4_active)==id)xbb_store(&x4_active,0);
#if XBB7_ENABLED
    if(!xbb_load(&x4_active))xbb_store(&x7_owner,0);
#endif
}
static void x4_abandon(unsigned id)
{
    if(xbb_load(&x4_owner)==id)xbb_store(&x4_abandoned,1);
}
static void x4_number(unsigned value,unsigned clipped)
{
    char text[16];
    if(clipped)XBB_OUTPUT("NA");
    else{snprintf(text,sizeof(text),"%u",value);XBB_OUTPUT(text);}
}
/* Independent summary task only. Frozen bank never copied onto task stacks. */
__attribute__((noinline)) static void x4_print(unsigned id,unsigned end)
{
    char line[180];unsigned locked=0;
    for(unsigned n=0;n<4 && !locked;++n)locked=x4_enter();
    if(!locked){snprintf(line,sizeof(line),"[XBB4] id=%u state=NA reason=observer_busy\n",id);XBB_OUTPUT(line);x4_abandon(id);return;}
    if(x4.id!=id || xbb_load(&x4_active)){
        x4_leave();snprintf(line,sizeof(line),"[XBB4] id=%u state=NA reason=bank_busy\n",id);XBB_OUTPUT(line);return;
    }
    x4.end=end;x4.miss_end=atomic_load_explicit(&x4_misses,memory_order_relaxed)-x4.miss_base;
    x4.late_end=atomic_load_explicit(&x4_late,memory_order_relaxed);
    xbb_store(&x4_bank,2);x4_leave();
    unsigned last=x4_index(end,100),first=last>=X4_TICKS?last-X4_TICKS+1:0;
    unsigned slast=x4_index(end,1000),sfirst=slast>=X4_SECONDS?slast-X4_SECONDS+1:0;
    if(last==UINT32_MAX || slast==UINT32_MAX){
        snprintf(line,sizeof(line),"[XBB4] id=%u state=NA reason=clock_invalid\n",id);
        XBB_OUTPUT(line);xbb_store(&x4_bank,0);return;
    }
    snprintf(line,sizeof(line),"[XBB4] id=%u start=%u end=%u rx_range=%u:%u sec_range=%u:%u observer_miss=%u",
        id,x4.start,end,first,last,sfirst,slast,x4.miss_end);XBB_OUTPUT(line);
    snprintf(line,sizeof(line)," pending=%u rx_late=%u concurrent=%u ts_back=%u ts_overlap=%u clipped=%u unavailable=%u state=%s\n",
        x4.pending,x4.late_end,x4.concurrent,x4.ts_back,x4.ts_overlap,x4.saturated,x4.unavailable,
        x4.miss_end||x4.pending||x4.concurrent?"partial":"complete");XBB_OUTPUT(line);
    snprintf(line,sizeof(line),"[XBB4T] id=%u empty=%u:%u:%u lock_busy=%u:%u:%u gate_wait=%u:%u:%u open_mask=%u\n",
        id,x4.failures[1],x4.wait_ms[1],x4.recoveries[1],x4.failures[2],x4.wait_ms[2],x4.recoveries[2],
        x4.failures[3],x4.wait_ms[3],x4.recoveries[3],x4.recover_mask);XBB_OUTPUT(line);
    unsigned base=x4.snapshots>X4_SECONDS?x4.snapshots-X4_SECONDS:0;
    while(base<x4.snapshots && x4.trp[base%X4_SECONDS].ms/1000U<sfirst)++base;
    snprintf(line,sizeof(line),"[XBB5H] id=%u total=%u kept=%u sparse_rx=1\n",id,x4.snapshots,x4.snapshots-base);XBB_OUTPUT(line);
#if XBB6_ENABLED
    unsigned first6=x4.snapshots>X6_CAP?x4.snapshots-X6_CAP:0;
#if XBB7_ENABLED
    x7_print(id,first6,x4.snapshots);
#endif
    for(unsigned k=first6;k<x4.snapshots;++k){
        const x6_row *p=&x4.net[k%X6_CAP];
        snprintf(line,sizeof(line),"[XBB6] id=%u ms=%u v=",id,p->ms);XBB_OUTPUT(line);
        for(unsigned j=0;j<X6_FIELDS;++j){
            snprintf(line,sizeof(line),"%s%u",j?":":"",(unsigned)p->v[j]);XBB_OUTPUT(line);
        }
        XBB_OUTPUT("\n");
        if((k&3U)==3U)XBB_PAUSE_OUTPUT();
    }
#endif
    for(unsigned k=base;k<x4.snapshots;++k){
        const x5_snapshot *p=&x4.trp[k%X4_SECONDS];
        snprintf(line,sizeof(line),"[XBB5] id=%u ms=%u gen=%u rc=%d n=",id,p->ms,p->generation,p->rc);XBB_OUTPUT(line);
        if(p->rc)XBB_OUTPUT("NA");
        else for(unsigned j=0;j<20;++j){
            snprintf(line,sizeof(line),"%s%u",j?":":"",p->values[j]);XBB_OUTPUT(line);
        }
        XBB_OUTPUT("\n");
        if((k&3U)==3U)XBB_PAUSE_OUTPUT();
    }
    for(unsigned sec=sfirst;sec<=slast;++sec){
        const x4_sec_bin *b=&x4.sec[sec%X4_SECONDS];
        snprintf(line,sizeof(line),"[XBB4S] id=%u sec=%u s=",id,sec);XBB_OUTPUT(line);
        if(b->second!=sec+1){XBB_OUTPUT("0:0:NA:NA:0:0:0:0:0:0:0 clip=0\n");continue;}
        unsigned values[]={b->rx_q,b->write_ms,b->qmin,b->qmax,b->zeros,b->empty_ms,b->busy_ms,b->gate_ms,b->empty_n,b->busy_n,b->gate_n};
        for(unsigned j=0;j<11;++j){
            if(j)XBB_OUTPUT(":");
            unsigned clip=j>=4?(b->clip&(1U<<(j-4))):j==2||j==3?b->qmin==UINT16_MAX:j==0?b->clip&128U:0;
            x4_number(values[j],clip);
        }
        snprintf(line,sizeof(line)," clip=%u\n",b->clip);XBB_OUTPUT(line);
    }
    unsigned printed=0;
    for(unsigned tick=first;tick<=last;++tick){
        const x4_rx_bin *b=&x4.rx[tick%X4_TICKS];
        if(b->tick!=tick+1)continue;
        ++printed;
        snprintf(line,sizeof(line),"[XBB4R] id=%u tick=%u r=",id,tick);XBB_OUTPUT(line);
        unsigned values[]={b->callbacks,b->admitted,b->audio_q,b->gap_ms,b->ts_gap_q,b->full,b->busy,b->unknown};
        for(unsigned j=0;j<8;++j){if(j)XBB_OUTPUT(":");x4_number(values[j],(b->clip&(1U<<j)) || (j==3 && !(b->gap_seen&1)) || (j==4 && !(b->gap_seen&2)) || (j==2 && b->unknown));}
        snprintf(line,sizeof(line)," clip=%u\n",b->clip);XBB_OUTPUT(line);
    }
    snprintf(line,sizeof(line),"[XBB5END] id=%u rx_rows=%u\n",id,printed);XBB_OUTPUT(line);
    xbb_store(&x4_bank,0);
}
