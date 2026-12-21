#define _POSIX_C_SOURCE 200809L
#include "xiaotai_script_engine.h"
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "script_scene_renderer.inc"
#include "scene-data.inc"
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))

uint64_t scene_vm_ops;
static int32_t scene_scratch[COUNT(aquarium_expr)];
static atomic_bool stop_media;
static atomic_uint pcm_blocks;

typedef lua_app_frame_t app_frame_t;
typedef lua_app_shape_t app_shape_t;
typedef struct { int x1,y1,x2,y2; } lv_area_t;
static const lv_area_t canvas={0,0,LUA_APP_WIDTH-1,LUA_APP_HEIGHT-1};
static const lv_area_t *const s_canvas=&canvas;
static lv_area_t dirty[8];
static unsigned dirty_count;

static int lower(int a,int b) { return a<b?a:b; }
static int upper(int a,int b) { return a>b?a:b; }

static bool _lv_area_intersect(lv_area_t *out,const lv_area_t *a,const lv_area_t *b)
{
    *out=(lv_area_t){upper(a->x1,b->x1),upper(a->y1,b->y1),lower(a->x2,b->x2),lower(a->y2,b->y2)};
    return out->x1<=out->x2 && out->y1<=out->y2;
}

static void _lv_area_join(lv_area_t *out,const lv_area_t *a,const lv_area_t *b)
{
    *out=(lv_area_t){lower(a->x1,b->x1),lower(a->y1,b->y1),upper(a->x2,b->x2),upper(a->y2,b->y2)};
}

static void lv_obj_get_coords(const lv_area_t *object,lv_area_t *out) { *out=*object; }
static void lv_obj_invalidate_area(const lv_area_t *object,const lv_area_t *area)
{
    (void)object;
    assert(dirty_count<COUNT(dirty));
    dirty[dirty_count++]=*area;
}
static void lv_obj_invalidate(const lv_area_t *object) { lv_obj_invalidate_area(object,object); }

#include "scene-damage.inc"

typedef struct {
    uint64_t ns,peak_ns,wall_us,binding_us,ops,peak_bytes;
} measurement_t;

static uint64_t clock_ns(clockid_t clock)
{
    struct timespec stamp;
    assert(!clock_gettime(clock,&stamp));
    return (uint64_t)stamp.tv_sec*1000000000U+stamp.tv_nsec;
}

static uint64_t wall_clock(void *unused) { (void)unused;return clock_ns(CLOCK_MONOTONIC)/1000U; }
static uint64_t cpu_clock(void *unused) { (void)unused;return clock_ns(CLOCK_THREAD_CPUTIME_ID)/1000U; }

/* Only a measured budget overrun can request independent full replays.
 * Never continue with a timed-out VM or a partially rendered frame. */
static void check_budget(lua_app_result_t result,bool has_cpu,uint64_t cpu,uint64_t quota,
                         uint64_t cutoff,uint32_t ms)
{
    if ((result==LUA_APP_CPU_TIME && has_cpu && cpu>quota) ||
        (result==LUA_APP_EXPIRED && wall_clock(NULL)>=cutoff)) {
        fprintf(stderr,"scene budget sample: input-ms=%u result=%d cpu-us=%" PRIu64
                " quota-us=%" PRIu64 " cutoff-us=%" PRIu64 " now-us=%" PRIu64 "\n",
                ms,result,cpu,quota,cutoff,wall_clock(NULL));
        exit(75); /* test_aquarium_scene_slice.py */
    }
}

static void *pcm(void *unused)
{
    (void)unused;
    uintptr_t sample=1;
    const struct timespec delay={0,1000000};
    while (!atomic_load(&stop_media)) {
        for (unsigned i=0;i<320;++i) sample=(sample*1664525U+1013904223U)^(sample>>16);
        atomic_fetch_add(&pcm_blocks,1);
        nanosleep(&delay,NULL);
    }
    return (void *)sample;
}

static lua_app_package_t read_source(const char *path,char *bytes,size_t cap)
{
    FILE *file=fopen(path,"rb");
    assert(file);
    size_t size=fread(bytes,1,cap,file);
    assert(size && size<cap && !fclose(file));
    return (lua_app_package_t){.source=bytes,.length=size,.builtin_bytecode=true,.engine=SCRIPT_HOST_LUA,
        .rtc=true,.permissions=SCRIPT_HOST_RTC};
}

