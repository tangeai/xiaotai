/* Single playback-task owner of bb. IRQ is a single DAC-IRQ producer, with
 * atomic-word ordered ring publication; no locks, queries, allocation or IO in IRQ.
 * Readers have a bounded retry budget. Never treat failed snapshots as zeros. */
#include <stdatomic.h>
#include <stdint.h>
#ifndef XBB_NATIVE
#include <stdio.h>
#endif
#include <string.h>
#ifdef XBB_NATIVE
/* pi32 lowers even relaxed C atomics into __sync_* hardware-lock helpers.
 * This SPSC publication lives in uncached physical SRAM, never VM/cache RAM.
 * Use one aligned word instruction, hardware ordering (SDK arch_atomic_read
 * uses csync), AND compiler memory barriers. This is not volatile-only SMP IO.
 * Only the DAC IRQ writes; readers use the sequence snapshot below. */
#include "byle_ordered_word.h"
#else
typedef atomic_uint xbb_word;
#define xbb_load(p) atomic_load(p)
#define xbb_store(p,n) atomic_store(p,n)
#define xbb_word_init(p,n) atomic_init(p,n)
#endif
#ifndef XIAOTAI_XBB_DISABLE_MEMORY_TIMER
#define XIAOTAI_XBB_DISABLE_MEMORY_TIMER 1
#endif
#ifndef XIAOTAI_XBB_SUMMARY_TASK
#define XIAOTAI_XBB_SUMMARY_TASK 1
#endif
#ifndef XBB_START_SUMMARY_TASK
#define XBB_START_SUMMARY_TASK(cb) ((void)(cb),-1)
#define XBB_SUMMARY_WAIT() ((void)0)
#define XBB_SUMMARY_WAKE() ((void)0)
#endif
#define XBB_IRQ_SLOTS 32U
#define XBB_EVENT_SLOTS 64U
#define XBB_MEMORY_SLOTS 60U
#ifndef XBB_CLOCK
#define XBB_CLOCK() 0U
#endif
#ifndef XBB_PHYSICAL
#define XBB_PHYSICAL() UINT32_MAX
#endif
#ifndef XBB_HEAP
#define XBB_HEAP() UINT32_MAX
#endif
#ifndef XBB_START_MEMORY_TIMER
#define XBB_START_MEMORY_TIMER(cb) ((void)(cb),0U)
#endif
typedef struct { xbb_word seq,count,last,at[XBB_IRQ_SLOTS]; } xbb_irq_atomic;
static xbb_irq_atomic bb_irq XBB_STORAGE;
/* One SDK task-message callback producer, playback-task consumer. Immutable committed
 * slots within an epoch; end copies the snapshot before the next epoch starts.
 * Every shared word is atomic, including payloads and the active request. */
