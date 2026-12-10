/* Called from the LVGL product timer. The console only copies the published
 * value. Never inspect a live VM, query another subsystem or print under mux. */
enum { SCRIPT_OBSERVATION_STALE_US = 500000 };
typedef struct {
    starter_script_observation_t app;
    uint64_t sampled_us, window_us, render_ms, lvgl_cpu_us;
    uint32_t boot, sequence, switch_generation, page_epoch, metrics_generation;
    uint32_t frames, pixels, max_render_ms, p50_ms, p95_ms, max_gap_us;
    uint32_t call_generation, played, dropped, write_failed, dma_gaps, dma_gap_us;
    bool cpu_valid;
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    bool diagnostic_replay;
#endif
} script_observation_t;

static portMUX_TYPE s_script_observation_mux = portMUX_INITIALIZER_UNLOCKED;
static script_observation_t s_script_observation;
static uint32_t s_script_observation_boot, s_script_observation_seq, s_script_metrics_generation;
static bool s_script_metrics_reset;

static void script_reset_metrics(uint32_t generation)
{
    s_script_metrics_generation=generation;
    s_script_metrics_reset=true;
}

static void script_metrics_begin(uint64_t now,const starter_media_status_t *media)
{
    s_script_metrics_reset=false;
    memset(&s_script_metrics,0,sizeof(s_script_metrics));
    s_script_metrics.start_us=now;
    s_script_metrics.media=*media;
#ifdef SCRIPT_LVGL_TASK_STATS
    if (s_script_lvgl_task) {
        TaskStatus_t task={0};
        vTaskGetInfo(s_script_lvgl_task,&task,pdFALSE,eInvalid);
        s_script_metrics.task_cpu_us=task.ulRunTimeCounter;
        s_script_metrics.task_cpu_valid=true;
    }
#endif
}

static void script_publish_observation(const starter_media_status_t *media)
{
    if (!s_script_observation_boot) s_script_observation_boot=esp_random();
    const uint64_t now=esp_timer_get_time();
    if (s_script_metrics_reset) script_metrics_begin(now,media);
    script_observation_t sample={
        .app=starter_script_observe(),
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
        .diagnostic_replay=starter_script_compare_replaying(),
#endif
        .sampled_us=now,
        .window_us=s_script_metrics_generation?now-s_script_metrics.start_us:0,
        .boot=s_script_observation_boot,.sequence=++s_script_observation_seq,
        .page_epoch=atomic_load(&s_script_page_epoch),
        .switch_generation=atomic_load(&s_script_receipt)>>SCRIPT_UI_RECEIPT_BITS,
        .metrics_generation=s_script_metrics_generation,
        .frames=s_script_metrics.frames,.pixels=s_script_metrics.pixels,
        .render_ms=s_script_metrics.render_ms,.max_render_ms=s_script_metrics.max_render_ms,
        .p50_ms=script_gap_percentile(50),.p95_ms=script_gap_percentile(95),
        .max_gap_us=s_script_metrics.max_gap_us,
        .call_generation=media->generation,
        .played=media->audio_played-s_script_metrics.media.audio_played,
        .dropped=media->audio_dropped-s_script_metrics.media.audio_dropped,
        .write_failed=media->audio_write_failed-s_script_metrics.media.audio_write_failed,
        .dma_gaps=media->call_dma_gap_count-s_script_metrics.media.call_dma_gap_count,
        .dma_gap_us=media->call_dma_gap_us-s_script_metrics.media.call_dma_gap_us,
    };
#ifdef SCRIPT_LVGL_TASK_STATS
    if (s_script_lvgl_task && s_script_metrics.task_cpu_valid) {
        TaskStatus_t task={0};
        vTaskGetInfo(s_script_lvgl_task,&task,pdFALSE,eInvalid);
        const bool same_epoch=sizeof(task.ulRunTimeCounter)>sizeof(uint32_t) ||
                              (now>>32)==(s_script_metrics.start_us>>32);
        if (same_epoch && task.ulRunTimeCounter>=s_script_metrics.task_cpu_us) {
            sample.cpu_valid=true;
            sample.lvgl_cpu_us=task.ulRunTimeCounter-s_script_metrics.task_cpu_us;
        }
    }
#endif
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    starter_script_compare_load((starter_script_compare_load_t){
        .sampled_us=now,.metrics_generation=sample.metrics_generation,
        .frames=sample.frames,.pixels=sample.pixels,.call_generation=sample.call_generation,
        .played=sample.played,.dropped=sample.dropped,.write_failed=sample.write_failed,.dma_gaps=sample.dma_gaps,
    });
#endif
    portENTER_CRITICAL(&s_script_observation_mux);
    s_script_observation=sample;
    portEXIT_CRITICAL(&s_script_observation_mux);
}

esp_err_t starter_product_script_status(bool reset_metrics)
{
    if (reset_metrics) return script_ui_submit(SCRIPT_UI_METRICS);

    script_observation_t sample;
    portENTER_CRITICAL(&s_script_observation_mux);
    sample=s_script_observation;
    portEXIT_CRITICAL(&s_script_observation_mux);
    const uint64_t age=esp_timer_get_time()-sample.sampled_us;
    const bool ready=sample.sequence && age<SCRIPT_OBSERVATION_STALE_US;
    printf("script-observation sample=%s boot=%lu seq=%lu sample-us=%llu age-us=%llu "
           "switch-gen=%lu page-epoch=%lu metrics-gen=%lu\n",
           ready?"ready":sample.sequence?"stale":"missing",
           (unsigned long)sample.boot,(unsigned long)sample.sequence,
           (unsigned long long)sample.sampled_us,(unsigned long long)age,
           (unsigned long)sample.switch_generation,(unsigned long)sample.page_epoch,
           (unsigned long)sample.metrics_generation);
    if (!ready) return ESP_OK;

    starter_script_print_observation(&sample.app);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    printf("script-replay active=%u\n",sample.diagnostic_replay);
#endif
    const unsigned caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    char cpu_us[24]="na";
    if (sample.cpu_valid)
        snprintf(cpu_us,sizeof(cpu_us),"%llu",(unsigned long long)sample.lvgl_cpu_us);
    printf("script-metrics wall-us=%llu lvgl-cpu-us=%s frames=%lu pixels=%lu "
           "render-wall-ms=%llu render-wall-max-ms=%lu "
           "gap-p50-ms-floor=%lu gap-p95-ms-floor=%lu gap-max-us=%lu "
           "internal-free=%zu internal-largest=%zu internal-boot-min=%zu "
           "call-gen=%lu played=%lu rx-drop=%lu audio-write-fail=%lu "
           "call-dma-gap-count=%lu call-dma-gap-us=%lu\n",
           (unsigned long long)sample.window_us,cpu_us,
           (unsigned long)sample.frames,(unsigned long)sample.pixels,
           (unsigned long long)sample.render_ms,(unsigned long)sample.max_render_ms,
           (unsigned long)sample.p50_ms,(unsigned long)sample.p95_ms,
           (unsigned long)sample.max_gap_us,heap_caps_get_free_size(caps),
           heap_caps_get_largest_free_block(caps),heap_caps_get_minimum_free_size(caps),
           (unsigned long)sample.call_generation,(unsigned long)sample.played,
           (unsigned long)sample.dropped,(unsigned long)sample.write_failed,
           (unsigned long)sample.dma_gaps,(unsigned long)sample.dma_gap_us);
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    printf("script-spiram free=%zu largest=%zu boot-min=%zu\n",
           heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
           heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
#endif
    return ESP_OK;
}
