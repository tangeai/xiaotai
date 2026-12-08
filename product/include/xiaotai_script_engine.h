#ifndef XIAOTAI_SCRIPT_ENGINE_H
#define XIAOTAI_SCRIPT_ENGINE_H
#include "xiaotai_script_host.h"

typedef struct {
    lua_app_t lua;
    script_load_stats_t load;
    lua_app_clock_t probe_cpu;
    bool (*is_canceled)(void);
    uint64_t deadline_us;
    unsigned language;
} script_engine_t;

// Python uses a caller-owned 64 KiB arena and may only run one instance.
lua_app_result_t script_engine_open(script_engine_t *engine,const lua_app_package_t *package,
                                    lua_app_clock_t clock,void *context,void *heap,void *stack_top);
lua_app_result_t script_engine_step(script_engine_t *engine,const lua_app_input_t *input,
                                   const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame);
lua_app_result_t script_engine_trial_step(script_engine_t *engine,const lua_app_input_t *input,
                                         const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame);
void script_engine_set_stack_top(const script_engine_t *engine,void *top);
void script_engine_close(script_engine_t *engine);
size_t script_engine_used(const script_engine_t *engine);
size_t script_engine_peak(const script_engine_t *engine);
#endif