typedef struct { xbb_word at,phy,heap; } xbb_memory_slot;
static struct {
    xbb_word request,seq,epoch,count,callbacks,dropped,max_gap,clock_bad;
    xbb_memory_slot slots[XBB_MEMORY_SLOTS];
} bb_mem XBB_STORAGE;
static unsigned bb_mem_last,bb_memory_timer_id;
static void xbb_memory_tick(void *unused);
/* Boot initializes the SRAM atomics before any DAC handler registration. */
static unsigned bb_ready;
typedef struct { uint32_t count,last,first; unsigned lost; } xbb_irq_view;
typedef struct { uint32_t n,min,max,sum; } xbb_dist;
typedef struct { unsigned at,type,value; int queue; unsigned tail; } xbb_event;
typedef struct {
    unsigned active,id,codec,base_irq,seen_irq,irq_first,irq_last,irq_first_valid;
    unsigned snapshot_miss,irq_lost,triads,triad_lost,triad_missing,pre_return;
    unsigned pending,partial_at,partial_return,partial_irq,write_at,write_irq,write_irq_valid;
    unsigned last_write,last_write_valid,sleep_at,frame_retry,frame_retry_sum;
    unsigned q_na,zero_q,zero_empty,zero_na,zero_tail,buffer_na,clock_bad,overflow;
    unsigned accept_hist[6],gap_hist[6],errors,shorts,start,last_p,last_i,last_w;
    int queue;
    unsigned tail;
    xbb_dist accepted,write_ms,gap,decode,sleep_ms,frame_sleep,buffer,sleep_buffer,q;
    xbb_dist p_i,i_w,p_w;
    /* Capped circular FIFO: retain first 64, do not overwrite on overflow. */
    xbb_event events[XBB_EVENT_SLOTS];
    unsigned event_head,event_count,event_total,event_dropped;
} xbb_stats;
static xbb_stats bb;
static unsigned bb_next_id;
typedef struct {
    unsigned epoch,count,callbacks,dropped,max_gap,clock_bad,valid;
    struct { unsigned at,phy,heap; } slots[XBB_MEMORY_SLOTS];
} xbb_memory_view;
typedef struct {
    xbb_stats stats;
    xbb_memory_view memory;
    unsigned end,fault,timer,dropped;
} xbb_summary_record;
/* Fixed one-slot handoff. Producer writes only while state=0; worker owns
 * the entire immutable payload until it release-stores state=0. Physical SRAM
 * plus ordered word publication avoids cross-core VM/cache aliasing. No wait,
 * allocation, queue change or inline UART fallback on the playback path. */
static xbb_summary_record bb_summary XBB_STORAGE;
static xbb_word bb_summary_state XBB_STORAGE;
static unsigned bb_summary_dropped;
static int bb_summary_rc;
static xbb_word bb_playing XBB_STORAGE;
static void xbb_raw_output(const char *text){XBB_OUTPUT(text);}
#ifdef XIAOTAI_DIAG193
#include "xiaotai_diag193.inc"
#endif
static void xbb_ended_output(const char *text)
{
#if XIAOTAI_XBB_SUMMARY_TASK
    /* Diagnostic worker alone waits; playback never waits for UART. A new
     * session pauses further chunks of an older, deferred summary. */
#ifdef XIAOTAI_DIAG193
    if(xbb_load(&bb_playing)){
        d193_release();
        do { XBB_PAUSE_OUTPUT(); } while(xbb_load(&bb_playing) || !d193_claim());
    }
#else
    while(xbb_load(&bb_playing))XBB_PAUSE_OUTPUT();
#endif
#endif
    xbb_raw_output(text);
#ifdef XIAOTAI_203D1
    /* The worker already owns the diagnostic UART. Interleave only at
     * completed line boundaries, never inside a multi-chunk XBB record. */
    static unsigned due;
    size_t len=strlen(text);
    if(len && text[len-1]=='\n'){
        unsigned now=XBB_CLOCK();
        if((int)(now-due)>=0){
            due=now+50U;
            x202_emit_owned();
        }
    }
#endif
}
#undef XBB_OUTPUT
#define XBB_OUTPUT(text) xbb_ended_output(text)
#include "xiaotai_audio_blackbox_v4.inc"
#if XIAOTAI_XBB_SUMMARY_TASK
static void xbb_summary_worker(void *unused);
#endif

