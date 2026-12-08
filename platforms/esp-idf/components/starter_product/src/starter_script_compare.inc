/* Console arms and exports. The UI owns the buffer while it is live.
 * The worker receives the mode by value and never writes to the buffer. */
enum { COMPARE_NORMAL=1, COMPARE_STILL, COMPARE_EMPTY, COMPARE_CAP=384, COMPARE_PAGE=3 };
enum { COMPARE_IDLE, COMPARE_CONFIGURE, COMPARE_ARMED, COMPARE_ACTIVE, COMPARE_FROZEN, COMPARE_READING };
enum { COMPARE_REJECTED, COMPARE_SHOWN, COMPARE_DEFERRED, COMPARE_SUPPRESSED, COMPARE_HELD };

typedef struct {
    uint32_t sequence, ms, wall_us, cpu_us, end_to_end_us, residency_us, tick_us, reads, probe_cycles;
    uint32_t empty_cpu_us, empty_wall_us;
    int32_t saved[LUA_APP_SAVE_WORDS];
    script_budget_observation_t samples;
    uint16_t hooks, waits, draw_calls;
    uint8_t result, presentation, has_cpu, detailed;
} script_compare_frame_t;

static EXT_RAM_BSS_ATTR script_compare_frame_t s_compare_frames[COMPARE_CAP];
static atomic_uint s_compare_stage;
static atomic_bool s_compare_stop;
static struct {
    uint64_t armed_until, until;
    unsigned seconds, mode, count;
    uint32_t id, entry, package, mhz;
    const char *reason;
} s_compare;
static script_engine_t s_compare_empty;
static uint32_t s_compare_empty_id;

esp_err_t starter_script_compare(const char *mode,unsigned seconds)
{
    if (!strcmp(mode,"off")) {
        atomic_store(&s_compare_stop,true);
        return ESP_OK;
    }
    unsigned selected=0;
    if (!strcmp(mode,"normal")) selected=COMPARE_NORMAL;
    else if (!strcmp(mode,"still")) selected=COMPARE_STILL;
    else if (!strcmp(mode,"empty")) selected=COMPARE_EMPTY;
    if (!selected || !seconds || seconds>10) return ESP_ERR_INVALID_ARG;
    unsigned stage=atomic_load(&s_compare_stage);
    if ((stage!=COMPARE_IDLE && stage!=COMPARE_FROZEN) ||
        !atomic_compare_exchange_strong(&s_compare_stage,&stage,COMPARE_CONFIGURE))
        return ESP_ERR_INVALID_STATE;
    ++s_compare.id;
    s_compare.armed_until=now_us(NULL)+15000000;
    s_compare.seconds=seconds;
    s_compare.mode=selected;
    s_compare.count=0;
    s_compare.entry=s_compare.package=s_compare.mhz=0;
    atomic_store(&s_compare_stop,false);
    atomic_store(&s_compare_stage,COMPARE_ARMED);
    return ESP_OK;
}

static void compare_finish(const char *reason)
{
    const unsigned stage=atomic_load(&s_compare_stage);
    if (stage!=COMPARE_ACTIVE && stage!=COMPARE_ARMED) return;
    s_compare.reason=reason;
    atomic_store(&s_compare_stage,COMPARE_FROZEN);
}

static void compare_expire(uint64_t now)
{
    const unsigned stage=atomic_load(&s_compare_stage);
    if ((stage==COMPARE_ACTIVE || stage==COMPARE_ARMED) && atomic_load(&s_compare_stop))
        compare_finish("off");
    else if (stage==COMPARE_ARMED && now>=s_compare.armed_until)
        compare_finish("no-frame");
    else if (stage==COMPARE_ACTIVE && now>=s_compare.until)
        compare_finish("elapsed");
}

static void compare_input(script_frame_job_t *job,uint64_t now)
{
    job->comparison_mode=job->comparison_id=0;
    compare_expire(now);
    const unsigned stage=atomic_load(&s_compare_stage);
    if (stage!=COMPARE_ARMED && stage!=COMPARE_ACTIVE) return;
    if (!script_frame_input_is_quiet(&job->input)) {
        compare_finish("interaction");
        return;
    }
    if (stage==COMPARE_ARMED) {
        s_compare.until=now+(uint64_t)s_compare.seconds*1000000U;
        s_compare.entry=job->scope.entry;
        s_compare.package=job->scope.package;
        s_compare.mhz=esp_clk_cpu_freq()/1000000U;
        atomic_store(&s_compare_stage,COMPARE_ACTIVE);
    }
    job->comparison_mode=s_compare.mode;
    job->comparison_id=s_compare.id;
    job->input.observe_budget=true;
}

static bool compare_suppresses_display(uint64_t now)
{
    compare_expire(now);
    return atomic_load(&s_compare_stage)==COMPARE_ACTIVE &&
        s_frame_job.comparison_id==s_compare.id && s_compare.mode!=COMPARE_NORMAL;
}

