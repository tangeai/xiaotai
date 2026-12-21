/* Reuse the scene replay's real Lua loaders and the platform damage stub. */
#define main aquarium_scene_compatibility_replay
#include "test_aquarium_scene_slice.c"
#undef main
#include <lauxlib.h>
#include <stdlib.h>
#include "script_scene_plan.inc"
#include "script_scene_reverse.inc"
#include "script_scene_indexed_damage.inc"
#include "script_scene_timeline.inc"
#include "../../product/src/xiaotai_script_scene.c"

enum { COST_STEPS=14000, COST_ROUNDS=3 };
enum { INPUT, LUA, COMMIT, NODES, DAMAGE, RECEIPT, PHASES };
enum { LEGACY, SCENE_BASE, SCENE_BACK, SCENE_PLAN, SCENE_DELTA, SCENE_REVERSE, SCENE_REUSE, SCENE_INDEXED,
       SCENE_TIMELINE, SCENE_PRODUCT, MODES };
static const char *const labels[]={"lifecycle","lua","scene-commit","nodes","damage","receipt"};
static const char *const lanes[]={"legacy","scene","back-buffer","prepared","delta","reverse","reuse","indexed","timeline","product"};

typedef struct {
    lua_app_package_t business;
    const char *asset;
    size_t asset_length;
} scene_bundle_t;

typedef struct {
    script_engine_t engine;
    lua_app_checkpoint_t scene,proposal;
    script_checkpoint_pending_t pending;
    lua_app_frame_t frames[2],effects;
    int32_t saved[4];
    uint32_t receipt;
    unsigned front,mode;
    unsigned requests;
    uint64_t stages[PHASES],total,max_worker_cpu,max_work_cpu,cold_ns;
    scene_plan_t plan;
    scene_reverse_t reverse;
    indexed_scene_t indexed;
    scene_timeline_t timeline;
} cost_lane_t;

#ifdef SCENE_COST_PIXELS
#include "script_scene_pixel_replay.inc"
#endif

enum { BUNDLE_CAPACITY=2*LUA_APP_COMPILED_MAX+12 };
static scene_bundle_t load_scene_bundle(const char *path,uint8_t bytes[BUNDLE_CAPACITY])
{
    FILE *file=fopen(path,"rb");
    assert(file);
    size_t size=fread(bytes,1,BUNDLE_CAPACITY,file);
    assert(size>=12 && !fclose(file) && !memcmp(bytes,"SCP1",4));
    size_t business=plan_u32(bytes+4),asset=plan_u32(bytes+8);
    assert(business && asset && business<LUA_APP_COMPILED_MAX && asset<LUA_APP_COMPILED_MAX && business+asset+12==size);
    return (scene_bundle_t){
        .business={.source=(const char *)bytes+12,.length=business,.builtin_bytecode=true,
                   .engine=SCRIPT_HOST_LUA,.rtc=true,.permissions=SCRIPT_HOST_RTC},
        .asset=(const char *)bytes+12+business,.asset_length=asset,
    };
}

static void load_plan_from_lua(cost_lane_t *lane,const scene_bundle_t *bundle)
{
    lua_State *vm=lane->engine.lua.vm;
    if (lane->mode==SCENE_PRODUCT) {
        assert(script_scene_load(&lane->plan,vm,bundle->asset,bundle->asset_length)==LUA_APP_OK);
        return;
    }
    const int top=lua_gettop(vm);
    assert(luaL_loadbufferx(vm,bundle->asset,bundle->asset_length,"scene-asset","b")==LUA_OK);
    assert(lua_pcall(vm,0,1,0)==LUA_OK && lua_type(vm,-1)==LUA_TSTRING);
    size_t size=0;
    const uint8_t *bytes=(const uint8_t *)lua_tolstring(vm,-1,&size);
    assert(lane->mode==SCENE_TIMELINE?load_timeline(&lane->timeline,&lane->plan,bytes,size):
        prepare_scene_plan(&lane->plan,bytes,size));
    lua_settop(vm,top);
}

static void stamp(cost_lane_t *lane,unsigned phase,uint64_t *previous)
{
#ifdef SCENE_COST_STAGES
    const uint64_t now=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    lane->stages[phase]+=now-*previous;
    *previous=now;
#else
    (void)lane;(void)phase;(void)previous;
#endif
}