void xbb_init(void)
{
    if(bb_ready)return;
    xbb_word_init(&bb_irq.seq,0);xbb_word_init(&bb_irq.count,0);xbb_word_init(&bb_irq.last,0);
    for(unsigned i=0;i<XBB_IRQ_SLOTS;++i)xbb_word_init(&bb_irq.at[i],0);
    xbb_word_init(&bb_mem.request,0);xbb_word_init(&bb_mem.seq,0);
    xbb_word_init(&bb_mem.epoch,0);xbb_word_init(&bb_mem.count,0);
    xbb_word_init(&bb_mem.callbacks,0);xbb_word_init(&bb_mem.dropped,0);
    xbb_word_init(&bb_mem.max_gap,0);xbb_word_init(&bb_mem.clock_bad,0);
    for(unsigned i=0;i<XBB_MEMORY_SLOTS;++i){
        xbb_word_init(&bb_mem.slots[i].at,0);xbb_word_init(&bb_mem.slots[i].phy,0);
        xbb_word_init(&bb_mem.slots[i].heap,0);
    }
    memset(&bb,0,sizeof(bb));bb_next_id=0;bb_ready=1;
    bb_mem_last=0;bb_memory_timer_id=0;
    xbb_word_init(&bb_summary_state,0);bb_summary_dropped=0;bb_summary_rc=0;
    xbb_word_init(&bb_playing,0);
    x4_init();
#ifdef XIAOTAI_DIAG193
    d193_init();
#endif
#if XIAOTAI_XBB_SUMMARY_TASK
    bb_summary_rc=XBB_START_SUMMARY_TASK(xbb_summary_worker);
#ifdef XIAOTAI_DIAG193
    char init[48];
    int n=snprintf(init,sizeof(init),"[X193I] rc=%d\n",bb_summary_rc);
    d193_emit(init,n,sizeof(init));
#endif
#endif
#if !XIAOTAI_XBB_DISABLE_MEMORY_TIMER
    bb_memory_timer_id=XBB_START_MEMORY_TIMER(xbb_memory_tick);
#else
    (void)xbb_memory_tick; /* no registration; existing 100ms MEM_DIAG unchanged */
#endif
}
static void xbb_memory_tick(void *unused)
{
    (void)unused;
    unsigned epoch=xbb_load(&bb_mem.request);if(!epoch)return;
    unsigned at=XBB_CLOCK(),phy=UINT32_MAX,heap=UINT32_MAX;
    unsigned same=xbb_load(&bb_mem.epoch)==epoch;
    unsigned n=same?xbb_load(&bb_mem.count):0;
    if(n<XBB_MEMORY_SLOTS){phy=XBB_PHYSICAL();heap=XBB_HEAP();}
    /* A slow getter must not publish into a finished or replacement session. */
    if(xbb_load(&bb_mem.request)!=epoch)return;
    unsigned seq=xbb_load(&bb_mem.seq);xbb_store(&bb_mem.seq,seq+1);
    if(!same){
        xbb_store(&bb_mem.epoch,epoch);xbb_store(&bb_mem.count,0);
        xbb_store(&bb_mem.callbacks,0);xbb_store(&bb_mem.dropped,0);
        xbb_store(&bb_mem.max_gap,0);xbb_store(&bb_mem.clock_bad,0);
        bb_mem_last=at;
    }else{
        unsigned gap=at-bb_mem_last;
        if(gap>0x7fffffffU)xbb_store(&bb_mem.clock_bad,xbb_load(&bb_mem.clock_bad)+1);
        else if(gap>xbb_load(&bb_mem.max_gap))xbb_store(&bb_mem.max_gap,gap);
        bb_mem_last=at;
    }
    xbb_store(&bb_mem.callbacks,xbb_load(&bb_mem.callbacks)+1);
    if(n<XBB_MEMORY_SLOTS){
        xbb_store(&bb_mem.slots[n].at,at);xbb_store(&bb_mem.slots[n].phy,phy);
        xbb_store(&bb_mem.slots[n].heap,heap);xbb_store(&bb_mem.count,n+1);
    }else xbb_store(&bb_mem.dropped,xbb_load(&bb_mem.dropped)+1);
    xbb_store(&bb_mem.seq,seq+2);
}
/* No RMW/spin loop: only the one registered DAC IRQ writes this publication.
 * A thread must NEVER reset these counters while the DAC is running. */
