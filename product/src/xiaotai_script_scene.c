#include <assert.h>
#include <string.h>
#include "lauxlib.h"
#include "xiaotai_script_host.h"
#include "xiaotai_script_scene_plan.inc"

lua_app_result_t script_scene_load(scene_plan_t *plan,void *lua,const char *chunk,size_t bytes)
{
    if (!plan || !lua || !chunk || !bytes || bytes>LUA_APP_COMPILED_MAX) return LUA_APP_INVALID;
    plan->node_count=0;
    lua_State *vm=lua;
    const int top=lua_gettop(vm);
    int status=luaL_loadbufferx(vm,chunk,bytes,"scene-asset","b");
    if (status==LUA_OK) status=lua_pcall(vm,0,1,0);
    lua_app_result_t result=status==LUA_ERRMEM?LUA_APP_MEMORY:LUA_APP_INVALID;
    if (status==LUA_OK && lua_type(vm,-1)==LUA_TSTRING) {
        size_t size=0;
        const uint8_t *asset=(const uint8_t *)lua_tolstring(vm,-1,&size);
        if (prepare_scene_plan(plan,asset,size)) result=LUA_APP_OK;
    }
    lua_settop(vm,top);
    return result;
}

bool script_scene_render(scene_plan_t *plan,const lua_app_checkpoint_t *committed,
    const lua_app_input_t *input,lua_app_frame_t *back)
{
    if (!plan || !plan->node_count || !committed || committed->version!=LUA_APP_CHECKPOINT_VERSION ||
        !input || !back) return false;
    return plan_render(plan,true,committed,input,back);
}

lua_app_result_t script_scene_render_bounded(scene_plan_t *plan,const lua_app_checkpoint_t *committed,
    const lua_app_input_t *input,lua_app_frame_t *back,uint64_t deadline,unsigned quota,
    lua_app_clock_t clock,lua_app_clock_t cpu,bool (*canceled)(void),script_frame_timing_t *timing)
{
    const uint64_t cutoff=script_frame_commit_deadline(deadline);
    const uint64_t start=clock(NULL);
    *timing=(script_frame_timing_t){.quota_us=quota};
    lua_app_result_t result=LUA_APP_OK;
    if ((canceled && canceled()) || start>=cutoff) {
        timing->expiry=SCRIPT_EXPIRY_BEFORE_CALL;
        result=LUA_APP_EXPIRED;
    } else {
        const uint64_t first=cpu?cpu(NULL):SCRIPT_CPU_UNAVAILABLE;
        if (!quota || first==SCRIPT_CPU_UNAVAILABLE) {
            result=LUA_APP_CPU_TIME;
        } else {
            const bool rendered=script_scene_render(plan,committed,input,back);
            const uint64_t last=cpu(NULL),done=clock(NULL);
            timing->wall_us=done-start;
            timing->has_cpu=last!=SCRIPT_CPU_UNAVAILABLE && last>=first;
            timing->cpu_us=timing->has_cpu?last-first:0;
            if ((canceled && canceled()) || done>=cutoff) result=LUA_APP_EXPIRED;
            else if (!rendered) result=LUA_APP_INVALID;
            else if (!timing->has_cpu || timing->cpu_us>quota) result=LUA_APP_CPU_TIME;
            timing->render_cpu_aborted=result==LUA_APP_CPU_TIME && timing->has_cpu;
        }
    }
    if (result!=LUA_APP_OK) *back=(lua_app_frame_t){0};
    return result;
}