static lua_app_input_t cost_input(uint32_t i)
{
    lua_app_input_t in={.ms=i*48,.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME,.authorized=true};
    if (i%400==5) {in.x=180;in.y=66;}
    if (i%400==6) {in.x=7;in.y=5;}
    in.guest=in.online=(i%500>=70 && i%500<350);
    in.generation=in.online?i/500+7:0;
    in.remote=in.online?(int32_t)(0x50000000 | (i&255)<<20 | (2U<<3) | 3U):-1;
    in.has_remote=in.remote!=-1;
    in.session=in.generation;
    in.phase=in.online?4:0;
    /* No media send is due on this explicit RTC action. */
    if (i%500==100) {
        in.intent=LUA_APP_UNMUTE;
        in.consent=in.session;
    }
    return in;
}

static bool render_back(cost_lane_t *lane,script_frame_scope_t incoming,script_frame_scope_t current,
    const lua_app_input_t *input,uint64_t deadline,uint64_t spent,lua_app_frame_t *next,uint64_t *work)
{
    const uint64_t cutoff=script_frame_commit_deadline(deadline);
    const uint64_t now=wall_clock(NULL);
    /* Only the measured lane supplies work. Negative deadline probes stay strict. */
    if (work && now>=cutoff)
        check_budget(LUA_APP_EXPIRED,true,spent,SCRIPT_WORK_CPU_US,cutoff,input->ms);
    if (spent>=SCRIPT_WORK_CPU_US || lane->scene.version!=LUA_APP_CHECKPOINT_VERSION ||
        script_frame_decision(&incoming,&current,now,deadline,true,false,false)!=SCRIPT_COMMIT)
        return false;
    if (lane->mode==SCENE_PRODUCT) {
        script_frame_timing_t timing;
        const lua_app_result_t result=script_scene_render_bounded(&lane->plan,&lane->scene,input,next,deadline,
                SCRIPT_WORK_CPU_US-spent,wall_clock,cpu_clock,NULL,&timing);
        if (work) check_budget(result,timing.has_cpu,timing.cpu_us,SCRIPT_WORK_CPU_US-spent,cutoff,input->ms);
        if (result!=LUA_APP_OK) return false;
        if (work) *work=spent+timing.cpu_us;
        return true;
    }
    const uint64_t start=cpu_clock(NULL);
    lua_app_frame_t candidate;
    bool rendered;
    if (lane->mode<SCENE_PLAN) {
        lua_app_frame_t *back=next;
        if (lane->mode==SCENE_BASE) {
            candidate=(lua_app_frame_t){0};
            back=&candidate;
        }
        back->count=back->pixels=back->text_count=0;
        rendered=evaluate_scene(&incoming,&current,&lane->scene,aquarium_expr,COUNT(aquarium_expr),
            aquarium_nodes,COUNT(aquarium_nodes),scene_scratch,input,back);
    } else if (lane->mode<SCENE_REVERSE) {
        rendered=plan_render(&lane->plan,lane->mode==SCENE_DELTA,&lane->scene,input,next);
    } else if (lane->mode==SCENE_INDEXED) {
        rendered=reverse_render_nodes(&lane->plan,&lane->reverse,&lane->scene,input,next,&lane->indexed.pending);
        if (rendered) {
            const lv_area_t viewport={0,0,(int)lane->reverse.width-1,(int)lane->reverse.height-1};
            indexed_damage(&lane->indexed,lane->frames[0].scene,&lane->reverse,&viewport);
        }
    } else if (lane->mode==SCENE_TIMELINE) {
        lua_app_checkpoint_t effective;
#ifdef SCENE_COST_DETAIL
        const uint64_t time_start=clock_ns(CLOCK_THREAD_CPUTIME_ID);
#endif
        resolve_timeline(&lane->timeline,&lane->scene,&effective);
#ifdef SCENE_COST_DETAIL
        lane->timeline.cpu_ns+=clock_ns(CLOCK_THREAD_CPUTIME_ID)-time_start;
#endif
        rendered=reverse_render(&lane->plan,&lane->reverse,&effective,input,next);
    } else {
        rendered=reverse_render(&lane->plan,&lane->reverse,&lane->scene,input,next);
    }
    if (rendered && lane->mode==SCENE_BASE) *next=candidate;
    const uint64_t draw=cpu_clock(NULL)-start;
    if (!rendered) return false;
    if (draw>SCRIPT_WORK_CPU_US-spent || wall_clock(NULL)>=cutoff) {
        if (work) check_budget(draw>SCRIPT_WORK_CPU_US-spent?LUA_APP_CPU_TIME:LUA_APP_EXPIRED,
                               true,draw,SCRIPT_WORK_CPU_US-spent,cutoff,input->ms);
        return false;
    }
    if (work) *work=spent+draw;
    return true;
}

