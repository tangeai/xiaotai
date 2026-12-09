#include "xiaotai_script_engine.h"
#include <string.h>
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
#include "xiaotai_python_app.h"
static script_engine_t *python_owner;
#endif

lua_app_result_t script_engine_open(script_engine_t *engine,const lua_app_package_t *package,
                                    lua_app_clock_t clock,void *context,void *heap,void *stack_top)
{
    if (!engine || engine->language || !package ||
        (engine->checkpoint_role!=LUA_APP_CHECKPOINT_LEGACY && package->engine!=SCRIPT_HOST_LUA))
        return LUA_APP_INVALID;
    engine->load=(script_load_stats_t){.probe_cpu=engine->probe_cpu,.is_canceled=engine->is_canceled,
                                      .deadline_us=engine->deadline_us,.compile_cpu_us=engine->compile_cpu_us,
                                      .compiled_output=engine->compiled_output,
                                      .resolve_rom_source=engine->resolve_rom_source,
                                      .checkpoint_role=engine->checkpoint_role,
                                      .total_cpu_limit=engine->checkpoint_reopen_cpu_us};
    lua_app_result_t result=LUA_APP_INVALID;
    if (package->engine==SCRIPT_HOST_LUA)
        result=lua_app_open_measured(&engine->lua,package,clock,context,&engine->load);
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    else if (package->engine==SCRIPT_HOST_PYTHON && !package->builtin_bytecode && !python_owner) {
        result=python_app_open(heap,stack_top,package,clock,context,&engine->load);
        if (result==LUA_APP_OK) python_owner=engine;
    }
#else
    (void)heap;
    (void)stack_top;
#endif
    engine->load.compiled_output=NULL;
    engine->load.resolve_rom_source=NULL;
    if (result==LUA_APP_OK) {
        engine->language=package->engine;
        engine->first_frame_pending=true;
        engine->clock=clock;
        engine->clock_context=context;
    }
    return result;
}

lua_app_result_t script_engine_step(script_engine_t *engine,const lua_app_input_t *in,
                                   const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame)
{
    engine->first_frame_pending=false;
    if (engine->language==SCRIPT_HOST_LUA) return lua_app_step(&engine->lua,in,saved,frame);
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (engine==python_owner) return python_app_step(in,saved,frame,NULL);
#endif
    return LUA_APP_INVALID;
}

static lua_app_result_t measured_step(script_engine_t *engine,const lua_app_input_t *in,
                                      const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                      script_load_stats_t *budget)
{
    engine->first_frame_pending=false;
    if (engine->language==SCRIPT_HOST_LUA) return lua_app_step_measured(&engine->lua,in,saved,frame,budget);
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (engine==python_owner) return python_app_step(in,saved,frame,budget);
#endif
    return LUA_APP_INVALID;
}

