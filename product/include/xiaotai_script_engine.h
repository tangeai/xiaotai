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
    bool (*enter_vm)(void);
    void (*leave_vm)(void);
    uint64_t deadline_us;
    unsigned compile_cpu_us;
    lua_compiled_output_t *compiled_output;
    bool (*resolve_rom_source)(lua_app_package_t *expanded);
    unsigned language;
    bool first_frame_pending;
} script_engine_t;

/* The worker may complete until the input expires. UI admission leaves
 * time for its own commit; scheduling does not consume the CPU quota. */
enum {
    SCRIPT_FRAME_STOP_US=8000, SCRIPT_FRAME_HOLD_LIMIT=2,
    SCRIPT_WORK_CPU_US=6000, SCRIPT_PUBLISH_US=150000, SCRIPT_UI_COMMIT_RESERVE_US=4000,
};
typedef enum {
    SCRIPT_EXPIRY_NONE, SCRIPT_EXPIRY_BEFORE_CALL, SCRIPT_EXPIRY_HOOK,
    SCRIPT_EXPIRY_VM_RETURN, SCRIPT_EXPIRY_AFTER_CALL,
} script_frame_expiry_t;
typedef struct {
    uint64_t wall_us, cpu_us, hook_expired_us;
    script_frame_expiry_t expiry;
    bool has_cpu;
    unsigned quota_us, templates, hook_checks, wait_only_hooks;
    script_cpu_sections_t sections;
    script_budget_observation_t observation;
} script_frame_timing_t;

// Python uses a caller-owned 64 KiB arena and may only run one instance.
lua_app_result_t script_engine_open(script_engine_t *engine,const lua_app_package_t *package,
                                    lua_app_clock_t clock,void *context,void *heap,void *stack_top);
lua_app_result_t script_engine_step(script_engine_t *engine,const lua_app_input_t *input,
                                   const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame);
/* Each newly opened interpreter can prepare one first frame. A retry under
 * the same entry deadline must set cold=false. No external outputs. */
lua_app_result_t script_engine_prepare_frame(script_engine_t *engine,const lua_app_input_t *input,
                                             const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                             bool cold,script_frame_timing_t *timing);
lua_app_result_t script_engine_live_step(script_engine_t *engine,const lua_app_input_t *input,
                                        const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                        uint64_t frame_started,script_frame_timing_t *timing);
typedef struct {
    uint32_t sequence,entry,package,session;
} script_frame_scope_t;
static inline uint64_t script_frame_commit_deadline(uint64_t deadline)
{
    return deadline>=SCRIPT_UI_COMMIT_RESERVE_US?deadline-SCRIPT_UI_COMMIT_RESERVE_US:0;
}

typedef enum { SCRIPT_COMMIT, SCRIPT_KEEP, SCRIPT_STOP } script_frame_decision_t;
script_frame_decision_t script_frame_decision(const script_frame_scope_t *submitted,
                                               const script_frame_scope_t *current,
                                               uint64_t now,uint64_t deadline,
                                               bool completed,bool quiet,bool paused);
lua_app_result_t script_engine_worker_step(script_engine_t *engine,const lua_app_input_t *input,
                                          const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                          uint64_t deadline,bool detail,script_frame_timing_t *timing);
bool script_frame_input_is_quiet(const lua_app_input_t *input);
bool script_frame_is_quiet(const lua_app_input_t *input,const int32_t saved[LUA_APP_SAVE_WORDS],
                           const lua_app_frame_t *frame);
bool script_frame_can_hold(const lua_app_input_t *input,const int32_t saved[LUA_APP_SAVE_WORDS],
                           const lua_app_frame_t *frame,const script_frame_timing_t *timing,
                           uint64_t elapsed,unsigned consecutive);
void script_engine_set_stack_top(const script_engine_t *engine,void *top);
void script_engine_close(script_engine_t *engine);
size_t script_engine_used(const script_engine_t *engine);
size_t script_engine_peak(const script_engine_t *engine);
#endif