static void run_lane(cost_lane_t *lane,const lua_app_input_t *original,uint32_t sequence)
{
    const bool scene_mode=lane->mode!=LEGACY;
    const uint64_t start=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    uint64_t boundary=start;
    const uint64_t deadline=wall_clock(NULL)+SCRIPT_PUBLISH_US;
    const script_frame_scope_t scope={sequence,1,6,original->generation};
    lua_app_input_t local=*original;
    local.receipt=lane->receipt;
    local.receipt_status=SCRIPT_HOST_OK;
    lua_app_frame_t *next=&lane->frames[lane->front^1U];
    const lua_app_frame_t *old=&lane->frames[lane->front];
    if (scene_mode) {
        assert(script_checkpoint_offer(&lane->pending,scope,&local,deadline));
    }
    stamp(lane,INPUT,&boundary);
    script_frame_timing_t timing={0};
    lua_app_result_t result=scene_mode
        ?script_engine_checkpoint_step(&lane->engine,&lane->pending.input,lane->saved,
              &lane->scene,&lane->proposal,&lane->effects,deadline,&timing)
        :script_engine_worker_step(&lane->engine,&local,lane->saved,next,deadline,false,&timing);
    check_budget(result,timing.has_cpu,timing.cpu_us,SCRIPT_WORK_CPU_US,script_frame_commit_deadline(deadline),local.ms);
    assert(result==LUA_APP_OK && timing.has_cpu && timing.cpu_us<=SCRIPT_WORK_CPU_US);
    stamp(lane,LUA,&boundary);
    const lua_app_frame_t *effects=scene_mode?&lane->effects:next;
    if (scene_mode) {
        assert(script_checkpoint_commit(&lane->pending,scope,scope,wall_clock(NULL),
            &lane->proposal,&lane->scene,effects));
    } else {
        assert(script_frame_decision(&scope,&scope,wall_clock(NULL),deadline,true,false,false)==SCRIPT_COMMIT);
    }
    memcpy(lane->saved,effects->state,sizeof(lane->saved));
    stamp(lane,COMMIT,&boundary);
    uint64_t work=timing.cpu_us;
    if (scene_mode) assert(render_back(lane,scope,scope,&local,deadline,timing.cpu_us,next,&work));
    if (work>lane->max_work_cpu) lane->max_work_cpu=work;
    stamp(lane,NODES,&boundary);
    dirty_count=0;
    if (lane->mode==SCENE_INDEXED) {
        indexed_publish(&lane->indexed,lane->frames[0].scene,&lane->reverse);
    } else {
        invalidate_frame_diff(old,next);
        lane->front^=1U;
    }
    stamp(lane,DAMAGE,&boundary);

    lane->receipt=effects->request.ticket;
    if (lane->receipt) {
        assert(effects->request.action==original->intent && effects->request.handle==original->consent);
        ++lane->requests;
        if (scene_mode)
            assert(script_checkpoint_receipt(&lane->pending,scope,SCRIPT_CHECKPOINT_RTC,lane->receipt,true));
    }
    if (scene_mode)
        assert(script_checkpoint_retire(&lane->pending,wall_clock(NULL)));
    stamp(lane,RECEIPT,&boundary);
    lane->total+=clock_ns(CLOCK_THREAD_CPUTIME_ID)-start;
    if (timing.cpu_us>lane->max_worker_cpu) lane->max_worker_cpu=timing.cpu_us;
}