static lua_app_result_t timed_step(script_engine_t *engine,const lua_app_input_t *in,
                                  const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                  uint64_t latest_start,uint64_t cutoff,bool (*canceled)(void),
                                  unsigned quota,unsigned missing_quota,
                                      bool count_sections,bool detail,script_frame_timing_t *timing,
                                      const lua_app_checkpoint_t *committed,lua_app_checkpoint_t *proposal)
{
    *timing=(script_frame_timing_t){.quota_us=quota};
    if (!engine->language) return LUA_APP_INVALID;
    uint64_t started=engine->clock(engine->clock_context);
    if (started>=latest_start || (canceled && canceled())) {
        timing->expiry=SCRIPT_EXPIRY_BEFORE_CALL;
        *frame=(lua_app_frame_t){0};
        return LUA_APP_EXPIRED;
    }
    script_load_stats_t budget={.probe_cpu=engine->probe_cpu,.deadline_us=cutoff,
                                .is_canceled=canceled,.step_cpu_us=quota,.step_wall_us=missing_quota,
                                .sections=count_sections?&timing->sections:NULL,.time_sections=detail,
                                .enter_vm=engine->enter_vm,.leave_vm=engine->leave_vm,
                                .observation=in->observe_budget?&timing->observation:NULL};
    lua_app_result_t result=committed
        ? lua_app_checkpoint_step_measured(&engine->lua,in,saved,committed,proposal,frame,&budget)
        : measured_step(engine,in,saved,frame,&budget);
    uint64_t done=engine->clock(engine->clock_context);
    timing->wall_us=done-started;
    timing->has_cpu=budget.probe_cpu && !budget.cpu_missing;
    timing->cpu_us=budget.cpu_elapsed;
    timing->templates=budget.templates;
    timing->hook_checks=budget.hook_checks;
    timing->hook_expired_us=budget.hook_expired_us;
    timing->wait_only_hooks=budget.wait_only_hooks;
    timing->observation.reject_at=budget.reject_at;
    timing->observation.reject_us=budget.reject_us;
    if (result==LUA_APP_EXPIRED) {
        if (budget.vm_not_entered) {
            timing->expiry=SCRIPT_EXPIRY_BEFORE_CALL;
            *frame=(lua_app_frame_t){0};
        } else {
            timing->expiry=budget.hook_expired?SCRIPT_EXPIRY_HOOK:SCRIPT_EXPIRY_VM_RETURN;
        }
    }
    if (result==LUA_APP_OK && (done>=cutoff || (canceled && canceled()))) {
        timing->expiry=SCRIPT_EXPIRY_AFTER_CALL;
        timing->expired_proposal_has_effects=committed && proposal &&
            !script_frame_is_quiet(in,saved,frame);
        *frame=(lua_app_frame_t){0};
        if (committed && !(engine->checkpoint_retain_clean_vm && timing->has_cpu))
            script_engine_close(engine);
        return LUA_APP_EXPIRED;
    }
    return result;
}

lua_app_result_t script_engine_prepare_frame(script_engine_t *engine,const lua_app_input_t *in,
                                             const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                             bool cold,script_frame_timing_t *timing)
{
    if (!engine->first_frame_pending || in->lifecycle!=SCRIPT_START || in->intent || in->consent || in->receipt ||
        in->key || in->gesture || in->x>=0 || in->y>=0 || in->can_send) {
        *timing=(script_frame_timing_t){0};
        *frame=(lua_app_frame_t){0};
        return LUA_APP_STARTUP_EFFECT;
    }
    lua_app_result_t result=timed_step(engine,in,saved,frame,engine->deadline_us,engine->deadline_us,
                                       engine->is_canceled,cold?SCRIPT_FIRST_CPU_US:SCRIPT_STEP_US,
                                       SCRIPT_STEP_US,false,false,timing,NULL,NULL);
    if (result==LUA_APP_OK && (frame->send || frame->request.action || frame->request.ticket))
        result=LUA_APP_STARTUP_EFFECT;
    if (result!=LUA_APP_OK) *frame=(lua_app_frame_t){0};
    return result;
}

lua_app_result_t script_engine_live_step(script_engine_t *engine,const lua_app_input_t *in,
                                        const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                        uint64_t frame_started,script_frame_timing_t *timing)
{
    const uint64_t cutoff=frame_started+SCRIPT_FRAME_STOP_US;
    return timed_step(engine,in,saved,frame,cutoff,cutoff,NULL,SCRIPT_STEP_US,SCRIPT_STEP_US,false,false,timing,NULL,NULL);
}

static bool same_scope(script_frame_scope_t a,script_frame_scope_t b)
{
    return a.sequence==b.sequence && a.entry==b.entry && a.package==b.package && a.session==b.session;
}

bool script_checkpoint_offer(script_checkpoint_pending_t *pending,script_frame_scope_t scope,
                             const lua_app_input_t *input,uint64_t deadline)
{
    if (!input || !scope.sequence || !deadline || pending->phase!=SCRIPT_CHECKPOINT_EMPTY)
        return false;
    const uint32_t distance=scope.sequence-pending->input_scope.sequence;
    if (pending->input_scope.sequence && (!distance || distance>=UINT32_C(0x80000000)))
        return false;
    pending->input_scope=scope;
    pending->input=*input;
    pending->input.names=NULL;
    if (input->names) {
        if (pending->input.contacts>8) pending->input.contacts=8;
        memcpy(pending->names,input->names,pending->input.contacts*sizeof(pending->names[0]));
    } else {
        pending->input.contacts=0;
    }
    pending->deadline=deadline;
    pending->phase=SCRIPT_CHECKPOINT_UNSENT;
    pending->request_ticket=0;
    pending->awaiting=pending->uncertain=0;
    return true;
}

