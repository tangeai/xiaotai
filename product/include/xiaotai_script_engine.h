#ifndef XIAOTAI_SCRIPT_ENGINE_H
#define XIAOTAI_SCRIPT_ENGINE_H
#include "xiaotai_script_host.h"

typedef struct {
    lua_app_t lua;
    script_load_stats_t load;
    lua_app_clock_t probe_cpu;
    lua_app_clock_t clock;
    void *clock_context;
    bool (*is_canceled)(void);
    uint64_t deadline_us;
    unsigned language;
} script_engine_t;

/* The publish deadline stays at SCRIPT_STEP_US. The bounded execution tail
 * lets a preempted idle tick return normally so the VM can be retained. */
enum { SCRIPT_FRAME_STOP_US=8000, SCRIPT_FRAME_HOLD_LIMIT=2 };
typedef struct {
    uint64_t wall_us, cpu_us;
    bool has_cpu;
} script_frame_timing_t;

// Python uses a caller-owned 64 KiB arena and may only run one instance.
lua_app_result_t script_engine_open(script_engine_t *engine,const lua_app_package_t *package,
                                    lua_app_clock_t clock,void *context,void *heap,void *stack_top);
lua_app_result_t script_engine_step(script_engine_t *engine,const lua_app_input_t *input,
                                   const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame);
lua_app_result_t script_engine_trial_step(script_engine_t *engine,const lua_app_input_t *input,
                                         const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame);
/* Prepare a first frame under the entry deadline using the same VM quotas.
 * A prepared frame may carry state, but must not request external delivery. */
lua_app_result_t script_engine_prepare_frame(script_engine_t *engine,const lua_app_input_t *input,
                                             const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                             script_frame_timing_t *timing);
lua_app_result_t script_engine_live_step(script_engine_t *engine,const lua_app_input_t *input,
                                        const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                        uint64_t frame_started,script_frame_timing_t *timing);
bool script_frame_can_hold(const lua_app_input_t *input,const int32_t saved[LUA_APP_SAVE_WORDS],
                           const lua_app_frame_t *frame,const script_frame_timing_t *timing,
                           uint64_t elapsed,unsigned consecutive);
void script_engine_set_stack_top(const script_engine_t *engine,void *top);
void script_engine_close(script_engine_t *engine);
size_t script_engine_used(const script_engine_t *engine);
size_t script_engine_peak(const script_engine_t *engine);
#endif