static void init_lane(cost_lane_t *lane,const lua_app_package_t *package,const scene_bundle_t *bundle,unsigned mode)
{
    *lane=(cost_lane_t){.saved={4,2434,2,0},.scene={.version=LUA_APP_CHECKPOINT_VERSION},.mode=mode};
    measurement_t opening={0};
    const lua_app_input_t start={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_START,.authorized=true};
    const uint64_t began=clock_ns(CLOCK_THREAD_CPUTIME_ID);
    const uint64_t wall_start=wall_clock(NULL);
    open_engine(&lane->engine,mode==LEGACY?LUA_APP_CHECKPOINT_LEGACY:LUA_APP_CHECKPOINT_BUSINESS,package,&opening);
    if (mode>=SCENE_PLAN) load_plan_from_lua(lane,bundle);
    if (mode>=SCENE_REVERSE && mode!=SCENE_PRODUCT)
        prepare_reverse(&lane->reverse,&lane->plan,mode==SCENE_REUSE || mode==SCENE_INDEXED);
    run_lane(lane,&start,1);
    lane->cold_ns=clock_ns(CLOCK_THREAD_CPUTIME_ID)-began;
    assert(wall_clock(NULL)-wall_start<SCRIPT_LOAD_WAIT_US);
    assert(lane->saved[0]==4 && lane->saved[1]==2434 && lane->saved[2]==2 && !lane->requests);
    memset(lane->stages,0,sizeof(lane->stages));
    lane->total=lane->max_worker_cpu=lane->max_work_cpu=0;
    lane->plan.evaluated=lane->plan.used_cache=lane->plan.expression_ns=lane->plan.placement_ns=0;
#ifdef SCENE_COST_DETAIL
    lane->plan.observed=lane->plan.possible=lane->plan.effective=lane->plan.stable=0;
    lane->plan.appeared=lane->plan.vanished=lane->plan.time_visits=0;
    lane->reverse.scanned=lane->reverse.rebuilt=0;
    lane->timeline.evaluated=lane->timeline.unchanged=lane->timeline.cpu_ns=0;
#endif
}

static void close_lane(cost_lane_t *lane)
{
    script_engine_close(&lane->engine);
    free(lane->reverse.rows);
    free(lane->reverse.shapes);
}

static void ordered_snapshot(const cost_lane_t *lane,lua_app_frame_t *frame)
{
    frame->count=frame->pixels=frame->text_count=0;
    for (uint64_t bits=lane->indexed.visible;bits;bits&=bits-1) {
        const lua_app_shape_t shape=lane->frames[0].scene[__builtin_ctzll(bits)];
        frame->scene[frame->count++]=shape;
        frame->pixels+=shape.w*shape.h;
    }
}

static void view_snapshot(const cost_lane_t *lane,lua_app_frame_t *frame)
{
    if (lane->mode==SCENE_INDEXED) ordered_snapshot(lane,frame);
    else *frame=lane->frames[lane->front];
}

