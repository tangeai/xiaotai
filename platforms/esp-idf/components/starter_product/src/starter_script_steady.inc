/* UI owns input collection, rendered frames and effects. The worker owns the
 * VM and its result. The atomic loader state transfers access to the mailbox. */
enum {
    SCRIPT_PRESSURE_CPU_US=4500, SCRIPT_PRESSURE_STREAK=3, SCRIPT_IDLE_PRESSURE_US=66000,
    SCRIPT_RESULT_POLL_MS=10,
};

static lv_timer_t *s_frame_handoff_timer;
static void poll_script_handoff(lv_timer_t *timer);

static void arm_script_handoff(void)
{
    /* LVGL8 has no task wake API. Run just the mailbox consumer on the UI
     * owner, between normal aquarium ticks, and sleep when no job is pending. */
    if (!s_frame_handoff_timer)
        s_frame_handoff_timer=lv_timer_create(poll_script_handoff,SCRIPT_RESULT_POLL_MS,NULL);
    else {
        lv_timer_reset(s_frame_handoff_timer);
        lv_timer_resume(s_frame_handoff_timer);
    }
}

static unsigned input_flags(const app_input_t *input)
{
    return (input->x>=0 || input->y>=0?1U:0U) |
           (input->gesture || input->key || input->platform_event?2U:0U) |
           (input->intent || input->consent || input->receipt?4U:0U) |
           (input->online || input->session || input->has_remote || input->phase?8U:0U) |
           (input->mic || input->local_audio || input->peer_audio || input->ai_state?16U:0U) |
           (input->lifecycle!=SCRIPT_RESUME?32U:0U);
}

