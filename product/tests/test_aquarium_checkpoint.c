#include "xiaotai_script_engine.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <string.h>

static uint64_t at;
static script_engine_t *measured;
static unsigned reject_hook;
static uint64_t reject_age, cpu_sample;
static bool in_call;
static atomic_bool media_stop;
static atomic_uint media_blocks;

static void *synthetic_media(void *unused)
{
    (void)unused;
    uint32_t signal=71,accumulator=0;
    const struct timespec interval={0,1000000};
    while (!atomic_load(&media_stop)) {
        for (unsigned sample=0;sample<320;++sample) {
            signal=1664525U*signal+1013904223U;
            accumulator=(accumulator>>1)+(signal>>16);
        }
        atomic_fetch_add(&media_blocks,1);
        nanosleep(&interval,NULL);
    }
    return (void *)(uintptr_t)accumulator;
}
static uint64_t tick(void *unused)
{
    (void)unused;
    if (in_call && measured->lua.checks==reject_hook && at<reject_age)
        at=reject_age-1;
    return ++at;
}

static uint64_t oncore(void *unused)
{
    (void)unused;
    return in_call && measured->lua.checks?cpu_sample:0;
}

static bool admit(void)
{
    in_call=true;
    return true;
}

static lua_app_result_t checkpoint_cpu_sample(script_engine_t *engine,const lua_app_input_t *input,
    const int32_t saved[4],const lua_app_checkpoint_t *scene,lua_app_checkpoint_t *proposal,
    lua_app_frame_t *frame,unsigned quota,unsigned cpu,uint64_t deadline,script_frame_timing_t *timing)
{
    reject_age=0; /* The sampled CPU value, not the wall clock, drives the rejection. */
    cpu_sample=cpu;
    measured=engine;
    engine->probe_cpu=oncore;
    engine->enter_vm=admit;
    engine->checkpoint_cpu_us=quota;
    const lua_app_result_t result=script_engine_checkpoint_step(engine,input,saved,scene,proposal,
                                                               frame,deadline,timing);
    in_call=false;
    measured=NULL;
    engine->probe_cpu=NULL;
    engine->enter_vm=NULL;
    engine->checkpoint_cpu_us=0;
    assert(timing->has_cpu && timing->cpu_us==cpu && timing->quota_us==quota);
    if (result!=LUA_APP_OK) {
        assert(!engine->lua.vm && !frame->count && !frame->text_count && !frame->request.ticket &&
               !frame->send && !frame->state[0]);
        if (proposal) assert(!proposal->version);
    }
    return result;
}

static void replay_expiry(script_engine_t *engine,const lua_app_package_t *module,
    const lua_app_input_t *input,const int32_t saved[4],const lua_app_checkpoint_t *scene,
    unsigned hook,uint64_t hook_age,uint64_t cpu)
{
    lua_app_checkpoint_t candidate;
    lua_app_checkpoint_t *proposal=engine->checkpoint_role==LUA_APP_CHECKPOINT_BUSINESS?&candidate:NULL;
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    const uint64_t queued=at;
    reject_hook=hook;
    reject_age=queued+hook_age;
    cpu_sample=cpu;
    measured=engine;
    engine->probe_cpu=oncore;
    engine->enter_vm=admit;
    const lua_app_result_t result=script_engine_checkpoint_step(engine,input,saved,scene,proposal,&frame,
        queued+SCRIPT_PUBLISH_US,&timing);
    if (result!=LUA_APP_EXPIRED)
        fprintf(stderr,"role=%u result=%s hooks=%u wanted=%u\n",engine->checkpoint_role,
                lua_app_result_name(result),timing.hook_checks,hook);
    assert(result==LUA_APP_EXPIRED);
    in_call=false;
    measured=NULL;
    assert(timing.expiry==SCRIPT_EXPIRY_HOOK && timing.hook_checks==hook);
    assert(timing.has_cpu && timing.cpu_us==cpu);
    assert(!frame.count && !frame.request.ticket && !frame.send && !frame.state[0]);
    if (proposal) assert(!proposal->version);
    assert(!engine->lua.vm);
    script_engine_close(engine);
    engine->probe_cpu=NULL;
    engine->enter_vm=NULL;
    assert(script_engine_open(engine,module,tick,NULL,NULL,NULL)==LUA_APP_OK);
}