static void late_scene(cost_lane_t *lane,const lua_app_package_t *business)
{
    const script_frame_scope_t scope={COST_STEPS+2,1,6,0},stale={COST_STEPS+2,1,6,1};
    const lua_app_input_t input=cost_input(COST_STEPS+1U);
    lua_app_frame_t before={0};
    view_snapshot(lane,&before);
    lua_app_frame_t candidate=before;
    const lua_app_checkpoint_t committed=lane->scene;
    const uint64_t now=wall_clock(NULL);
    assert(script_checkpoint_offer(&lane->pending,scope,&input,now+SCRIPT_PUBLISH_US));
    script_frame_timing_t measured={0};
    assert(script_engine_checkpoint_step(&lane->engine,&lane->pending.input,lane->saved,
        &lane->scene,&lane->proposal,&lane->effects,now+SCRIPT_PUBLISH_US,&measured)==LUA_APP_OK);
    assert(!script_checkpoint_commit(&lane->pending,scope,scope,now+SCRIPT_PUBLISH_US,
        &lane->proposal,&lane->scene,&lane->effects));
    assert(script_checkpoint_retire(&lane->pending,now+SCRIPT_PUBLISH_US));
    assert(!memcmp(&committed,&lane->scene,sizeof(committed)));
    assert(!render_back(lane,scope,stale,&input,now+SCRIPT_PUBLISH_US,0,&candidate,NULL));
    assert(!render_back(lane,scope,scope,&input,now,0,&candidate,NULL));
    assert(!render_back(lane,scope,scope,&input,now+SCRIPT_PUBLISH_US,SCRIPT_WORK_CPU_US,&candidate,NULL));
    same_frame(&before,&candidate);
    script_engine_t reference;
    measurement_t opening={0};
    open_engine(&reference,LUA_APP_CHECKPOINT_BUSINESS,business,&opening);
    lua_app_checkpoint_t expected;
    lua_app_frame_t effects;
    const uint64_t reference_deadline=wall_clock(NULL)+SCRIPT_PUBLISH_US;
    assert(script_engine_checkpoint_step(&reference,&input,lane->saved,&committed,&expected,
        &effects,reference_deadline,&measured)==LUA_APP_OK);
    run_lane(lane,&input,COST_STEPS+3);
    assert(!memcmp(&expected,&lane->scene,sizeof(expected)));
    script_engine_close(&reference);

    /* An effect already committed is retained when presentation misses its
     * cutoff. Expiry retires an unresolved offer without authorizing a retry. */
    const script_frame_scope_t action_scope={COST_STEPS+4,1,6,19};
    lua_app_input_t action={.ms=(COST_STEPS+2)*48,.x=155,.y=90,.remote=-1,.authorized=true,
        .online=true,.phase=4,.session=19,.generation=19,.intent=LUA_APP_UNMUTE,.consent=19};
    const uint64_t deadline=wall_clock(NULL)+SCRIPT_PUBLISH_US;
    assert(script_checkpoint_offer(&lane->pending,action_scope,&action,deadline));
    assert(script_engine_checkpoint_step(&lane->engine,&lane->pending.input,lane->saved,
        &lane->scene,&lane->proposal,&lane->effects,deadline,&measured)==LUA_APP_OK);
    const uint32_t ticket=lane->effects.request.ticket;
    assert(ticket && lane->effects.request.action==LUA_APP_UNMUTE);
    assert(script_checkpoint_commit(&lane->pending,action_scope,action_scope,wall_clock(NULL),
        &lane->proposal,&lane->scene,&lane->effects));
    lua_app_frame_t published={0};
    view_snapshot(lane,&published);
    candidate=published;
    assert(!render_back(lane,action_scope,action_scope,&action,wall_clock(NULL),measured.cpu_us,&candidate,NULL));
    same_frame(&published,&candidate);
    if (lane->mode==SCENE_INDEXED) {
        /* Stage new geometry, then hold it without publishing. The next
         * accepted presentation must still cover the held old boundaries. */
        assert(render_back(lane,action_scope,action_scope,&action,deadline,measured.cpu_us,&candidate,NULL));
        assert(lane->indexed.pending && lane->indexed.changed);
        view_snapshot(lane,&candidate);
        same_frame(&published,&candidate);
    }
    assert(!script_checkpoint_commit(&lane->pending,action_scope,action_scope,wall_clock(NULL),
        &lane->proposal,&lane->scene,&lane->effects));
    assert(script_checkpoint_retire(&lane->pending,deadline));
    assert(lane->pending.uncertain==SCRIPT_CHECKPOINT_RTC);
    assert(!script_checkpoint_receipt(&lane->pending,action_scope,SCRIPT_CHECKPOINT_RTC,ticket,true));
    assert(!memcmp(&lane->scene,&lane->proposal,sizeof(lane->scene)));
}

