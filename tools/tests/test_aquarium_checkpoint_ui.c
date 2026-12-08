#include "xiaotai_script_engine.h"
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
#include "xiaotai_script_scene.h"
#endif
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#define TAG "script-fixture"
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))

enum { SCRIPT_LOADER_ACTIVE, SCRIPT_FRAME_READY, SCRIPT_FRAME_QUEUED };
enum { ESP_OK, ESP_ERR_INVALID_STATE };
typedef int esp_err_t;
typedef script_frame_scope_t starter_aquarium_script_scope_t;
typedef lua_app_frame_t app_frame_t;
typedef struct {
    script_frame_scope_t scope;
    lua_app_input_t input;
    bool render_only,has_touch;
    script_host_touch_t touch;
    uint64_t queued,deadline;
    unsigned cpu_remaining;
    bool business_has_cpu;
    uint64_t business_cpu_us,business_wall_us;
    int32_t words[4];
} script_frame_job_t;
static script_frame_job_t s_frame_job;
static script_host_input_queue_t s_touch_queue;
static unsigned s_wall_drops,s_front,s_steps,s_wall_streak;
static unsigned s_route,s_script_entry=4,s_frame_sequence=10,s_max_step_us;
static const struct { uint32_t generation; } s_cached[]={{6}};
static struct { lua_app_result_t result; script_frame_scope_t scope; script_frame_timing_t timing; bool skipped; } s_frame_result;
static struct {
    unsigned samples,missing,cpu_max_us,above_target,publish_max_us;
    unsigned checkpoint_samples,checkpoint_missing,checkpoint_pressure_frames;
    unsigned checkpoint_cpu_max_us,checkpoint_wall_max_us;
} s_frame_profile;
static unsigned s_worker_pressure;
enum { SCRIPT_PRESSURE_CPU_US=4500, SCRIPT_PRESSURE_STREAK=3, SCRIPT_COST_NEAR_US=5000 };
static script_checkpoint_pending_t s_checkpoint_input;
static lua_app_checkpoint_t s_checkpoint_proposal,s_checkpoint_scene={.version=1,.words={90}};
static lua_app_input_t s_input;
static app_frame_t s_frames[2],s_prepared_frame;
static int32_t s_words[4]={1,90,0,0};
static bool s_script_paused,s_has_frame=true;
static atomic_uint s_loader;
static uint64_t s_next_send_us;
enum { SCRIPT_SEND_US=200000 };
static const struct { char id[6]; } s_program={{'a','q','u','a','r','m'}};
static lua_app_request_t s_last_consent;
static uint32_t s_dispatched_invite;
static const unsigned session=7;
static uint64_t clock_age=1000;
static unsigned stopped,saved,offered,invalidated;
static uint64_t now_us(void *unused) { (void)unused;return clock_age; }
static struct status { uint32_t session_generation; } starter_runtime_status_snapshot(void)
{
    return (struct status){session};
}
static bool frame_scope_current(void) { return true; }
static bool frame_layout_current(void) { return true; }
static bool frame_effects_current(void) { return clock_age<s_frame_job.deadline; }
static void checkpoint(uint64_t now,bool leaving) { (void)now;(void)leaving;++saved; }
static void invalidate_frame_diff(const app_frame_t *old,const app_frame_t *next)
{
    assert(old!=next);
    ++invalidated;
}
static void sample_complete_frame(uint64_t now) { (void)now; }
static void report_ready_switches(bool failed) { (void)failed; }
static void trace_frame_stage(const char *reason,unsigned stage) { (void)reason;(void)stage; }
static void trace_steady_cost(bool failed) { (void)failed; }
static void notify_steady_worker(void) { atomic_store(&s_loader,SCRIPT_FRAME_QUEUED); }
static bool stop_steady_frame(const char *reason) { (void)reason;++stopped;return false; }
static esp_err_t offer(const char id[6],int32_t message,starter_aquarium_script_scope_t scope,uint64_t deadline)
{
    (void)id;(void)message;(void)scope;(void)deadline;assert(false);return ESP_OK;
}
static esp_err_t control_until(const lua_app_request_t *request,starter_aquarium_script_scope_t scope,uint64_t deadline)
{
    assert(request->ticket==22 && scope.sequence==s_frame_sequence && clock_age<deadline);
    ++offered;
    return ESP_OK;
}
static const struct {
    esp_err_t (*offer)(const char *,int32_t,starter_aquarium_script_scope_t,uint64_t);
    esp_err_t (*control_until)(const lua_app_request_t *,starter_aquarium_script_scope_t,uint64_t);
} channel={offer,control_until},*s_channel=&channel;