__attribute__((noinline)) void xbb_irq_at(uint32_t now)
{
    if(!bb_ready)return;
    unsigned seq=xbb_load(&bb_irq.seq),n=xbb_load(&bb_irq.count);
    xbb_store(&bb_irq.seq,seq+1);
    xbb_store(&bb_irq.at[n%XBB_IRQ_SLOTS],now);
    xbb_store(&bb_irq.count,n+1);xbb_store(&bb_irq.last,now);
    xbb_store(&bb_irq.seq,seq+2);
}
static int xbb_irq_read(unsigned after,xbb_irq_view *v)
{
    for(unsigned attempt=0;attempt<4;++attempt){
        unsigned a=xbb_load(&bb_irq.seq);if(a&1U)continue;
        xbb_irq_view value;
        value.count=xbb_load(&bb_irq.count);value.last=xbb_load(&bb_irq.last);
        unsigned delta=value.count-after;
        value.lost=delta>XBB_IRQ_SLOTS;
        value.first=delta && !value.lost?xbb_load(&bb_irq.at[after%XBB_IRQ_SLOTS]):0;
        if(a==xbb_load(&bb_irq.seq)){*v=value;return 1;}
    }
    return 0;
}
static void xbb_add(xbb_dist *d,unsigned n)
{
    if(!d->n || n<d->min)d->min=n;
    if(n>d->max)d->max=n;
    ++d->n;
    if(UINT32_MAX-d->sum<n){d->sum=UINT32_MAX;++bb.overflow;}else d->sum+=n;
}
static unsigned xbb_elapsed(unsigned now,unsigned then)
{
    unsigned n=now-then;
    if(n>0x7fffffffU){++bb.clock_bad;return 0;}
    return n;
}
static void xbb_irqs(void)
{
    xbb_irq_view v;
    if(!xbb_irq_read(bb.base_irq,&v)){++bb.snapshot_miss;return;}
    if(!bb.irq_first_valid && v.count!=bb.base_irq){
        if(!v.lost){bb.irq_first=v.first;bb.irq_first_valid=1;}else ++bb.irq_lost;
    }
    bb.seen_irq=v.count-bb.base_irq;bb.irq_last=v.last;
}
void xbb_begin(unsigned codec,uint32_t now)
{
    xbb_store(&bb_playing,1);
    /* Existing media lifecycle serializes playback tasks. */
    memset(&bb,0,sizeof(bb));bb.id=++bb_next_id;bb.codec=codec;bb.start=now;bb.queue=-1;
    xbb_irq_view v;
    if(!xbb_irq_read(0,&v)){++bb.snapshot_miss;bb.base_irq=xbb_load(&bb_irq.count);}
    else bb.base_irq=v.count;
    bb.active=1;
#ifdef XIAOTAI_DIAG193
    xbb_store(&d193_id,bb.id);
#endif
    x4_begin(bb.id,codec,now);
    xbb_store(&bb_mem.request,bb.id);
}
static void xbb_event_at(unsigned type,unsigned at,unsigned value)
{
    ++bb.event_total;
    unsigned i=(bb.event_head+bb.event_count)%XBB_EVENT_SLOTS;
    if(bb.event_count==XBB_EVENT_SLOTS){++bb.event_dropped;bb.event_head=(bb.event_head+1U)%XBB_EVENT_SLOTS;}
    else ++bb.event_count;
    bb.events[i]=(xbb_event){at,type,value,type=='D'?-1:bb.queue,
        type=='D'?UINT32_MAX:bb.tail};
}
void xbb_queue(int depth,unsigned pending_bytes)
{
    if(!bb.active)return;
    bb.queue=depth;bb.tail=pending_bytes;
    if(depth<0)++bb.q_na;else xbb_add(&bb.q,(unsigned)depth);
}
static void xbb_buffer_sample(unsigned sleeping,unsigned at)
{
    int n=XBB_BUFFER();
    if(n<0){++bb.buffer_na;return;}
    xbb_add(&bb.buffer,(unsigned)n);
    if(sleeping)xbb_add(&bb.sleep_buffer,(unsigned)n);
    if(!n){
#ifdef XIAOTAI_DIAG193
        xbb_store(&d193_zero,xbb_load(&d193_zero)+1);
#endif
        x4_zero(at);
        if(bb.queue<0)++bb.zero_na;else if(bb.queue)++bb.zero_q;else ++bb.zero_empty;
        if(bb.tail)++bb.zero_tail;
        if(!sleeping)xbb_event_at('Z',at,0);
    }
}
void xbb_write_before(uint32_t now)
{
    if(!bb.active)return;
    xbb_irqs();
    if(bb.pending){
        xbb_irq_view v;
        if(!xbb_irq_read(bb.partial_irq,&v)){++bb.snapshot_miss;++bb.triad_lost;}
        else if(v.lost)++bb.triad_lost;
        else if(v.count==bb.partial_irq)++bb.triad_missing;
        else {
            ++bb.triads;bb.last_p=bb.partial_at;bb.last_i=v.first;bb.last_w=now;
            if((int32_t)(v.first-bb.partial_return)<0)++bb.pre_return;
            xbb_add(&bb.p_i,xbb_elapsed(v.first,bb.partial_at));
            xbb_add(&bb.i_w,xbb_elapsed(now,v.first));
            xbb_add(&bb.p_w,xbb_elapsed(now,bb.partial_at));
        }
        bb.pending=0;
    }
    xbb_buffer_sample(0,now);
    bb.write_at=now;
    xbb_irq_view v;
    bb.write_irq_valid=xbb_irq_read(0,&v);
    if(bb.write_irq_valid)bb.write_irq=v.count;else ++bb.snapshot_miss;
}
void xbb_write_after(uint32_t now,unsigned wanted,int accepted)
{
    if(!bb.active)return;
    unsigned elapsed=xbb_elapsed(now,bb.write_at);
    xbb_add(&bb.write_ms,elapsed);
    if(elapsed>5U)xbb_event_at('W',now,elapsed);
    if(accepted<0){++bb.errors;return;}
    unsigned n=(unsigned)accepted;
    xbb_add(&bb.accepted,n);
    unsigned bin=!n?0:n<=80?1:n<=160?2:n<=320?3:n<=640?4:5;
    ++bb.accept_hist[bin];
    if(n){
        if(bb.last_write_valid){
            unsigned gap=xbb_elapsed(now,bb.last_write);xbb_add(&bb.gap,gap);
            if(gap>=20U)xbb_event_at('G',now,gap);
            ++bb.gap_hist[!gap?0:gap<5?1:gap<10?2:gap<20?3:gap<40?4:5];
        }
        bb.last_write=now;bb.last_write_valid=1;
    }
    if(n<wanted){
        ++bb.shorts;bb.pending=bb.write_irq_valid;
        if(!bb.pending)++bb.triad_lost;
        bb.partial_at=bb.write_at;bb.partial_return=now;bb.partial_irq=bb.write_irq;
    }
}
void xbb_sleep_before(uint32_t now,int depth,unsigned pending_bytes)
{
    if(!bb.active)return;
    xbb_queue(depth,pending_bytes);xbb_buffer_sample(1,now);bb.sleep_at=now;
}
void xbb_sleep_after(uint32_t now,int depth,unsigned pending_bytes)
{
    if(!bb.active)return;
    unsigned elapsed=xbb_elapsed(now,bb.sleep_at);xbb_add(&bb.sleep_ms,elapsed);
    bb.frame_retry+=elapsed;++bb.frame_retry_sum;
    xbb_queue(depth,pending_bytes);xbb_buffer_sample(1,now);
}
void xbb_decode(uint32_t elapsed){if(bb.active){
    xbb_add(&bb.decode,elapsed);if(elapsed>15U)xbb_event_at('D',XBB_CLOCK(),elapsed);
}}
void xbb_frame_end(void)
{
    if(!bb.active)return;
    xbb_add(&bb.frame_sleep,bb.frame_retry);bb.frame_retry=0;
}
/* One physical line, bounded stack chunks. Bypass the lossy 256-byte logger
 * only here, after playback has stopped; no formatting/output in hot paths. */