static void print_lane(const char *name,const cost_lane_t *lane,unsigned round)
{
    printf("lane=%s round=%u total-ns=%" PRIu64 " worker-max-us=%" PRIu64 " work-max-us=%" PRIu64
           " heap=%zu rtc=%u cold-ns=%" PRIu64 " plan-bytes=%zu evaluated=%" PRIu64 " cached=%" PRIu64
           " expr-ns=%" PRIu64 " placement-ns=%" PRIu64 " reverse-bytes=%zu indexed-bytes=%zu timeline-bytes=%zu",
           name,round,lane->total,lane->max_worker_cpu,lane->max_work_cpu,script_engine_peak(&lane->engine),lane->requests,
           lane->cold_ns,lane->mode>=SCENE_PLAN?sizeof(lane->plan):0,lane->plan.evaluated,lane->plan.used_cache,
           lane->plan.expression_ns,lane->plan.placement_ns,
           lane->mode>=SCENE_REVERSE?sizeof(lane->reverse)+lane->reverse.bytes:0,
           lane->mode==SCENE_INDEXED?sizeof(lane->indexed):0,
           lane->mode==SCENE_TIMELINE?sizeof(lane->timeline):0);
    for (unsigned i=0;i<PHASES;++i)
        printf(" %s-ns=%" PRIu64,labels[i],lane->stages[i]);
    putchar('\n');
#ifdef SCENE_COST_DETAIL
    if (lane->mode==SCENE_DELTA) {
        const scene_plan_t *p=&lane->plan;
        assert(p->observed==COST_STEPS*p->node_count && p->effective+p->stable==p->possible);
        assert(p->appeared && p->vanished && p->time_visits);
        printf("node-activity round=%u slots=%" PRIu64 " dependency-hits=%" PRIu64
               " clipped-changes=%" PRIu64 " stable-hits=%" PRIu64 " show=%" PRIu64
               " hide=%" PRIu64 " time-hits=%" PRIu64 "\n",
               round,p->observed,p->possible,p->effective,p->stable,p->appeared,p->vanished,p->time_visits);
    }
    if (lane->mode==SCENE_REUSE) {
        assert(lane->reverse.scanned && lane->reverse.rebuilt<lane->reverse.scanned);
        printf("node-reuse round=%u scanned=%" PRIu64 " rebuilt=%" PRIu64 "\n",
            round,lane->reverse.scanned,lane->reverse.rebuilt);
    }
    if (lane->mode==SCENE_TIMELINE) {
        printf("timeline-activity round=%u evaluated=%" PRIu64 " phase-reused=%" PRIu64
               " timeline-ns=%" PRIu64 " expr=%zu scheduled=%zu\n",round,lane->timeline.evaluated,
            lane->timeline.unchanged,lane->timeline.cpu_ns,lane->plan.expr_count,lane->plan.dynamic_count);
    }
#endif
}

static void time_boundaries(const cost_lane_t *plain,const cost_lane_t *optimized)
{
    scene_plan_t reference=plain->plan,candidate=optimized->plan;
    scene_timeline_t timeline=optimized->timeline;
    lua_app_checkpoint_t checkpoint=plain->scene,effective;
    assert(timeline.count && reference.expr_count>candidate.expr_count);
    const lua_app_input_t input={0};
    /* Jump forward, backward, and across whole periods at the exact tick
     * and either side. Also exercise floor/remainder for signed checkpoints. */
    const int32_t jumps[]={0,1,-1,7,-19,103,0};
    for (unsigned i=0;i<timeline.count;++i) {
        const timeline_group_t *group=&timeline.groups[i];
        for (unsigned tick=0;tick<=group->period;++tick) {
            for (unsigned j=0;j<COUNT(jumps);++j) {
                for (int offset=-1;offset<=1;++offset) {
                    const int64_t time=(int64_t)jumps[j]*group->cycle+tick*group->step+offset;
                    if (time<INT32_MIN || time>INT32_MAX) continue;
                    checkpoint.words[timeline.source]=(int32_t)time;
                    resolve_timeline(&timeline,&checkpoint,&effective);
                    lua_app_frame_t expected,actual;
                    assert(plan_render(&reference,true,&checkpoint,&input,&expected));
                    assert(plan_render(&candidate,true,&effective,&input,&actual));
                    same_frame(&expected,&actual);
                }
            }
        }
    }
    const int32_t extremes[]={INT32_MIN,INT32_MAX,INT32_MIN,0,0};
    for (unsigned i=0;i<COUNT(extremes);++i) {
        lua_app_frame_t expected,actual;
        checkpoint.words[timeline.source]=extremes[i];
        resolve_timeline(&timeline,&checkpoint,&effective);
        assert(plan_render(&reference,true,&checkpoint,&input,&expected));
        assert(plan_render(&candidate,true,&effective,&input,&actual));
        same_frame(&expected,&actual);
    }
}

