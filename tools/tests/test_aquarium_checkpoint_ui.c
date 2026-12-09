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

enum { SCRIPT_LOADER_ACTIVE, SCRIPT_FRAME_READY, SCRIPT_FRAME_QUEUED,
    SCRIPT_FRAME_CLAIMED,SCRIPT_FRAME_RUNNING,SCRIPT_FRAME_REVOKED };
enum { ESP_OK, ESP_ERR_INVALID_STATE };
typedef int esp_err_t;
typedef script_frame_scope_t starter_aquarium_script_scope_t;
typedef lua_app_frame_t app_frame_t;
typedef struct {
    script_frame_scope_t scope;
    lua_app_input_t input;
    bool checkpoint_job,render_only,has_touch;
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
static uint64_t s_last_step_us;
static unsigned stopped,saved,offered,invalidated;
static bool s_touch_overflow;
static struct { atomic_uint entered,returned,cutoff; } s_frame_trace;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
#define SCRIPT_MIN_UPDATE_US 30000U
static const char *stop_reason;
typedef unsigned UBaseType_t;
#define portSET_INTERRUPT_MASK_FROM_ISR() 0U
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(mask) ((void)(mask))
#endif
static uint64_t now_us(void *unused) { (void)unused;return clock_age; }
static unsigned frame_stamp(uint64_t now) { return (unsigned)(now-s_frame_job.queued)+1; }
typedef struct { uint32_t session_generation; } starter_runtime_status_t;
static starter_runtime_status_t starter_runtime_status_snapshot(void)
{
    return (starter_runtime_status_t){session};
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
static void trace_unavailable_cost(const char *stage) { (void)stage; }
static bool receive_checkpoint_frame(uint64_t now);
static bool receive_steady_frame(void) { return receive_checkpoint_frame(clock_age); }
static void notify_steady_worker(void) { atomic_store(&s_loader,SCRIPT_FRAME_QUEUED); }
static bool stop_steady_frame(const char *reason)
{
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    stop_reason=reason;
#endif
    (void)reason;
    ++stopped;
    return false;
}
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
static bool checkpoint_worker_canceled(void) { return atomic_load(&s_loader)==SCRIPT_FRAME_REVOKED; }
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static bool startup_sample;
static const uint8_t *checkpoint_asset_start,*checkpoint_asset_end;
static bool starter_script_profile_begin(void) { assert(startup_sample);return true; }
static void starter_script_profile_end(void) { assert(startup_sample); }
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

static uint64_t replay_cpu;
static bool preempt_after_return_check;
static uint64_t stable_cpu(void *context)
{
    (void)context;
    if (preempt_after_return_check) {
        preempt_after_return_check=false;
        clock_age+=100;
    }
    replay_cpu+=17;
    return replay_cpu;
}

static void late_return(void)
{
    clock_age+=149924;
    preempt_after_return_check=true;
}

static void replay_clean_lua_return(script_engine_t *engine,const lua_app_checkpoint_t *committed,
                                   const int32_t words[LUA_APP_SAVE_WORDS])
{
    lua_app_input_t input={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
    script_frame_timing_t timing;
    lua_app_checkpoint_t proposed;
    lua_app_frame_t frame;
    engine->probe_cpu=stable_cpu;
    engine->checkpoint_retain_clean_vm=true;
    struct lua_State *const vm=engine->lua.vm;
    for (unsigned pair=0;pair<64;++pair) {
        input.ms+=33;
        const uint64_t late=clock_age+SCRIPT_PUBLISH_US;
        engine->leave_vm=late_return;
        const lua_app_result_t result=script_engine_checkpoint_step(
            engine,&input,words,committed,&proposed,&frame,late,&timing);
        if (result!=LUA_APP_EXPIRED)
            fprintf(stderr,"late return pair=%u result=%s wall=%" PRIu64 " cpu=%" PRIu64 "\n",
                    pair,lua_app_result_name(result),timing.wall_us,timing.cpu_us);
        assert(result==LUA_APP_EXPIRED);
        assert(timing.expiry==SCRIPT_EXPIRY_AFTER_CALL && timing.has_cpu && !timing.expired_proposal_has_effects);
        assert(engine->lua.vm==vm && !proposed.version && !frame.count && !frame.state[0]);
        engine->leave_vm=NULL;
        clock_age+=SCRIPT_MIN_UPDATE_US;
        input.ms+=33;
        assert(script_engine_checkpoint_step(engine,&input,words,committed,&proposed,&frame,
            clock_age+SCRIPT_PUBLISH_US,&timing)==LUA_APP_OK);
        assert(engine->lua.vm==vm && proposed.version==LUA_APP_CHECKPOINT_VERSION &&
            frame.state[0]==words[0] && !frame.send && !frame.request.ticket);
    }
    puts("formal bytecode under 64 late returns: same clean VM, zero expired proposals, fresh snapshots recover");
}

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
    replay_clean_lua_return(&engine,&ready,words);
    script_engine_close(&engine);
    startup_sample=false;
    puts("production scene startup: one business VM, asset validation, nonempty saved state and budgeted first frame");
}
#endif

static void prepare_visual_overrun(void)
{
    const script_frame_scope_t scope={++s_frame_sequence,s_script_entry,6,session};
    s_frame_job=(script_frame_job_t){.scope=scope,.queued=clock_age,.deadline=clock_age+SCRIPT_PUBLISH_US,
        .checkpoint_job=true,.render_only=true,.cpu_remaining=2300,.business_has_cpu=true,.business_cpu_us=3700};
    s_frame_result.scope=scope;
    s_frame_result.result=LUA_APP_CPU_TIME;
    s_frame_result.timing=(script_frame_timing_t){
        .has_cpu=true,.render_cpu_aborted=true,.cpu_us=2316,.quota_us=2300};
    s_checkpoint_input.phase=SCRIPT_CHECKPOINT_SETTLED;
    s_checkpoint_input.input_scope=scope;
    s_checkpoint_input.deadline=s_frame_job.deadline;
    s_prepared_frame=(app_frame_t){0};
    atomic_store(&s_loader,SCRIPT_FRAME_CLAIMED);
}

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static void capture_business(lua_app_input_t input)
{
    s_checkpoint_input=(script_checkpoint_pending_t){0};
    s_wall_streak=0;
    clock_age+=SCRIPT_PUBLISH_US*3;
    s_frame_job=(script_frame_job_t){.scope={++s_frame_sequence,s_script_entry,6,session},
        .checkpoint_job=true,.input=input,.queued=clock_age,.deadline=clock_age+SCRIPT_PUBLISH_US,
        .cpu_remaining=SCRIPT_WORK_CPU_US};
    assert(script_checkpoint_offer(&s_checkpoint_input,s_frame_job.scope,&input,s_frame_job.deadline));
    s_frame_result.scope=s_frame_job.scope;
    s_frame_result.skipped=false;
    atomic_store(&s_frame_trace.cutoff,0);
    atomic_store(&s_frame_trace.entered,0);
    atomic_store(&s_loader,SCRIPT_FRAME_READY);
}

static void replay_captured_expiry(void)
{
    const lua_app_input_t idle={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME};
    const lua_app_input_t visit={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_RESUME,
        .phase=4,.session=7,.receipt=22};
    const unsigned before_steps=s_steps,before_saved=saved,before_offered=offered,before_front=s_front;
    capture_business(visit);
    clock_age+=128770;
    atomic_store(&s_loader,SCRIPT_FRAME_CLAIMED);
    assert(!admit_steady_vm());
    /* A rejected worker cannot attempt to reload a missing VM. */
    step_checkpoint_worker(&s_frame_job.input,true);
    assert(s_frame_result.result==LUA_APP_EXPIRED && s_frame_result.timing.expiry==SCRIPT_EXPIRY_BEFORE_CALL);
    atomic_store(&s_loader,SCRIPT_FRAME_READY);
    assert(!service_steady_frame() && !strcmp(stop_reason,"checkpoint-expired-transaction"));

    capture_business(idle);
    clock_age=script_frame_commit_deadline(s_frame_job.deadline)-SCRIPT_MIN_UPDATE_US;
    atomic_store(&s_loader,SCRIPT_FRAME_CLAIMED);
    assert(admit_steady_vm());
    clock_age+=SCRIPT_MIN_UPDATE_US;
    assert(service_steady_frame() && atomic_load(&s_loader)==SCRIPT_FRAME_REVOKED);
    assert(service_steady_frame() && atomic_load(&s_loader)==SCRIPT_FRAME_REVOKED);
    assert(s_steps==before_steps && s_front==before_front);
    clock_age=s_frame_job.deadline+SCRIPT_PUBLISH_US;
    assert(!service_steady_frame());

    capture_business(idle);
    clock_age+=149924;
    s_frame_result.result=LUA_APP_EXPIRED;
    s_frame_result.timing=(script_frame_timing_t){.expiry=SCRIPT_EXPIRY_AFTER_CALL,.has_cpu=true,.cpu_us=3093};
    assert(receive_checkpoint_frame(clock_age));
    assert(s_last_step_us==clock_age && s_checkpoint_input.phase==SCRIPT_CHECKPOINT_UNSENT);
    assert(s_front==before_front && s_steps==before_steps && saved==before_saved);

    capture_business(idle);
    clock_age+=26699;
    s_frame_result.result=LUA_APP_CPU_TIME;
    s_frame_result.timing=(script_frame_timing_t){.has_cpu=true,.cpu_us=6108,
        .reopened=true,.reopen_has_cpu=true,.reopen_cpu_us=5139,.observation={.reject_at=SCRIPT_REJECT_HOOK}};
    assert(receive_checkpoint_frame(clock_age));
    assert(s_last_step_us==clock_age && s_frame_profile.checkpoint_cpu_max_us==6108);

    capture_business(visit);
    clock_age+=8878;
    atomic_store(&s_loader,SCRIPT_FRAME_CLAIMED);
    assert(admit_steady_vm());
    clock_age=s_frame_job.queued+225643;
    assert(service_steady_frame() && atomic_load(&s_loader)==SCRIPT_FRAME_RUNNING);
    clock_age=s_frame_job.queued+270903;
    s_frame_result.result=LUA_APP_EXPIRED;
    s_frame_result.timing=(script_frame_timing_t){.expiry=SCRIPT_EXPIRY_HOOK};
    atomic_store(&s_loader,SCRIPT_FRAME_READY);
    assert(!service_steady_frame());
    assert(!strcmp(stop_reason,"checkpoint-expired-transaction"));
    assert(s_checkpoint_input.phase==SCRIPT_CHECKPOINT_UNSENT && s_checkpoint_input.input.receipt==22);

    capture_business(visit);
    clock_age+=57583;
    s_frame_result.result=LUA_APP_CPU_TIME;
    s_frame_result.timing=(script_frame_timing_t){.reopened=true,.reopen_wall_us=33000};
    assert(!receive_checkpoint_frame(clock_age));
    assert(!strcmp(stop_reason,"checkpoint-cpu-unverified"));
    assert(s_steps==before_steps && s_front==before_front && saved==before_saved && offered==before_offered);
    puts("captured expiry: idle proposal remains uncommitted, cooldown precedes reopen, active receipt is never replayed");
}
#endif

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
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    assert(!receive_checkpoint_frame(clock_age));
    assert(!strcmp(stop_reason,"checkpoint-expired-transaction"));
    stopped=0;
    s_wall_streak=1; /* The legacy scenario below starts after one display miss. */
#else
    assert(receive_checkpoint_frame(clock_age));
#endif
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
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    assert(!receive_checkpoint_frame(++clock_age));
    assert(!strcmp(stop_reason,"checkpoint-frame-conflict"));
    stopped=0;
#else
    assert(receive_checkpoint_frame(++clock_age));
#endif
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
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    s_frame_job.input=(lua_app_input_t){.x=-1,.y=-1,.lifecycle=SCRIPT_RESUME};
    s_checkpoint_input.input=s_frame_job.input;
    s_checkpoint_input.phase=SCRIPT_CHECKPOINT_UNSENT;
    s_checkpoint_input.request_ticket=s_checkpoint_input.awaiting=0;
#endif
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
    replay_captured_expiry();
    run_scene_startup(argv[1],argv[2]);
#endif
    puts("production UI: 3700+2316 us holds once, no effect replay, next fresh frame publishes");
    puts("production UI: two consecutive holds maximum; business, stale, missing or unsafe proof stops");
}