static void timing(measurement_t *metric,uint64_t begin,uint64_t ops,size_t heap)
{
    const uint64_t elapsed=clock_ns(CLOCK_THREAD_CPUTIME_ID)-begin;
    metric->ns+=elapsed;
    if (elapsed>metric->peak_ns) metric->peak_ns=elapsed;
    metric->ops+=scene_vm_ops-ops;
    if (heap>metric->peak_bytes) metric->peak_bytes=heap;
}

static void open_engine(script_engine_t *engine,lua_app_checkpoint_role_t role,const lua_app_package_t *package,
    measurement_t *metric)
{
    const uint64_t ops=scene_vm_ops,begin=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    const uint64_t wall_start=wall_clock(NULL);
    *engine=(script_engine_t){.checkpoint_role=role,.probe_cpu=cpu_clock,.deadline_us=wall_start+300000};
    assert(script_engine_open(engine,package,wall_clock,NULL,NULL,NULL)==LUA_APP_OK);
    metric->wall_us+=wall_clock(NULL)-wall_start;
    timing(metric,begin,ops,engine->load.peak);
}

static uint64_t step(script_engine_t *engine,const lua_app_input_t *input,const int32_t saved[4],
    const lua_app_checkpoint_t *old,lua_app_checkpoint_t *next,lua_app_frame_t *frame,
    unsigned quota,measurement_t *metric)
{
    const uint64_t ops=scene_vm_ops,started=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    const uint64_t wall_start=wall_clock(NULL);
    script_cpu_sections_t sections={0};
    script_load_stats_t budget={.probe_cpu=cpu_clock,
#ifdef SCENE_PROFILE_BINDINGS
        .sections=&sections,.time_sections=true,
#endif
        .step_cpu_us=quota,.step_wall_us=quota,.deadline_us=wall_clock(NULL)+SCRIPT_PUBLISH_US};
    const lua_app_result_t result=old
        ?lua_app_checkpoint_step_measured(&engine->lua,input,saved,old,next,frame,&budget)
        :lua_app_step_measured(&engine->lua,input,saved,frame,&budget);
    timing(metric,started,ops,script_engine_peak(engine));
    metric->wall_us+=wall_clock(NULL)-wall_start;
    metric->binding_us+=sections.us[SCRIPT_CPU_BINDINGS]+sections.us[SCRIPT_CPU_DRAW]+sections.us[SCRIPT_CPU_TEMPLATES];
    check_budget(result,!budget.cpu_missing,budget.cpu_elapsed,quota,budget.deadline_us,input->ms);
    assert(result==LUA_APP_OK && !budget.cpu_missing && budget.cpu_elapsed<=quota);
    return budget.cpu_elapsed;
}

static bool render_nodes(script_frame_scope_t incoming,script_frame_scope_t current,
    const lua_app_checkpoint_t *committed,const lua_app_input_t *input,uint64_t deadline,
    uint64_t business_us,lua_app_frame_t *frame)
{
    const uint64_t cutoff=script_frame_commit_deadline(deadline);
    if (business_us>=SCRIPT_WORK_CPU_US || wall_clock(NULL)>=cutoff) return false;
    const uint64_t start=cpu_clock(NULL);
    lua_app_frame_t candidate={0};
    if (!evaluate_scene(&incoming,&current,committed,aquarium_expr,COUNT(aquarium_expr),
            aquarium_nodes,COUNT(aquarium_nodes),scene_scratch,input,&candidate) ||
        cpu_clock(NULL)-start>SCRIPT_WORK_CPU_US-business_us || wall_clock(NULL)>=cutoff)
        return false;
    *frame=candidate;
    return true;
}

static void same_frame(const lua_app_frame_t *reference,const lua_app_frame_t *test)
{
    assert(reference->count==test->count && reference->pixels==test->pixels && !reference->text_count && !test->text_count);
    for (unsigned i=0;i<test->count;++i) {
        const lua_app_shape_t a=reference->scene[i],b=test->scene[i];
        assert(a.x==b.x && a.y==b.y && a.w==b.w && a.h==b.h && a.color==b.color && a.rounded==b.rounded);
    }
}