static void reuse_viewport(void)
{
    /* A generic graph exercising stable input, ordinal gaps and clipping. */
    scene_plan_t plan={
        .expr={{SC_WORD,0,0,0},{SC_WORD,1,0,0}},
        .nodes={{0,1,2,3,3,4,false},{3,2,2,3,3,4,true}},
        .values={[3]=12,[4]=0xff},
        .depends={1,2},.inputs=3,.schedule={0,1},
        .expr_count=5,.node_count=2,.dynamic_count=2,
    };
    scene_reverse_t reverse={0};
    prepare_reverse(&reverse,&plan,true);
    lua_app_checkpoint_t committed={.words={1,15}};
    lua_app_input_t input={.width=20,.height=25};
    lua_app_frame_t old={0},back={0},reference={0};
    assert(reverse_render(&plan,&reverse,&committed,&input,&old));
    assert(old.count==2 && old.scene[0].w==5 && old.scene[1].rounded);
    assert(reverse_render(&plan,&reverse,&committed,&input,&back));
    same_frame(&old,&back);
    input.width=14;
    assert(reverse_render(&plan,&reverse,&committed,&input,&back));
    assert(back.count==1 && back.scene[0].rounded);
    assert(place_scene(&plan,&input,&reference));
    same_frame(&reference,&back);
    dirty_count=0;
    invalidate_frame_diff(&old,&back);
    assert(dirty_count);
    lv_area_t expected[COUNT(dirty)];
    const unsigned areas=dirty_count;
    memcpy(expected,dirty,areas*sizeof(dirty[0]));
    dirty_count=0;
    invalidate_frame_diff(&old,&reference);
    assert(areas==dirty_count && !memcmp(expected,dirty,areas*sizeof(dirty[0])));
    input.width=27;
    committed.words[1]=-1;
    assert(!reverse_render(&plan,&reverse,&committed,&input,&back));
    assert(!reverse.placed);
    committed.words[0]=0;
    assert(reverse_render(&plan,&reverse,&committed,&input,&back));
    assert(back.count==1 && back.scene[0].rounded);
    committed.words[0]=1;
    committed.words[1]=15;
    assert(reverse_render(&plan,&reverse,&committed,&input,&back));
    assert(back.count==2 && back.scene[0].w==12 && back.scene[1].rounded);
    free(reverse.rows);
    free(reverse.shapes);

    plan.nodes[2]=plan.nodes[0];
    plan.node_count=3;
    reverse=(scene_reverse_t){0};
    prepare_reverse(&reverse,&plan,true);
    input.width=input.height=12;
    committed.words[1]=0;
    assert(!reverse_render(&plan,&reverse,&committed,&input,&back));
    assert(!place_scene(&plan,&input,&reference));
    assert(!reverse.placed);
    committed.words[0]=0;
    assert(reverse_render(&plan,&reverse,&committed,&input,&back));
    assert(place_scene(&plan,&input,&reference));
    same_frame(&reference,&back);
    free(reverse.rows);
    free(reverse.shapes);
}

