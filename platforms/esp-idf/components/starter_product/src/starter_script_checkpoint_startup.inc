#define SCRIPT_CHECKPOINT_STARTUP_WITNESS 1
typedef struct {
    uint64_t wall_us,cpu_us;
    unsigned quota_us;
    int phase;
    bool has_cpu;
    lua_app_result_t result;
} checkpoint_startup_sample_t;

typedef struct {
    checkpoint_startup_sample_t stages[4];
    unsigned count;
} checkpoint_startup_profile_t;

/* Written by the worker until READY, read only by the UI owner afterwards. */
static checkpoint_startup_profile_t s_checkpoint_startup;

static lua_app_result_t checkpoint_first_open(script_engine_t *engine,const lua_app_package_t *program,
    lua_app_checkpoint_role_t role,uint64_t deadline,bool (*canceled)(void),bool sampled,
    checkpoint_startup_profile_t *profile)
{
    if (!profile) return open_checkpoint_role(engine,program,role,deadline,canceled);
    const uint64_t start=now_us(NULL);
    const uint64_t cpu_start=sampled?starter_script_profile_us(NULL):SCRIPT_CPU_UNAVAILABLE;
    const lua_app_result_t result=open_checkpoint_role(engine,program,role,deadline,canceled);
    const uint64_t done=now_us(NULL);
    const uint64_t cpu_done=sampled?starter_script_profile_us(NULL):SCRIPT_CPU_UNAVAILABLE;
    const bool valid=cpu_start!=SCRIPT_CPU_UNAVAILABLE && cpu_done!=SCRIPT_CPU_UNAVAILABLE && cpu_done>=cpu_start;
    profile->stages[profile->count++]=(checkpoint_startup_sample_t){
        .wall_us=done-start,.cpu_us=valid?cpu_done-cpu_start:0,.has_cpu=valid,
        .phase=engine->load.phase,.result=result,
    };
    return result;
}