static void print_measurement(const char *name,measurement_t m)
{
    printf("%s cpu-us=%" PRIu64 " worst-us=%" PRIu64 " lua-op-dispatch=%" PRIu64
        " bindings-us=%" PRIu64 " vm-heap-peak=%" PRIu64 " wall-us=%" PRIu64 "\n",
        name,m.ns/1000,m.peak_ns/1000,m.ops,m.binding_us,m.peak_bytes,m.wall_us);
}

int main(int argc,char **argv)
{
    assert(argc==4);
    static char sources[3][LUA_APP_COMPILED_MAX];
    const lua_app_package_t legacy=read_source(argv[1],sources[0],sizeof(sources[0]));
    const lua_app_package_t business=read_source(argv[2],sources[1],sizeof(sources[1]));
    const lua_app_package_t renderer=read_source(argv[3],sources[2],sizeof(sources[2]));
    script_engine_t old,biz,visual,single;
    measurement_t old_open={0},business_open={0},render_open={0},single_open={0};
    measurement_t old_cold={0},dual_cold={0},slice_cold={0};
    measurement_t legacy_step={0},pair_business={0},pair_draw={0},slice_business={0},host_draw={0};
    measurement_t touch_legacy={0},touch_pair={0},touch_slice={0},damage_cost={0};
    lua_app_checkpoint_t pair={.version=1},slice={.version=1},proposed,alternative;
    script_checkpoint_pending_t slot={0};
    lua_app_frame_t expected,ready,shown,rendered,effects;
    lua_app_frame_t prior_old={0},prior_slice={0};
    int32_t saved[4]={4,2434,2,0};
    lua_app_input_t in={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_START,.authorized=true};
    enum { COLD_REPETITIONS=32, STEPS=14000 };
    for (unsigned cold=0;cold<COLD_REPETITIONS;++cold) {
        pair=(lua_app_checkpoint_t){.version=1};
        slice=pair;
        open_engine(&old,LUA_APP_CHECKPOINT_LEGACY,&legacy,&old_open);
        open_engine(&biz,LUA_APP_CHECKPOINT_BUSINESS,&business,&business_open);
        open_engine(&visual,LUA_APP_CHECKPOINT_RENDER,&renderer,&render_open);
        open_engine(&single,LUA_APP_CHECKPOINT_BUSINESS,&business,&single_open);
        const script_frame_scope_t scope={1,1,6,0};
        step(&old,&in,saved,NULL,NULL,&expected,SCRIPT_WORK_CPU_US,&old_cold);
        uint64_t spent=step(&biz,&in,saved,&pair,&proposed,&ready,SCRIPT_WORK_CPU_US,&dual_cold);
        assert(spent<SCRIPT_WORK_CPU_US);
        step(&visual,&in,saved,&proposed,NULL,&shown,SCRIPT_WORK_CPU_US-spent,&dual_cold);
        spent=step(&single,&in,saved,&slice,&alternative,&effects,SCRIPT_WORK_CPU_US,&slice_cold);
        rendered=(lua_app_frame_t){0};
        const uint64_t started=clock_ns(CLOCK_THREAD_CPUTIME_ID);
        const uint64_t wall_start=wall_clock(NULL);
        assert(render_nodes(scope,scope,&alternative,&in,wall_clock(NULL)+SCRIPT_PUBLISH_US,spent,&rendered));
        timing(&slice_cold,started,scene_vm_ops,0);
        slice_cold.wall_us+=wall_clock(NULL)-wall_start;
        same_frame(&shown,&rendered);
        assert(!effects.send && !effects.request.ticket && !memcmp(saved,effects.state,sizeof(saved)));
        if (cold+1<COLD_REPETITIONS) {
            script_engine_close(&old);
            script_engine_close(&biz);
            script_engine_close(&visual);
            script_engine_close(&single);
        }
    }
    pair=proposed;
    slice=alternative;
    pthread_t task;
    assert(!pthread_create(&task,NULL,pcm,NULL));
    while (!atomic_load(&pcm_blocks)) {
        const struct timespec delay={0,1000000};
        nanosleep(&delay,NULL);
    }
    unsigned feeds=0,visits=0,saves=0,partial_frames=0;
    uint64_t dirty_pixels=0;
    in.lifecycle=SCRIPT_RESUME;
    for (uint32_t i=1;i<=STEPS;++i) {
        in.ms=i*48;
        in.x=in.y=-1;
        if (i%400==5) {in.x=180;in.y=66;++feeds;}
        if (i%400==6) {in.x=7;in.y=5;}
        in.guest=in.online=(i%500>=70 && i%500<350);
        in.generation=in.online?i/500+7:0;
        in.remote=in.online?(int32_t)(0x50000000 | (i&255)<<20 | (2U<<3) | 3U):-1;
        in.has_remote=in.remote!=-1;
        in.session=in.generation;
        in.phase=in.online?4:0;
        if (in.online) ++visits;
        const uint64_t legacy_begin=clock_ns(CLOCK_THREAD_CPUTIME_ID),legacy_ops=scene_vm_ops;
        step(&old,&in,saved,NULL,NULL,&expected,SCRIPT_WORK_CPU_US,&legacy_step);
        if (in.x>=0) timing(&touch_legacy,legacy_begin,legacy_ops,0);
        const uint64_t pair_begin=clock_ns(CLOCK_THREAD_CPUTIME_ID),pair_ops=scene_vm_ops;
        uint64_t spent=step(&biz,&in,saved,&pair,&proposed,&ready,SCRIPT_WORK_CPU_US,&pair_business);
        assert(spent<SCRIPT_WORK_CPU_US);
        step(&visual,&in,ready.state,&proposed,NULL,&shown,SCRIPT_WORK_CPU_US-spent,&pair_draw);
        if (in.x>=0) timing(&touch_pair,pair_begin,pair_ops,0);
        pair=proposed;

        const uint64_t touch_begin=clock_ns(CLOCK_THREAD_CPUTIME_ID),touch_ops=scene_vm_ops;
        const script_frame_scope_t scope={i,1,6,in.generation};
        const uint64_t deadline=wall_clock(NULL)+SCRIPT_PUBLISH_US;
        assert(script_checkpoint_offer(&slot,scope,&in,deadline));
        spent=step(&single,&slot.input,saved,&slice,&alternative,&effects,SCRIPT_WORK_CPU_US,&slice_business);
        assert(script_checkpoint_commit(&slot,scope,scope,wall_clock(NULL),&alternative,&slice,&effects));
        assert(!script_checkpoint_commit(&slot,scope,scope,wall_clock(NULL),&alternative,&slice,&effects));
        assert(script_checkpoint_retire(&slot,wall_clock(NULL)));
        rendered=(lua_app_frame_t){0};
        const uint64_t render_begin=clock_ns(CLOCK_THREAD_CPUTIME_ID);
        assert(render_nodes(scope,scope,&slice,&in,deadline,spent,&rendered));
        timing(&host_draw,render_begin,scene_vm_ops,0);
        dirty_count=0;
        const uint64_t dirty_begin=clock_ns(CLOCK_THREAD_CPUTIME_ID);
        invalidate_frame_diff(&prior_slice,&rendered);
        timing(&damage_cost,dirty_begin,scene_vm_ops,0);
        if (in.x>=0) timing(&touch_slice,touch_begin,touch_ops,0);
        const unsigned slice_dirty_count=dirty_count;
        lv_area_t slice_dirty[COUNT(dirty)];
        memcpy(slice_dirty,dirty,dirty_count*sizeof(dirty[0]));
        unsigned dirty_area=0;
        for (unsigned j=0;j<dirty_count;++j) dirty_area+=script_damage_pixels(&dirty[j]);
        dirty_pixels+=dirty_area;
        if (dirty_area<LUA_APP_WIDTH*LUA_APP_HEIGHT) ++partial_frames;
        dirty_count=0;
        invalidate_frame_diff(&prior_old,&expected);
        assert(dirty_count==slice_dirty_count &&
               !memcmp(dirty,slice_dirty,dirty_count*sizeof(dirty[0])));
        prior_old=expected;
        prior_slice=rendered;
        assert(!memcmp(&pair,&slice,sizeof(pair)));
        assert(!memcmp(expected.state,effects.state,sizeof(saved)));
        if (memcmp(saved,effects.state,sizeof(saved))) ++saves;
        memcpy(saved,effects.state,sizeof(saved));
        same_frame(&expected,&shown);
        same_frame(&shown,&rendered);
    }

    /* One scoped RTC proposal, one receipt, then old-scene presentation is forbidden. */
    const script_frame_scope_t scope={STEPS+1,1,6,18},stale={STEPS+1,2,6,18};
    in=(lua_app_input_t){.x=155,.y=90,.ms=673100,.online=true,.authorized=true,.can_send=true,
        .intent=LUA_APP_UNMUTE,.phase=4,.session=18,.generation=18,.consent=18};
    assert(script_checkpoint_offer(&slot,scope,&in,wall_clock(NULL)+SCRIPT_PUBLISH_US));
    measurement_t action={0};
    const uint64_t action_cpu=step(&single,&slot.input,saved,&slice,&alternative,&effects,SCRIPT_WORK_CPU_US,&action);
    assert(effects.request.action==LUA_APP_UNMUTE && effects.request.ticket && !effects.send);
    assert(script_checkpoint_commit(&slot,scope,scope,wall_clock(NULL),&alternative,&slice,&effects));
    assert(!script_checkpoint_commit(&slot,scope,scope,wall_clock(NULL),&alternative,&slice,&effects));
    assert(!script_checkpoint_receipt(&slot,stale,SCRIPT_CHECKPOINT_RTC,effects.request.ticket,true));
    assert(script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_RTC,effects.request.ticket,true));
    assert(!script_checkpoint_receipt(&slot,scope,SCRIPT_CHECKPOINT_RTC,effects.request.ticket,true));
    const uint64_t deadline=wall_clock(NULL)+SCRIPT_PUBLISH_US;
    assert(!render_nodes(scope,stale,&slice,&in,deadline,action_cpu,&rendered));
    assert(!render_nodes(scope,scope,&slice,&in,deadline,SCRIPT_WORK_CPU_US,&rendered));
    assert(!render_nodes(scope,scope,&slice,&in,wall_clock(NULL),action_cpu,&rendered));
    /* Presentation consumes an immutable committed vector after the VM dies. */
    script_engine_close(&single);
    rendered=(lua_app_frame_t){0};
    assert(render_nodes(scope,scope,&slice,&in,deadline,action_cpu,&rendered) && rendered.count>0);
    atomic_store(&stop_media,true);
    assert(!pthread_join(task,NULL));
    script_engine_close(&old);
    script_engine_close(&biz);
    script_engine_close(&visual);
    printf("steps=%u feeds=%u visitor-steps=%u save-changes=%u pcm-blocks=%u cold-opens=%u "
        "asset-bytes=%zu scratch-bytes=%zu prepared-frame-bytes=%zu equal-ordered-rects=14000 "
           "same-dirty-rects=14000 partial-frames=%u dirty-pixels=%" PRIu64 "\n",
        STEPS,feeds,visits,saves,atomic_load(&pcm_blocks),COLD_REPETITIONS,
        sizeof(aquarium_expr)+sizeof(aquarium_nodes),sizeof(scene_scratch),sizeof(lua_app_frame_t),partial_frames,dirty_pixels);
    print_measurement("legacy-open",old_open);
    print_measurement("pair-business-open",business_open);
    print_measurement("pair-render-open",render_open);
    print_measurement("slice-open",single_open);
    print_measurement("legacy-first",old_cold);
    print_measurement("pair-first",dual_cold);
    print_measurement("slice-first",slice_cold);
    print_measurement("legacy-step",legacy_step);
    print_measurement("pair-business",pair_business);
    print_measurement("pair-draw",pair_draw);
    print_measurement("slice-business",slice_business);
    print_measurement("slice-host-draw",host_draw);
    print_measurement("slice-damage",damage_cost);
    print_measurement("legacy-touch-step",touch_legacy);
    print_measurement("pair-touch-steps",touch_pair);
    print_measurement("slice-touch-commit-node",touch_slice);
    return 0;
}
