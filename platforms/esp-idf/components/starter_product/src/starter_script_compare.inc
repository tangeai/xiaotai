/* Console arms and exports. The UI owns the buffer while it is live.
 * The worker receives the mode by value and never writes to the buffer. */
enum { COMPARE_NORMAL=1, COMPARE_STILL, COMPARE_EMPTY, COMPARE_REPLAY_NORMAL, COMPARE_REPLAY_STILL,
       COMPARE_CAP=384, COMPARE_PAGE=3, COMPARE_REPLAY_PERIOD_US=100000,
       COMPARE_REPLAY_COLD_WALL_US=800000, COMPARE_REPLAY_COLD_CPU_US=120000 };
enum { COMPARE_IDLE, COMPARE_CONFIGURE, COMPARE_ARMED, COMPARE_ACTIVE, COMPARE_FROZEN, COMPARE_READING };
enum { COMPARE_REJECTED, COMPARE_SHOWN, COMPARE_DEFERRED, COMPARE_SUPPRESSED, COMPARE_HELD };

typedef struct {
    uint32_t sequence, ms, wall_us, cpu_us, end_to_end_us, residency_us, tick_us, reads, probe_cycles;
    uint32_t empty_cpu_us, empty_wall_us, work;
    int32_t saved[LUA_APP_SAVE_WORDS];
    script_budget_observation_t samples;
    uint16_t hooks, waits, draw_calls;
    uint8_t result, presentation, has_cpu, detailed;
} script_compare_frame_t;

static EXT_RAM_BSS_ATTR script_compare_frame_t s_compare_frames[COMPARE_CAP];
static atomic_uint s_compare_stage;
static atomic_bool s_compare_stop;
static starter_script_compare_load_t s_compare_latest_load;
static struct {
    uint64_t armed_until, until;
    unsigned seconds, mode, count;
    uint32_t id, entry, package, mhz;
    const char *reason;
    starter_script_compare_load_t start_load, end_load;
} s_compare;
static script_engine_t s_compare_empty;
static uint32_t s_compare_empty_id;
static script_engine_t s_compare_replay;
static EXT_RAM_BSS_ATTR lua_app_frame_t s_compare_preview;
static EXT_RAM_BSS_ATTR uint8_t s_compare_replay_source[LUA_APP_SOURCE_MAX];
static lua_app_package_t s_compare_replay_package;
static bool s_compare_preview_visible;

/* A cold t=0 warm-up followed by the idle input times from build.274 #30–38.
 * Capture the seed explicitly. Natural device age remains owned by the live VM. */
static const int32_t compare_replay_times[]={0,3153,3266,3394,3529,3652,3775,3898,4016,4129};
static const int32_t compare_replay_seed[LUA_APP_SAVE_WORDS]={0,41,0,0};
static int32_t s_compare_replay_state[LUA_APP_SAVE_WORDS];

static bool compare_is_replay(unsigned mode)
{
    return mode==COMPARE_REPLAY_NORMAL || mode==COMPARE_REPLAY_STILL;
}

static bool compare_replay_requested(void)
{
    const unsigned stage=atomic_load(&s_compare_stage);
    return (stage==COMPARE_ARMED || stage==COMPARE_ACTIVE) && compare_is_replay(s_compare.mode);
}

bool starter_script_compare_replaying(void)
{
    return compare_replay_requested();
}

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
    else if (!strcmp(mode,"replay-normal")) selected=COMPARE_REPLAY_NORMAL;
    else if (!strcmp(mode,"replay-still")) selected=COMPARE_REPLAY_STILL;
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
    s_compare.start_load=s_compare.end_load=(starter_script_compare_load_t){0};
    atomic_store(&s_compare_stop,false);
    atomic_store(&s_compare_stage,COMPARE_ARMED);
    return ESP_OK;
}

static void compare_finish(const char *reason)
{
    const unsigned stage=atomic_load(&s_compare_stage);
    if (stage!=COMPARE_ACTIVE && stage!=COMPARE_ARMED) return;
    s_compare.reason=reason;
    s_compare.end_load=s_compare_latest_load;
    if (s_compare_preview_visible) {
        s_compare_preview_visible=false;
        if (s_canvas) lv_obj_invalidate(s_canvas);
    }
    atomic_store(&s_compare_stage,COMPARE_FROZEN);
}