static uint32_t s_checkpoint_first_sequence=1;
#include "ui-production.inc"

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static scene_plan_t s_checkpoint_plan={
    .expr={{SC_CONST,1,0,0},{SC_CONST,0,0,0}},
    .nodes={{0,1,1,0,0,1,false}},.values={1,0},.expr_count=2,.node_count=1,
};
#else
static script_engine_t s_checkpoint_renderer;
#endif
static struct { script_engine_t engine; } s_vm;
static lua_app_package_t s_load_program;
static uint64_t reopen_cpu;
static uint64_t starter_script_profile_us(void *context)
{
    (void)context;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    static unsigned reads;
    if (reopen_cpu!=SCRIPT_CPU_UNAVAILABLE)
        return reads++%2?reopen_cpu:0;
#endif
    return reopen_cpu;
}
static bool checkpoint_worker_canceled(void) { return false; }
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static bool startup_sample;
static const uint8_t *checkpoint_asset_start,*checkpoint_asset_end;
static bool starter_script_profile_begin(void) { assert(startup_sample);return true; }
static void starter_script_profile_end(void) { assert(startup_sample); }
static bool admit_steady_vm(void) { return true; }
static void left_steady_vm(void) {}
#else
static bool admit_steady_vm(void) { assert(false); return false; }
static void left_steady_vm(void) { assert(false); }
#endif
static lua_app_result_t open_checkpoint_role(script_engine_t *engine,const lua_app_package_t *package,
    lua_app_checkpoint_role_t role,uint64_t deadline,bool (*canceled)(void))
{
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (startup_sample) {
        assert(role==LUA_APP_CHECKPOINT_BUSINESS);
        engine->checkpoint_role=role;
        engine->deadline_us=deadline;
        engine->is_canceled=canceled;
        return script_engine_open(engine,package,now_us,NULL,NULL,NULL);
    }
#endif
    (void)package;
    assert(role==LUA_APP_CHECKPOINT_RENDER && deadline==s_frame_job.deadline && !canceled());
    assert(engine->checkpoint_reopen_cpu_us==2300);
    clock_age+=2500;
    return LUA_APP_OK;
}
#include "checkpoint-worker.inc"
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
#include "checkpoint-startup.inc"

static size_t read_chunk(const char *path,uint8_t *bytes,size_t capacity)
{
    FILE *file=fopen(path,"rb");
    assert(file);
    const size_t size=fread(bytes,1,capacity,file);
    assert(size && size<capacity && !fclose(file));
    return size;
}