static void xbb_print_dist(const char *name,const xbb_dist *d)
{
    char line[112];
    if(!d->n)snprintf(line,sizeof(line)," %s=NA",name);
    else snprintf(line,sizeof(line)," %s=%u,%u,%u,%u",name,d->n,d->min,d->max,d->sum);
    XBB_OUTPUT(line);
}
static void xbb_print_events(unsigned part,const xbb_stats *v)
{
    char line[128];
    snprintf(line,sizeof(line),"[XBB3E] id=%u part=%u/2 stored=%u total=%u dropped=%u",
        v->id,part,v->event_count,v->event_total,v->event_dropped);XBB_OUTPUT(line);
    if(v->event_count)snprintf(line,sizeof(line)," from=%u to=%u e=[",
        v->events[v->event_head].at,
        v->events[(v->event_head+v->event_count-1U)%XBB_EVENT_SLOTS].at);
    else snprintf(line,sizeof(line)," from=NA to=NA e=[");
    XBB_OUTPUT(line);
    unsigned first=(part-1U)*32U,limit=first+32U;
    if(limit>v->event_count)limit=v->event_count;
    for(unsigned i=first;i<limit;++i){
        const xbb_event *e=&v->events[(v->event_head+i)%XBB_EVENT_SLOTS];
        snprintf(line,sizeof(line),"%s%u:%c:%u:",i==first?"":",",e->at,(char)e->type,e->value);XBB_OUTPUT(line);
        if(e->queue<0)XBB_OUTPUT("NA");
        else{snprintf(line,sizeof(line),"%u",(unsigned)e->queue);XBB_OUTPUT(line);}
        if(e->tail==UINT32_MAX)XBB_OUTPUT(":NA");
        else{snprintf(line,sizeof(line),":%u",e->tail);XBB_OUTPUT(line);}
    }
    XBB_OUTPUT("]\n");
}
/* Capture on the producing task before a later session can replace the
 * timer epoch. Committed slots are immutable; snapshot retries are bounded. */