void starter_script_compare_load(starter_script_compare_load_t sample)
{
    s_compare_latest_load=sample;
    if (atomic_load(&s_compare_stage)!=COMPARE_ACTIVE) return;
    const starter_script_compare_load_t *start=&s_compare.start_load;
    if (start->sampled_us && sample.metrics_generation!=start->metrics_generation) {
        compare_finish("metrics-reset");
        return;
    }
    if (start->sampled_us && (sample.call_generation!=start->call_generation ||
        sample.write_failed>start->write_failed || sample.dma_gaps>start->dma_gaps))
        compare_finish("media");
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
        if (compare_is_replay(s_compare.mode)) {
            /* Do not run a substituted package under the evidence label. */
            static const uint8_t formal[32]={
                0xab,0x0f,0x6b,0x7b,0xcd,0x4a,0x65,0xf4,0xf7,0xd6,0x1a,0xc4,0x1b,0xce,0xcd,0x75,
                0x84,0x8d,0x68,0x18,0x48,0xb8,0xbe,0x89,0xc0,0xea,0x95,0xb9,0x35,0xf6,0xb2,0x71,
            };
            if (s_program.engine!=SCRIPT_HOST_LUA || s_program.revision!=5 || s_program.builtin_bytecode ||
                s_program.length>sizeof(s_compare_replay_source) ||
                memcmp(s_cached[s_route].digest,formal,sizeof(formal))) {
                compare_finish("package");
                return;
            }
            s_compare_replay_package=s_program;
            memcpy(s_compare_replay_source,s_program.source,s_program.length);
            s_compare_replay_package.source=(const char *)s_compare_replay_source;
            memcpy(s_compare_replay_state,compare_replay_seed,sizeof(s_compare_replay_state));
        }
        s_compare.until=now+(uint64_t)s_compare.seconds*1000000U;
        s_compare.entry=job->scope.entry;
        s_compare.package=job->scope.package;
        s_compare.mhz=esp_clk_cpu_freq()/1000000U;
        s_compare.start_load=s_compare_latest_load;
        atomic_store(&s_compare_stage,COMPARE_ACTIVE);
    }
    job->comparison_mode=s_compare.mode;
    job->comparison_id=s_compare.id;
    job->input.observe_budget=true;
    if (compare_is_replay(job->comparison_mode)) {
        job->replay_index=s_compare.count;
        /* Preserve canvas geometry. All business input is synthetic and quiet. */
        const lua_app_input_t shape=job->input;
        job->input=(lua_app_input_t){
            .ms=compare_replay_times[job->replay_index],.x=-1,.y=-1,.remote=-1,
            .lifecycle=job->replay_index?SCRIPT_RESUME:SCRIPT_START,.observe_budget=true,
            .width=shape.width,.height=shape.height,.physical_width=shape.physical_width,
            .physical_height=shape.physical_height,.rotation=shape.rotation,.layout_epoch=shape.layout_epoch,
        };
        memcpy(job->words,s_compare_replay_state,sizeof(job->words));
        if (!job->replay_index) job->deadline=now+COMPARE_REPLAY_COLD_WALL_US;
    }
}

static bool compare_suppresses_display(uint64_t now)
{
    compare_expire(now);
    return atomic_load(&s_compare_stage)==COMPARE_ACTIVE &&
        s_frame_job.comparison_id==s_compare.id && s_compare.mode!=COMPARE_NORMAL;
}

static uint32_t compare_work(const lua_app_frame_t *frame)
{
    uint32_t hash=2166136261U;
    /* Use named fields to avoid hashing C padding. */
    for (unsigned i=0;i<frame->count;++i) {
        const lua_app_shape_t *r=&frame->scene[i];
        const uint32_t words[]={r->x,r->y,r->w,r->h,r->color,r->rounded};
        for (unsigned n=0;n<sizeof(words)/sizeof(*words);++n) hash=(hash^words[n])*16777619U;
    }
    for (unsigned i=0;i<frame->text_count;++i) {
        hash=(hash^frame->texts[i].x)*16777619U;
        hash=(hash^frame->texts[i].y)*16777619U;
        hash=(hash^frame->texts[i].color)*16777619U;
        for (const char *c=frame->texts[i].text;*c;++c) hash=(hash^(uint8_t)*c)*16777619U;
    }
    for (unsigned i=0;i<LUA_APP_SAVE_WORDS;++i) hash=(hash^frame->state[i])*16777619U;
    return hash;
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
    if (compare_is_replay(s_compare.mode) && presentation!=COMPARE_REJECTED)
        row->work=compare_work(&s_prepared_frame);
    memcpy(row->saved,s_frame_job.words,sizeof(row->saved));
    if (presentation==COMPARE_REJECTED) compare_finish("reject");
    else if (compare_is_replay(s_compare.mode) &&
             s_compare.count==sizeof(compare_replay_times)/sizeof(*compare_replay_times)) compare_finish("trajectory");
    else if (s_compare.count==COMPARE_CAP) compare_finish("capacity");
}