static lua_app_package_t read_package(const char *path, uint8_t bytes[LUA_APP_PACKAGE_MAX+1])
{
    FILE *f=fopen(path,"rb");
    assert(f);
    size_t size=fread(bytes,1,LUA_APP_PACKAGE_MAX+1,f);
    assert(!fclose(f));
    lua_app_package_t package;
    assert(script_host_parse(&package,bytes,size));
    return package;
}

static bool same_rect(lua_app_shape_t a,lua_app_shape_t b)
{
    return a.x==b.x && a.y==b.y && a.w==b.w && a.h==b.h && a.color==b.color && a.rounded==b.rounded;
}

int main(int argc,char **argv)
{
    assert(argc==5);
    uint8_t bytes[2][LUA_APP_PACKAGE_MAX+1];
    const lua_app_package_t legacy=read_package(argv[1],bytes[0]);
    lua_app_package_t paired=read_package(argv[2],bytes[1]);
    static char business_bytes[LUA_APP_COMPILED_MAX], render_bytes[LUA_APP_COMPILED_MAX];
    FILE *f=fopen(argv[3],"rb"); assert(f);
    paired.length=fread(business_bytes,1,sizeof(business_bytes),f); assert(!fclose(f));
    paired.source=business_bytes; paired.builtin_bytecode=true; paired.expanded_length=0;
    const lua_app_package_t business_module=paired;

    script_engine_t old={0}, business={.checkpoint_role=LUA_APP_CHECKPOINT_BUSINESS},
        display={.checkpoint_role=LUA_APP_CHECKPOINT_RENDER};
    assert(script_engine_open(&old,&legacy,tick,NULL,NULL,NULL)==LUA_APP_OK);
    lua_app_result_t open=script_engine_open(&business,&paired,tick,NULL,NULL,NULL);
    printf("business open %s peak %zu\n",lua_app_result_name(open),business.load.peak);
    assert(open==LUA_APP_OK);
    f=fopen(argv[4],"rb"); assert(f);
    paired.length=fread(render_bytes,1,sizeof(render_bytes),f); assert(!fclose(f));
    paired.source=render_bytes;

    open=script_engine_open(&display,&paired,tick,NULL,NULL,NULL);
    printf("render open %s peak %zu\n",lua_app_result_name(open),display.load.peak);
    assert(open==LUA_APP_OK);

    lua_app_checkpoint_t scene={.version=LUA_APP_CHECKPOINT_VERSION},next;
    script_checkpoint_pending_t slot={0};
    int32_t saved[4]={4,2434,2,0};
    lua_app_input_t in={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME,.authorized=true};
    lua_app_frame_t expected,proposed,shown;
    script_frame_timing_t t1,t2,t3;
    unsigned feeds=0,offline_saves=0,visit_frames=0;
    unsigned held=0,fresh=0,reopened=0,streak=0,longest_streak=0;
    size_t render_peak=script_engine_peak(&display);
    pthread_t media;
    assert(!pthread_create(&media,NULL,synthetic_media,NULL));
    while (!atomic_load(&media_blocks)) {
        const struct timespec brief={0,1000000};
        nanosleep(&brief,NULL);
    }
    const clock_t begin=clock();
    for (uint32_t step=1;step<=14000;++step) {
        in.ms=step*48;
        in.x=in.y=-1;
        if (step%400==5) { in.x=180; in.y=66; ++feeds; }
        if (step%400==6) { in.x=7; in.y=5; }
        in.guest=in.online=(step%500>=70 && step%500<350);
        in.generation=in.online?step/500+7:0;
        in.remote=in.online?(int32_t)(0x50000000 | (step&255)<<20 | (2U<<3) | 3U):-1;
        in.has_remote=in.remote!=-1;
        in.session=in.generation;
        in.phase=in.online?4:0;
        if (in.online) ++visit_frames;
        /* Separation changes the render instruction count. Recreate the
         * observed wall crossing at that role's last available hook. */
        if (step==1649) replay_expiry(&display,&paired,&in,saved,&scene,3,150001,3444);
        if (step==4176) replay_expiry(&business,&business_module,&in,saved,&scene,2,152636,1165);
        const uint64_t deadline=at+SCRIPT_PUBLISH_US;
        assert(script_engine_worker_step(&old,&in,saved,&expected,deadline,false,&t1)==LUA_APP_OK);
        const script_frame_scope_t identity={step,1,6,in.generation};
        assert(script_checkpoint_offer(&slot,identity,&in,deadline));
        lua_app_result_t b=checkpoint_cpu_sample(&business,&slot.input,saved,&scene,&next,&proposed,
            SCRIPT_WORK_CPU_US,3700,deadline,&t2);
        if (b!=LUA_APP_OK) fprintf(stderr,"business failed step=%u code=%s\n", step,lua_app_result_name(b));
        assert(b==LUA_APP_OK);
        assert(script_checkpoint_commit(&slot,identity,identity,at,&next,&scene,&proposed));
        assert(!memcmp(proposed.state,expected.state,sizeof(saved)));
        if (memcmp(saved,proposed.state,sizeof(saved))) ++offline_saves;
        memcpy(saved,proposed.state,sizeof(saved));
        assert(script_checkpoint_retire(&slot,at));
        if (!display.lua.vm) {
            script_engine_close(&display);
            assert(script_engine_open(&display,&paired,tick,NULL,NULL,NULL)==LUA_APP_OK);
            ++reopened;
        }
        const bool inject=step==8 || step%101==50 || step%101==51;
        const unsigned remainder=SCRIPT_WORK_CPU_US-t2.cpu_us;
        lua_app_result_t r=checkpoint_cpu_sample(&display,&in,saved,&scene,NULL,&shown,
            remainder,inject?2316:2110,deadline,&t3);
        if (script_engine_peak(&display)>render_peak) render_peak=script_engine_peak(&display);
        if (inject) {
            assert(r==LUA_APP_CPU_TIME && t3.render_cpu_aborted);
            assert(t3.observation.reject_at==SCRIPT_REJECT_HOOK);
            ++held;
            if (++streak>longest_streak) longest_streak=streak;
            continue; /* The business commit above is final. */
        }
        if (r!=LUA_APP_OK) fprintf(stderr,"render failed step=%u code=%s\n",step,lua_app_result_name(r));
        assert(r==LUA_APP_OK);
        ++fresh;
        streak=0;
        assert(shown.count==expected.count && shown.pixels==expected.pixels);
        for (unsigned i=0;i<shown.count;++i) {
            if (!same_rect(shown.scene[i],expected.scene[i]))
                fprintf(stderr,"step=%u rect=%u legacy xy=%d/%d split xy=%d/%d\n",step,i,
                    expected.scene[i].x,expected.scene[i].y,shown.scene[i].x,shown.scene[i].y);
            assert(same_rect(shown.scene[i],expected.scene[i]));
        }
    }
    atomic_store(&media_stop,true);
    assert(!pthread_join(media,NULL));
    assert(held==reopened && fresh+held==14000 && longest_streak==SCRIPT_FRAME_HOLD_LIMIT);
    printf("frames=14000 fresh=%u visual-holds=%u reopen=%u max-streak=%u simulated-sec=672 visits=%u feed-inputs=%u save-changes=%u host-cpu=%.3fs peaks=%zu/%zu pcm-blocks=%u\n",
        fresh,held,reopened,longest_streak,
        visit_frames,feeds,offline_saves,(double)(clock()-begin)/CLOCKS_PER_SEC,
        script_engine_peak(&business),render_peak,atomic_load(&media_blocks));

    /* An action takes the single external proposal slot even when there is
     * an outgoing motion sample ready on the same input. */
    in=(lua_app_input_t){.ms=673100,.x=155,.y=90,.online=true,.authorized=true,
        .can_send=true,.session=18,.generation=18,.phase=4,.intent=LUA_APP_UNMUTE,.consent=18};
    const script_frame_scope_t scope={14001,1,6,18};
    uint64_t deadline=at+SCRIPT_PUBLISH_US;
    assert(script_checkpoint_offer(&slot,scope,&in,deadline));
    assert(script_engine_checkpoint_step(&business,&slot.input,saved,&scene,&next,&proposed,deadline,&t2)==LUA_APP_OK);
    assert(proposed.request.action==LUA_APP_UNMUTE && proposed.request.ticket && !proposed.send);
    assert(script_checkpoint_commit(&slot,scope,scope,at,&next,&scene,&proposed));
    assert(!script_checkpoint_commit(&slot,scope,scope,at,&next,&scene,&proposed));
    memcpy(saved,proposed.state,sizeof(saved));
    const lua_app_checkpoint_t before_visual_abort=scene;
    assert(checkpoint_cpu_sample(&display,&in,saved,&scene,NULL,&shown,2300,2316,deadline,&t3)==LUA_APP_CPU_TIME);
    assert(t3.render_cpu_aborted && !memcmp(&before_visual_abort,&scene,sizeof(scene)));
    assert(!script_checkpoint_receipt(&slot,(script_frame_scope_t){14001,2,6,18},
        SCRIPT_CHECKPOINT_RTC,proposed.request.ticket,true));
    assert(script_checkpoint_retire(&slot,deadline));
    assert(slot.uncertain==SCRIPT_CHECKPOINT_RTC);
    assert(!script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_RTC,proposed.request.ticket,true));
    script_engine_close(&display);
    assert(script_engine_open(&display,&paired,tick,NULL,NULL,NULL)==LUA_APP_OK);
    assert(script_engine_checkpoint_step(&display,&in,saved,&scene,NULL,&shown,
                                        at+SCRIPT_PUBLISH_US,&t3)==LUA_APP_OK);
    assert(shown.count>0 && !shown.request.ticket && !shown.send && !memcmp(shown.state,saved,sizeof(saved)));

    const script_frame_scope_t refused={14002,1,6,18};
    deadline=at+SCRIPT_PUBLISH_US;
    assert(script_checkpoint_offer(&slot,refused,&in,deadline));
    assert(checkpoint_cpu_sample(&business,&slot.input,saved,&scene,&next,&proposed,
                                 SCRIPT_WORK_CPU_US,6316,deadline,&t2)==LUA_APP_CPU_TIME);
    assert(!t2.render_cpu_aborted && !script_checkpoint_commit(&slot,refused,refused,at,&next,&scene,&proposed));
    assert(slot.phase==SCRIPT_CHECKPOINT_UNSENT && !memcmp(&before_visual_abort,&scene,sizeof(scene)));
    /* Power loss discards the role heaps, pending input and scene. The
     * historical four persisted words remain the sole cold-start seed. */
    script_engine_close(&business);
    script_engine_close(&display);
    assert(script_engine_open(&business,&business_module,tick,NULL,NULL,NULL)==LUA_APP_OK);
    assert(script_engine_open(&display,&paired,tick,NULL,NULL,NULL)==LUA_APP_OK);
    scene=(lua_app_checkpoint_t){.version=LUA_APP_CHECKPOINT_VERSION};
    in=(lua_app_input_t){.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_START};
    deadline=at+SCRIPT_PUBLISH_US;
    assert(script_engine_checkpoint_step(&business,&in,saved,&scene,&next,&proposed,deadline,&t2)==LUA_APP_OK);
    assert(!memcmp(proposed.state,saved,sizeof(saved)) && !proposed.send && !proposed.request.ticket);
    assert(script_engine_checkpoint_step(&display,&in,saved,&next,NULL,&shown,deadline,&t3)==LUA_APP_OK);
    assert(shown.count>0);
    puts("formal checkpoint freezes 1649/4176 stages, one RTC claim, scoped late receipt rejected");
    script_engine_close(&display);
    script_engine_close(&business);
    script_engine_close(&old);
}