bool script_checkpoint_commit(script_checkpoint_pending_t *pending,script_frame_scope_t submitted,
    script_frame_scope_t current,
    uint64_t now,const lua_app_checkpoint_t *proposal,lua_app_checkpoint_t *committed,
    const lua_app_frame_t *effects)
{
    if (pending->phase!=SCRIPT_CHECKPOINT_UNSENT || !same_scope(current,submitted) ||
        !same_scope(submitted,pending->input_scope) ||
        now>=script_frame_commit_deadline(pending->deadline) || !proposal || !committed || !effects ||
        proposal==committed || proposal->version!=LUA_APP_CHECKPOINT_VERSION ||
        effects->count || effects->text_count || effects->visual_deferred ||
        (effects->send && (!pending->input.online || !pending->input.can_send)) ||
        (effects->request.ticket && (!pending->input.authorized ||
         effects->request.handle!=pending->input.consent || effects->request.action!=pending->input.intent)))
        return false;
    *committed=*proposal;
    pending->request_ticket=effects->request.ticket;
    pending->awaiting=(effects->request.ticket?SCRIPT_CHECKPOINT_RTC:0) |
                      (effects->send?SCRIPT_CHECKPOINT_MESSAGE:0);
    pending->phase=pending->awaiting?SCRIPT_CHECKPOINT_AWAITING_RECEIPT:SCRIPT_CHECKPOINT_SETTLED;
    return true;
}

bool script_checkpoint_receipt(script_checkpoint_pending_t *pending,script_frame_scope_t scope,
    unsigned effect,uint32_t ticket,bool confirmed)
{
    if (pending->phase!=SCRIPT_CHECKPOINT_AWAITING_RECEIPT || !same_scope(scope,pending->input_scope) ||
        (effect!=SCRIPT_CHECKPOINT_RTC && effect!=SCRIPT_CHECKPOINT_MESSAGE) ||
        !(pending->awaiting&effect) || ticket!=(effect==SCRIPT_CHECKPOINT_RTC?pending->request_ticket:0))
        return false;
    pending->awaiting&=~effect;
    if (!confirmed) pending->uncertain|=effect;
    if (!pending->awaiting) pending->phase=SCRIPT_CHECKPOINT_SETTLED;
    return true;
}

bool script_checkpoint_discard_unsent(script_checkpoint_pending_t *pending,script_frame_scope_t scope)
{
    if (pending->phase!=SCRIPT_CHECKPOINT_UNSENT || !same_scope(scope,pending->input_scope) ||
        pending->awaiting || pending->request_ticket)
        return false;
    /* Retain the mailbox sequence fence even though nothing was committed. */
    pending->phase=SCRIPT_CHECKPOINT_EMPTY;
    return true;
}

bool script_checkpoint_retire(script_checkpoint_pending_t *pending,uint64_t now)
{
    if (pending->phase==SCRIPT_CHECKPOINT_EMPTY ||
        (pending->phase!=SCRIPT_CHECKPOINT_SETTLED && now<pending->deadline))
        return false;
    pending->uncertain|=pending->awaiting;
    pending->awaiting=0;
    pending->phase=SCRIPT_CHECKPOINT_EMPTY;
    return true;
}

script_frame_decision_t script_frame_decision(const script_frame_scope_t *submitted,
                                               const script_frame_scope_t *current,
                                               uint64_t now,uint64_t deadline,
                                               bool completed,bool quiet,bool paused)
{
    if (!same_scope(*submitted,*current) || !completed) return SCRIPT_STOP;
    if (paused || now>=script_frame_commit_deadline(deadline))
        return quiet?SCRIPT_KEEP:SCRIPT_STOP;
    return SCRIPT_COMMIT;
}

lua_app_result_t script_engine_worker_step(script_engine_t *engine,const lua_app_input_t *input,
                                          const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *frame,
                                          uint64_t deadline,bool detail,script_frame_timing_t *timing)
{
    return timed_step(engine,input,saved,frame,script_frame_commit_deadline(deadline),deadline,
                      engine->is_canceled,SCRIPT_WORK_CPU_US,SCRIPT_WORK_CPU_US,true,detail,timing,NULL,NULL);
}