static void checkpoint_first_step_sample(checkpoint_startup_profile_t *profile,
    const script_frame_timing_t *timing,lua_app_result_t result)
{
    if (!profile) return;
    profile->stages[profile->count++]=(checkpoint_startup_sample_t){
        .wall_us=timing->wall_us,.cpu_us=timing->cpu_us,.has_cpu=timing->has_cpu,
        .quota_us=timing->quota_us,.phase=-1,.result=result,
    };
}

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
static lua_app_result_t prepare_checkpoint_scene(script_engine_t *business,
    const lua_app_package_t *program,const lua_app_input_t *input,const int32_t words[LUA_APP_SAVE_WORDS],
    lua_app_checkpoint_t *ready,lua_app_frame_t *frame,uint64_t deadline,bool (*canceled)(void),
    checkpoint_startup_profile_t *profile)
{
    const lua_app_checkpoint_t empty={.version=LUA_APP_CHECKPOINT_VERSION};
    const bool sampled=starter_script_profile_begin();
    lua_app_clock_t cpu=sampled?starter_script_profile_us:NULL;
    if (profile) profile->count=0;
    business->probe_cpu=cpu;
    business->checkpoint_cpu_us=0;
    lua_app_result_t result=checkpoint_first_open(business,program,LUA_APP_CHECKPOINT_BUSINESS,
        deadline,canceled,sampled,profile);
    script_frame_timing_t timing={0};
    if (result==LUA_APP_OK) {
        const uint64_t start=now_us(NULL),first=cpu?cpu(NULL):SCRIPT_CPU_UNAVAILABLE;
        if (first==SCRIPT_CPU_UNAVAILABLE) result=LUA_APP_CPU_TIME;
        else if ((canceled && canceled()) || start>=script_frame_commit_deadline(deadline))
            result=LUA_APP_EXPIRED;
        else result=script_scene_load(&s_checkpoint_plan,business->lua.vm,(const char *)checkpoint_asset_start,
            checkpoint_asset_end-checkpoint_asset_start);
        const uint64_t last=cpu?cpu(NULL):SCRIPT_CPU_UNAVAILABLE,done=now_us(NULL);
        timing.has_cpu=first!=SCRIPT_CPU_UNAVAILABLE && last!=SCRIPT_CPU_UNAVAILABLE && last>=first;
        timing.cpu_us=timing.has_cpu?last-first:0;
        timing.wall_us=done-start;
        timing.quota_us=SCRIPT_LOAD_TOP_US;
        if (result==LUA_APP_OK && (!timing.has_cpu || timing.cpu_us>SCRIPT_LOAD_TOP_US)) result=LUA_APP_CPU_TIME;
        if (result==LUA_APP_OK && ((canceled && canceled()) || done>=script_frame_commit_deadline(deadline)))
            result=LUA_APP_EXPIRED;
        checkpoint_first_step_sample(profile,&timing,result);
    }
    if (result==LUA_APP_OK) {
        result=script_engine_checkpoint_step(business,input,words,&empty,ready,frame,deadline,&timing);
        if (result==LUA_APP_OK && (frame->request.ticket || frame->send))
            result=LUA_APP_STARTUP_EFFECT;
        if (result==LUA_APP_OK && (!timing.has_cpu || timing.cpu_us>=SCRIPT_WORK_CPU_US))
            result=LUA_APP_CPU_TIME;
        checkpoint_first_step_sample(profile,&timing,result);
        if (result==LUA_APP_OK) {
            result=script_scene_render_bounded(&s_checkpoint_plan,ready,input,frame,deadline,
                SCRIPT_WORK_CPU_US-timing.cpu_us,now_us,cpu,canceled,&timing);
            checkpoint_first_step_sample(profile,&timing,result);
        }
    }
    if (sampled) starter_script_profile_end();
    return result;
}
#else
static lua_app_result_t prepare_checkpoint_pair(script_engine_t *business,script_engine_t *render,
    const lua_app_package_t *program,const lua_app_input_t *input,const int32_t words[LUA_APP_SAVE_WORDS],
    lua_app_checkpoint_t *ready,lua_app_frame_t *frame,uint64_t deadline,bool (*canceled)(void),
    checkpoint_startup_profile_t *profile)
{
    const lua_app_checkpoint_t empty={.version=LUA_APP_CHECKPOINT_VERSION};
    const bool sampled=starter_script_profile_begin();
    if (profile) profile->count=0;
    business->probe_cpu=render->probe_cpu=sampled?starter_script_profile_us:NULL;
    business->checkpoint_cpu_us=render->checkpoint_cpu_us=0;
    lua_app_result_t result=checkpoint_first_open(business,program,LUA_APP_CHECKPOINT_BUSINESS,deadline,canceled,sampled,profile);
    if (result==LUA_APP_OK)
        result=checkpoint_first_open(render,program,LUA_APP_CHECKPOINT_RENDER,deadline,canceled,sampled,profile);
    script_frame_timing_t timing={0};
    if (result==LUA_APP_OK) {
        result=script_engine_checkpoint_step(business,input,words,&empty,ready,frame,deadline,&timing);
        if (result==LUA_APP_OK && (frame->request.ticket || frame->send))
            result=LUA_APP_STARTUP_EFFECT;
        const uint64_t spent=timing.has_cpu?timing.cpu_us:timing.wall_us;
        if (result==LUA_APP_OK && spent>=SCRIPT_WORK_CPU_US)
            result=timing.has_cpu?LUA_APP_CPU_TIME:LUA_APP_TIME;
        checkpoint_first_step_sample(profile,&timing,result);
        if (result==LUA_APP_OK) {
            render->checkpoint_cpu_us=SCRIPT_WORK_CPU_US-spent;
            int32_t saved[LUA_APP_SAVE_WORDS];
            memcpy(saved,frame->state,sizeof(saved));
            result=script_engine_checkpoint_step(render,input,saved,ready,NULL,frame,deadline,&timing);
            checkpoint_first_step_sample(profile,&timing,result);
        }
    }
    if (sampled) starter_script_profile_end();
    return result;
}
#endif

static void log_checkpoint_startup(uint32_t entry)
{
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
    static const char *const names[]={"business-open","asset-load","business-first","host-first"};
#else
    static const char *const names[]={"business-open","render-open","business-first","render-first"};
#endif
    for (unsigned i=0;i<s_checkpoint_startup.count;++i) {
        const checkpoint_startup_sample_t *sample=&s_checkpoint_startup.stages[i];
        ESP_LOGI(TAG,"script-checkpoint-startup entry=%" PRIu32 " stage=%s result=%s last-load-phase=%d"
                 " wall-us=%" PRIu64 " cpu-valid=%u cpu-us=%" PRIu64 " step-quota-us=%u",
                 entry,names[i],lua_app_result_name(sample->result),sample->phase,
                 sample->wall_us,sample->has_cpu,sample->cpu_us,sample->quota_us);
    }
}
