/* The console owns the record and Flash transaction. The loader owns the VM.
 * Its read-only source lease survives timeout until it acknowledges cancellation. */
enum { SCRIPT_TRIAL_IDLE, SCRIPT_TRIAL_QUEUED, SCRIPT_TRIAL_RUNNING,
       SCRIPT_TRIAL_DONE, SCRIPT_TRIAL_CANCELED };
enum { SCRIPT_TRIAL_WAIT_US=550000 };
static atomic_uint s_trial_state;
static struct {
    app_package_t program;
    uint64_t deadline;
    size_t compiled_size;
    lua_app_result_t result;
} s_trial;

static bool trial_canceled(void)
{
    return atomic_load(&s_trial_state)==SCRIPT_TRIAL_CANCELED;
}

static bool service_package_trial(void)
{
    unsigned state=SCRIPT_TRIAL_QUEUED;
    if (!atomic_compare_exchange_strong(&s_trial_state,&state,SCRIPT_TRIAL_RUNNING)) return false;
    active_app_t trial={0};
    trial.engine.deadline_us=s_trial.deadline;
    trial.engine.is_canceled=trial_canceled;
    lua_compiled_output_t output={0};
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (is_checkpoint_source(&s_trial.program)) {
        lua_app_checkpoint_t proposed;
        const int32_t words[LUA_APP_SAVE_WORDS]={0};
        const app_input_t in={.x=-1,.y=-1,.remote=-1,.lifecycle=SCRIPT_START};
        app_frame_t frame;
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
        /* Installation holds the package write lease. Do not overwrite the
         * worker-owned scene plan if a previous display still owns it. */
        const uint64_t first_deadline=now_us(NULL)+SCRIPT_PUBLISH_US;
        const uint64_t deadline=first_deadline<s_trial.deadline?first_deadline:s_trial.deadline;
        s_trial.result=atomic_load(&s_loader)==SCRIPT_LOADER_IDLE
            ?prepare_checkpoint_scene(&trial.engine,&s_trial.program,&in,words,&proposed,&frame,
                deadline,trial_canceled,NULL):LUA_APP_EXPIRED;
#else
        script_engine_t render={0};
        s_trial.result=prepare_checkpoint_pair(&trial.engine,&render,&s_trial.program,&in,words,
            &proposed,&frame,s_trial.deadline,trial_canceled,NULL);
        script_engine_close(&render);
#endif
        close_app(&trial);
        s_trial.compiled_size=0;
        state=SCRIPT_TRIAL_RUNNING;
        if (!atomic_compare_exchange_strong(&s_trial_state,&state,SCRIPT_TRIAL_DONE))
            atomic_store(&s_trial_state,SCRIPT_TRIAL_IDLE);
        return true;
    }
#endif
    if (s_trial.program.engine==SCRIPT_HOST_LUA && !s_trial.program.builtin_bytecode) {
        output=begin_compiled();
        trial.engine.compiled_output=&output;
    }
    const uint64_t start=now_us(NULL);
    lua_app_result_t result=start>=s_trial.deadline?LUA_APP_EXPIRED:open_app(&trial,&s_trial.program);
    const script_load_stats_t *load=&trial.engine.load;
    ESP_LOGI(TAG,"script-install-load engine=%u result=%s compile-us=%" PRIu64
             " cpu-compile-us=%" PRIu64 " peak=%zu worker-stack-min=%u",
             s_trial.program.engine,lua_app_result_name(result),load->us[SCRIPT_LOAD_COMPILE],
             load->cpu_us[SCRIPT_LOAD_COMPILE],load->peak,(unsigned)uxTaskGetStackHighWaterMark(NULL));
    ESP_LOGI(TAG,"script-install-layout rom=%u source-bytes=%zu expanded-bytes=%zu"
             " unpack-us=%" PRIu64 " vm-us=%" PRIu64 " top-us=%" PRIu64
             " compiler-peak=%zu compiler-allocations=%u",
             s_trial.program.builtin_bytecode,s_trial.program.length,s_trial.program.expanded_length,
             load->us[SCRIPT_LOAD_UNPACK],load->us[SCRIPT_LOAD_VM],load->us[SCRIPT_LOAD_TOP],
             load->compile_peak,load->compile_allocations);
    if (result==LUA_APP_OK) {
        app_frame_t frame;
        const int32_t words[LUA_APP_SAVE_WORDS]={0};
        const app_input_t in={.x=-1,.y=-1};
        const bool sampled=starter_script_profile_begin();
        trial.engine.probe_cpu=sampled?starter_script_profile_us:NULL;
        script_frame_timing_t timing;
        result=script_engine_prepare_frame(&trial.engine,&in,words,&frame,true,&timing);
        if (sampled) starter_script_profile_end();
        ESP_LOGI(TAG,"script-install-first engine=%u result=%s vm-wall-us=%" PRIu64
                 " vm-cpu-valid=%u vm-cpu-us=%" PRIu64 " quota-us=%u templates=%u",
                 s_trial.program.engine,lua_app_result_name(result),timing.wall_us,timing.has_cpu,
                 timing.cpu_us,timing.quota_us,timing.templates);
    }
    close_app(&trial);
    s_trial.result=result;
    s_trial.compiled_size=result==LUA_APP_OK?output.size:0;
    state=SCRIPT_TRIAL_RUNNING;
    if (!atomic_compare_exchange_strong(&s_trial_state,&state,SCRIPT_TRIAL_DONE))
        atomic_store(&s_trial_state,SCRIPT_TRIAL_IDLE);
    return true;
}

static lua_app_result_t run_package_trial(const app_package_t *program,uint64_t deadline)
{
    s_trial.program=*program;
    s_trial.deadline=deadline;
    s_trial.compiled_size=0;
    atomic_store(&s_trial_state,SCRIPT_TRIAL_QUEUED);
    xTaskNotifyGive(s_loader_task);
    for (;;) {
        unsigned state=atomic_load(&s_trial_state);
        const bool expired=now_us(NULL)>=deadline;
        if (state==SCRIPT_TRIAL_DONE) {
            const lua_app_result_t result=s_trial.result;
            atomic_store(&s_trial_state,SCRIPT_TRIAL_IDLE);
            return expired?LUA_APP_EXPIRED:result;
        }
        if (expired) {
            const unsigned cancel=state==SCRIPT_TRIAL_QUEUED?SCRIPT_TRIAL_IDLE:SCRIPT_TRIAL_CANCELED;
            if (atomic_compare_exchange_strong(&s_trial_state,&state,cancel)) return LUA_APP_EXPIRED;
        } else vTaskDelay(1);
    }
}