__attribute__((noinline)) static void xbb_capture_memory(xbb_memory_view *v,unsigned id)
{
    memset(v,0,sizeof(*v));
    for(unsigned attempt=0;attempt<4;++attempt){
        unsigned seq=xbb_load(&bb_mem.seq);if(seq&1U)continue;
        unsigned epoch=xbb_load(&bb_mem.epoch),count=xbb_load(&bb_mem.count);
        v->callbacks=xbb_load(&bb_mem.callbacks);v->dropped=xbb_load(&bb_mem.dropped);
        v->max_gap=xbb_load(&bb_mem.max_gap);v->clock_bad=xbb_load(&bb_mem.clock_bad);
        if(seq!=xbb_load(&bb_mem.seq))continue;
        v->valid=1;
        if(epoch!=id){v->callbacks=v->dropped=v->max_gap=v->clock_bad=0;return;}
        if(count>XBB_MEMORY_SLOTS){v->valid=0;return;}
        v->epoch=epoch;v->count=count;
        for(unsigned i=0;i<count;++i){
            v->slots[i].at=xbb_load(&bb_mem.slots[i].at);
            v->slots[i].phy=xbb_load(&bb_mem.slots[i].phy);
            v->slots[i].heap=xbb_load(&bb_mem.slots[i].heap);
        }
        return;
    }
}
static void xbb_print_memory(const xbb_summary_record *r)
{
    char line[160];const xbb_memory_view *v=&r->memory;
    snprintf(line,sizeof(line),"[XBB3M] id=%u timer=%u stored=",r->stats.id,r->timer);XBB_OUTPUT(line);
#if XIAOTAI_XBB_DISABLE_MEMORY_TIMER
    XBB_OUTPUT("NA callbacks=NA cap_drop=NA max_gap_ms=NA mem_clock_bad=NA mem_snap_miss=NA m=NA reason=disabled\n");return;
#endif
    if(!v->valid){XBB_OUTPUT("NA callbacks=NA cap_drop=NA max_gap_ms=NA mem_clock_bad=NA mem_snap_miss=1 m=NA\n");return;}
    snprintf(line,sizeof(line),"%u callbacks=%u cap_drop=%u max_gap_ms=",v->count,v->callbacks,v->dropped);XBB_OUTPUT(line);
    if(v->callbacks<2)XBB_OUTPUT("NA");else{snprintf(line,sizeof(line),"%u",v->max_gap);XBB_OUTPUT(line);}
    snprintf(line,sizeof(line)," mem_clock_bad=%u mem_snap_miss=0 m=[",v->clock_bad);XBB_OUTPUT(line);
    for(unsigned i=0;i<v->count;++i){
        unsigned at=v->slots[i].at,phy=v->slots[i].phy,heap=v->slots[i].heap;
        snprintf(line,sizeof(line),"%s%u:",i?",":"",at);XBB_OUTPUT(line);
        if(phy==UINT32_MAX)XBB_OUTPUT("NA");else{snprintf(line,sizeof(line),"%u",phy);XBB_OUTPUT(line);}
        XBB_OUTPUT(":");
        if(heap==UINT32_MAX)XBB_OUTPUT("NA");else{snprintf(line,sizeof(line),"%u",heap);XBB_OUTPUT(line);}
    }
    XBB_OUTPUT("]\n");
}
__attribute__((noinline)) static void xbb_print_summary(const xbb_summary_record *r)
{
    const xbb_stats *v=&r->stats;unsigned now=r->end,fault=r->fault;
    char line[220];
    snprintf(line,sizeof(line),"[XBB2] id=%u codec=%u start=%u end=%u irq=%u first=",
        v->id,v->codec,v->start,now,v->seen_irq);XBB_OUTPUT(line);
    if(v->irq_first_valid)snprintf(line,sizeof(line),"%u",v->irq_first);else snprintf(line,sizeof(line),"NA");
    XBB_OUTPUT(line);
    if(v->seen_irq)snprintf(line,sizeof(line)," last=%u",v->irq_last);else snprintf(line,sizeof(line)," last=NA");
    XBB_OUTPUT(line);
    snprintf(line,sizeof(line)," snap_miss=%u irq_lost=%u tri=%u,%u,%u,%u pending=%u",
        v->snapshot_miss,v->irq_lost,v->triads,v->triad_missing,v->triad_lost,v->pre_return,v->pending);XBB_OUTPUT(line);
    if(v->triads)snprintf(line,sizeof(line)," points=%u,%u,%u",v->last_p,v->last_i,v->last_w);
    else snprintf(line,sizeof(line)," points=NA");
    XBB_OUTPUT(line);
    xbb_print_dist("pi_ms",&v->p_i);xbb_print_dist("iw_ms",&v->i_w);xbb_print_dist("pw_ms",&v->p_w);
    xbb_print_dist("accepted_B",&v->accepted);
    snprintf(line,sizeof(line)," accepted_hist=%u,%u,%u,%u,%u,%u short=%u err=%u",
        v->accept_hist[0],v->accept_hist[1],v->accept_hist[2],v->accept_hist[3],v->accept_hist[4],v->accept_hist[5],v->shorts,v->errors);XBB_OUTPUT(line);
    xbb_print_dist("buf_raw",&v->buffer);xbb_print_dist("sleep_buf_raw",&v->sleep_buffer);
    snprintf(line,sizeof(line)," floor=NA interior_samples=0 zero_q=%u zero_empty=%u zero_qNA=%u zero_tail=%u bufNA=%u",
        v->zero_q,v->zero_empty,v->zero_na,v->zero_tail,v->buffer_na);XBB_OUTPUT(line);
    xbb_print_dist("queue_frames",&v->q);
    xbb_print_dist("decode_ms",&v->decode);xbb_print_dist("write_ms",&v->write_ms);
    xbb_print_dist("sleep_ms",&v->sleep_ms);xbb_print_dist("frame_sleep_ms",&v->frame_sleep);xbb_print_dist("gap_ms",&v->gap);
    snprintf(line,sizeof(line)," gap_hist=%u,%u,%u,%u,%u,%u qNA=%u clock_bad=%u sum_overflow=%u fault=%u",
        v->gap_hist[0],v->gap_hist[1],v->gap_hist[2],v->gap_hist[3],v->gap_hist[4],v->gap_hist[5],v->q_na,v->clock_bad,v->overflow,fault);XBB_OUTPUT(line);
    snprintf(line,sizeof(line)," summary_task=%u summary_drop=%u\n",
        (unsigned)XIAOTAI_XBB_SUMMARY_TASK,r->dropped);XBB_OUTPUT(line);
    xbb_print_events(1,v);xbb_print_events(2,v);xbb_print_memory(r);
    x4_print(v->id,now);
}

