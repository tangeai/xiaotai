/* Included by the existing logger TU: no SDK file-list or audio policy change.
 * Producers never format, allocate, wait, or overwrite retained events. */
#include "xiaotai_mem_diag.h"
#if XIAOTAI_MEM_DIAG
#ifndef XMEM_HOST
#include "byle_compat.h"
#include "byle_osal.h"
#include "xiaotai_wake.h"
#endif
#include <string.h>
/* Quiet logging discards text unconditionally. Retain a single scratch
 * record for synchronous ansA snapshots instead of 24 undeliverable rows. */
#if defined(XIAOTAI_202D1) && XIAOTAI_QUIET_LOG
#define MEM_EVENTS 1U
#else
#define MEM_EVENTS 24U
#endif
typedef struct {
    uint32_t id, generation, tag, start_free, minimum, min_at, media_at;
    unsigned kind, ten_done, pre_end;
    const char *stage;
} mem_window_t;
typedef struct {
    uint32_t seq, at, phy, heap, heap_min, runs, aec_runs;
    mem_window_t window;
    const char *op;
    unsigned type, phase;
    int ans, enable, kws, rc;
} mem_event_t;
static struct {
    mem_window_t windows[2]; /* AI and an incoming offer can overlap. */
    mem_event_t events[MEM_EVENTS];
    unsigned head, count, seq, next_id, ans_runs, aec_runs, prompt;
    uint32_t global_min, global_at, global_id, last_sample, max_gap, report_at;
    const char *global_stage, *phase;
    unsigned global_kind;
    int ans, enable;
#ifdef XIAOTAI_DIAG193
    unsigned ans_open_mask,ans_phy[2],ans_heap[2];
#endif
} s_mem;
static atomic_uint s_mem_lock __attribute__((used,section(".sram_spinlock_section")));
static atomic_uint s_mem_overflow __attribute__((used,section(".sram_spinlock_section")));
static atomic_uint s_mem_contended __attribute__((used,section(".sram_spinlock_section")));
static atomic_uint s_mem_state_gap __attribute__((used,section(".sram_spinlock_section")));
static unsigned s_mem_ready;
/* Consumer owns this record across logger rejection; producers cannot replace it. */
static mem_event_t s_mem_output;
static unsigned s_mem_output_part, s_mem_turn;

void xiaotai_mem_init(void)
{
    if (s_mem_ready) return; /* Boot caller, before worker/timer publication. */
    memset(&s_mem,0,sizeof(s_mem));
    atomic_init(&s_mem_lock,0);atomic_init(&s_mem_overflow,0);atomic_init(&s_mem_contended,0);
    atomic_init(&s_mem_state_gap,0);
    s_mem.ans=s_mem.enable=-1;
    s_mem.global_min=UINT32_MAX;s_mem.global_stage=s_mem.phase="boot";
    s_mem_output_part=s_mem_turn=0;
    s_mem_ready=1;
}
static int mem_lock(void)
{
    unsigned empty=0;
    if (!s_mem_ready) return 0;
    if (atomic_compare_exchange_strong_explicit(&s_mem_lock,&empty,1,memory_order_acquire,memory_order_relaxed)) return 1;
    atomic_fetch_add_explicit(&s_mem_contended,1,memory_order_relaxed);return 0;
}
static void mem_unlock(void){atomic_store_explicit(&s_mem_lock,0,memory_order_release);}
#ifdef XIAOTAI_DIAG193
/* X193A keeps the legacy bypass field at 1 for existing readers. */
/* Read the existing SDK probe. Never call SSP or format while holding the lock.
 * Deltas bracket open and can include other tasks' allocations. */
