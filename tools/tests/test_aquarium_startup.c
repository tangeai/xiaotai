#include "xiaotai_script_engine.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#define ESP_LOGI(tag, ...) ((void)0)

static bool business_cpu;
static uint64_t business_cost, clock_us;
static unsigned render_quota, opened_roles, stepped_roles;
static lua_app_checkpoint_role_t denied_open;
static uint64_t now_us(void *unused) { (void)unused; return clock_us; }
static bool starter_script_profile_begin(void) { return true; }
static void starter_script_profile_end(void) {}
static uint64_t starter_script_profile_us(void *unused) { return now_us(unused)/2; }

static lua_app_result_t open_checkpoint_role(script_engine_t *engine,const lua_app_package_t *program,
    lua_app_checkpoint_role_t role,uint64_t deadline,bool (*canceled)(void))
{
    (void)program;
    assert(deadline==150000 && !canceled);
    engine->checkpoint_role=role;
    engine->load.phase=SCRIPT_LOAD_TOP;
    clock_us+=100;
    ++opened_roles;
    return role==denied_open?LUA_APP_CPU_TIME:LUA_APP_OK;
}

lua_app_result_t script_engine_checkpoint_step(script_engine_t *engine,const lua_app_input_t *input,
    const int32_t words[LUA_APP_SAVE_WORDS],const lua_app_checkpoint_t *old,lua_app_checkpoint_t *next,
    lua_app_frame_t *frame,uint64_t deadline,script_frame_timing_t *timing)
{
    (void)input; (void)words; (void)old; (void)next; (void)frame; (void)deadline;
    ++stepped_roles;
    if (engine->checkpoint_role==LUA_APP_CHECKPOINT_BUSINESS) {
        *timing=(script_frame_timing_t){.cpu_us=business_cpu?business_cost:0,
            .wall_us=business_cost,.has_cpu=business_cpu,.quota_us=SCRIPT_WORK_CPU_US};
        return LUA_APP_OK;
    }
    render_quota=engine->checkpoint_cpu_us;
    *timing=(script_frame_timing_t){.cpu_us=2301,.wall_us=4000,.has_cpu=true,.quota_us=render_quota};
    return render_quota && timing->cpu_us>render_quota?LUA_APP_CPU_TIME:LUA_APP_OK;
}

#include "startup-production.inc"

static lua_app_result_t prepare(bool witness)
{
    script_engine_t business={0},visual={0};
    const lua_app_input_t in={0};
    int32_t words[LUA_APP_SAVE_WORDS]={0};
    lua_app_frame_t frame={0};
    lua_app_checkpoint_t proposal={0};
    opened_roles=stepped_roles=render_quota=0;
#ifdef SCRIPT_CHECKPOINT_STARTUP_WITNESS
    return prepare_checkpoint_pair(&business,&visual,NULL,&in,words,&proposal,&frame,150000,NULL,
        witness?&s_checkpoint_startup:NULL);
#else
    (void)witness;
    return prepare_checkpoint_pair(&business,&visual,NULL,&in,words,&proposal,&frame,150000,NULL);
#endif
}

int main(void)
{
    business_cost=3700;
    assert(prepare(true)==LUA_APP_CPU_TIME);
    assert(opened_roles==2 && stepped_roles==2 && render_quota==2300);
#ifdef SCRIPT_CHECKPOINT_STARTUP_WITNESS
    assert(s_checkpoint_startup.count==4);
    const checkpoint_startup_sample_t *stages=s_checkpoint_startup.stages;
    assert(stages[0].phase==SCRIPT_LOAD_TOP && stages[0].wall_us==100 && stages[0].cpu_us==50);
    assert(stages[2].wall_us==3700 && !stages[2].has_cpu);
    assert(stages[3].quota_us==2300 && stages[3].cpu_us==2301 && stages[3].result==LUA_APP_CPU_TIME);
#endif
    business_cpu=true;
    assert(prepare(true)==LUA_APP_CPU_TIME && render_quota==2300);
    business_cost=6000;
    assert(prepare(true)==LUA_APP_CPU_TIME && stepped_roles==1);
    business_cpu=false;
    assert(prepare(true)==LUA_APP_TIME && stepped_roles==1);
    denied_open=LUA_APP_CHECKPOINT_RENDER;
    assert(prepare(true)==LUA_APP_CPU_TIME && opened_roles==2 && !stepped_roles);
#ifdef SCRIPT_CHECKPOINT_STARTUP_WITNESS
    assert(s_checkpoint_startup.count==2);
    assert(s_checkpoint_startup.stages[1].result==LUA_APP_CPU_TIME);
    denied_open=LUA_APP_CHECKPOINT_LEGACY;
    business_cost=3000;
    assert(prepare(false)==LUA_APP_OK && opened_roles==2 && stepped_roles==2);
    assert(s_checkpoint_startup.count==2 && s_checkpoint_startup.stages[1].result==LUA_APP_CPU_TIME);
#endif
    puts("checkpoint startup: stage witnesses and paired CPU/wall fallback verified");
}