#if XIAOTAI_XBB_SUMMARY_TASK
static void xbb_summary_drain(void)
{
    if(xbb_load(&bb_summary_state)!=1U)return;
#ifdef XIAOTAI_DIAG193
    if(xbb_load(&bb_playing) || !d193_claim())return;
    xbb_store(&d193_worker,bb_summary.stats.id);
#endif
    xbb_print_summary(&bb_summary);
#ifdef XIAOTAI_DIAG193
    xbb_store(&d193_done,bb_summary.stats.id);
    d193_release();
#endif
    xbb_store(&bb_summary_state,0);
}
static void xbb_summary_worker(void *unused)
{
    (void)unused;
    for(;;){
#ifdef XIAOTAI_DIAG193
        int wait=XBB_SUMMARY_WAIT();
        xbb_store(&d193_checks,xbb_load(&d193_checks)+1);
        if(xbb_load(&bb_summary_state)==1U)xbb_store(&d193_wait_result,(unsigned)wait);
#else
        XBB_SUMMARY_WAIT();
#endif
        xbb_summary_drain();
    }
}
#endif
__attribute__((noinline)) void xbb_end(uint32_t now,unsigned fault)
{
#ifdef XIAOTAI_DIAG193
    xbb_store(&d193_exit,bb.id);
#endif
    if(!bb.active)return;
    xbb_irqs();bb.active=0;xbb_store(&bb_mem.request,0);
    x4_end(bb.id);
    xbb_store(&bb_playing,0);
#if XIAOTAI_XBB_SUMMARY_TASK
    if(bb_summary_rc || xbb_load(&bb_summary_state)){
#ifdef XIAOTAI_DIAG193
        xbb_store(&d193_drop,bb_summary_dropped+1);
#endif
        ++bb_summary_dropped;x4_abandon(bb.id);return; /* diagnostic loss; never stall media */
    }
#endif
    memcpy(&bb_summary.stats,&bb,sizeof(bb));
    xbb_capture_memory(&bb_summary.memory,bb.id);
    bb_summary.end=now;bb_summary.fault=fault;bb_summary.timer=bb_memory_timer_id;
    bb_summary.dropped=bb_summary_dropped;
#if XIAOTAI_XBB_SUMMARY_TASK
    xbb_store(&bb_summary_state,1);
#ifdef XIAOTAI_DIAG193
    int post=XBB_SUMMARY_WAKE();
    xbb_store(&d193_post,(unsigned)post);
#else
    XBB_SUMMARY_WAKE();
#endif
#else
    xbb_print_summary(&bb_summary);
#endif
}