int main(int argc,char **argv)
{
    assert(argc==5);
    static char sources[2][LUA_APP_COMPILED_MAX];
    static uint8_t packages_bytes[2][BUNDLE_CAPACITY];
    const lua_app_package_t legacy=read_source(argv[1],sources[0],sizeof(sources[0]));
    const lua_app_package_t business=read_source(argv[2],sources[1],sizeof(sources[1]));
    const scene_bundle_t bundle=load_scene_bundle(argv[3],packages_bytes[0]);
    const scene_bundle_t timeline=load_scene_bundle(argv[4],packages_bytes[1]);
    assert(bundle.business.length==business.length &&
        !memcmp(bundle.business.source,business.source,business.length));
    assert(timeline.business.length==business.length &&
        !memcmp(timeline.business.source,business.source,business.length));
    printf("timeline-assets original-luac=%zu timeline-luac=%zu overlay-stack=%zu\n",
        bundle.asset_length,timeline.asset_length,sizeof(lua_app_checkpoint_t));
    static cost_lane_t run[MODES];
    const lua_app_package_t *const packages[]={&legacy,&business,&business,&bundle.business,
        &bundle.business,&bundle.business,&bundle.business,&bundle.business,&timeline.business,&bundle.business};
    static const uint8_t invalid[8]={'S','C','N','1',1,0,1,0};
    assert(!prepare_scene_plan(&run[SCENE_PLAN].plan,invalid,sizeof(invalid)));
    reuse_viewport();
#ifdef SCENE_COST_PIXELS
    indexed_geometry();
#endif
    pthread_t audio;
    assert(!pthread_create(&audio,NULL,pcm,NULL));
    for (unsigned round=1;round<=COST_ROUNDS;++round) {
        for (unsigned i=0;i<MODES;++i)
            init_lane(&run[i],packages[i],i==SCENE_TIMELINE?&timeline:&bundle,i);
#ifdef SCENE_COST_PIXELS
        pixel_start(&run[LEGACY],&run[SCENE_INDEXED],&run[SCENE_TIMELINE]);
#endif
        for (uint32_t i=1;i<=COST_STEPS;++i) {
            lua_app_input_t input=cost_input(i);
            lv_area_t damage[MODES][COUNT(dirty)];
            unsigned areas[MODES];
            for (unsigned lane=0;lane<MODES;++lane) {
                const unsigned mode=round%2?lane:MODES-1-lane;
                run_lane(&run[mode],&input,i+1);
                areas[mode]=dirty_count;
                memcpy(damage[mode],dirty,dirty_count*sizeof(dirty[0]));
            }
            for (unsigned mode=1;mode<MODES;++mode) {
                const cost_lane_t *old=&run[LEGACY],*alt=&run[mode];
                lua_app_frame_t snapshot;
                if (mode==SCENE_INDEXED) {
                    ordered_snapshot(alt,&snapshot);
                    same_frame(&old->frames[old->front],&snapshot);
                } else {
                    same_frame(&old->frames[old->front],&alt->frames[alt->front]);
                    assert(areas[mode]==areas[LEGACY] &&
                        !memcmp(damage[mode],damage[LEGACY],areas[mode]*sizeof(dirty[0])));
                }
                assert(!memcmp(old->saved,alt->saved,sizeof(old->saved)) && old->requests==alt->requests);
                assert(old->receipt==alt->receipt);
            }
#ifdef SCENE_COST_PIXELS
            pixel_frame(&run[LEGACY],&run[SCENE_INDEXED],&run[SCENE_TIMELINE],damage[LEGACY],areas[LEGACY],
                damage[SCENE_INDEXED],areas[SCENE_INDEXED]);
#endif
        }
#ifdef SCENE_COST_PIXELS
        pixel_report(round);
#endif
        assert(run[LEGACY].requests==28 && run[LEGACY].saved[1]>2434);
        time_boundaries(&run[SCENE_REVERSE],&run[SCENE_TIMELINE]);
        for (unsigned i=0;i<MODES;++i) {
            print_lane(lanes[i],&run[i],round);
            if (i!=LEGACY) late_scene(&run[i],&business);
            close_lane(&run[i]);
        }
    }
    enum { COLD_OPEN_REPETITIONS=32 };
    uint64_t cold_total[MODES]={0};
    for (unsigned i=0;i<COLD_OPEN_REPETITIONS;++i) {
        for (unsigned lane=0;lane<MODES;++lane) {
            const unsigned mode=i%2?MODES-1-lane:lane;
            init_lane(&run[mode],packages[mode],mode==SCENE_TIMELINE?&timeline:&bundle,mode);
            cold_total[mode]+=run[mode].cold_ns;
            close_lane(&run[mode]);
        }
    }
    for (unsigned i=0;i<MODES;++i)
        printf("cold-lane=%s opens=%u total-ns=%" PRIu64 "\n",lanes[i],COLD_OPEN_REPETITIONS,cold_total[i]);
    atomic_store(&stop_media,true);
    assert(!pthread_join(audio,NULL) && atomic_load(&pcm_blocks)>0);
    printf("cost-parity frames=%u rounds=%u cadence-ms=48 pcm-blocks=%u late=covered\n",
        COST_STEPS,COST_ROUNDS,atomic_load(&pcm_blocks));
    printf("host-object-bytes effects=%zu checkpoint-pair=%zu pending=%zu shared-frame-pair=%zu\n",
           sizeof(run[0].effects),sizeof(run[0].scene)+sizeof(run[0].proposal),
           sizeof(run[0].pending),sizeof(run[0].frames));
}