static void notify_steady_worker(void)
{
    atomic_store(&s_frame_trace.claimed,0);
    atomic_store(&s_frame_trace.entered,0);
    atomic_store(&s_frame_trace.returned,0);
    atomic_store(&s_frame_trace.cutoff,0);
    atomic_store(&s_frame_trace.released,0);
    atomic_store(&s_loader,SCRIPT_FRAME_QUEUED);
    xTaskNotifyGive(s_loader_task);
    arm_script_handoff();
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
static starter_aquarium_script_scope_t checkpoint_rtc_scope(script_frame_scope_t scope)
{
    return (starter_aquarium_script_scope_t){scope.sequence,scope.entry,scope.package,scope.session};
}
#endif

static void queue_steady_frame(uint64_t now)
{
    script_frame_job_t *job=&s_frame_job;
    const starter_runtime_status_t runtime=starter_runtime_status_snapshot();
    job->scope=(script_frame_scope_t){++s_frame_sequence,s_script_entry,
                                    s_cached[s_route].generation,runtime.session_generation};
    job->queued=now;
    job->deadline=now+SCRIPT_PUBLISH_US;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    job->checkpoint_job=s_checkpoint_entry;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    job->recovery_only=false;
#endif
    if (job->checkpoint_job && !job->scope.sequence) job->scope.sequence=++s_frame_sequence;
    job->render_only=job->has_touch=false;
    job->cpu_remaining=SCRIPT_WORK_CPU_US;
#endif
    memcpy(job->words,s_words,sizeof(job->words));
    if (s_pause_pending) {
        job->input=(lua_app_input_t){.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_PAUSE,
            .ms=(int32_t)(((now-s_started_us)/1000U)%INT32_MAX)};
        s_pause_pending=false;
    } else {
        lua_app_input_t *input=&s_input;
        input->ms=(int32_t)(((now-s_started_us)/1000U)%INT32_MAX);
        input->remote=-1;
        input->online=s_channel && s_channel->receive(s_program.id,&input->remote);
        input->has_remote=input->online && input->remote!=-1;
        input->guest=false;
        input->generation=0;
        input->authorized=s_channel && s_channel->control && s_channel->session;
        lv_disp_t *display=lv_obj_get_disp(s_canvas);
        unsigned width=lv_obj_get_width(s_canvas),height=lv_obj_get_height(s_canvas);
        const unsigned rotation=lv_disp_get_rotation(display);
        if (!width || !height) {width=LUA_APP_WIDTH;height=LUA_APP_HEIGHT;}
        if (width!=input->width || height!=input->height || rotation!=input->rotation) {
            ++input->layout_epoch;
            input->platform_event|=SCRIPT_EVENT_LAYOUT;
            input->width=width;
            input->height=height;
            input->rotation=rotation;
            s_pointer=(script_host_pointer_t){0};
            s_touch_queue=(script_host_input_queue_t){0};
            (void)script_host_push_touch(&s_touch_queue,(script_host_touch_t){
                .kind=SCRIPT_TOUCH_CANCEL,.id=1
            });
        }
        input->physical_width=lv_disp_get_physical_hor_res(display);
        input->physical_height=lv_disp_get_physical_ver_res(display);
        if (input->authorized) s_channel->session(input);
        const bool input_enabled=!input->authorized || input->phase==0 || input->phase==4;
        if (!input_enabled && s_pointer.active) {
            s_pointer.active=false;
            s_touch_queue=(script_host_input_queue_t){0};
            (void)script_host_push_touch(&s_touch_queue,(script_host_touch_t){
                .kind=SCRIPT_TOUCH_CANCEL,.id=1
            });
        }
        script_host_touch_t touch;
        bool has_touch;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (job->checkpoint_job) {
            has_touch=s_touch_queue.count!=0;
            if (has_touch) {
                touch=s_touch_queue.items[s_touch_queue.head];
                job->touch=touch;
                job->has_touch=true;
            }
        } else
#endif
        has_touch=script_host_take_touch(&s_touch_queue,&touch);
        if (has_touch) {
            input->gesture=touch.kind;
            input->pointer=touch.id;
            input->pointer_x=touch.x;
            input->pointer_y=touch.y;
            if (touch.click && input_enabled) {input->x=touch.x;input->y=touch.y;}
        }
        input->can_send=input->online && now>=s_next_send_us;
        job->input=*input;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (!job->checkpoint_job)
#endif
        {
        if (input->intent) {
            s_last_consent=(lua_app_request_t){.action=input->intent,.handle=input->consent};
            if (input->intent==LUA_APP_INVITE) s_dispatched_invite=input->consent;
        }
        input->intent=LUA_APP_NO_ACTION;
        input->consent=0;
        input->key=input->platform_event=0;
        }
        input->x=input->y=-1;
        input->gesture=0;
    }
    if (job->input.names && job->input.contacts) {
        const unsigned capacity=sizeof(job->names)/sizeof(job->names[0]);
        if (job->input.contacts>capacity) job->input.contacts=capacity;
        memcpy(job->names,job->input.names,job->input.contacts*sizeof(job->names[0]));
    }
    job->input.names=NULL;
    job->input.allow_visual_defer=s_has_frame && !s_visual_deferred_last;
    if (s_worker_pressure>=SCRIPT_PRESSURE_STREAK && now-s_last_step_us<SCRIPT_IDLE_PRESSURE_US &&
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
        !compare_replay_requested() &&
#endif
        script_frame_input_is_quiet(&job->input)) {
        /* These transient fields were empty, so the next poll still sees
         * the next touch, authorization, packet or lifecycle intent. */
        --s_frame_sequence;
        return;
    }
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (job->checkpoint_job &&
        !script_checkpoint_offer(&s_checkpoint_input,job->scope,&job->input,job->deadline)) {
        --s_frame_sequence;
        return;
    }
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (job->checkpoint_job) job->comparison_mode=0;
    else
#endif
    compare_input(job,now);
#endif
    s_input_tail[job->scope.sequence%SCRIPT_INPUT_TAIL]=(script_input_sample_t){
        job->scope.sequence,job->input.ms,job->words[1],job->input.x,job->input.y,input_flags(&job->input)
    };
    s_last_step_us=now;
    notify_steady_worker();
}

static bool frame_effects_current(void)
{
    return starter_runtime_status_snapshot().session_generation==s_frame_job.scope.session &&
        (!s_channel || !s_channel->current || s_channel->current(&s_frame_job.input)) &&
        now_us(NULL)<s_frame_job.deadline;
}

#include "starter_script_damage.inc"

static unsigned commit_steady_frame(uint64_t now)
{
    app_frame_t *old=&s_frames[s_front],*next=&s_frames[s_front^1U];
    const lua_app_input_t *input=&s_frame_job.input;
    memcpy(s_words,next->state,sizeof(s_words));
    s_input.receipt=next->request.ticket;
    esp_err_t receipt=ESP_OK;
    if (next->request.ticket && input->authorized && s_channel && s_channel->control)
        receipt=frame_effects_current()?s_channel->control(&next->request):ESP_ERR_INVALID_STATE;
    switch (receipt) {
    case ESP_OK: s_input.receipt_status=SCRIPT_HOST_OK; break;
    case ESP_ERR_INVALID_STATE: s_input.receipt_status=SCRIPT_HOST_STALE; break;
    case ESP_ERR_NOT_SUPPORTED: s_input.receipt_status=SCRIPT_HOST_UNSUPPORTED; break;
    case ESP_ERR_TIMEOUT: case ESP_ERR_NO_MEM: s_input.receipt_status=SCRIPT_HOST_BUSY; break;
    default: s_input.receipt_status=SCRIPT_HOST_INVALID; break;
    }
    if (next->send && input->can_send && s_channel && now>=s_next_send_us && frame_effects_current()) {
        s_next_send_us=now+SCRIPT_SEND_US;
        s_channel->send(s_program.id,next->message);
    }
    checkpoint(now,false);
    s_visual_deferred_last=next->visual_deferred;
    if (next->visual_deferred) {
        ++s_frame_profile.visual_deferrals;
        return 2;
    }
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (compare_suppresses_display(now)) return COMPARE_SUPPRESSED;
#endif
    ++s_steps;
    const uint32_t age=now-s_frame_job.queued;
    if (age>s_frame_profile.publish_max_us) s_frame_profile.publish_max_us=age;
    const uint64_t draw_started=now_us(NULL);
    invalidate_frame_diff(old,next);
    s_front^=1U;
    const uint32_t draw=now_us(NULL)-draw_started;
    if (draw>s_frame_profile.draw_max_us) s_frame_profile.draw_max_us=draw;
    sample_complete_frame(now);
    return 1;
}

static bool stop_steady_frame(const char *reason)
{
    s_script_fault=true;
    ++s_failures;
    if (s_canvas) lv_obj_invalidate(s_canvas);
    ESP_LOGW(TAG,"stopped %.6s reason=%s",s_program.id,reason);
    starter_script_detach();
    return false;
}

static bool frame_layout_current(void)
{
    const lua_app_input_t *input=&s_frame_job.input;
    const unsigned width=lv_obj_get_width(s_canvas),height=lv_obj_get_height(s_canvas);
    return input->width==(width && height?width:LUA_APP_WIDTH) &&
        input->height==(width && height?height:LUA_APP_HEIGHT) &&
        input->rotation==lv_disp_get_rotation(lv_obj_get_disp(s_canvas));
}

static bool frame_scope_current(void)
{
    const lua_app_input_t *input=&s_frame_job.input;
    return frame_layout_current() &&
        (!s_channel || !s_channel->current || s_frame_result.skipped ||
         (!s_prepared_frame.request.ticket && !s_prepared_frame.send) || s_channel->current(input));
}

#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
static bool receive_compare_replay(uint64_t now)
{
    compare_expire(now);
    if (atomic_load(&s_compare_stage)==COMPARE_ACTIVE && s_frame_job.comparison_id==s_compare.id) {
        const script_frame_scope_t *scope=&s_frame_result.scope;
        const bool valid=s_frame_result.result==LUA_APP_OK && !s_frame_result.skipped &&
            !s_script_paused && scope->sequence==s_frame_sequence && scope->entry==s_script_entry &&
            scope->package==s_cached[s_route].generation &&
            scope->session==starter_runtime_status_snapshot().session_generation &&
            frame_layout_current() && now<script_frame_commit_deadline(s_frame_job.deadline);
        if (valid) {
            /* Effects go only to the shadow state. Do not call the live commit. */
            memcpy(s_compare_replay_state,s_prepared_frame.state,sizeof(s_compare_replay_state));
            const bool shown=s_frame_job.comparison_mode==COMPARE_REPLAY_NORMAL || !s_frame_job.replay_index;
            if (shown) {
                const app_frame_t *old=s_compare_preview_visible?&s_compare_preview:&s_frames[s_front];
                invalidate_frame_diff(old,&s_prepared_frame);
                s_compare_preview=s_prepared_frame;
                s_compare_preview_visible=true;
            }
            compare_record(now,shown?COMPARE_SHOWN:COMPARE_SUPPRESSED);
        } else compare_record(now,COMPARE_REJECTED);
    }
    atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
    return s_has_frame;
}
#endif

static void record_cpu_pressure(uint64_t cpu_us)
{
    if (cpu_us>=SCRIPT_PRESSURE_CPU_US) {
        if (s_worker_pressure<2U*SCRIPT_PRESSURE_STREAK) ++s_worker_pressure;
    } else if (s_worker_pressure) --s_worker_pressure;
}

static void record_cpu_sample(bool valid,uint64_t cpu_us)
{
    if (!valid) {
        ++s_frame_profile.missing;
        return;
    }
    ++s_frame_profile.samples;
    if (cpu_us>s_frame_profile.cpu_max_us) s_frame_profile.cpu_max_us=cpu_us;
    if (cpu_us>SCRIPT_STEP_US) ++s_frame_profile.above_target;
}

static void record_worker_profile(uint64_t now)
{
    const script_frame_timing_t *timing=&s_frame_result.timing;
    const uint32_t age=now-s_frame_job.queued, queue=s_frame_result.started-s_frame_job.queued;
    s_frame_profile.memory=s_worker_memory;
    s_frame_profile.peak=s_worker_peak;
    if (queue>s_frame_profile.queue_max_us) s_frame_profile.queue_max_us=queue;
    const unsigned ready=atomic_load(&s_frame_trace.released);
    if (ready && ready-1>s_frame_profile.ready_max_us) s_frame_profile.ready_max_us=ready-1;
    if (age>s_frame_profile.receive_max_us) s_frame_profile.receive_max_us=age;
    if (timing->wall_us>s_max_attempt_us) s_max_attempt_us=timing->wall_us;
    if (s_frame_result.skipped) return;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (!s_frame_job.checkpoint_job)
#endif
    {
        if (timing->has_cpu) record_cpu_pressure(timing->cpu_us);
        record_cpu_sample(timing->has_cpu,timing->cpu_us);
    }
    if (timing->sections.samples[SCRIPT_CPU_VM]) ++s_frame_profile.detail_frames;
    const uint64_t binding_us=timing->sections.us[SCRIPT_CPU_BINDINGS]+timing->sections.us[SCRIPT_CPU_DRAW];
    if (binding_us>s_frame_profile.binding_max_us) s_frame_profile.binding_max_us=binding_us;
    if (timing->sections.us[SCRIPT_CPU_GC]>s_frame_profile.gc_max_us)
        s_frame_profile.gc_max_us=timing->sections.us[SCRIPT_CPU_GC];
    if (timing->sections.us[SCRIPT_CPU_TEMPLATES]>s_frame_profile.template_max_us)
        s_frame_profile.template_max_us=timing->sections.us[SCRIPT_CPU_TEMPLATES];
    s_frame_profile.template_builds+=timing->templates;
}

static bool hold_steady_frame(const char *reason)
{
    ++s_wall_drops;
    if (++s_wall_streak>SCRIPT_FRAME_HOLD_LIMIT) return stop_steady_frame(reason);
    atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
    return true;
}

static void trace_steady_handoff(uint64_t now,bool quiet)
{
    const script_frame_timing_t *timing=&s_frame_result.timing;
    ESP_LOGI(TAG,"script-dispatch seq=%" PRIu32 " queue-us=%" PRIu64 " work-wall-us=%" PRIu64
             " work-cpu-us=%" PRIu64 " cpu-valid=%u handoff-us=%" PRIu64 " age-us=%" PRIu64
             " worker-core=%u/%u ui-core=%u commit-reserve-us=%u quiet=%u result-poll-ms=%u",
             s_frame_job.scope.sequence,s_frame_result.started-s_frame_job.queued,
             timing->wall_us,timing->cpu_us,timing->has_cpu,now-s_worker_dispatch.done,
             now-s_frame_job.queued,s_worker_dispatch.start_core,s_worker_dispatch.end_core,
             esp_cpu_get_core_id(),SCRIPT_UI_COMMIT_RESERVE_US,quiet,SCRIPT_RESULT_POLL_MS);
}

static void trace_input_tail(void)
{
    const uint32_t stop=s_frame_job.scope.sequence, begin=stop>SCRIPT_INPUT_TAIL?stop-SCRIPT_INPUT_TAIL+1:1;
    for (uint32_t seq=begin;seq && seq<=stop;++seq) {
        const script_input_sample_t *sample=&s_input_tail[seq%SCRIPT_INPUT_TAIL];
        if (sample->sequence==seq)
            ESP_LOGI(TAG,"script-input seq=%" PRIu32 " ms=%" PRId32 " age=%" PRId32 " x=%d y=%d flags=%u",
                     seq,sample->ms,sample->age,sample->x,sample->y,sample->flags);
    }
}

static void trace_unavailable_cost(const char *stage)
{
    ESP_LOGI(TAG,"script-cost seq=%" PRIu32 " ms=%" PRId32 " flags=%u unavailable=%s",
             s_frame_job.scope.sequence,s_frame_job.input.ms,input_flags(&s_frame_job.input),stage);
    trace_input_tail();
}

static void trace_steady_cost(bool failed)
{
    const script_frame_timing_t *t=&s_frame_result.timing;
    const script_cpu_sections_t *s=&t->sections;
    const starter_script_profile_report_t *clock=&s_worker_dispatch.clock;
    ESP_LOGI(TAG,"script-cost seq=%" PRIu32 " ms=%" PRId32 " flags=%u failed=%u"
             " residency-us=%" PRIu32 " tick-us=%" PRIu32 " probe-cycles=%" PRIu32 " reads=%" PRIu32
             " cpu-us=%" PRIu64 " hooks=%u detail=%u expiry-stage=%u reject-at=%s reject-us=%u vm=%" PRIu64 "/%u binds=%" PRIu64 "/%u"
             " templates=%" PRIu64 "/%u gc=%" PRIu64 "/%u alloc=%" PRIu64 "/%u",
             s_frame_job.scope.sequence,s_frame_job.input.ms,input_flags(&s_frame_job.input),failed,
             clock->residency_us,clock->tick_us,clock->probe_cycles,clock->probe_reads,t->cpu_us,
             t->hook_checks,s->samples[SCRIPT_CPU_VM]!=0,(unsigned)t->expiry,
             t->observation.reject_at==SCRIPT_REJECT_HOOK?"hook":
             t->observation.reject_at==SCRIPT_REJECT_RETURN?"return":"none",t->observation.reject_us,
             s->us[SCRIPT_CPU_VM],s->samples[SCRIPT_CPU_VM],
             s->us[SCRIPT_CPU_BINDINGS],s->samples[SCRIPT_CPU_BINDINGS],
             s->us[SCRIPT_CPU_TEMPLATES],s->samples[SCRIPT_CPU_TEMPLATES],
             s->us[SCRIPT_CPU_GC],s->samples[SCRIPT_CPU_GC],s->us[SCRIPT_CPU_ALLOC],s->samples[SCRIPT_CPU_ALLOC]);
    if (failed)
        ESP_LOGI(TAG,"script-worker-clock seq=%" PRIu32 " hook-expired-age-us=%" PRIu64
                 " offcore-us=%" PRIu32 " switch-boundaries=%" PRIu32 " cpu-valid=%u",
                 s_frame_job.scope.sequence,t->hook_expired_us?t->hook_expired_us-s_frame_job.queued:0,
                 clock->offcore_us,clock->switch_boundaries,t->has_cpu);
    ESP_LOGI(TAG,"script-cost-work seq=%" PRIu32 " draw-us=%" PRIu64 "/%u"
             " calls vm=%u draw=%u binds=%u templates=%u gc=%u alloc=%u near-detail=%u wait-only-hooks=%u",
             s_frame_job.scope.sequence,s->us[SCRIPT_CPU_DRAW],s->samples[SCRIPT_CPU_DRAW],
             s->calls[SCRIPT_CPU_VM],s->calls[SCRIPT_CPU_DRAW],s->calls[SCRIPT_CPU_BINDINGS],
             s->calls[SCRIPT_CPU_TEMPLATES],s->calls[SCRIPT_CPU_GC],s->calls[SCRIPT_CPU_ALLOC],
             s_worker_dispatch.near_detail,t->wait_only_hooks);
    if (failed) trace_input_tail();
}

static void report_ready_switches(bool failed)
{
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    if (!s_frame_result.skipped && (failed || s_frame_result.timing.wall_us>=80000))
        log_worker_switches(s_frame_result.scope.sequence,s_frame_result.scope.entry,&s_worker_dispatch.switches);
#else
    (void)failed;
#endif
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
static bool checkpoint_touch_current(void)
{
    if (!s_frame_job.has_touch) return true;
    if (!s_touch_queue.count) return false;
    const script_host_touch_t a=s_frame_job.touch,b=s_touch_queue.items[s_touch_queue.head];
    return a.kind==b.kind && a.id==b.id && a.x==b.x && a.y==b.y && a.click==b.click;
}

static void cancel_expired_checkpoint_input(uint64_t now)
{
    if (s_checkpoint_input.phase!=SCRIPT_CHECKPOINT_UNSENT || now<s_checkpoint_input.deadline)
        return;
    if (s_frame_job.has_touch && checkpoint_touch_current()) {
        script_host_touch_t expired;
        (void)script_host_take_touch(&s_touch_queue,&expired);
    }
    const lua_app_input_t *input=&s_checkpoint_input.input;
    if (input->intent && input->intent==s_input.intent && input->consent==s_input.consent) {
        /* An expired gesture has not run. Keep the token closed to an
         * automatic native fallback; a subsequent gesture gets its own input. */
        s_last_consent=(lua_app_request_t){.action=input->intent,.handle=input->consent};
        if (input->intent==LUA_APP_INVITE) s_dispatched_invite=input->consent;
        s_input.intent=LUA_APP_NO_ACTION;
        s_input.consent=0;
        s_input.receipt=s_checkpoint_input.input_scope.sequence;
        s_input.receipt_status=SCRIPT_HOST_STALE;
    }
    if ((s_frame_job.has_touch && s_frame_job.touch.click) || input->intent)
        ESP_LOGW(TAG,"script-input-canceled seq=%" PRIu32 " entry=%" PRIu32 " reason=deadline",
                 s_checkpoint_input.input_scope.sequence,s_checkpoint_input.input_scope.entry);
}

/* One terminal sample per input. A missing phase cannot be paired with
 * another input or presented as a measured total. */
static void record_checkpoint_cost(const script_frame_timing_t *timing,bool published)
{
    const script_frame_job_t *job=&s_frame_job;
    const bool valid=timing && timing->has_cpu && (!job->render_only || job->business_has_cpu);
    const uint64_t business=job->render_only?job->business_cpu_us:(timing?timing->cpu_us:0);
    const uint64_t render=job->render_only && timing?timing->cpu_us:0;
    const uint64_t total=business+render;
    const uint64_t wall=(job->render_only?job->business_wall_us:0)+(timing?timing->wall_us:0);
    if (wall>s_frame_profile.checkpoint_wall_max_us) s_frame_profile.checkpoint_wall_max_us=wall;
    if (valid) {
        ++s_frame_profile.checkpoint_samples;
        if (total>s_frame_profile.checkpoint_cpu_max_us) s_frame_profile.checkpoint_cpu_max_us=total;
        if (total>=SCRIPT_PRESSURE_CPU_US) ++s_frame_profile.checkpoint_pressure_frames;
        record_cpu_pressure(total);
    } else ++s_frame_profile.checkpoint_missing;
    if (published) {
        record_cpu_sample(valid,total);
        if (wall>s_max_step_us) s_max_step_us=wall;
    }
    if (timing && job->render_only && (timing->reopened || !published || job->scope.sequence%128==1)) {
        ESP_LOGI(TAG,"script-checkpoint-cost seq=%" PRIu32 " entry=%" PRIu32
                 " published=%u cpu-valid=%u business-valid=%u render-valid=%u"
                 " business-us=%" PRIu64 " reopened=%u reopen-valid=%u reopen-us=%" PRIu64
                 " reopen-wall-us=%" PRIu64 " draw-us=%" PRIu64 " total-us=%" PRIu64 " wall-us=%" PRIu64
                 " available-us=%u"
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
                 " renderer=host-scene"
#endif
                 ,
                 job->scope.sequence,job->scope.entry,published,valid,job->business_has_cpu,timing->has_cpu,
                 business,timing->reopened,timing->reopen_has_cpu,timing->reopen_cpu_us,timing->reopen_wall_us,
                 render-timing->reopen_cpu_us,valid?total:0,wall,job->cpu_remaining);
    }
}

static bool drop_checkpoint_display(void)
{
    return hold_steady_frame("checkpoint-display-miss");
}

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static bool checkpoint_job_layout_current(void)
{
    const script_frame_scope_t *scope=&s_frame_job.scope;
    return scope->sequence==s_frame_sequence && scope->entry==s_script_entry &&
        scope->package==s_cached[s_route].generation &&
        (uint32_t)(scope->sequence-s_checkpoint_first_sequence)<UINT32_C(0x80000000) &&
        frame_layout_current();
}

static bool checkpoint_job_current(void)
{
    return s_frame_job.scope.session==starter_runtime_status_snapshot().session_generation &&
        checkpoint_job_layout_current();
}

static bool checkpoint_pending_matches(void)
{
    const script_frame_job_t *job=&s_frame_job;
    const script_frame_scope_t *input=&s_checkpoint_input.input_scope;
    return s_checkpoint_input.deadline==job->deadline &&
        input->sequence==job->scope.sequence && input->entry==job->scope.entry &&
        input->package==job->scope.package && input->session==job->scope.session;
}

static bool checkpoint_can_abandon(void)
{
    const script_frame_job_t *job=&s_frame_job;
    if (!s_has_frame || s_script_paused || !checkpoint_job_layout_current() ||
        !checkpoint_pending_matches())
        return false;
    /* Drawing consumes the already committed snapshot. A new RTC scope
     * does not invalidate the original commit or its outstanding receipt. */
    if (job->render_only)
        return s_checkpoint_scene.version==LUA_APP_CHECKPOINT_VERSION &&
            (s_checkpoint_input.phase==SCRIPT_CHECKPOINT_SETTLED ||
             s_checkpoint_input.phase==SCRIPT_CHECKPOINT_AWAITING_RECEIPT);
    return job->scope.session==starter_runtime_status_snapshot().session_generation &&
        s_checkpoint_input.phase==SCRIPT_CHECKPOINT_UNSENT &&
        !job->has_touch && !s_checkpoint_input.request_ticket && !s_checkpoint_input.awaiting &&
        script_frame_input_is_quiet(&job->input) &&
        script_frame_input_is_quiet(&s_checkpoint_input.input);
}

/* These words belong to the exact bundled aquarium checkpoint ABI. The
 * next step recomputes time from the retained clock and render values from
 * its inputs. Fish motion is disposable only while no pellet can be eaten. */
static bool checkpoint_disposable_state(const app_frame_t *frame)
{
    enum { FISH_X=1, FISH_FACING=3, CLOCK_MS=4, AGE_CARRY=5, FISH_AGE=7, FIRST_PELLET=8, LAST_PELLET=10,
           FIRST_DRAW_WORD=41, LAST_DRAW_WORD=46, SAVED_AGE=1 };
    const lua_app_checkpoint_t *proposal=&s_checkpoint_proposal,*live=&s_checkpoint_scene;
    if (proposal->version!=LUA_APP_CHECKPOINT_VERSION || live->version!=proposal->version)
        return false;
    bool no_feed=true;
    for (unsigned i=FIRST_PELLET;i<=LAST_PELLET;++i)
        no_feed=no_feed && !live->words[i] && !proposal->words[i];
    for (unsigned i=0;i<LUA_APP_CHECKPOINT_WORDS;++i) {
        if (proposal->words[i]==live->words[i] || i==CLOCK_MS || i==AGE_CARRY || i==FISH_AGE ||
            (no_feed && i>=FISH_X && i<=FISH_FACING) || (i>=FIRST_DRAW_WORD && i<=LAST_DRAW_WORD))
            continue;
        return false;
    }
    for (unsigned i=0;i<LUA_APP_SAVE_WORDS;++i) {
        if (frame->state[i]==s_words[i]) continue;
        if (i!=SAVED_AGE || !(frame->recomputable_save&(1U<<i)) ||
            frame->state[i]<s_words[i] || frame->state[i]!=proposal->words[FISH_AGE])
            return false;
    }
    return true;
}

static bool discard_late_checkpoint_observation(uint64_t now)
{
    const script_frame_job_t *job=&s_frame_job;
    const lua_app_input_t *input=&job->input;
    const app_frame_t *frame=&s_prepared_frame;
    const script_frame_timing_t *timing=&s_frame_result.timing;
    if (job->render_only || !s_has_frame || s_script_paused || !checkpoint_job_current() ||
        !checkpoint_pending_matches() || s_checkpoint_input.phase!=SCRIPT_CHECKPOINT_UNSENT ||
        s_frame_result.result!=LUA_APP_OK || s_frame_result.skipped || !timing->has_cpu ||
        timing->cpu_us>SCRIPT_WORK_CPU_US || now<script_frame_commit_deadline(job->deadline))
        return false;
    /* A receipt here is a stable observation of an already settled ticket.
     * Pending, replaced and uncertain receipts cannot establish that proof. */
    if (job->has_touch || input->lifecycle!=SCRIPT_RESUME || input->x>=0 || input->y>=0 ||
        input->gesture || input->key || input->platform_event || input->intent ||
        input->consent || input->has_remote || input->receipt!=s_input.receipt ||
        input->receipt_status!=s_input.receipt_status ||
        (input->receipt && input->receipt_status!=SCRIPT_HOST_OK &&
         input->receipt_status!=SCRIPT_HOST_STALE && input->receipt_status!=SCRIPT_HOST_BUSY) ||
        frame->count || frame->text_count || frame->visual_deferred || frame->send ||
        frame->request.ticket || frame->request.action || frame->request.handle ||
        memcmp(job->words,s_words,sizeof(job->words)) || !checkpoint_disposable_state(frame))
        return false;
    if (!script_checkpoint_discard_unsent(&s_checkpoint_input,job->scope)) return false;
    s_last_step_us=now;
    return true;
}

static bool checkpoint_stale_display(uint32_t session)
{
    const script_frame_job_t *job=&s_frame_job;
    const script_frame_timing_t *timing=&s_frame_result.timing;
    if (!job->render_only || job->scope.session==session || !checkpoint_can_abandon())
        return false;
    if (s_frame_result.skipped) return s_frame_result.result==LUA_APP_EXPIRED;
    return (s_frame_result.result==LUA_APP_OK || s_frame_result.result==LUA_APP_EXPIRED) &&
        (s_frame_result.result!=LUA_APP_OK ||
         (job->business_has_cpu && timing->has_cpu && timing->cpu_us<=job->cpu_remaining)) &&
        !s_prepared_frame.send && !s_prepared_frame.request.ticket &&
        !s_prepared_frame.request.action && !s_prepared_frame.request.handle;
}

static bool drop_stale_checkpoint_display(uint32_t session)
{
    ESP_LOGI(TAG,"script-checkpoint-display-stale-session seq=%" PRIu32 " entry=%" PRIu32
             " old-session=%" PRIu32 " session=%" PRIu32 " result=%s",
             s_frame_job.scope.sequence,s_frame_job.scope.entry,s_frame_job.scope.session,
             session,lua_app_result_name(s_frame_result.result));
    (void)session;
    return drop_checkpoint_display();
}

static bool discard_overtaken_approval_observation(uint64_t now)
{
    const script_frame_job_t *job=&s_frame_job;
    const lua_app_input_t *input=&job->input;
    const app_frame_t *frame=&s_prepared_frame;
    if ((s_input.intent!=LUA_APP_ACCEPT && s_input.intent!=LUA_APP_REJECT) ||
        !s_input.consent || s_input.consent!=input->invite || input->phase!=AQUARIUM_PENDING ||
        !input->authorized || !s_channel || !s_channel->current || !s_channel->current(input) ||
        !s_has_frame || s_script_paused || !checkpoint_job_current() || !checkpoint_pending_matches() ||
        now>=script_frame_commit_deadline(job->deadline))
        return false;
    /* Only discard an observation preceding this approval. Touches,
     * incoming events, ordinary saves and any outgoing effects still fail closed. */
    if (job->has_touch || input->lifecycle!=SCRIPT_RESUME || input->x>=0 || input->y>=0 ||
        input->gesture || input->key || input->platform_event || input->intent ||
        input->consent || input->has_remote || input->receipt!=s_input.receipt ||
        input->receipt_status!=s_input.receipt_status || input->receipt_status==SCRIPT_HOST_SUBMITTED ||
        frame->count || frame->text_count || frame->visual_deferred || frame->send ||
        frame->request.ticket || frame->request.action || frame->request.handle ||
        s_checkpoint_proposal.version!=LUA_APP_CHECKPOINT_VERSION)
        return false;
    for (unsigned i=0;i<LUA_APP_SAVE_WORDS;++i)
        if (frame->state[i]!=job->words[i] && !(frame->recomputable_save & (1U<<i))) return false;
    return script_checkpoint_discard_unsent(&s_checkpoint_input,job->scope);
}

static bool settle_checkpoint_miss(const char *reason)
{
    if (!checkpoint_can_abandon())
        return stop_steady_frame("checkpoint-expired-transaction");
    if (s_frame_job.render_only) return drop_checkpoint_display();
    /* Keep the committed state and the existing transaction deadline. The
     * next mailbox slot is also paced from release, so it cannot immediately
     * spend another frame's budget rebuilding a VM in the same contention. */
    s_last_step_us=now_us(NULL);
    return hold_steady_frame(reason);
}

static bool request_checkpoint_recovery(void)
{
    if (!settle_checkpoint_miss("checkpoint-recovery-miss-streak")) return false;
    if (!s_checkpoint_recovery.expires)
        s_checkpoint_recovery.expires=s_last_step_us+SCRIPT_RECOVERY_WINDOW_US;
    s_checkpoint_recovery.needed=true;
    return true;
}

/* The timed job gets the worker by itself, with no offered input, no save,
 * and no render. Pace the slots before and after it using the normal cadence. */
static bool schedule_checkpoint_recovery(uint64_t now)
{
    if (!s_checkpoint_recovery.needed || s_script_paused ||
        now-s_last_step_us<SCRIPT_MIN_UPDATE_US)
        return true;
    if (!checkpoint_job_current() || s_checkpoint_input.phase!=SCRIPT_CHECKPOINT_EMPTY ||
        s_checkpoint_recovery.attempts>=SCRIPT_RECOVERY_ATTEMPTS)
        return stop_steady_frame("checkpoint-recovery-unavailable");
    script_frame_job_t *job=&s_frame_job;
    if (!(++s_frame_sequence)) ++s_frame_sequence;
    job->scope.sequence=s_frame_sequence;
    job->queued=now;
    job->deadline=now+SCRIPT_PUBLISH_US;
    if (job->deadline>s_checkpoint_recovery.expires)
        job->deadline=s_checkpoint_recovery.expires;
    job->render_only=false;
    job->recovery_only=true;
    ++s_checkpoint_recovery.attempts;
    notify_steady_worker();
    return true;
}

static bool finish_checkpoint_recovery(uint64_t now,const script_frame_timing_t *timing,lua_app_result_t result)
{
    const script_frame_job_t *job=&s_frame_job;
    record_checkpoint_cost(timing,false);
    ESP_LOGW(TAG,"script-checkpoint-recovery seq=%" PRIu32 " entry=%" PRIu32
             " attempt=%u result=%s valid=%u cpu-us=%" PRIu64 " wall-us=%" PRIu64 " age-us=%" PRIu64,
             job->scope.sequence,job->scope.entry,s_checkpoint_recovery.attempts,
             lua_app_result_name(result),timing && timing->has_cpu,timing?timing->cpu_us:0,
             timing?timing->wall_us:0,now-job->queued);
    if (!checkpoint_job_current() || s_script_paused)
        return stop_steady_frame("checkpoint-recovery-conflict");
    if (result==LUA_APP_OK && timing && timing->has_cpu && timing->cpu_us<=SCRIPT_WORK_CPU_US &&
        now<script_frame_commit_deadline(job->deadline))
        s_checkpoint_recovery.needed=false;
    if (s_checkpoint_recovery.needed && s_checkpoint_recovery.attempts>=SCRIPT_RECOVERY_ATTEMPTS)
        return stop_steady_frame("checkpoint-recovery-exhausted");
    s_last_step_us=now_us(NULL);
    atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
    return true;
}
#endif

static bool checkpoint_can_hold_render_cpu(script_frame_scope_t current,uint64_t now)
{
    const script_frame_job_t *job=&s_frame_job;
    const script_frame_timing_t *timing=&s_frame_result.timing;
    return job->render_only && s_has_frame && !s_frame_result.skipped &&
        timing->render_cpu_aborted && timing->has_cpu &&
        (timing->cpu_us>job->cpu_remaining ||
         (timing->reopened && timing->reopen_has_cpu && timing->reopen_cpu_us==job->cpu_remaining)) &&
        s_checkpoint_scene.version==LUA_APP_CHECKPOINT_VERSION &&
        (s_checkpoint_input.phase==SCRIPT_CHECKPOINT_SETTLED ||
         s_checkpoint_input.phase==SCRIPT_CHECKPOINT_AWAITING_RECEIPT) &&
        !s_prepared_frame.count && !s_prepared_frame.text_count &&
        !s_prepared_frame.send && !s_prepared_frame.request.ticket && !s_prepared_frame.request.action &&
        script_frame_decision(&s_frame_result.scope,&current,now,job->deadline,true,false,false)==SCRIPT_COMMIT &&
        script_frame_decision(&s_checkpoint_input.input_scope,&current,now,job->deadline,true,false,false)==SCRIPT_COMMIT;
}

/* Called only after the UI acquired READY. The worker owns no output while
 * the UI publishes either the business state or the display of that state. */
static bool receive_checkpoint_frame(uint64_t now)
{
    script_frame_job_t *job=&s_frame_job;
    const uint32_t session=starter_runtime_status_snapshot().session_generation;
    const script_frame_scope_t current={s_frame_sequence,s_script_entry,s_cached[s_route].generation,session};
    const lua_app_result_t result=s_frame_result.result;
    const script_frame_timing_t *timing=&s_frame_result.timing;
    const script_frame_scope_t *received=&s_frame_result.scope;
    const bool same_result=received->sequence==job->scope.sequence && received->entry==job->scope.entry &&
        received->package==job->scope.package && received->session==job->scope.session;
    const bool scope=same_result && frame_scope_current() && current.entry==job->scope.entry &&
        current.package==job->scope.package && current.session==job->scope.session &&
        current.sequence==job->scope.sequence &&
        (uint32_t)(job->scope.sequence-s_checkpoint_first_sequence)<UINT32_C(0x80000000);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    const unsigned worker_release=atomic_load(&s_frame_trace.released);
    if (same_result && atomic_load(&s_frame_trace.cutoff) && worker_release &&
        worker_release-1>=job->deadline-job->queued+SCRIPT_PUBLISH_US) {
        record_checkpoint_cost(timing,false);
        trace_frame_stage("checkpoint-release-past-window",SCRIPT_FRAME_READY);
        return stop_steady_frame("checkpoint-worker-release-timeout");
    }
    if (scope && discard_late_checkpoint_observation(now)) {
        record_checkpoint_cost(timing,false);
        ESP_LOGW(TAG,"script-checkpoint-late-discard seq=%" PRIu32 " entry=%" PRIu32
                 " age-us=%" PRIu64 " release-us=%u cpu-us=%" PRIu64,
                 job->scope.sequence,job->scope.entry,now-job->queued,worker_release,timing->cpu_us);
        return hold_steady_frame("checkpoint-business-miss");
    }
#endif
    if (!scope || s_script_paused || result!=LUA_APP_OK ||
        now>=script_frame_commit_deadline(job->deadline)) {
        record_checkpoint_cost(same_result?timing:NULL,false);
        report_ready_switches(true);
        trace_frame_stage(job->render_only?"checkpoint-display-rejected":"checkpoint-business-rejected",
                          SCRIPT_FRAME_READY);
        trace_steady_cost(true);
        if (result==LUA_APP_CPU_TIME && scope && !s_script_paused &&
            checkpoint_can_hold_render_cpu(current,now)) {
            ESP_LOGW(TAG,"script-visual-cpu seq=%" PRIu32 " entry=%" PRIu32
                     " used-us=%" PRIu64 " available-us=%u streak=%u",
                     current.sequence,current.entry,s_frame_result.timing.cpu_us,
                     job->cpu_remaining,s_wall_streak+1);
            return drop_checkpoint_display();
        }
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (!scope || s_script_paused) {
            if (same_result && checkpoint_stale_display(session))
                return drop_stale_checkpoint_display(session);
            ESP_LOGW(TAG,"script-checkpoint-scope-conflict seq=%" PRIu32 " entry=%" PRIu32
                     " same-result=%u same-layout=%u old-session=%" PRIu32 " session=%" PRIu32
                     " paused=%u render=%u transaction=%u",job->scope.sequence,job->scope.entry,
                     same_result,checkpoint_job_layout_current(),job->scope.session,session,
                     s_script_paused,job->render_only,s_checkpoint_input.phase);
            return stop_steady_frame("checkpoint-frame-conflict");
        }
        if (!job->render_only) {
            ESP_LOGW(TAG,"script-checkpoint-business-failure seq=%" PRIu32
                     " outcome=%s sample=%u reopened=%u reopen-sample=%u"
                     " reopen-us=%" PRIu64 " reopen-wall-us=%" PRIu64 " expiry=%u age-us=%" PRIu64
                     " proposal=%u rtc=%u send=%u pending=%u",
                     job->scope.sequence,lua_app_result_name(result),timing->has_cpu,timing->reopened,
                     timing->reopen_has_cpu,timing->reopen_cpu_us,timing->reopen_wall_us,timing->expiry,
                     now-job->queued,s_checkpoint_proposal.version,s_prepared_frame.request.ticket!=0,
                     s_prepared_frame.send,s_checkpoint_input.phase);
            if (result==LUA_APP_CPU_TIME && !timing->has_cpu)
                return stop_steady_frame("checkpoint-cpu-unverified");
            if (timing->expired_proposal_has_effects ||
                (result==LUA_APP_OK && !script_frame_is_quiet(&job->input,job->words,&s_prepared_frame)))
                return stop_steady_frame("checkpoint-expired-proposal");
            if (s_frame_result.vm_closed && (result==LUA_APP_EXPIRED || result==LUA_APP_TIME))
                return request_checkpoint_recovery();
        }
        if (result==LUA_APP_OK || result==LUA_APP_EXPIRED || result==LUA_APP_TIME)
            return settle_checkpoint_miss("checkpoint-business-miss");
#endif
        if (result!=LUA_APP_OK && result!=LUA_APP_EXPIRED && result!=LUA_APP_TIME)
            return stop_steady_frame(lua_app_result_name(result));
        return job->render_only?drop_checkpoint_display():hold_steady_frame("checkpoint-business-miss");
    }
    if (job->render_only) {
        app_frame_t *old=&s_frames[s_front],*next=&s_frames[s_front^1U];
        *next=s_prepared_frame;
        const uint32_t fresh_session=starter_runtime_status_snapshot().session_generation;
        if (now_us(NULL)>=script_frame_commit_deadline(job->deadline) || !frame_layout_current() ||
            fresh_session!=job->scope.session) {
            record_checkpoint_cost(timing,false);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
            if (fresh_session!=job->scope.session) {
                if (checkpoint_stale_display(fresh_session)) return drop_stale_checkpoint_display(fresh_session);
                return stop_steady_frame("checkpoint-frame-conflict");
            }
            return settle_checkpoint_miss("checkpoint-display-miss");
#else
            return drop_checkpoint_display();
#endif
        }
        invalidate_frame_diff(old,next);
        s_front^=1U;
        ++s_steps;
        s_wall_streak=0;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        s_checkpoint_recovery=(script_checkpoint_recovery_t){0};
#endif
        record_checkpoint_cost(timing,true);
        const uint32_t age=now-job->queued;
        if (age>s_frame_profile.publish_max_us) s_frame_profile.publish_max_us=age;
        sample_complete_frame(now);
        atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
        return true;
    }
    const lua_app_input_t *input=&job->input;
    const lua_app_request_t request=s_prepared_frame.request;
    const bool same_touch=checkpoint_touch_current();
    const bool same_intent=input->intent==s_input.intent;
    const bool same_consent=input->consent==s_input.consent;
    const bool mixed=request.ticket && s_prepared_frame.send;
    const bool may_commit=same_touch && same_intent && same_consent && !mixed;
    if (!may_commit || !script_checkpoint_commit(&s_checkpoint_input,s_frame_result.scope,current,now_us(NULL),
            &s_checkpoint_proposal,&s_checkpoint_scene,&s_prepared_frame)) {
        record_checkpoint_cost(timing,false);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (same_touch && (!same_intent || !same_consent) && !mixed && discard_overtaken_approval_observation(now_us(NULL))) {
            ESP_LOGI(TAG,"script-checkpoint-approval-deferred seq=%" PRIu32 " entry=%" PRIu32 " action=%u",
                     job->scope.sequence,job->scope.entry,s_input.intent);
            return hold_steady_frame("checkpoint-input-changed");
        }
        ESP_LOGW(TAG,"script-checkpoint-input-rejected seq=%" PRIu32 " entry=%" PRIu32
                 " touch=%u intent=%u consent=%u mixed=%u commit-attempt=%u phase=%u"
                 " job-action=%u live-action=%u approval-match=%u view-current=%u deadline=%u"
                 " pending-match=%u pending-phase=%u proposal=%u rtc=%u send=%u",
                 job->scope.sequence,job->scope.entry,same_touch,same_intent,same_consent,mixed,
                 may_commit,input->phase,input->intent,s_input.intent,
                 s_input.consent && s_input.consent==input->invite,
                 s_channel && s_channel->current && s_channel->current(input),
                 now_us(NULL)>=script_frame_commit_deadline(job->deadline),
                 checkpoint_pending_matches(),s_checkpoint_input.phase,
                 s_checkpoint_proposal.version==LUA_APP_CHECKPOINT_VERSION,request.ticket!=0,
                 s_prepared_frame.send);
        if (!script_frame_is_quiet(input,job->words,&s_prepared_frame))
            return stop_steady_frame("checkpoint-input-conflict");
        return settle_checkpoint_miss("checkpoint-input-changed");
#else
        return hold_steady_frame("checkpoint-input-changed");
#endif
    }

    if (job->has_touch) {
        script_host_touch_t consumed;
        (void)script_host_take_touch(&s_touch_queue,&consumed);
    }
    if (input->intent) {
        s_last_consent=(lua_app_request_t){.action=input->intent,.handle=input->consent};
        if (input->intent==LUA_APP_INVITE) s_dispatched_invite=input->consent;
    }
    s_input.intent=LUA_APP_NO_ACTION;
    s_input.consent=0;
    s_input.key=s_input.platform_event=0;
    memcpy(s_words,s_prepared_frame.state,sizeof(s_words));
    checkpoint(now,false);

    /* An ESP_OK here means the bounded runtime adapter accepted the offer.
     * Without a completion witness it stays pending and expires unknown. */
    if (request.ticket) {
        const esp_err_t offered=frame_effects_current() && s_channel && s_channel->control_until
            ? s_channel->control_until(&request,checkpoint_rtc_scope(current),job->deadline):ESP_ERR_INVALID_STATE;
        s_input.receipt=request.ticket;
        s_input.receipt_status=offered==ESP_OK?SCRIPT_HOST_SUBMITTED:
            (offered==ESP_ERR_INVALID_STATE?SCRIPT_HOST_STALE:SCRIPT_HOST_BUSY);
        if (offered!=ESP_OK)
            (void)script_checkpoint_receipt(&s_checkpoint_input,current,SCRIPT_CHECKPOINT_RTC,request.ticket,false);
    }
    if (s_prepared_frame.send) {
        const esp_err_t offered=frame_effects_current() && s_channel && s_channel->offer
            ? s_channel->offer(s_program.id,s_prepared_frame.message,checkpoint_rtc_scope(current),job->deadline)
            :ESP_ERR_INVALID_STATE;
        s_next_send_us=now+SCRIPT_SEND_US;
        /* Offer is a terminal local disposition for a best-effort message.
         * An accepted slot may expire or drop under SDK pressure. It cannot
         * be overwritten by another offer or used to infer peer delivery. */
        (void)offered;
        (void)script_checkpoint_receipt(&s_checkpoint_input,current,SCRIPT_CHECKPOINT_MESSAGE,0,false);
    }
    const uint64_t spent=timing->has_cpu?timing->cpu_us:timing->wall_us;
    if (spent>=SCRIPT_WORK_CPU_US || now_us(NULL)>=script_frame_commit_deadline(job->deadline)
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        || spent>SCRIPT_WORK_CPU_US-SCRIPT_SCENE_RENDER_MIN_US
#endif
        ) {
        record_checkpoint_cost(timing,false);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (spent>SCRIPT_WORK_CPU_US-SCRIPT_SCENE_RENDER_MIN_US)
            ESP_LOGW(TAG,"script-checkpoint-draw-deferred seq=%" PRIu32 " business-us=%" PRIu64
                     " draw-min-us=%u",job->scope.sequence,spent,SCRIPT_SCENE_RENDER_MIN_US);
        job->render_only=true; /* Business is committed; only the display expired. */
        return settle_checkpoint_miss("checkpoint-display-miss");
#else
        return drop_checkpoint_display();
#endif
    }
    job->business_has_cpu=timing->has_cpu;
    job->business_cpu_us=timing->cpu_us;
    job->business_wall_us=timing->wall_us;
    memcpy(job->words,s_words,sizeof(job->words));
    job->render_only=true;
    job->cpu_remaining=SCRIPT_WORK_CPU_US-spent;
    notify_steady_worker();
    return true;
}
#endif

static bool receive_steady_frame(void)
{
    const uint64_t now=now_us(NULL);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (compare_is_replay(s_frame_job.comparison_mode)) return receive_compare_replay(now);
#endif
    record_worker_profile(now);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_frame_job.recovery_only)
        return finish_checkpoint_recovery(now,&s_frame_result.timing,s_frame_result.result);
#endif
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_frame_job.checkpoint_job) return receive_checkpoint_frame(now);
#endif
    const lua_app_result_t result=s_frame_result.result;
    if (result!=LUA_APP_OK && !s_frame_result.skipped) {
        if (now>=s_frame_job.deadline && !atomic_load(&s_frame_trace.cutoff))
            atomic_store(&s_frame_trace.cutoff,frame_stamp(now));
        trace_frame_stage(result==LUA_APP_EXPIRED?"ready-expired":"ready-error",SCRIPT_FRAME_READY);
        report_ready_switches(true);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
        compare_record(now,COMPARE_REJECTED);
#endif
        trace_steady_handoff(now,false);
        trace_steady_cost(true);
        if (result!=LUA_APP_TIME && result!=LUA_APP_EXPIRED && result!=LUA_APP_CPU_TIME)
            reject_package(s_route,result);
        ESP_LOGW(TAG,"frame-profile vm-wall-us=%" PRIu64 " vm-cpu-valid=%u vm-cpu-us=%" PRIu64
                 " draw-submit-us=0 frame-us=%" PRIu64 " seq=%" PRIu32 " templates=%u",
                 s_frame_result.timing.wall_us,s_frame_result.timing.has_cpu,s_frame_result.timing.cpu_us,
                 now-s_frame_job.queued,s_frame_result.scope.sequence,s_frame_result.timing.templates);
        return stop_steady_frame(result==LUA_APP_EXPIRED?"worker-deadline":lua_app_result_name(result));
    }
    const starter_runtime_status_t runtime=starter_runtime_status_snapshot();
    script_frame_scope_t current={s_frame_sequence,s_script_entry,
                                  s_cached[s_route].generation,runtime.session_generation};
    if (current.sequence!=s_frame_result.scope.sequence || current.entry!=s_frame_result.scope.entry ||
        current.package!=s_frame_result.scope.package || current.session!=s_frame_result.scope.session) {
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
        compare_record(now,COMPARE_REJECTED);
#endif
        report_ready_switches(true);
        trace_steady_handoff(now,false);
        trace_steady_cost(true);
        return stop_steady_frame("frame-conflict");
    }
    if (s_frame_job.input.lifecycle==SCRIPT_PAUSE && !s_frame_result.skipped) {
        /* A matching lifecycle notification has no commit-side effects. */
        report_ready_switches(false);
        atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
        return true;
    }
    const bool quiet=s_frame_result.skipped?script_frame_input_is_quiet(&s_frame_job.input):
        script_frame_is_quiet(&s_frame_job.input,s_frame_job.words,&s_prepared_frame);
    bool scope=frame_scope_current();
    uint64_t publish=now_us(NULL);
    script_frame_decision_t decision=script_frame_decision(&s_frame_result.scope,&current,
        publish,s_frame_job.deadline,scope,quiet,s_script_paused);
    if (decision==SCRIPT_COMMIT) {
        /* Stage the back buffer before the final admission check. A rejected
         * candidate cannot change the published frame or any external state. */
        s_frames[s_front^1U]=s_prepared_frame;
        const starter_runtime_status_t fresh=starter_runtime_status_snapshot();
        current=(script_frame_scope_t){s_frame_sequence,s_script_entry,
                                       s_cached[s_route].generation,fresh.session_generation};
        scope=frame_scope_current() && fresh.session_generation==s_frame_result.scope.session;
        publish=now_us(NULL);
        decision=script_frame_decision(&s_frame_result.scope,&current,publish,
            s_frame_job.deadline,scope,quiet,s_script_paused);
    }
    if (decision!=SCRIPT_COMMIT) {
        if (publish>=script_frame_commit_deadline(s_frame_job.deadline) &&
                !atomic_load(&s_frame_trace.cutoff)) {
            atomic_store(&s_frame_trace.cutoff,frame_stamp(publish));
            trace_frame_stage("late-result",SCRIPT_FRAME_READY);
        }
        report_ready_switches(decision==SCRIPT_STOP);
        trace_steady_handoff(now,quiet);
        ESP_LOGI(TAG,"script-publication seq=%" PRIu32 " decision=%s age-us=%" PRIu64 " scope=%u",
                 s_frame_job.scope.sequence,decision==SCRIPT_KEEP?"hold":"reject",
                 publish-s_frame_job.queued,scope);
    }
    if (decision==SCRIPT_STOP) trace_steady_cost(true);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (decision!=SCRIPT_COMMIT)
        compare_record(now,decision==SCRIPT_STOP?COMPARE_REJECTED:COMPARE_HELD);
#endif
    if (decision==SCRIPT_STOP) return stop_steady_frame(scope?"publication-expired-transaction":"frame-conflict");
    if (decision==SCRIPT_KEEP) return hold_steady_frame("publication-miss-streak");

    s_wall_streak=0;
    if (s_frame_result.timing.wall_us>s_max_step_us) s_max_step_us=s_frame_result.timing.wall_us;
    const unsigned presentation=commit_steady_frame(publish);
    report_ready_switches(false);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    compare_record(now,presentation);
    if (!s_frame_job.comparison_mode)
#endif
    {
        if (s_frame_job.scope.sequence%128==1) trace_steady_handoff(now,quiet);
        if (s_frame_result.timing.cpu_us>=SCRIPT_COST_NEAR_US || s_worker_dispatch.near_detail)
            trace_steady_cost(false);
    }
    (void)presentation;
    atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
    return true;
}