int x193_ans_snapshot(char *line,unsigned cap,unsigned now)
{
    if(!mem_lock())return snprintf(line,cap,"[X193A] %u NA\n",now);
    unsigned gap=atomic_load(&s_mem_state_gap);
    int ans=gap?-1:s_mem.ans,enable=gap?-1:s_mem.enable;
    unsigned runs=s_mem.ans_runs,aec=s_mem.aec_runs;
    unsigned pair=s_mem.ans_open_mask;
    unsigned p0=s_mem.ans_phy[0],p1=s_mem.ans_phy[1];
    unsigned h0=s_mem.ans_heap[0],h1=s_mem.ans_heap[1];
    unsigned missed=atomic_load(&s_mem_contended);
    mem_unlock();
    if(pair!=3)return snprintf(line,cap,"[X193A] %u %d:%d:%u:%u %u NA %u\n",
        now,ans,enable,runs,aec,1U,missed);
    return snprintf(line,cap,"[X193A] %u %d:%d:%u:%u %u %u:%u:%u:%u %u\n",
        now,ans,enable,runs,aec,1U,p0,p1,h0,h1,missed);
}
#endif
static const char *mem_kind(unsigned k){return k==1?"ai":k==2?"wx_out":k==3?"wx_in":"idle";}
static const char *mem_bool(int n){return n<0?"NA":n?"1":"0";}
static mem_window_t *mem_find(uint32_t g)
{
    for(unsigned i=0;i<2;++i)if(s_mem.windows[i].id && s_mem.windows[i].generation==g)return &s_mem.windows[i];
    return NULL;
}
static void mem_measure(uint32_t at,uint32_t phy)
{
    if(atomic_exchange(&s_mem_state_gap,0))s_mem.ans=s_mem.enable=-1;
    if(s_mem.last_sample && at-s_mem.last_sample>s_mem.max_gap)s_mem.max_gap=at-s_mem.last_sample;
    s_mem.last_sample=at;
    mem_window_t *current=NULL;
    for(unsigned i=0;i<2;++i){
        mem_window_t *w=&s_mem.windows[i];if(!w->id)continue;
        if(phy<w->minimum){w->minimum=phy;w->min_at=at;}
        /* Prefer active media over an overlapping incoming offer. */
        if(!current || w->media_at)current=w;
    }
    if(phy<s_mem.global_min){
        s_mem.global_min=phy;s_mem.global_at=at;
        s_mem.global_kind=current?current->kind:0;s_mem.global_id=current?current->id:0;
        s_mem.global_stage=s_mem.phase?s_mem.phase:(current?current->stage:"idle");
    }
}
static mem_event_t *mem_enqueue(mem_window_t *w,const char *op,unsigned type,unsigned phase,int rc)
{
    uint32_t at=rtos_get_time(),phy=byle_get_free_physical_bytes();
    mem_measure(at,phy);
#if defined(XIAOTAI_202D1) && XIAOTAI_QUIET_LOG
    s_mem.count = 0;
#endif
    if(s_mem.count==MEM_EVENTS){atomic_fetch_add_explicit(&s_mem_overflow,1,memory_order_relaxed);return NULL;}
    mem_event_t *e=&s_mem.events[(s_mem.head+s_mem.count)%MEM_EVENTS];
    *e=(mem_event_t){.seq=++s_mem.seq,.at=at,.phy=phy,
        .heap=rtos_get_free_heap_size(),.heap_min=rtos_get_minimum_free_heap_size(),
        .runs=s_mem.ans_runs,.aec_runs=s_mem.aec_runs,.ans=s_mem.ans,.enable=s_mem.enable,
        .kws=xiaotai_wake_kws_running(),.op=op,.type=type,.phase=phase,.rc=rc};
    if(w)e->window=*w;
    ++s_mem.count;
    return e;
}
static void mem_finish(mem_window_t *w)
{
    if(!w->pre_end){w->stage="pre_end";mem_enqueue(w,"pre_end",0,0,-1);}
    w->stage="end";mem_enqueue(w,"end",2,0,-1);
    memset(w,0,sizeof(*w));
}
void xiaotai_mem_begin(unsigned kind,uint32_t generation,uint32_t tag)
{
    if(!mem_lock())return;
    mem_window_t *w=&s_mem.windows[kind==1?0:1];
    if(w->id)mem_finish(w);
    *w=(mem_window_t){.id=++s_mem.next_id,.generation=generation,.tag=tag,.kind=kind,
        .stage=kind==3?"incoming":"offer",.start_free=byle_get_free_physical_bytes(),
        .minimum=UINT32_MAX};
    if(!s_mem.prompt)s_mem.phase=NULL;
    mem_enqueue(w,w->stage,0,0,-1);mem_unlock();
}
void xiaotai_mem_bind_wechat(uint32_t g)
{
    if(!mem_lock())return;
    if(s_mem.windows[1].id)s_mem.windows[1].generation=g;
    mem_unlock();
}
void xiaotai_mem_tag(uint32_t g,uint32_t tag)
{
    if(!mem_lock())return;
    mem_window_t *w=mem_find(g);if(w)w->tag=tag;
    mem_unlock();
}
void xiaotai_mem_mark(uint32_t g,const char *stage)
{
    if(!mem_lock())return;
    mem_window_t *w=mem_find(g);
    if(w){
        if(strcmp(stage,"pre_end")==0 && w->pre_end){mem_unlock();return;}
        w->stage=stage;if(!s_mem.prompt)s_mem.phase=NULL;
        if(strcmp(stage,"media")==0 && !w->media_at)w->media_at=rtos_get_time();
        if(strcmp(stage,"pre_end")==0)w->pre_end=1;
        mem_enqueue(w,stage,0,0,-1);
    }
    mem_unlock();
}
void xiaotai_mem_phase(const char *stage)
{
    if(!mem_lock())return;
    s_mem.phase=stage;s_mem.prompt=stage && strcmp(stage,"prompt_begin")==0;
    mem_window_t *w=s_mem.windows[0].id?&s_mem.windows[0]:s_mem.windows[1].id?&s_mem.windows[1]:NULL;
    mem_enqueue(w,stage?stage:"prompt_end",0,0,-1);mem_unlock();
}
void xiaotai_mem_end(uint32_t g)
{
    if(!mem_lock())return;
    mem_window_t *w=mem_find(g);if(w)mem_finish(w);
    if(!s_mem.prompt)s_mem.phase=NULL;
    mem_unlock();
}
void xiaotai_mem_end_wechat(void)
{
    if(!mem_lock())return;
    if(s_mem.windows[1].id)mem_finish(&s_mem.windows[1]);
    if(!s_mem.prompt)s_mem.phase=NULL;
    mem_unlock();
}
void xiaotai_mem_component(const char *op,unsigned phase,int rc,int open,int enable)
{
    if(!mem_lock()){if(s_mem_ready)atomic_store(&s_mem_state_gap,1);return;}
    if(atomic_exchange(&s_mem_state_gap,0))s_mem.ans=s_mem.enable=-1;
    if(phase){if(open!=-2)s_mem.ans=open;if(enable!=-2)s_mem.enable=enable;}
    else if(strcmp(op,"ansA_open")==0 || strcmp(op,"ansA_close")==0){s_mem.ans=s_mem.enable=-1;}
    mem_window_t *w=s_mem.windows[0].id?&s_mem.windows[0]:s_mem.windows[1].id?&s_mem.windows[1]:NULL;
#ifdef XIAOTAI_DIAG193
    mem_event_t *sample=mem_enqueue(w,op,1,phase,rc);
    if(strcmp(op,"ansA_open")==0){
        if(!phase || !sample || rc!=0 || s_mem.ans_open_mask!=1)s_mem.ans_open_mask=0;
        if(sample && !phase){
            s_mem.ans_phy[0]=sample->phy;s_mem.ans_heap[0]=sample->heap;
            s_mem.ans_open_mask=1;
        }else if(sample && s_mem.ans_open_mask==1){
            s_mem.ans_phy[1]=sample->phy;s_mem.ans_heap[1]=sample->heap;
            s_mem.ans_open_mask=3;
        }
    }
#else
    mem_enqueue(w,op,1,phase,rc);
#endif
    mem_unlock();
}
void xiaotai_mem_run(int enabled)
{
    if(!mem_lock())return;
    ++s_mem.ans_runs;if(enabled==1)++s_mem.aec_runs;
    mem_unlock();
}
void xiaotai_mem_sample(void *unused)
{
    (void)unused;if(!mem_lock())return;
    uint32_t at=rtos_get_time();mem_measure(at,byle_get_free_physical_bytes());
    for(unsigned i=0;i<2;++i){
        mem_window_t *w=&s_mem.windows[i];
        if(w->id && w->media_at && !w->ten_done && at-w->media_at>=10000U){
            w->ten_done=1;w->stage="plus10s";mem_enqueue(w,"plus10s",0,0,-1);
        }
    }
    if((int32_t)(at-s_mem.report_at)>=0){
        mem_event_t *e=mem_enqueue(NULL,"lowwater",3,0,-1);s_mem.report_at=at+5000U;
        if(e){e->window=(mem_window_t){.id=s_mem.global_id,.kind=s_mem.global_kind,
            .minimum=s_mem.global_min,.min_at=s_mem.global_at,.stage=s_mem.global_stage,
            .start_free=s_mem.max_gap};}
    }
    mem_unlock();
}
void xiaotai_mem_poll(void)
{
    /* Alternate with netdiag/first-frame publisher; neither can starve. */
    if(s_mem_turn++%2U)return;
    if(!s_mem_output_part){
        if(!mem_lock())return;
        if(s_mem.count){s_mem_output=s_mem.events[s_mem.head];s_mem.head=(s_mem.head+1U)%MEM_EVENTS;--s_mem.count;s_mem_output_part=1;}
        mem_unlock();
    }
    if(!s_mem_output_part)return;
    mem_event_t *e=&s_mem_output;mem_window_t *w=&e->window;
    char rc_text[16], gen_text[16], tag_text[16];
    if(e->type==1 && e->phase && e->rc!=INT32_MIN)snprintf(rc_text,sizeof(rc_text),"%d",e->rc);
    else strcpy(rc_text,"NA");
    if(w->generation)snprintf(gen_text,sizeof(gen_text),"%u",w->generation);else strcpy(gen_text,"NA");
    if(w->tag)snprintf(tag_text,sizeof(tag_text),"%08x",w->tag);else strcpy(tag_text,"NA");
    int ok;
    if(s_mem_output_part==1){
        if(e->type==3)ok=xiaotai_log_try_write(XIAOTAI_LOG_INFO,"memdiag",
            "memglobal seq=%u min=%u at=%u kind=%s id=%u stage=%s sample_ms=100 max_gap_ms=%u overflow=%u missed=%u\n",
            e->seq,w->minimum,w->min_at,mem_kind(w->kind),w->id,w->stage,w->start_free,
            atomic_load(&s_mem_overflow),atomic_load(&s_mem_contended));
        else if(e->type==2)ok=xiaotai_log_try_write(XIAOTAI_LOG_INFO,"memdiag",
            "memcall end seq=%u id=%u gen=%s kind=%s min=%u at=%u peak_used=%u start_free=%u\n",
            e->seq,w->id,gen_text,mem_kind(w->kind),w->minimum,w->min_at,
            w->start_free>w->minimum?w->start_free-w->minimum:0,w->start_free);
        else ok=xiaotai_log_try_write(XIAOTAI_LOG_INFO,"memdiag",
            "memcall seq=%u part=1/2 id=%u gen=%s tag=%s kind=%s stage=%s at=%u physical_free=%u heap_free=%u heap_min=%u\n",
            e->seq,w->id,gen_text,tag_text,mem_kind(w->kind),e->op,e->at,e->phy,e->heap,e->heap_min);
    }else ok=xiaotai_log_try_write(XIAOTAI_LOG_INFO,"memdiag",
        "memcall seq=%u part=2/2 id=%u at=%u op=%s phase=%s rc=%s ansA=%s aec_enable=%s kws=%s ans_runs=%u aec_runs=%u\n",
        e->seq,w->id,e->at,e->op,e->type==1?(e->phase?"end":"begin"):"sample",
        rc_text,mem_bool(e->ans),mem_bool(e->enable),mem_bool(e->kws),e->runs,e->aec_runs);
    if(ok){if(e->type==3 || s_mem_output_part==2)s_mem_output_part=0;else s_mem_output_part=2;}
}
#endif