static void run_scene_startup(const char *business,const char *asset)
{
    static uint8_t program_bytes[LUA_APP_COMPILED_MAX],asset_bytes[LUA_APP_COMPILED_MAX];
    const lua_app_package_t program={.source=(const char *)program_bytes,
        .length=read_chunk(business,program_bytes,sizeof(program_bytes)),.builtin_bytecode=true,
        .engine=SCRIPT_HOST_LUA,.rtc=true,.permissions=SCRIPT_HOST_RTC};
    checkpoint_asset_start=asset_bytes;
    checkpoint_asset_end=asset_bytes+read_chunk(asset,asset_bytes,sizeof(asset_bytes));
    const lua_app_input_t input={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_START,.authorized=true};
    const int32_t words[LUA_APP_SAVE_WORDS]={4,2434,2,0};
    lua_app_checkpoint_t ready;
    lua_app_frame_t frame={0};
    script_engine_t engine={0};
    startup_sample=true;
    reopen_cpu=0;
    assert(prepare_checkpoint_scene(&engine,&program,&input,words,&ready,&frame,clock_age+SCRIPT_PUBLISH_US,
        checkpoint_worker_canceled,&s_checkpoint_startup)==LUA_APP_OK);
    assert(engine.lua.vm && ready.version==LUA_APP_CHECKPOINT_VERSION && frame.count &&
        !memcmp(words,frame.state,sizeof(words)) && !frame.send && !frame.request.ticket);
    assert(s_checkpoint_startup.count==4 && s_checkpoint_startup.stages[3].has_cpu);
    log_checkpoint_startup(1);
    script_engine_close(&engine);
    engine=(script_engine_t){0};
    uint8_t header=asset_bytes[0];
    asset_bytes[0]=0;
    assert(prepare_checkpoint_scene(&engine,&program,&input,words,&ready,&frame,clock_age+SCRIPT_PUBLISH_US,
        checkpoint_worker_canceled,&s_checkpoint_startup)==LUA_APP_INVALID);
    assert(s_checkpoint_startup.count==2);
    asset_bytes[0]=header;
    script_engine_close(&engine);
    engine=(script_engine_t){0};
    assert(prepare_checkpoint_scene(&engine,&program,&input,words,&ready,&frame,clock_age+SCRIPT_PUBLISH_US,
        checkpoint_worker_canceled,NULL)==LUA_APP_OK);
    script_engine_close(&engine);
    startup_sample=false;
    puts("production scene startup: one business VM, asset validation, nonempty saved state and budgeted first frame");
}
#endif

static void prepare_visual_overrun(void)
{
    const script_frame_scope_t scope={++s_frame_sequence,s_script_entry,6,session};
    s_frame_job=(script_frame_job_t){.scope=scope,.queued=clock_age,.deadline=clock_age+SCRIPT_PUBLISH_US,
        .render_only=true,.cpu_remaining=2300,.business_has_cpu=true,.business_cpu_us=3700};
    s_frame_result.scope=scope;
    s_frame_result.result=LUA_APP_CPU_TIME;
    s_frame_result.timing=(script_frame_timing_t){
        .has_cpu=true,.render_cpu_aborted=true,.cpu_us=2316,.quota_us=2300};
    s_checkpoint_input.phase=SCRIPT_CHECKPOINT_SETTLED;
    s_checkpoint_input.input_scope=scope;
    s_prepared_frame=(app_frame_t){0};
}