static bool service_steady_frame(void)
{
    if (s_touch_overflow) return stop_steady_frame("click-queue-full");
    const uint64_t now=now_us(NULL);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    if (s_checkpoint_entry && s_checkpoint_recovery.expires && now>=s_checkpoint_recovery.expires)
        return stop_steady_frame("checkpoint-recovery-timeout");
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    compare_expire(now);
#endif
    unsigned stage=atomic_load(&s_loader);
    if (stage==SCRIPT_FRAME_QUEUED && now>=script_frame_commit_deadline(s_frame_job.deadline) &&
        atomic_compare_exchange_strong(&s_loader,&stage,SCRIPT_LOADER_ACTIVE)) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (s_frame_job.recovery_only) return finish_checkpoint_recovery(now,NULL,LUA_APP_EXPIRED);
#endif
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (s_frame_job.checkpoint_job) {
            record_checkpoint_cost(NULL,false);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
            return settle_checkpoint_miss("checkpoint-queue-miss");
#else
            return s_frame_job.render_only?drop_checkpoint_display():hold_steady_frame("checkpoint-queue-miss");
#endif
        }
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
        if (compare_is_replay(s_frame_job.comparison_mode)) {
            compare_finish("queue");
            return s_has_frame;
        }
#endif
        /* The worker never acquired this input. Only discard a pure
         * animation sample, leaving newer UI events queued for the next job. */
        const starter_runtime_status_t runtime=starter_runtime_status_snapshot();
        if (runtime.session_generation!=s_frame_job.scope.session) {
            trace_unavailable_cost("queue-conflict");
            return stop_steady_frame("frame-conflict");
        }
        if (!script_frame_input_is_quiet(&s_frame_job.input)) {
            trace_unavailable_cost("queue-expired");
            return stop_steady_frame("queue-expired-transaction");
        }
        /* Keep the ordinary admission cadence after revoking a sample. */
        s_last_step_us=now;
        return hold_steady_frame("queue-miss-streak");
    }
    if (stage==SCRIPT_FRAME_QUEUED) return s_has_frame;
    if (stage==SCRIPT_FRAME_CLAIMED && now>=script_frame_commit_deadline(s_frame_job.deadline)) {
        if (atomic_compare_exchange_strong(&s_loader,&stage,SCRIPT_FRAME_REVOKED)) {
            atomic_store(&s_frame_trace.cutoff,frame_stamp(now));
            trace_frame_stage("cutoff-pre-vm",SCRIPT_FRAME_REVOKED);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
            if (s_frame_job.checkpoint_job) return s_has_frame;
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
            if (compare_is_replay(s_frame_job.comparison_mode)) {
                compare_finish("worker-deadline");
                return s_has_frame;
            }
#endif
            const script_frame_scope_t *scope=&s_frame_job.scope;
            if (scope->sequence!=s_frame_sequence || scope->entry!=s_script_entry ||
                scope->package!=s_cached[s_route].generation ||
                scope->session!=starter_runtime_status_snapshot().session_generation ||
                !frame_layout_current())
                return stop_steady_frame("frame-conflict");
            if (!script_frame_input_is_quiet(&s_frame_job.input))
                return stop_steady_frame("pre-vm-expired-transaction");
            /* Keep the preceding frame. The next job cannot overwrite this
             * one before the worker publishes its skip acknowledgement. */
            return s_has_frame;
        }
    }
    if (stage==SCRIPT_FRAME_REVOKED) {
        /* Bound the wait for ownership release. No new frame may publish
         * against the expired input, even during this cleanup interval. */
        if (now>=s_frame_job.deadline && now-s_frame_job.deadline>=SCRIPT_PUBLISH_US &&
            atomic_compare_exchange_strong(&s_loader,&stage,SCRIPT_LOADER_CANCELED)) {
            trace_frame_stage("cancel-unacknowledged",SCRIPT_LOADER_CANCELED);
            ESP_LOGW(TAG,"script-cancel-unacknowledged seq=%" PRIu32 " entry=%" PRIu32
                     " age-us=%" PRIu64,s_frame_job.scope.sequence,s_frame_job.scope.entry,
                     now-s_frame_job.queued);
            return stop_steady_frame(
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
                s_frame_job.checkpoint_job && atomic_load(&s_frame_trace.entered)?
                "checkpoint-worker-release-timeout":
#endif
                "pre-vm-release-timeout");
        }
        stage=atomic_load(&s_loader);
    }
    if (stage==SCRIPT_FRAME_RUNNING) {
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        /* Revoking the mailbox fences staged effects; it does not claim
         * that this VM has returned or that an effectful input is replayable. */
        if (s_frame_job.checkpoint_job && now>=script_frame_commit_deadline(s_frame_job.deadline) &&
            (s_frame_job.recovery_only || checkpoint_can_abandon() ||
             (!s_frame_job.render_only && checkpoint_pending_matches() &&
              s_checkpoint_input.phase==SCRIPT_CHECKPOINT_UNSENT &&
              !s_checkpoint_input.request_ticket && !s_checkpoint_input.awaiting)) &&
            atomic_compare_exchange_strong(&s_loader,&stage,SCRIPT_FRAME_REVOKED)) {
            atomic_store(&s_frame_trace.cutoff,frame_stamp(now));
            trace_frame_stage("checkpoint-cutoff-revoked",SCRIPT_FRAME_RUNNING);
            return s_has_frame;
        }
#endif
        if (now>=s_frame_job.deadline && atomic_load(&s_loader)==SCRIPT_FRAME_RUNNING) {
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
            if (s_frame_job.checkpoint_job && now-s_frame_job.deadline<SCRIPT_PUBLISH_US) {
                if (!atomic_load(&s_frame_trace.cutoff)) {
                    atomic_store(&s_frame_trace.cutoff,frame_stamp(now));
                    trace_frame_stage("checkpoint-cutoff-running",SCRIPT_FRAME_RUNNING);
                }
                return s_has_frame;
            }
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
            if (compare_is_replay(s_frame_job.comparison_mode)) {
                compare_finish("worker-deadline");
                return s_has_frame;
            }
#endif
            atomic_store(&s_frame_trace.cutoff,frame_stamp(now));
            trace_frame_stage("cutoff-running",SCRIPT_FRAME_RUNNING);
            trace_unavailable_cost("worker-in-flight");
            return stop_steady_frame("worker-deadline");
        }
        stage=atomic_load(&s_loader);
    }
    if (stage==SCRIPT_FRAME_READY) return receive_steady_frame();
    return s_has_frame;
}

