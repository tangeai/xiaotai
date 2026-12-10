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
    lua_app_checkpoint_role_t checkpoint_role;
    unsigned checkpoint_cpu_us; /* zero uses the ordinary worker limit */
    unsigned checkpoint_reopen_cpu_us;
    /* Optional async logic-lane runaway CPU cap (0 = clamp to SCRIPT_WORK_CPU_US). */
    unsigned async_cpu_us;
    /* Only for a verified checkpoint role whose persistent Lua state is
     * confined to the words supplied by the host on each call. */
    bool checkpoint_retain_clean_vm;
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
    uint64_t reopen_wall_us, reopen_cpu_us;
    script_frame_expiry_t expiry;
    bool has_cpu;
    bool expired_proposal_has_effects;
    bool render_cpu_aborted, reopened, reopen_has_cpu;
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

/* Single UI-owner slot. The worker receives copies. The sequence identifies
 * the input; the same sequence cannot acquire another dispatch right. */
typedef enum {
    SCRIPT_CHECKPOINT_EMPTY, SCRIPT_CHECKPOINT_UNSENT,
    SCRIPT_CHECKPOINT_AWAITING_RECEIPT, SCRIPT_CHECKPOINT_SETTLED,
} script_checkpoint_phase_t;
enum { SCRIPT_CHECKPOINT_RTC=1, SCRIPT_CHECKPOINT_MESSAGE=2 };
typedef struct {
    script_frame_scope_t input_scope;
    lua_app_input_t input;
    char names[8][32];
    uint64_t deadline;
    uint32_t request_ticket;
    unsigned awaiting, uncertain;
    script_checkpoint_phase_t phase;
} script_checkpoint_pending_t;

bool script_checkpoint_offer(script_checkpoint_pending_t *pending,script_frame_scope_t scope,
                             const lua_app_input_t *input,uint64_t deadline);
/* Commit the snapshot and grant exactly one right to dispatch the proposed
 * effects. The caller must settle each dispatched effect, including unknown
 * outcome, without resending it. */
bool script_checkpoint_commit(script_checkpoint_pending_t *pending,script_frame_scope_t submitted,
    script_frame_scope_t current,
    uint64_t now,const lua_app_checkpoint_t *proposal,lua_app_checkpoint_t *committed,
    const lua_app_frame_t *effects);
bool script_checkpoint_receipt(script_checkpoint_pending_t *pending,script_frame_scope_t scope,
    unsigned effect,uint32_t ticket,bool confirmed);
/* The UI has proved the completed proposal contains no committed effects. */
bool script_checkpoint_discard_unsent(script_checkpoint_pending_t *pending,script_frame_scope_t scope);
/* Expiry may retire an unsent input or close an unresolved dispatch as
 * uncertain. Neither path grants a right to replay an effect. */
bool script_checkpoint_retire(script_checkpoint_pending_t *pending,uint64_t now);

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
/* Invoke one isolated role with an already committed RAM checkpoint. Only
 * the business role writes a proposal. The UI still owns commit and effects. */
lua_app_result_t script_engine_checkpoint_step(script_engine_t *engine,const lua_app_input_t *input,
    const int32_t saved[LUA_APP_SAVE_WORDS],const lua_app_checkpoint_t *committed,
    lua_app_checkpoint_t *proposal,lua_app_frame_t *frame,uint64_t deadline,script_frame_timing_t *timing);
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
