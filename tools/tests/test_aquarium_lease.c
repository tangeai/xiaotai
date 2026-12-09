#include "xiaotai_script_lease.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static lua_app_package_t business;
static script_lease_pool_t pool;
static script_lease_slot_t slots[SCRIPT_LEASE_SLOTS];
static script_checkpoint_pending_t ledger;
static lua_app_checkpoint_t scene;
static const int32_t saved[LUA_APP_SAVE_WORDS]={4,123,0,0};
static const lua_app_input_t idle={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
static pthread_mutex_t shared_runtime_lock=PTHREAD_MUTEX_INITIALIZER;
static size_t max_overlap;
static uint64_t max_standby_wall,max_standby_cpu;

typedef struct {
    pthread_t task;
    pthread_mutex_t mutex;
    pthread_cond_t event;
    script_lease_t lease;
    uint64_t clock;
    uint64_t actual_us,cpu_us;
    size_t resident,peak;
    bool arrived,paused,continue_work,shared_lock;
} worker_t;

static uint64_t clock_us(void *context)
{
    return *(const uint64_t *)context;
}

static uint64_t read_clock(clockid_t id)
{
    struct timespec now;
    assert(!clock_gettime(id,&now));
    return (uint64_t)now.tv_sec*1000000+now.tv_nsec/1000;
}

static uint64_t cpu_us(void *unused)
{
    (void)unused;
    return read_clock(CLOCK_THREAD_CPUTIME_ID);
}

static void open_slot(worker_t *w,script_lease_slot_t *slot)
{
    const uint64_t began=read_clock(CLOCK_MONOTONIC),start_cpu=cpu_us(NULL);
    script_engine_close(&slot->engine);
    slot->engine=(script_engine_t){.checkpoint_role=LUA_APP_CHECKPOINT_BUSINESS,
        .probe_cpu=cpu_us,.deadline_us=script_frame_commit_deadline(slot->deadline),
        .checkpoint_reopen_cpu_us=SCRIPT_WORK_CPU_US};
    slot->result=script_engine_open(&slot->engine,&business,clock_us,&w->clock,NULL,NULL);
    w->actual_us=read_clock(CLOCK_MONOTONIC)-began;
    w->cpu_us=cpu_us(NULL)-start_cpu;
    w->resident=script_engine_used(&slot->engine);
}

static void *run_worker(void *context)
{
    worker_t *w=context;
    script_lease_slot_t *slot=script_lease_claim(&pool,w->lease);
    assert(slot);
    assert(!pthread_mutex_lock(&w->mutex));
    if (w->paused) {
        if (w->shared_lock) assert(!pthread_mutex_lock(&shared_runtime_lock));
        open_slot(w,slot);
    }
    w->arrived=true;
    assert(!pthread_cond_signal(&w->event));
    while (w->paused && !w->continue_work)
        assert(!pthread_cond_wait(&w->event,&w->mutex));
    assert(!pthread_mutex_unlock(&w->mutex));

    if (!w->paused) {
        if (w->shared_lock) assert(!pthread_mutex_lock(&shared_runtime_lock));
        open_slot(w,slot);
    }
    /* Deliberately miss a cancel check to exercise fencing a READY result
     * with staged effects. The virtual wall clock is injected by the test. */
    const uint64_t invoke=read_clock(CLOCK_MONOTONIC),cpu_invoke=cpu_us(NULL);
    if (slot->result==LUA_APP_OK && w->cpu_us<SCRIPT_WORK_CPU_US) {
        slot->engine.checkpoint_cpu_us=SCRIPT_WORK_CPU_US-w->cpu_us;
        slot->result=script_engine_checkpoint_step(&slot->engine,&slot->input,slot->words,&slot->snapshot,
            &slot->proposal,&slot->frame,slot->deadline,&slot->timing);
    } else if (slot->result==LUA_APP_OK) slot->result=LUA_APP_CPU_TIME;
    w->actual_us+=read_clock(CLOCK_MONOTONIC)-invoke;
    w->cpu_us+=cpu_us(NULL)-cpu_invoke;
    if (slot->timing.has_cpu) slot->timing.cpu_us=w->cpu_us;
    w->peak=script_engine_peak(&slot->engine);
    if (w->shared_lock) assert(!pthread_mutex_unlock(&shared_runtime_lock));
    script_lease_worker_finish(&pool,w->lease);
    return NULL;
}

static void start(worker_t *w,script_lease_t lease,uint64_t clock,bool pause,bool shared_lock)
{
    *w=(worker_t){.lease=lease,.clock=clock,.paused=pause,.shared_lock=shared_lock};
    assert(!pthread_mutex_init(&w->mutex,NULL));
    assert(!pthread_cond_init(&w->event,NULL));
    assert(!pthread_create(&w->task,NULL,run_worker,w));
    assert(!pthread_mutex_lock(&w->mutex));
    while (!w->arrived) assert(!pthread_cond_wait(&w->event,&w->mutex));
    assert(!pthread_mutex_unlock(&w->mutex));
}

static void join(worker_t *w)
{
    assert(!pthread_join(w->task,NULL));
    assert(!pthread_cond_destroy(&w->event));
    assert(!pthread_mutex_destroy(&w->mutex));
}

static void unpause(worker_t *w)
{
    assert(!pthread_mutex_lock(&w->mutex));
    w->continue_work=true;
    assert(!pthread_cond_signal(&w->event));
    assert(!pthread_mutex_unlock(&w->mutex));
}

static void reset(void)
{
    for (unsigned i=0;i<SCRIPT_LEASE_SLOTS;++i) script_engine_close(&slots[i].engine);
    script_lease_init(&pool,slots);
    ledger=(script_checkpoint_pending_t){0};
    scene=(lua_app_checkpoint_t){.version=LUA_APP_CHECKPOINT_VERSION,.words={1,120,90,1,0,0,9,123}};
}

static const script_frame_scope_t a={1,1,6,1},b={2,2,6,2},c={3,3,6,3};
static const lua_app_input_t approve={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME,
    .authorized=true,.intent=LUA_APP_ACCEPT,.consent=27,.invite=27};
static const lua_app_input_t feed={.x=125,.y=90,.remote=-1,.lifecycle=SCRIPT_RESUME};

static script_lease_t submit(script_frame_scope_t scope,const lua_app_input_t *input,uint64_t at)
{
    script_lease_t lease={0};
    assert(script_lease_submit(&pool,&ledger,scope,input,at,&scene,saved,&lease));
    return lease;
}

static void independent(void)
{
    reset();
    worker_t old,active;
    lua_app_frame_t effects={0};
    lua_app_input_t old_input=approve;
    old_input.x=125;
    old_input.y=90;
    old_input.consent=old_input.invite=19;
    const script_lease_t old_lease=submit(a,&old_input,1000000);
    start(&old,old_lease,1025857,true,false);
    assert(!script_lease_submit(&pool,&ledger,b,&approve,1025858,&scene,saved,&(script_lease_t){0}));
    assert(script_lease_receive(&pool,&ledger,old_lease,a,&old_input,1173191,&scene,&effects)==
        SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    assert(script_lease_worker_revoked(&pool,old_lease));
    const script_lease_t new_lease=submit(b,&approve,1173200);
    assert(old_lease.slot!=new_lease.slot && slots[new_lease.slot].snapshot.words[1]==120);
    script_lease_t invalid=new_lease;
    invalid.tag|=1U;
    assert(!script_lease_claim(&pool,invalid));
    assert(old.resident && &slots[old_lease.slot].engine!=&slots[new_lease.slot].engine);
    start(&active,new_lease,1173300,false,false);
    join(&active);
    assert(script_lease_receive(&pool,&ledger,new_lease,b,&approve,1180000,&scene,&effects)==SCRIPT_LEASE_COMMITTED);
    assert(effects.request.action==LUA_APP_ACCEPT && effects.request.handle==27 && effects.request.ticket);
    assert(script_lease_receive(&pool,&ledger,new_lease,b,&approve,1180001,&scene,&effects)==SCRIPT_LEASE_REJECTED);
    assert(!script_lease_submit(&pool,&ledger,c,&idle,1180002,&scene,saved,&(script_lease_t){0}));
    const uint32_t ticket=effects.request.ticket;
    const lua_app_checkpoint_t committed=scene;

    /* New worker has already committed while old is still asleep. Its late
     * staged feed result must not reach UI or mutate the active receipt. */
    assert(!old.continue_work && atomic_load(&pool.slots[old_lease.slot])!=0);
    unpause(&old);
    join(&old);
    const lua_app_frame_t *late=&slots[old_lease.slot].frame;
    assert(late->state[0]==5 && late->request.action==LUA_APP_ACCEPT &&
        late->request.handle==19 && late->request.ticket==ticket);
    assert(script_lease_receive(&pool,&ledger,old_lease,b,&approve,1516669,&scene,&effects)==SCRIPT_LEASE_REJECTED);
    assert(memcmp(&scene,&committed,sizeof(scene))==0);
    assert(!script_checkpoint_receipt(&ledger,a,SCRIPT_CHECKPOINT_RTC,ticket,true));
    assert(script_checkpoint_receipt(&ledger,b,SCRIPT_CHECKPOINT_RTC,ticket,true));
    assert(!script_checkpoint_receipt(&ledger,b,SCRIPT_CHECKPOINT_RTC,ticket,true));
    assert(script_checkpoint_retire(&ledger,1180003));
    const size_t overlap=old.resident+active.peak;
    if (overlap>max_overlap) max_overlap=overlap;
    if (active.actual_us>max_standby_wall) max_standby_wall=active.actual_us;
    if (active.cpu_us>max_standby_cpu) max_standby_cpu=active.cpu_us;
    assert(old.resident<=old.peak && active.cpu_us<=SCRIPT_WORK_CPU_US);
}

static void shared_wait(void)
{
    reset();
    worker_t old,next;
    lua_app_frame_t effects={0};
    const script_lease_t old_lease=submit(a,&feed,1000000);
    start(&old,old_lease,1025857,true,true);
    assert(script_lease_receive(&pool,&ledger,old_lease,a,&feed,1173191,&scene,&effects)==SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    script_lease_t fresh=submit(b,&approve,1173200);

    /* A single dispatcher cannot even claim the second job while held. */
    assert(script_lease_receive(&pool,&ledger,fresh,b,&approve,1173201,&scene,&effects)==SCRIPT_LEASE_PENDING);
    assert(script_lease_receive(&pool,&ledger,fresh,b,&approve,1319200,&scene,&effects)==SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    assert(!script_lease_claim(&pool,fresh));

    /* Separate POSIX threads still cannot progress through a common lock. */
    fresh=submit(c,&approve,1319201);
    start(&next,fresh,1319300,false,true);
    assert(script_lease_receive(&pool,&ledger,fresh,c,&approve,1465201,&scene,&effects)==SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    assert(!script_lease_submit(&pool,&ledger,(script_frame_scope_t){4,4,6,4},&idle,1465202,
        &scene,saved,&(script_lease_t){0}));
    assert(!effects.request.ticket && ledger.phase==SCRIPT_CHECKPOINT_EMPTY);
    assert(script_lease_worker_revoked(&pool,old_lease));
    assert(script_lease_worker_revoked(&pool,fresh));
    /* Terminate the simulated permanent wait only to dispose of the host
     * fixture threads. No production path forcibly deletes a worker. */
    unpause(&old);
    join(&old);
    join(&next);
    assert(script_lease_receive(&pool,&ledger,fresh,c,&approve,1516669,&scene,&effects)==SCRIPT_LEASE_BUSY);
    (void)submit((script_frame_scope_t){4,4,6,4},&idle,1516670);
    puts("shared dispatcher and common lock both miss publication; at exhaustion admission fails immediately");
}

static void late_and_mixed(void)
{
    reset();
    lua_app_frame_t effects={0};
    for (unsigned i=1;i<=1000;++i) {
        const script_frame_scope_t scope={i,1,6,1};
        const uint64_t queued=(uint64_t)i*SCRIPT_PUBLISH_US*2;
        const script_lease_t lease=submit(scope,&approve,queued);
        script_lease_slot_t *slot=script_lease_claim(&pool,lease);
        assert(slot);
        slot->proposal=scene;
        ++slot->proposal.words[1];
        slot->frame=(lua_app_frame_t){.state={9,123,0,0},
            .request={LUA_APP_ACCEPT,27,i},.send=i%5==0};
        slot->result=LUA_APP_OK;
        slot->timing=(script_frame_timing_t){.cpu_us=i%7==0?6001:2626,.has_cpu=i%11!=0};
        const bool late=i%2!=0, valid=i%5 && i%7 && i%11;
        script_lease_worker_finish(&pool,lease);
        const lua_app_checkpoint_t prior=scene;
        assert(script_lease_receive(&pool,&ledger,lease,scope,&approve,queued+(late?257000:4000),
            &scene,&effects)==(late?SCRIPT_LEASE_EXPIRED_UNCOMMITTED:
                                            valid?SCRIPT_LEASE_COMMITTED:SCRIPT_LEASE_REJECTED));
        if (!late && valid) {
            assert(scene.words[1]==prior.words[1]+1 && effects.request.ticket==i);
            assert(script_checkpoint_receipt(&ledger,scope,SCRIPT_CHECKPOINT_RTC,i,true));
            assert(script_checkpoint_retire(&ledger,queued+4001));
        } else {
            assert(memcmp(&scene,&prior,sizeof(scene))==0 && ledger.phase==SCRIPT_CHECKPOINT_EMPTY);
        }
        assert(!script_lease_claim(&pool,lease));
    }
    puts("1000 mixed READY results: late nonquiet, stale tickets, missing/overlimit CPU and mixed effects do not commit");
}

static void replay_build302_timelines_and_lifecycle(void)
{
    reset();
    lua_app_frame_t effects={0}, rendered={0};

    /* 1) 21201 frame 32: worker READY at 3.751 ms (CPU 2.626 ms), UI observes at 257 ms. */
    const script_frame_scope_t f32={32,2,6,1};
    const script_lease_t l32=submit(f32,&feed,5066021000ULL);
    script_lease_slot_t *s32=script_lease_claim(&pool,l32);
    assert(s32);
    s32->proposal=scene;
    ++s32->proposal.words[1];
    s32->frame=(lua_app_frame_t){.state={5,123,0,0}};
    s32->result=LUA_APP_OK;
    s32->timing=(script_frame_timing_t){.wall_us=2564,.cpu_us=2626,.has_cpu=true};
    script_lease_worker_finish(&pool,l32);
    const lua_app_checkpoint_t before_32=scene;
    assert(script_lease_receive(&pool,&ledger,l32,f32,&feed,5066021000ULL+257000ULL,&scene,&effects)==
        SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    assert(memcmp(&scene,&before_32,sizeof(scene))==0);
    assert(ledger.phase==SCRIPT_CHECKPOINT_EMPTY);
    assert(script_lease_has_free_slot(&pool));

    /* 2) 31201 frame 63985: 25.857 ms enter VM, still running at 173.191 / 337.949 ms,
     * returns at 423.707 ms, releases at 516.669 ms. Standby slot advances immediately. */
    const script_frame_scope_t f63985={63985,1,6,1};
    const script_frame_scope_t f63986={63986,1,6,1};
    worker_t stalled, standby;
    const script_lease_t l_old=submit(f63985,&feed,4330456000ULL);
    start(&stalled,l_old,4330456000ULL+25857ULL,true,false);
    /* At 173.191 ms: past 146 ms commit cutoff -> expired uncommitted, slot retired. */
    assert(script_lease_receive(&pool,&ledger,l_old,f63985,&feed,4330456000ULL+173191ULL,&scene,&effects)==
        SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    assert(script_lease_worker_revoked(&pool,l_old));
    assert(script_lease_has_free_slot(&pool));

    /* Standby slot runs and commits while old worker is still stalled at 338 ms. */
    const script_lease_t l_new=submit(f63986,&approve,4330456000ULL+174000ULL);
    assert(l_new.slot!=l_old.slot);
    start(&standby,l_new,4330456000ULL+174500ULL,false,false);
    join(&standby);
    assert(script_lease_receive(&pool,&ledger,l_new,f63986,&approve,4330456000ULL+180000ULL,&scene,&effects)==
        SCRIPT_LEASE_COMMITTED);
    assert(effects.request.action==LUA_APP_ACCEPT && effects.request.handle==27 && effects.request.ticket);
    const uint32_t active_ticket=effects.request.ticket;

    /* Render-only lease commits on the free standby slot without mutating ledger. */
    script_lease_t l_ren={0};
    assert(script_lease_submit_render(&pool,f63986,&approve,4330456000ULL+174000ULL+SCRIPT_PUBLISH_US,
                                      &scene,&l_ren));
    script_lease_slot_t *s_ren=script_lease_claim(&pool,l_ren);
    assert(s_ren);
    s_ren->frame=(lua_app_frame_t){.count=3};
    s_ren->result=LUA_APP_OK;
    s_ren->timing=(script_frame_timing_t){.cpu_us=650,.has_cpu=true};
    script_lease_worker_finish(&pool,l_ren);
    assert(script_lease_receive_render(&pool,l_ren,f63986,4330456000ULL+182000ULL,&rendered)==
        SCRIPT_LEASE_COMMITTED);
    assert(rendered.count==3);

    /* Stale scope render is rejected cleanly. */
    const script_frame_scope_t stale_scope={63986,1,6,99};
    assert(script_lease_submit_render(&pool,f63986,&approve,4330456000ULL+300000ULL,&scene,&l_ren));
    s_ren=script_lease_claim(&pool,l_ren);
    assert(s_ren);
    s_ren->frame=(lua_app_frame_t){.count=4};
    s_ren->result=LUA_APP_OK;
    s_ren->timing=(script_frame_timing_t){.cpu_us=500,.has_cpu=true};
    script_lease_worker_finish(&pool,l_ren);
    assert(script_lease_receive_render(&pool,l_ren,stale_scope,4330456000ULL+185000ULL,&rendered)==
        SCRIPT_LEASE_REJECTED);
    assert(rendered.count==3);

    /* Single-settlement of RTC receipt; duplicate or old-scope receipt rejected. */
    assert(!script_checkpoint_receipt(&ledger,f63985,SCRIPT_CHECKPOINT_RTC,active_ticket,true));
    assert(script_checkpoint_receipt(&ledger,f63986,SCRIPT_CHECKPOINT_RTC,active_ticket,true));
    assert(!script_checkpoint_receipt(&ledger,f63986,SCRIPT_CHECKPOINT_RTC,active_ticket,true));
    assert(script_checkpoint_retire(&ledger,4330456000ULL+186000ULL));

    /* 3) Concurrent detach/re-entry & dual-slot exhaustion + auto-resume. */
    const script_frame_scope_t f_entry2={63987,2,6,2};
    worker_t second_stalled;
    const script_lease_t l_second=submit(f_entry2,&feed,4330456000ULL+337949ULL);
    start(&second_stalled,l_second,4330456000ULL+338000ULL,true,false);
    /* Detach retires active slot into DRAINING because slot 0 is still RETIRED. */
    assert(script_lease_retire_active(&pool,&ledger));
    assert(!script_lease_has_free_slot(&pool));
    assert(!script_lease_submit(&pool,&ledger,(script_frame_scope_t){63988,3,6,3},&idle,
                                4330456000ULL+423707ULL,&scene,saved,&(script_lease_t){0}));

    /* Old worker finally returns at 424/517 ms and second drains -> pool auto-recovers. */
    unpause(&stalled);
    join(&stalled);
    unpause(&second_stalled);
    join(&second_stalled);
    assert(script_lease_has_free_slot(&pool));
    const script_lease_t l_resumed=submit((script_frame_scope_t){63988,3,6,3},&idle,4330456000ULL+516669ULL);
    assert(l_resumed.tag!=0);
    assert(script_lease_retire_active(&pool,&ledger));
    assert(script_lease_has_free_slot(&pool));
    puts("build.302 257/173/338/424/517 ms timelines, render lease, stale scope, detach/re-entry and auto-resume verified");
}

static void replay_31201_reopen_thrash_and_mic_toggle(void)
{
    reset();
    lua_app_frame_t effects={0};
    worker_t lane0, lane1;

    /* 1) Lane 0 (Core 1) stalls under downlink audio and retires -> closes VM on finish. */
    const script_frame_scope_t s1={100,2,6,1};
    const script_lease_t l0=submit(s1,&idle,2000000ULL);
    assert(l0.slot==0);
    start(&lane0,l0,2020000ULL,true,false);
    assert(script_lease_receive(&pool,&ledger,l0,s1,&idle,2175000ULL,&scene,&effects)==
        SCRIPT_LEASE_EXPIRED_UNCOMMITTED);
    assert(script_lease_worker_revoked(&pool,l0));

    /* 2) Active TiRTC call prefers Core 0 (lane 1), opens warm VM, commits mic/action intent. */
    const script_frame_scope_t s2={101,2,6,1};
    script_lease_t l1={0};
    assert(script_lease_submit_preferred(&pool,&ledger,s2,&approve,2176000ULL,&scene,saved,1U,&l1));
    assert(l1.slot==1);
    start(&lane1,l1,2176500ULL,false,false);
    join(&lane1);
    assert(script_lease_receive(&pool,&ledger,l1,s2,&approve,2182000ULL,&scene,&effects)==
        SCRIPT_LEASE_COMMITTED);
    assert(effects.request.action==LUA_APP_ACCEPT && effects.request.handle==27 && effects.request.ticket);
    assert(slots[1].engine.lua.vm!=NULL); /* lane 1 stays warm */
    assert(script_checkpoint_receipt(&ledger,s2,SCRIPT_CHECKPOINT_RTC,effects.request.ticket,true));
    assert(script_checkpoint_retire(&ledger,2182500ULL));

    /* 3) Lane 0 finally finishes and closes its VM (now SLOT_FREE & cold).
     * Even when preferred_slot=0, submit MUST choose warm lane 1 and NOT thrash cold lane 0! */
    unpause(&lane0);
    join(&lane0);
    assert(slots[0].engine.lua.vm==NULL && slots[1].engine.lua.vm!=NULL);
    lua_app_input_t unmute=approve;
    unmute.intent=LUA_APP_UNMUTE;
    for (unsigned step=0;step<8;++step) {
        const script_frame_scope_t sc={102+step,2,6,1};
        const uint64_t t=2200000ULL+(uint64_t)step*40000ULL;
        script_lease_t next={0};
        assert(script_lease_submit_preferred(&pool,&ledger,sc,&unmute,t,&scene,saved,0U,&next));
        assert(next.slot==1); /* warm lane 1 selected every time; zero cold reopen thrash */
        script_lease_slot_t *slot=script_lease_claim(&pool,next);
        assert(slot && slot->engine.lua.vm!=NULL);
        slot->proposal=scene;
        slot->frame=(lua_app_frame_t){.state={4,123,0,0},.request={LUA_APP_UNMUTE,27,102+step}};
        slot->result=LUA_APP_OK;
        slot->timing=(script_frame_timing_t){.cpu_us=2400,.has_cpu=true};
        script_lease_worker_finish(&pool,next);
        assert(script_lease_receive(&pool,&ledger,next,sc,&unmute,t+6000ULL,&scene,&effects)==
            SCRIPT_LEASE_COMMITTED);
        assert(effects.request.action==LUA_APP_UNMUTE && effects.request.ticket==102+step);
        assert(script_checkpoint_receipt(&ledger,sc,SCRIPT_CHECKPOINT_RTC,102+step,true));
        assert(script_checkpoint_retire(&ledger,t+7000ULL));
    }
    puts("31201 reopen-thrash eliminated: warm lane 1 reused across 8 consecutive frames with mic toggle committed");
}

int main(int argc,char **argv)
{
    assert(argc==2);
    static char bytes[8192];
    FILE *src=fopen(argv[1],"rb");
    assert(src);
    size_t length=fread(bytes,1,sizeof(bytes),src);
    assert(length>0 && length<sizeof(bytes) && !fclose(src));
    business=(lua_app_package_t){.source=bytes,.length=length,.builtin_bytecode=true,
        .engine=SCRIPT_HOST_LUA,.rtc=true,.permissions=SCRIPT_HOST_RTC};
    for (unsigned i=0;i<32;++i) independent();
    printf("32 independent-worker trials: old 517 ms reply fenced; observed Lua overlap peak=%zu B; standby open+step max wall=%llu us CPU=%llu us\n",
        max_overlap,(unsigned long long)max_standby_wall,(unsigned long long)max_standby_cpu);
    shared_wait();
    late_and_mixed();
    replay_build302_timelines_and_lifecycle();
    replay_31201_reopen_thrash_and_mic_toggle();
    reset();
    printf("host ABI control=%zu B one-slot storage=%zu B ledger=%zu B\n",
        sizeof(pool),sizeof(slots[0]),sizeof(ledger));
}