#ifdef CONFIG_STARTER_SCRIPT_DUAL_LEASE
#include "starter_script_lease_steady.inc"
#endif

static void poll_script_handoff(lv_timer_t *timer)
{
    if (s_canvas && s_script_task==xTaskGetCurrentTaskHandle()) {
        if (s_loading && !s_script_paused)
            (void)finish_startup();
        else if (!s_loading) {
#ifdef CONFIG_STARTER_SCRIPT_DUAL_LEASE
            if (s_checkpoint_entry) (void)lease_service_steady_frame();
            else
#endif
            (void)service_steady_frame();
        }
    }
    if (s_canvas && s_loading) return;
#ifdef CONFIG_STARTER_SCRIPT_DUAL_LEASE
    if (s_checkpoint_entry) {
        if (!script_lease_is_active(&s_lease_pool) && !s_script_degraded_paused)
            lv_timer_pause(timer);
        return;
    }
#endif
    const unsigned stage=atomic_load(&s_loader);
    if (stage!=SCRIPT_FRAME_QUEUED && stage!=SCRIPT_FRAME_CLAIMED && stage!=SCRIPT_FRAME_RUNNING &&
        stage!=SCRIPT_FRAME_REVOKED && stage!=SCRIPT_FRAME_READY) lv_timer_pause(timer);
}

