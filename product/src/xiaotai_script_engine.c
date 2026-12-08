#include "xiaotai_script_engine.h"
#include "xiaotai_python_app.h"

static script_engine_t *python_owner;

lua_app_result_t script_engine_open(script_engine_t *engine,const lua_app_package_t *package,
                                    lua_app_clock_t clock,void *context,void *heap,void *stack_top)
{
    if (!engine || engine->language || !package) return LUA_APP_INVALID;
    engine->load=(script_load_stats_t){.probe_cpu=engine->probe_cpu,.is_canceled=engine->is_canceled,
                                      .deadline_us=engine->deadline_us};
    lua_app_result_t result=LUA_APP_INVALID;
    if (package->engine==SCRIPT_HOST_LUA)
        result=lua_app_open_measured(&engine->lua,package,clock,context,&engine->load);
    else if (package->engine==SCRIPT_HOST_PYTHON && !package->builtin_bytecode && !python_owner) {
        result=python_app_open(heap,stack_top,package,clock,context,&engine->load);
        if (result==LUA_APP_OK) python_owner=engine;
    }
    if (result==LUA_APP_OK) engine->language=package->engine;
    return result;
}

lua_app_result_t script_engine_step(script_engine_t *engine,const lua_app_input_t *in,
                                   const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame)
{
    if (engine->language==SCRIPT_HOST_LUA) return lua_app_step(&engine->lua,in,saved,frame);
    if (engine==python_owner) return python_app_step(in,saved,frame,NULL);
    return LUA_APP_INVALID;
}

lua_app_result_t script_engine_trial_step(script_engine_t *engine,const lua_app_input_t *in,
                                         const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame)
{
    script_load_stats_t budget={.probe_cpu=engine->probe_cpu,.is_canceled=engine->is_canceled,
                                .deadline_us=engine->deadline_us};
    if (engine->language==SCRIPT_HOST_LUA) return lua_app_step_measured(&engine->lua,in,saved,frame,&budget);
    if (engine==python_owner) return python_app_step(in,saved,frame,&budget);
    return LUA_APP_INVALID;
}

void script_engine_set_stack_top(const script_engine_t *engine,void *top)
{
    if (engine==python_owner) python_app_set_stack_top(top);
}

void script_engine_close(script_engine_t *engine)
{
    if (engine->language==SCRIPT_HOST_LUA) lua_app_close(&engine->lua);
    if (engine==python_owner) {
        python_app_close();
        python_owner=NULL;
    }
    engine->language=0;
}

size_t script_engine_used(const script_engine_t *engine)
{
    if (engine==python_owner) return python_app_used();
    return engine->lua.bytes;
}
size_t script_engine_peak(const script_engine_t *engine)
{
    if (engine==python_owner) return python_app_peak();
    return engine->lua.peak;
}