static void compare_record(uint64_t now,unsigned presentation)
{
    if (atomic_load(&s_compare_stage)!=COMPARE_ACTIVE ||
        s_frame_job.comparison_id!=s_compare.id) return;
    const script_frame_timing_t *t=&s_frame_result.timing;
    script_compare_frame_t *row=&s_compare_frames[s_compare.count++];
    *row=(script_compare_frame_t){
        .sequence=s_frame_job.scope.sequence,.ms=s_frame_job.input.ms,.wall_us=t->wall_us,
        .cpu_us=t->cpu_us,.end_to_end_us=now-s_frame_job.queued,
        .residency_us=s_worker_dispatch.clock.residency_us,.tick_us=s_worker_dispatch.clock.tick_us,
        .probe_cycles=s_worker_dispatch.clock.probe_cycles,
        .reads=s_worker_dispatch.clock.probe_reads,.empty_cpu_us=s_frame_result.empty_cpu_us,
        .empty_wall_us=s_frame_result.empty_wall_us,.samples=t->observation,.hooks=t->hook_checks,
        .waits=t->wait_only_hooks,.draw_calls=t->sections.calls[SCRIPT_CPU_DRAW],
        .result=s_frame_result.result,.presentation=presentation,.has_cpu=t->has_cpu,
        .detailed=t->sections.samples[SCRIPT_CPU_VM]!=0,
    };
    memcpy(row->saved,s_frame_job.words,sizeof(row->saved));
    if (presentation==COMPARE_REJECTED) compare_finish("reject");
    else if (s_compare.count==COMPARE_CAP) compare_finish("capacity");
}

static void compare_empty_probe(void)
{
    s_frame_result.empty_cpu_us=s_frame_result.empty_wall_us=UINT32_MAX;
    if (s_frame_job.comparison_mode!=COMPARE_EMPTY) {
        if (s_compare_empty.language) script_engine_close(&s_compare_empty);
        return;
    }
    if (s_frame_result.result!=LUA_APP_OK || now_us(NULL)+25000>=s_frame_job.deadline) return;
    if (s_compare_empty_id!=s_frame_job.comparison_id) {
        script_engine_close(&s_compare_empty);
        s_compare_empty_id=s_frame_job.comparison_id;
        static const char source[]="return function() end";
        const lua_app_package_t empty={.source=source,.length=sizeof(source)-1,.engine=SCRIPT_HOST_LUA};
        s_compare_empty.deadline_us=now_us(NULL)+8000;
        (void)script_engine_open(&s_compare_empty,&empty,now_us,NULL,NULL,NULL);
        return; /* A compile is not an empty-step sample. */
    }
    if (!s_compare_empty.language || !starter_script_profile_begin()) return;
    s_compare_empty.probe_cpu=starter_script_profile_us;
    lua_app_input_t input=s_frame_job.input;
    input.observe_budget=false;
    lua_app_frame_t unused;
    script_frame_timing_t t;
    const uint64_t cutoff=now_us(NULL)+8000;
    const lua_app_result_t result=script_engine_worker_step(&s_compare_empty,&input,
        s_frame_job.words,&unused,cutoff,false,&t);
    starter_script_profile_end();
    if (result==LUA_APP_OK && t.has_cpu) {
        s_frame_result.empty_cpu_us=t.cpu_us;
        s_frame_result.empty_wall_us=t.wall_us;
    }
}

esp_err_t starter_script_compare_dump(unsigned offset)
{
    unsigned stage=COMPARE_FROZEN;
    if (!atomic_compare_exchange_strong(&s_compare_stage,&stage,COMPARE_READING))
        return ESP_ERR_INVALID_STATE;
    const bool valid=offset<=s_compare.count;
    printf("compare v=1 id=%" PRIu32 " mode=%u entry=%" PRIu32 " gen=%" PRIu32
           " mhz=%" PRIu32 " n=%u reason=%s\n",s_compare.id,s_compare.mode,s_compare.entry,
           s_compare.package,s_compare.mhz,s_compare.count,s_compare.reason);
    for (unsigned i=offset;i<s_compare.count && i-offset<COMPARE_PAGE;++i) {
        const script_compare_frame_t *r=&s_compare_frames[i];
        const script_budget_observation_t *o=&r->samples;
        const char *reject=o->reject_at==SCRIPT_REJECT_HOOK?"hook":
            o->reject_at==SCRIPT_REJECT_RETURN?"return":"none";
        printf("compare-row id=%" PRIu32 " i=%u seq=%" PRIu32 " ms=%" PRIu32
               " %d,%d,%d,%d w=%" PRIu32 " c=%" PRIu32 " age=%" PRIu32
               " v=%u r=%u p=%u d=%u nr=%" PRIu32 " tick=%" PRIu32 " res=%" PRIu32 " probe=%" PRIu32
               " h=%u wait=%u mask=%u draw=%u defer=%u,%u,%u reject-at=%s reject-us=%u empty=%" PRIu32 ",%" PRIu32 " samples=",
               s_compare.id,i,r->sequence,r->ms,(int)r->saved[0],(int)r->saved[1],
               (int)r->saved[2],(int)r->saved[3],r->wall_us,r->cpu_us,r->end_to_end_us,
               r->has_cpu,r->result,r->presentation,r->detailed,r->reads,r->tick_us,r->residency_us,r->probe_cycles,
               r->hooks,r->waits,o->hook_mask,r->draw_calls,o->defer_seen,o->defer_cached_us,
               o->defer_measured_us,reject,o->reject_us,r->empty_cpu_us,r->empty_wall_us);
        for (unsigned j=0;j<SCRIPT_HOOK_SAMPLES;++j)
            printf("%s%u",j?",":"",o->hook_us[j]);
        putchar('\n');
    }
    atomic_store(&s_compare_stage,COMPARE_FROZEN);
    return valid?ESP_OK:ESP_ERR_INVALID_ARG;
}