bool starter_script_step(void)
{
    if (!s_canvas) return false;
    if (s_script_task!=xTaskGetCurrentTaskHandle()) return s_has_frame;
    if (s_loading) return finish_startup();
#ifdef CONFIG_STARTER_SCRIPT_DUAL_LEASE
    if (s_checkpoint_entry) {
        if (!lease_service_steady_frame()) return false;
        const uint64_t now=now_us(NULL);
        if (!script_lease_is_active(&s_lease_pool)) {
            bool applied;
            if ((s_checkpoint_input.awaiting&SCRIPT_CHECKPOINT_RTC) &&
                now<s_checkpoint_input.deadline &&
                starter_runtime_aquarium_script_receipt(checkpoint_rtc_scope(s_checkpoint_input.input_scope),
                    s_checkpoint_input.request_ticket,&applied) &&
                script_checkpoint_receipt(&s_checkpoint_input,s_checkpoint_input.input_scope,
                    SCRIPT_CHECKPOINT_RTC,s_checkpoint_input.request_ticket,applied))
                s_input.receipt_status=applied?SCRIPT_HOST_OK:SCRIPT_HOST_STALE;
            const unsigned awaiting=s_checkpoint_input.awaiting;
            if (script_checkpoint_retire(&s_checkpoint_input,now) &&
                (awaiting&SCRIPT_CHECKPOINT_RTC) && s_input.receipt==s_checkpoint_input.request_ticket &&
                s_input.receipt_status==SCRIPT_HOST_SUBMITTED)
                s_input.receipt_status=SCRIPT_HOST_OUTCOME_UNKNOWN;
            s_pause_pending=false;
            if (s_checkpoint_input.phase!=SCRIPT_CHECKPOINT_EMPTY) return s_has_frame;
            if (!s_script_paused && now-s_last_step_us>=SCRIPT_MIN_UPDATE_US)
                lease_queue_steady_frame(now_us(NULL));
        }
        return s_has_frame;
    }
#endif
    if (!service_steady_frame()) return false;
    const uint64_t now=now_us(NULL);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_checkpoint_entry && atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE) {
        bool applied;
        if ((s_checkpoint_input.awaiting&SCRIPT_CHECKPOINT_RTC) &&
            now<s_checkpoint_input.deadline &&
            starter_runtime_aquarium_script_receipt(checkpoint_rtc_scope(s_checkpoint_input.input_scope),
                s_checkpoint_input.request_ticket,&applied) &&
            script_checkpoint_receipt(&s_checkpoint_input,s_checkpoint_input.input_scope,
                SCRIPT_CHECKPOINT_RTC,s_checkpoint_input.request_ticket,applied))
            s_input.receipt_status=applied?SCRIPT_HOST_OK:SCRIPT_HOST_STALE;
        const unsigned awaiting=s_checkpoint_input.awaiting;
        cancel_expired_checkpoint_input(now);
        if (script_checkpoint_retire(&s_checkpoint_input,now) &&
            (awaiting&SCRIPT_CHECKPOINT_RTC) && s_input.receipt==s_checkpoint_input.request_ticket &&
            s_input.receipt_status==SCRIPT_HOST_SUBMITTED)
            s_input.receipt_status=SCRIPT_HOST_OUTCOME_UNKNOWN;
        s_pause_pending=false;
        if (s_checkpoint_input.phase!=SCRIPT_CHECKPOINT_EMPTY) return s_has_frame;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        if (s_checkpoint_recovery.needed) return schedule_checkpoint_recovery(now);
#endif
    }
#endif
    unsigned period=SCRIPT_MIN_UPDATE_US;
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (compare_replay_requested()) period=COMPARE_REPLAY_PERIOD_US;
#endif
    if (atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE &&
        (s_pause_pending || (!s_script_paused && now-s_last_step_us>=period)))
        queue_steady_frame(now_us(NULL));
    return s_has_frame;
}