int main(int argc,char **argv)
{
#ifndef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    (void)argc;(void)argv;
#endif
    script_host_touch_t touch={.kind=SCRIPT_TOUCH_UP,.id=2,.x=150,.y=75,.click=true};
    assert(script_host_push_touch(&s_touch_queue,touch));
    s_frame_job=(script_frame_job_t){.scope={10,4,6,7},.queued=900,.deadline=150900,.has_touch=true,.touch=touch,
        .input={.intent=LUA_APP_UNMUTE,.authorized=true,.session=7,.consent=7}};
    s_input=s_frame_job.input;
    s_frame_result.scope=s_frame_job.scope;
    assert(script_checkpoint_offer(&s_checkpoint_input,s_frame_job.scope,&s_input,s_frame_job.deadline));
    s_frame_result.result=LUA_APP_EXPIRED;
    clock_age=s_frame_job.deadline+1;
    assert(receive_checkpoint_frame(clock_age));
    assert(s_touch_queue.count==1 && s_input.intent && !offered && !saved && !s_steps);
    assert(s_checkpoint_scene.words[0]==90);
    cancel_expired_checkpoint_input(clock_age);
    assert(!s_touch_queue.count && !s_input.intent && !offered && !saved);
    assert(script_checkpoint_retire(&s_checkpoint_input,clock_age));
    assert(script_host_push_touch(&s_touch_queue,touch));
    s_input=s_frame_job.input; /* A distinct gesture after the cancellation. */

    ++s_frame_sequence;
    ++s_frame_job.scope.sequence;
    s_frame_result.scope=s_frame_job.scope;
    s_frame_job.queued=clock_age;
    s_frame_job.deadline=clock_age+SCRIPT_PUBLISH_US;
    assert(script_checkpoint_offer(&s_checkpoint_input,s_frame_job.scope,&s_input,s_frame_job.deadline));
    s_frame_result.result=LUA_APP_OK;
    s_frame_result.timing.has_cpu=true;
    s_frame_result.timing.cpu_us=3700;
    s_checkpoint_proposal=(lua_app_checkpoint_t){.version=1,.words={91}};
    s_prepared_frame=(app_frame_t){.state={2,91,0,0},.request={LUA_APP_UNMUTE,7,22}};
    assert(receive_checkpoint_frame(clock_age));
    assert(!s_touch_queue.count && !s_input.intent && offered==1 && saved==1 && !s_steps);
    assert(s_input.receipt_status==SCRIPT_HOST_SUBMITTED);
    assert(s_checkpoint_scene.words[0]==91 && s_frame_job.cpu_remaining==2300);
    assert(s_frame_job.render_only && atomic_load(&s_loader)==SCRIPT_FRAME_QUEUED);

    s_frame_result.result=LUA_APP_CPU_TIME;
    s_frame_result.timing.cpu_us=2316;
    s_frame_result.timing.render_cpu_aborted=true;
    s_prepared_frame=(app_frame_t){0};
    assert(receive_checkpoint_frame(++clock_age));
    assert(!s_steps && !invalidated && offered==1 && saved==1 && !stopped);
    assert(s_wall_streak==2 && atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE);
    assert(s_frame_profile.samples==0 && s_frame_profile.checkpoint_samples==1);
    assert(s_frame_profile.checkpoint_cpu_max_us==6016 && s_worker_pressure==1);
    assert(s_checkpoint_scene.words[0]==91);
    assert(script_checkpoint_receipt(&s_checkpoint_input,s_frame_job.scope,SCRIPT_CHECKPOINT_RTC,22,true));
    assert(script_checkpoint_retire(&s_checkpoint_input,clock_age));

    /* The next queued sample has its own input identity. It cannot reuse
     * the original action or publish the dropped render's commands. */
    ++s_frame_sequence;
    ++s_frame_job.scope.sequence;
    s_frame_job.has_touch=false;
    s_frame_job.render_only=false;
    s_frame_job.input=(lua_app_input_t){.x=-1,.y=-1};
    s_frame_job.queued=clock_age;
    s_frame_job.deadline=clock_age+SCRIPT_PUBLISH_US;
    s_frame_result.scope=s_frame_job.scope;
    s_input=s_frame_job.input;
    s_frame_result.result=LUA_APP_OK;
    s_frame_result.timing=(script_frame_timing_t){.has_cpu=true,.cpu_us=3700,.wall_us=4100};
    s_prepared_frame=(app_frame_t){.state={2,91,0,0}};
    assert(script_checkpoint_offer(&s_checkpoint_input,s_frame_job.scope,&s_input,s_frame_job.deadline));
    assert(receive_checkpoint_frame(clock_age));
    assert(!s_steps && offered==1 && saved==2 && s_wall_streak==2 && s_worker_pressure==1);
    s_frame_result.timing=(script_frame_timing_t){.has_cpu=true,.cpu_us=2200,
        .reopened=true,.reopen_has_cpu=true,.reopen_cpu_us=500,.wall_us=2500,.reopen_wall_us=650};
    s_prepared_frame=(app_frame_t){.count=1};
    assert(receive_checkpoint_frame(++clock_age));
    assert(s_steps==1 && invalidated==1 && offered==1 && saved==2);
    assert(!s_wall_streak && s_checkpoint_input.phase==SCRIPT_CHECKPOINT_SETTLED);
    assert(s_frame_profile.samples==1 && s_frame_profile.cpu_max_us==5900 && s_worker_pressure==2);
    assert(s_frame_profile.checkpoint_cpu_max_us==6016 && s_frame_profile.checkpoint_pressure_frames==2);
    assert(s_max_step_us==6600 && s_frame_profile.checkpoint_wall_max_us==6600);
    assert(!script_checkpoint_receipt(&s_checkpoint_input,(script_frame_scope_t){11,3,6,7},
                                      SCRIPT_CHECKPOINT_RTC,22,true));
    s_checkpoint_first_sequence=13; /* The old frame is canceled by suspend/remount. */
    assert(receive_checkpoint_frame(++clock_age));
    assert(s_steps==1 && offered==1 && invalidated==1 && !stopped);
    s_wall_streak=0;
    for (unsigned attempt=0;attempt<=SCRIPT_FRAME_HOLD_LIMIT;++attempt) {
        prepare_visual_overrun();
        assert(receive_checkpoint_frame(++clock_age)==(attempt<SCRIPT_FRAME_HOLD_LIMIT));
        assert(s_steps==1 && invalidated==1 && offered==1 && saved==2);
    }
    assert(stopped==1);

    /* A business rejection, missing proof, or stale scope never gets the
     * extra pure-display tolerance, even if the numeric sample looks right. */
    for (unsigned failure=0;failure<8;++failure) {
        prepare_visual_overrun();
        switch (failure) {
        case 0: s_frame_job.render_only=false; break;
        case 1: s_frame_result.timing.has_cpu=false; break;
        case 2: s_frame_result.timing.render_cpu_aborted=false; break;
        case 3: s_checkpoint_input.phase=SCRIPT_CHECKPOINT_UNSENT; break;
        case 4: ++s_frame_result.scope.session; break;
        case 5: s_prepared_frame.count=1; break;
        case 6: clock_age=s_frame_job.deadline; break;
        case 7: s_prepared_frame.request.action=LUA_APP_UNMUTE; break;
        }
        const unsigned drops=s_wall_drops;
        assert(!receive_checkpoint_frame(++clock_age));
        assert(stopped==2+failure && s_wall_drops==drops);
    }
    s_wall_streak=0;
    prepare_visual_overrun();
    assert(receive_checkpoint_frame(++clock_age));
    prepare_visual_overrun();
    s_frame_job.render_only=false;
    s_frame_result.result=LUA_APP_EXPIRED;
    assert(receive_checkpoint_frame(++clock_age));
    prepare_visual_overrun();
    assert(!receive_checkpoint_frame(++clock_age));
    s_wall_streak=0;
    prepare_visual_overrun();
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    reopen_cpu=2300;
    step_checkpoint_worker(&s_frame_job.input,true);
    assert(s_frame_result.result==LUA_APP_OK && s_frame_result.timing.cpu_us==2300 && s_prepared_frame.count==1);
    prepare_visual_overrun();
    reopen_cpu=2316;
    step_checkpoint_worker(&s_frame_job.input,true);
    assert(s_frame_result.result==LUA_APP_CPU_TIME && s_frame_result.timing.render_cpu_aborted &&
           s_frame_result.timing.cpu_us==2316 && !s_prepared_frame.count);
#else
    reopen_cpu=2300;
    step_checkpoint_worker(&s_frame_job.input,true);
    assert(s_frame_result.result==LUA_APP_CPU_TIME && !s_checkpoint_renderer.lua.vm);
    assert(s_frame_result.timing.reopen_cpu_us==2300 && s_frame_result.timing.render_cpu_aborted);
#endif
    assert(receive_checkpoint_frame(++clock_age));
    assert(s_wall_streak==1 && s_frame_profile.cpu_max_us==5900 && s_frame_profile.checkpoint_cpu_max_us==6016);
    prepare_visual_overrun();
    reopen_cpu=SCRIPT_CPU_UNAVAILABLE;
    step_checkpoint_worker(&s_frame_job.input,true);
    assert(!s_frame_result.timing.has_cpu && !s_frame_result.timing.render_cpu_aborted);
    assert(!receive_checkpoint_frame(++clock_age));
    assert(s_wall_streak==1);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    assert(argc==3);
    run_scene_startup(argv[1],argv[2]);
#endif
    puts("production UI: 3700+2316 us holds once, no effect replay, next fresh frame publishes");
    puts("production UI: two consecutive holds maximum; business, stale, missing or unsafe proof stops");
}