lua_app_result_t script_engine_checkpoint_step(script_engine_t *engine,const lua_app_input_t *input,
    const int32_t saved[LUA_APP_SAVE_WORDS],const lua_app_checkpoint_t *committed,
    lua_app_checkpoint_t *proposal,lua_app_frame_t *frame,uint64_t deadline,script_frame_timing_t *timing)
{
    if (!engine || engine->language!=SCRIPT_HOST_LUA || !committed || committed==proposal ||
        !input || !saved || !frame || !timing || engine->checkpoint_role==LUA_APP_CHECKPOINT_LEGACY)
        return LUA_APP_INVALID;
    const unsigned quota=engine->async_cpu_us
        ? engine->async_cpu_us
        : (engine->checkpoint_cpu_us && engine->checkpoint_cpu_us<SCRIPT_WORK_CPU_US
            ? engine->checkpoint_cpu_us:SCRIPT_WORK_CPU_US);
    const lua_app_result_t result=timed_step(engine,input,saved,frame,script_frame_commit_deadline(deadline),
        deadline,engine->is_canceled,quota,quota,true,false,timing,committed,proposal);
    timing->render_cpu_aborted=result==LUA_APP_CPU_TIME &&
        engine->checkpoint_role==LUA_APP_CHECKPOINT_RENDER && !engine->lua.vm &&
        timing->has_cpu && timing->cpu_us>quota &&
        (timing->observation.reject_at==SCRIPT_REJECT_HOOK ||
         timing->observation.reject_at==SCRIPT_REJECT_RETURN);
    if (result!=LUA_APP_OK) {
        *frame=(lua_app_frame_t){0};
        if (proposal) *proposal=(lua_app_checkpoint_t){0};
    }
    return result;
}

bool script_frame_input_is_quiet(const lua_app_input_t *in)
{
    return in->lifecycle==SCRIPT_RESUME && in->x<0 && in->y<0 && !in->gesture &&
        !in->key && !in->platform_event && !in->receipt && !in->consent && !in->intent &&
        !in->online && !in->guest && !in->has_remote && !in->can_send && !in->mic && !in->phase &&
        !in->invite && !in->session && !in->generation && !in->ai_state &&
        !in->local_audio && !in->peer_audio;
}

bool script_frame_is_quiet(const lua_app_input_t *in,const int32_t saved[LUA_APP_SAVE_WORDS],
                           const lua_app_frame_t *frame)
{
    /* A passive timer can propose its value again after an unpublished
     * frame. Never carry an interaction, send, or ordinary save across it. */
    if (!script_frame_input_is_quiet(in) || frame->visual_deferred || frame->send ||
        frame->request.ticket || frame->request.action)
        return false;
    for (unsigned i=0;i<LUA_APP_SAVE_WORDS;++i)
        if (saved[i]!=frame->state[i] && !(frame->recomputable_save & (1U<<i))) return false;
    return true;
}

bool script_frame_can_hold(const lua_app_input_t *in,const int32_t saved[LUA_APP_SAVE_WORDS],
                           const lua_app_frame_t *frame,const script_frame_timing_t *timing,
                           uint64_t elapsed,unsigned consecutive)
{
    return timing->has_cpu && timing->cpu_us<=SCRIPT_STEP_US &&
        elapsed<SCRIPT_FRAME_STOP_US && consecutive<SCRIPT_FRAME_HOLD_LIMIT &&
        script_frame_is_quiet(in,saved,frame);
}

void script_engine_set_stack_top(const script_engine_t *engine,void *top)
{
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (engine==python_owner) python_app_set_stack_top(top);
#else
    (void)engine;
    (void)top;
#endif
}

void script_engine_close(script_engine_t *engine)
{
    if (engine->language==SCRIPT_HOST_LUA) lua_app_close(&engine->lua);
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (engine==python_owner) {
        python_app_close();
        python_owner=NULL;
    }
#endif
    engine->language=0;
    engine->first_frame_pending=false;
}

size_t script_engine_used(const script_engine_t *engine)
{
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (engine==python_owner) return python_app_used();
#endif
    return engine->lua.bytes;
}
size_t script_engine_peak(const script_engine_t *engine)
{
#ifndef XIAOTAI_SCRIPT_LUA_ONLY
    if (engine==python_owner) return python_app_peak();
#endif
    return engine->lua.peak;
}