static bool compare_replay_cancelled(void)
{
    return atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED ||
        atomic_load(&s_compare_stage)!=COMPARE_ACTIVE || atomic_load(&s_compare_stop);
}

static void compare_replay_step(void)
{
    s_frame_result.empty_cpu_us=s_frame_result.empty_wall_us=UINT32_MAX;
    if (!s_frame_job.replay_index) {
        script_engine_close(&s_compare_replay);
        s_compare_replay.deadline_us=s_frame_job.deadline;
        s_compare_replay.compile_cpu_us=COMPARE_REPLAY_COLD_CPU_US;
        s_compare_replay.is_canceled=compare_replay_cancelled;
        const bool sampled=starter_script_profile_begin();
        s_compare_replay.probe_cpu=sampled?starter_script_profile_us:NULL;
        s_frame_result.result=script_engine_open(&s_compare_replay,&s_compare_replay_package,now_us,NULL,NULL,NULL);
        if (sampled) starter_script_profile_end();
        if (s_frame_result.result!=LUA_APP_OK) return;
    }
    const bool sampled=starter_script_profile_begin();
    s_compare_replay.probe_cpu=sampled?starter_script_profile_us:NULL;
    if (!s_frame_job.replay_index)
        s_frame_result.result=script_engine_prepare_frame(&s_compare_replay,&s_frame_job.input,
            s_frame_job.words,&s_prepared_frame,true,&s_frame_result.timing);
    else
        s_frame_result.result=script_engine_worker_step(&s_compare_replay,&s_frame_job.input,
            s_frame_job.words,&s_prepared_frame,s_frame_job.deadline,false,&s_frame_result.timing);
    if (sampled) {
        s_worker_dispatch.clock=starter_script_profile_report();
        starter_script_profile_end();
    }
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
    if (!offset) {
        const starter_script_compare_load_t loads[]={s_compare.start_load,s_compare.end_load};
        for (unsigned i=0;i<2;++i) {
            const starter_script_compare_load_t *l=&loads[i];
            printf("compare-load id=%" PRIu32 " edge=%s stamp=%" PRIu64
                   " metrics=%" PRIu32 " lcd=%" PRIu32 " pixels=%" PRIu32
                   " call=%" PRIu32 " played=%" PRIu32 " drop=%" PRIu32 " write-fail=%" PRIu32 " dma-gap=%" PRIu32 "\n",
                   s_compare.id,i?"end":"start",l->sampled_us,l->metrics_generation,l->frames,l->pixels,
                   l->call_generation,l->played,l->dropped,l->write_failed,l->dma_gaps);
        }
    }
    for (unsigned i=offset;i<s_compare.count && i-offset<COMPARE_PAGE;++i) {
        const script_compare_frame_t *r=&s_compare_frames[i];
        const script_budget_observation_t *o=&r->samples;
        const char *reject=o->reject_at==SCRIPT_REJECT_HOOK?"hook":
            o->reject_at==SCRIPT_REJECT_RETURN?"return":"none";
        printf("compare-row id=%" PRIu32 " i=%u seq=%" PRIu32 " ms=%" PRIu32
               " %d,%d,%d,%d w=%" PRIu32 " c=%" PRIu32 " age=%" PRIu32
               " v=%u r=%u p=%u d=%u nr=%" PRIu32 " tick=%" PRIu32 " res=%" PRIu32 " probe=%" PRIu32
               " h=%u wait=%u mask=%u draw=%u defer=%u,%u,%u reject-at=%s reject-us=%u empty=%" PRIu32 ",%" PRIu32 " work=%" PRIu32 " samples=",
               s_compare.id,i,r->sequence,r->ms,(int)r->saved[0],(int)r->saved[1],
               (int)r->saved[2],(int)r->saved[3],r->wall_us,r->cpu_us,r->end_to_end_us,
               r->has_cpu,r->result,r->presentation,r->detailed,r->reads,r->tick_us,r->residency_us,r->probe_cycles,
               r->hooks,r->waits,o->hook_mask,r->draw_calls,o->defer_seen,o->defer_cached_us,
               o->defer_measured_us,reject,o->reject_us,r->empty_cpu_us,r->empty_wall_us,r->work);
        for (unsigned j=0;j<SCRIPT_HOOK_SAMPLES;++j)
            printf("%s%u",j?",":"",o->hook_us[j]);
        putchar('\n');
    }
    atomic_store(&s_compare_stage,COMPARE_FROZEN);
    return valid?ESP_OK:ESP_ERR_INVALID_ARG;
}
