/*
 * 开发期串口控制台。
 *
 * 这个模块是人工操作的 adapter：只解析参数、调用公开接口并打印结果。
 * 它不拥有 Wi-Fi、凭证或会话状态。量产按键/UI 应调用相同接口，而不是复用
 * ESP console 的命令处理函数。
 */
#include "starter_console.h"
#include "starter_pipeline_diag.h"
#include "starter_audio_trace.h"
#include "sdkconfig.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

#include <stdio.h>
#include <stdatomic.h>
#include "xiaotai_console_policy.h"
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_freertos_hooks.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "platform_client.h"
#include "runtime_config.h"
#include "starter_media.h"
#include "starter_product.h"
#include "starter_runtime.h"
#include "esp_ota_ops.h"
#include "starter_ota.h"
#include "starter_tirtc.h"
#include "starter_voice.h"
#include "wifi_manager.h"

static esp_console_repl_t *s_repl;

#if CONFIG_STARTER_AUDIO_PACKET_TRACE
static int command_audio_trace(int argc, char **argv)
{
    if (argc != 2) { puts("Usage: audio-trace arm|stop|status|dump|clear"); return 1; }
    if (!strcmp(argv[1], "arm")) {
        bool ok = !starter_media_status().active && starter_audio_trace_arm();
        printf("AUDIO_TRACE_ARM ok=%u\n", (unsigned)ok); return ok ? 0 : 1;
    }
    if (!strcmp(argv[1], "clear")) {
        starter_audio_trace_clear(); puts("AUDIO_TRACE_CLEARED"); return 0;
    }
    if (!strcmp(argv[1], "stop")) starter_audio_trace_stop();
    else if (strcmp(argv[1], "status") && strcmp(argv[1], "dump")) return 1;
    size_t count; uint32_t lost; bool armed;
    starter_audio_trace_status(&count, &lost, &armed);
    printf("AUDIO_TRACE_STATUS count=%u lost=%lu armed=%u\n",
           (unsigned)count, (unsigned long)lost, (unsigned)armed);
    if (strcmp(argv[1], "dump")) return 0;
    if (armed) return 1;
    for (size_t i=0; i<count; ++i) {
        starter_audio_trace_row_t r;
        if (!starter_audio_trace_read(i, &r)) return 1;
        printf("AUDIO_TRACE_ROW %u %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu\n",
            (unsigned)i, (unsigned long)r.stage, (unsigned long)r.generation,
            (unsigned long)r.timestamp_ms, (unsigned long)r.length,
            (unsigned long)r.media, (unsigned long)r.flags, (unsigned long)r.stream_id,
            (unsigned long)r.hash, (unsigned long)r.at_ms, (unsigned long)r.detail);
    }
    printf("AUDIO_TRACE_END count=%u lost=%lu\n", (unsigned)count, (unsigned long)lost);
    return 0;
}
#endif


#if CONFIG_STARTER_AUDIO_PACKET_TRACE
static int command_audio_capture(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: audio-capture arm|stop|status|dump|clear\n");
        return 1;
    }
    if (strcmp(argv[1], "arm") == 0) {
        esp_err_t err = starter_media_audio_capture_arm();
        printf("AUDIO_CAPTURE_ARM rc=%d (arm while idle, then start AI)\n", err);
        return err == ESP_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "clear") == 0) {
        starter_media_audio_capture_clear();
        printf("AUDIO_CAPTURE_CLEARED\n");
        return 0;
    }
    if (strcmp(argv[1], "stop") == 0) starter_media_audio_capture_stop();
    else if (strcmp(argv[1], "status") != 0 && strcmp(argv[1], "dump") != 0) return 1;
    size_t bytes; uint32_t frames, reason; bool armed;
    starter_media_audio_capture_status(&bytes, &frames, &armed, &reason);
    printf("AUDIO_CAPTURE bytes=%u frames=%lu armed=%u reason=%lu\n",
           (unsigned)bytes, (unsigned long)frames, (unsigned)armed, (unsigned long)reason);
    if (strcmp(argv[1], "dump") != 0) return 0;
    if (armed) {
        printf("AUDIO_CAPTURE_ERROR stop before dump\n");
        return 1;
    }
    uint8_t chunk[96]; char hex[193];
    const char digits[] = "0123456789abcdef";
    size_t offset = 0;
    while (offset < bytes) {
        size_t size = starter_media_audio_capture_read(offset, chunk, sizeof(chunk));
        if (!size) return 1;
        for (size_t i = 0; i < size; i++) {
            hex[i*2] = digits[chunk[i] >> 4]; hex[i*2+1] = digits[chunk[i] & 15];
        }
        hex[size*2] = '\0';
        printf("AUDIO_CAPTURE_DATA %u %s\n", (unsigned)offset, hex);
        offset += size;
    }
    printf("AUDIO_CAPTURE_END bytes=%u\n", (unsigned)offset);
    return 0;
}
#endif

static void print_firmware_identity(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char elf_sha256[65];
    (void)esp_app_get_elf_sha256(elf_sha256, sizeof(elf_sha256));
    printf("Firmware: version=%s built=%s %s elf-sha256=%s\n",
           app->version,
           app->date,
           app->time,
           elf_sha256);
}

static int command_ota(int argc, char **argv)
{
    if (argc != 1) return 1;
    if (strcmp(argv[0], "ota-check") == 0)
        return starter_runtime_ota_check() == ESP_OK ? 0 : 1;
    const esp_partition_t *slot = esp_ota_get_running_partition();
    printf("OTA version=%s partition=%s result=%s\n", esp_app_get_description()->version,
           slot ? slot->label : "unknown", starter_ota_status());
    return 0;
}

static int command_version(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("usage: version\n");
        return 1;
    }
    print_firmware_identity();
    printf("TiRTC SDK: %s\n", starter_tirtc_version());
    return 0;
}

static void print_audio_observation(const starter_media_audio_diagnostics_t *audio)
{
    if (!audio->correlated) {
        printf("Audio window correlation: unavailable (no complete supported window).\n");
        return;
    }
    printf("Audio window: id=%lu read-ms=%lu..%lu generation=%lu mode=%lu active=%u "
           "wall/audio-ms=%lu/%lu worker/dma-frames=%lu/%lu of=%lu "
           "pending-peak=%lu dma-tail-max-ms=%lu clipped-mic/ref=%lu/%lu\n",
           (unsigned long)audio->window, (unsigned long)audio->start_ms,
           (unsigned long)audio->at_ms, (unsigned long)audio->generation,
           (unsigned long)audio->mode, (unsigned)audio->media_active,
           (unsigned long)audio->wall_ms, (unsigned long)audio->audio_ms,
           (unsigned long)audio->worker_frames, (unsigned long)audio->dma_frames,
           (unsigned long)audio->frames, (unsigned long)audio->pending_peak,
           (unsigned long)audio->dma_peak_ms, (unsigned long)audio->mic_clipped,
           (unsigned long)audio->reference_clipped);
    printf("Audio window deltas: ");
    if (audio->counters_valid) {
        printf("tx/rx/drop=%lu/%lu/%lu ", (unsigned long)audio->tx_delta,
               (unsigned long)audio->rx_delta, (unsigned long)audio->dropped_delta);
    } else {
        printf("tx/rx/drop=unknown (counter reset) ");
    }
    if (audio->capture_overflow_supported) {
        printf("capture-overflow=%lu events\n", (unsigned long)audio->capture_overflow_delta);
    } else {
        printf("capture-overflow=unknown (board probe unavailable)\n");
    }
}

static void print_ai_diagnostic_events(void)
{
    starter_runtime_diagnostics_t events = {0};
    starter_runtime_diagnostics(&events);
    printf("AI/runtime recent events (bounded history; no transcript):\n");
    for (unsigned i = 0; i < events.count && i < STARTER_DIAGNOSTIC_EVENTS; ++i) {
        const starter_diagnostic_event_t *event = &events.events[i];
        printf("AI event: at-ms=%lu session=%lu label=%.32s value=%d\n",
               (unsigned long)event->at_ms, (unsigned long)event->session,
               event->label, event->value);
    }
}

/* Console-only output: never print from the capture/model hot path. */
static void print_wake_diagnostics(void)
{
    starter_media_audio_diagnostics_t audio;
    starter_media_audio_diagnostics(&audio);
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    starter_voice_status_t v = starter_voice_status();
    printf("Voicute: ready=%d init-error=%d listening=%d threshold=%u/1000 frontend=aec-clean "
           "fed=%lu dropped=%lu resets=%lu inference=%lu hits=%lu probability=%lu/1000 "
           "avg/max-us=%lu/%lu over-hop=%lu reject-epoch/age/error=%lu/%lu/%lu\n",
           v.ready, v.init_error, v.listening, v.threshold_milli, (unsigned long)v.fed,
           (unsigned long)v.dropped, (unsigned long)v.resets, (unsigned long)v.model_frames,
           (unsigned long)v.detections, (unsigned long)v.last_raw_probability_milli,
           (unsigned long)v.detect_avg_us, (unsigned long)v.max_detect_us,
           (unsigned long)v.detect_over_budget, (unsigned long)v.reject_epoch,
           (unsigned long)v.reject_age, (unsigned long)v.reject_id);
    printf("Voice levels: mic/ref/clean rms-avg=%lu/%lu/%lu rms-max=%lu/%lu/%lu "
           "peak=%lu/%lu/%lu dc=%ld/%ld/%ld\n",
           (unsigned long)audio.rms_avg[0], (unsigned long)audio.rms_avg[1], (unsigned long)audio.rms_avg[2],
           (unsigned long)audio.rms_max[0], (unsigned long)audio.rms_max[1], (unsigned long)audio.rms_max[2],
           (unsigned long)audio.peak[0], (unsigned long)audio.peak[1], (unsigned long)audio.peak[2],
           (long)audio.dc_avg[0], (long)audio.dc_avg[1], (long)audio.dc_avg[2]);
    printf("Voice window: id=%lu frames=%lu at-ms=%lu age-ms=%lu "
           "aec-us-avg=%lu measure-us-avg/max=%lu/%lu\n",
           (unsigned long)audio.window, (unsigned long)audio.frames,
           (unsigned long)audio.at_ms, (unsigned long)(now - audio.at_ms),
           (unsigned long)audio.aec_avg_us, (unsigned long)audio.measurement_avg_us,
           (unsigned long)audio.measurement_max_us);
    print_audio_observation(&audio);
}

#if CONFIG_IDF_TARGET_ESP32S3
#define TASK_SAMPLE_COUNT 9U
static const char *const s_task_sample_names[TASK_SAMPLE_COUNT] = {
    "board_audio_tx", "board_audio_rx", "rtc_audio_tx", "taskLVGL",
    "starter_session", "voicute_wake", "board_mjpeg", "IDLE0", "IDLE1",
};
/* ISR data stays internal. Only handle identity is compared; no TCB/name access.
 * These selected tasks live from startup until reset. Dynamic SDK tasks are
 * deliberately grouped under other rather than retaining their handles. */
static DRAM_ATTR portMUX_TYPE s_task_sample_mux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR bool s_task_sampling;
static DRAM_ATTR TaskHandle_t s_task_sample_handles[TASK_SAMPLE_COUNT];
static DRAM_ATTR uint32_t s_task_samples[CONFIG_FREERTOS_NUMBER_OF_CORES][TASK_SAMPLE_COUNT + 1U];

static void IRAM_ATTR task_sample_tick(void)
{
    unsigned core = xPortGetCoreID();
    portENTER_CRITICAL_ISR(&s_task_sample_mux);
    if (s_task_sampling) {
        TaskHandle_t running = xTaskGetCurrentTaskHandleForCore(core);
        unsigned slot = TASK_SAMPLE_COUNT;
        for (unsigned i = 0; i < TASK_SAMPLE_COUNT; ++i) {
            if (s_task_sample_handles[i] != NULL && s_task_sample_handles[i] == running) {
                slot = i;
                break;
            }
        }
        ++s_task_samples[core][slot];
    }
    portEXIT_CRITICAL_ISR(&s_task_sample_mux);
}
#endif

static int command_task_diag(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("Usage: task-diag\n");
        return 1;
    }
#if CONFIG_IDF_TARGET_ESP32S3
    TaskHandle_t handles[TASK_SAMPLE_COUNT];
    uint32_t samples[CONFIG_FREERTOS_NUMBER_OF_CORES][TASK_SAMPLE_COUNT + 1U];
    for (unsigned i = 0; i < TASK_SAMPLE_COUNT; ++i)
        handles[i] = xTaskGetHandle(s_task_sample_names[i]);
    portENTER_CRITICAL(&s_task_sample_mux);
    s_task_sampling = false;
    memcpy(s_task_sample_handles, handles, sizeof(handles));
    memset(s_task_samples, 0, sizeof(s_task_samples));
    portEXIT_CRITICAL(&s_task_sample_mux);
    unsigned registered = 0;
    for (; registered < CONFIG_FREERTOS_NUMBER_OF_CORES; ++registered) {
        esp_err_t err = esp_register_freertos_tick_hook_for_cpu(task_sample_tick, registered);
        if (err != ESP_OK) {
            for (unsigned c = 0; c < registered; ++c)
                esp_deregister_freertos_tick_hook_for_cpu(task_sample_tick, c);
            printf("Task observation unavailable: hook registration failed core=%u error=%d\n",
                   registered, (int)err);
            return 1;
        }
    }
    print_firmware_identity();
    printf("Task observation: 5 seconds, tick sampling; no priority changes.\n");
    const int64_t started = esp_timer_get_time();
    portENTER_CRITICAL(&s_task_sample_mux);
    s_task_sampling = true;
    portEXIT_CRITICAL(&s_task_sample_mux);
    vTaskDelay(pdMS_TO_TICKS(5000));
    portENTER_CRITICAL(&s_task_sample_mux);
    s_task_sampling = false;
    memcpy(samples, s_task_samples, sizeof(samples));
    portEXIT_CRITICAL(&s_task_sample_mux);
    const int64_t finished = esp_timer_get_time();
    for (unsigned c = 0; c < registered; ++c)
        esp_deregister_freertos_tick_hook_for_cpu(task_sample_tick, c);
    printf("Task observation wall-us=%llu; shares are tick samples, NOT exact CPU time.\n",
           (unsigned long long)(finished - started));
    for (unsigned i = 0; i < TASK_SAMPLE_COUNT; ++i)
        if (handles[i] == NULL)
            printf("Task sample: task=%s unavailable\n", s_task_sample_names[i]);
    for (unsigned c = 0; c < CONFIG_FREERTOS_NUMBER_OF_CORES; ++c) {
        uint32_t total = 0;
        for (unsigned i = 0; i <= TASK_SAMPLE_COUNT; ++i) total += samples[c][i];
        printf("Task sample: core=%u total=%lu\n", c, (unsigned long)total);
        for (unsigned i = 0; i <= TASK_SAMPLE_COUNT; ++i) {
            if (i < TASK_SAMPLE_COUNT && handles[i] == NULL) continue;
            uint32_t share = total == 0 ? 0 : (uint32_t)((uint64_t)samples[c][i] * 1000U / total);
            printf("Task sample: core=%u task=%s samples=%lu share-permille=%lu\n",
                   c, i == TASK_SAMPLE_COUNT ? "other" : s_task_sample_names[i],
                   (unsigned long)samples[c][i], (unsigned long)share);
        }
    }
    return 0;
#else
    printf("Task tick observation not available on this target.\n");
    return 1;
#endif
}

static int command_voice_diag(int argc, char **argv)
{
    char *end = NULL;
    unsigned long seconds = argc == 1 ? 20 : argc == 2 ? strtoul(argv[1], &end, 10) : 0;
    if (seconds < 5 || seconds > 30 || (argc == 2 && (end == argv[1] || *end != '\0'))) {
        printf("Usage: voice-diag [seconds:5..30]\n");
        return 1;
    }
    print_firmware_identity();
    printf("Audio observation only: converse normally; no configuration changes.\n");
    printf("Repeated window IDs are the same sample. DMA tail is estimated; "
           "read boundaries are not hardware sample timestamps.\n");
    print_ai_diagnostic_events();
    for (unsigned long i = 0; i <= seconds; ++i) {
        print_wake_diagnostics();
        if (i != seconds) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    print_ai_diagnostic_events();
    printf("Voice observation: complete; no configuration or model state changed.\n");
    return 0;
}


/* 汇总各深模块的只读快照，不读取或打印 device_secret。 */
static void print_audio_timing(starter_media_status_t media)
{
    if (media.audio_rx_queue_capacity != 0U) {
        printf("Audio RX buffer: slots=%lu overflow=%lu prefill-waits=%lu\n",
               (unsigned long)media.audio_rx_queue_capacity,
               (unsigned long)media.audio_rx_overflow,
               (unsigned long)media.audio_rx_prefill_waits);
        if (media.audio_pcm_last_samples == 0U) {
            /* Before a decoded frame, timing fields have no observation.
             * Zero-initialized fields are unavailable, not zero-cost work. */
            printf("Audio RX queue: queue-peak=%lu\n",
                   (unsigned long)media.audio_rx_queue_peak);
            printf("Audio timing: unavailable (not collected)\n");
            return;
        }
        printf("Audio RX timing: burst10ms=%lu queue-peak=%lu pcm-last=%lu "
               "decode/lock/write-max=%lu/%lu/%lu us\n",
               (unsigned long)media.audio_rx_burst_max,
               (unsigned long)media.audio_rx_queue_peak,
               (unsigned long)media.audio_pcm_last_samples,
               (unsigned long)media.audio_decode_max_us,
               (unsigned long)media.audio_lock_max_us,
               (unsigned long)media.audio_write_max_us);
        printf("Audio timing avg: decode/lock/write=%lu/%lu/%lu us\n",
               (unsigned long)media.audio_decode_avg_us,
               (unsigned long)media.audio_lock_avg_us,
               (unsigned long)media.audio_write_avg_us);
        if (media.audio_encode_max_us != 0U) {
            printf("Audio encode timing: avg/max=%lu/%lu us\n",
                   (unsigned long)media.audio_encode_avg_us,
                   (unsigned long)media.audio_encode_max_us);
        } else {
            printf("Audio encode timing: unavailable (not collected)\n");
        }
    }
}

/* Temporary observation: normal reply boundaries may also cross the threshold. */
static void print_audio_gap_observation(starter_media_status_t media)
{
    if (!media.audio_trace_supported) return;
    if (media.audio_rx_prefill_target_ms != 0U) {
        printf("Audio AI buffer: target-ms=%lu rebuffers=%lu\n",
               (unsigned long)media.audio_rx_prefill_target_ms,
               (unsigned long)media.audio_rx_rebuffers);
    }
    if (media.audio_trace_frame == 0U) {
        printf("Audio gap observation: no complete observation; not a continuity verdict\n");
        return;
    }
    printf("Audio gap observation: at-ms=%lu frame=%lu "
           "write-gap-ms=%lu rx-gap-ms=%lu queue-ms=%lu pending=%lu "
           "decode/lock/write=%lu/%lu/%lu us\n",
           (unsigned long)media.audio_trace_at_ms,
           (unsigned long)media.audio_trace_frame,
           (unsigned long)media.audio_trace_write_gap_ms,
           (unsigned long)media.audio_trace_rx_gap_ms,
           (unsigned long)media.audio_trace_queue_ms,
           (unsigned long)media.audio_trace_pending,
           (unsigned long)media.audio_trace_decode_us,
           (unsigned long)media.audio_trace_lock_us,
           (unsigned long)media.audio_trace_write_us);
}

static int command_video_submit(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "pause") != 0 &&
                      strcmp(argv[1], "resume") != 0 &&
                      strcmp(argv[1], "show") != 0)) {
        printf("Usage: video-submit pause|resume|show\n");
        return 1;
    }
    if (strcmp(argv[1], "show") != 0 &&
        !starter_tirtc_debug_video_submit_pause(strcmp(argv[1], "pause") == 0)) {
        printf("Video submit probe requires a connected P4 device call and development diagnostics.\n");
        return 1;
    }
    unsigned state = starter_tirtc_debug_video_submit_state();
    printf("Video submit probe: state=%s skipped=%u; camera/encoder unchanged; SDK backlog may still drain\n",
           state == 1 ? "paused" : state == 2 ? "await-keyframe" : "submitting",
           starter_tirtc_debug_video_submit_skipped());
    return 0;
}

static int command_media_diag(int argc, char **argv)
{
#if !CONFIG_STARTER_PIPELINE_DIAGNOSTICS
    (void)argc; (void)argv;
    printf("Media diagnostics compiled out; enable CONFIG_STARTER_PIPELINE_DIAGNOSTICS in a development build.\n");
    return 1;
#else
    if (argc != 2) { printf("Usage: media-diag on|off|show|reset\n"); return 1; }
    if (strcmp(argv[1], "on") == 0) starter_pipeline_diag_set_enabled(true);
    else if (strcmp(argv[1], "off") == 0) starter_pipeline_diag_set_enabled(false);
    else if (strcmp(argv[1], "reset") == 0) starter_pipeline_diag_reset();
    else if (strcmp(argv[1], "show") != 0) { printf("Usage: media-diag on|off|show|reset\n"); return 1; }
    (void)starter_tirtc_send_buffer_used();
    starter_pipeline_diag_report(strcmp(argv[1], "show") == 0);
    return 0;
#endif
}

static int command_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    starter_runtime_status_t runtime = starter_runtime_status();
    starter_media_status_t media = starter_media_status();
    print_firmware_identity();
    printf("Wi-Fi: %s", wifi_manager_connected() ? "connected" : "disconnected");
    if (wifi_manager_provisioning()) {
        printf(" (SoftAP %s)", wifi_manager_provisioning_ssid());
    }
    printf("\nPlatform: api=%s mqtt=%s\n",
           platform_client_ready() ? "ready" : "offline",
           platform_client_mqtt_connected() ? "connected" : "disconnected");
    printf("Local voice: wake=voicute-tflite phrase=你好小钛 ready=%d listening=%d\n",
           starter_voice_ready(), starter_voice_status().listening);
    printf("TiRTC: started=%s connection=%s mode=%d send-buffer=%u\n",
           starter_tirtc_started() ? "yes" : "no",
           starter_tirtc_connected() ? "active" : "none",
           (int)starter_tirtc_mode(),
           (unsigned)starter_tirtc_send_buffer_used());
    printf("Session: %s generation=%lu connection=%lu last-error=%d stack-min-free=%lu\n",
           starter_runtime_state_name(runtime.state),
           (unsigned long)runtime.session_generation,
           (unsigned long)runtime.connection_generation,
           runtime.last_error,
           (unsigned long)runtime.stack_high_water_bytes);
    printf("Media: active=%s audio-tx=%lu video-tx=%lu audio-rx=%lu dropped=%lu\n",
           media.active ? "yes" : "no",
           (unsigned long)media.audio_sent,
           (unsigned long)media.video_sent,
           (unsigned long)media.audio_received,
           (unsigned long)media.audio_dropped);
    printf("Downlink: decoded=%lu played=%lu decode-fail=%lu gate=%lu i2s-fail=%lu\n",
           (unsigned long)media.audio_decoded,
           (unsigned long)media.audio_played,
           (unsigned long)media.audio_decode_failed,
           (unsigned long)media.audio_playback_blocked,
           (unsigned long)media.audio_write_failed);
    printf("Audio playback: pending=%lu active=%s pcm-ms=%lu dma-ms=%lu rx-overflow=%lu last-rx-ms=%lu\n",
           (unsigned long)media.audio_playback_pending,
           media.audio_playback_active ? "yes" : "no",
           (unsigned long)media.audio_playback_pcm_ms,
           (unsigned long)media.audio_playback_dma_ms,
           (unsigned long)media.audio_rx_overflow,
           (unsigned long)media.audio_rx_last_ms);
    print_audio_timing(media);
    print_audio_gap_observation(media);
    printf("AEC: processed=%lu errors=%lu clipped-mic/ref=%lu/%lu\n",
           (unsigned long)media.aec_processed,
           (unsigned long)media.aec_errors,
           (unsigned long)media.aec_mic_clipped,
           (unsigned long)media.aec_reference_clipped);
    printf("Media timing: max-aec/jpeg=%lu/%lu us deadline-miss=%lu/%lu\n",
           (unsigned long)media.aec_max_process_us,
           (unsigned long)media.jpeg_max_encode_us,
           (unsigned long)media.aec_deadline_misses,
           (unsigned long)media.jpeg_deadline_misses);
    printf("Heap: internal-free=%u internal-largest=%u psram-free=%u psram-largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    print_wake_diagnostics();
    return 0;
}

static int command_ai_start(int argc, char **argv)
{
    /* 串口命令和板载 BOOT 按键复用同一产品控制接口。 */
    (void)argv;
    if (argc != 1) {
        printf("usage: ai-start\n");
        return 1;
    }
    esp_err_t err = starter_runtime_ai_start();
    if (err != ESP_OK) {
        printf("AI start rejected: %s\n", esp_err_to_name(err));
        return 1;
    }
    return 0;
}

static int command_voice_config(int argc, char **argv)
{
    char *end = NULL;
    unsigned long threshold = argc == 2 ? strtoul(argv[1], &end, 10) : 0;
    if (argc != 2 || end == argv[1] || *end != '\0' || threshold < 50 || threshold > 990) {
        printf("usage: voice-config <threshold-milli:50..990>; volatile, default 700\n");
        return 1;
    }
    esp_err_t err = starter_voice_configure((unsigned)threshold, true);
    printf("Voicute configuration: %s\n", esp_err_to_name(err));
    return err == ESP_OK ? 0 : 1;
}

static int command_ai_stop(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("usage: ai-stop\n");
        return 1;
    }
    esp_err_t err = starter_runtime_ai_stop();
    if (err != ESP_OK) {
        printf("AI stop rejected: %s\n", esp_err_to_name(err));
        return 1;
    }
    return 0;
}

static int command_voice_test(int argc, char **argv)
{
    static const struct {
        const char *phrase;
    } cases[] = {
        {"你好小钛"},
        {"小钛小钛，今天天气怎么样"},
        {"小钛同学，给我讲个故事"},
        {"你好小钛，帮我联系家人"},
    };
    if (argc == 2 && strcmp(argv[1], "self-test") == 0) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            starter_voice_result_t parsed = {0};
            esp_err_t err = starter_voice_parse(cases[i].phrase, &parsed);
            if (err != ESP_OK || parsed.intent != STARTER_VOICE_INTENT_WAKE_ONLY) {
                printf("voice parser self-test failed at case %u: err=%s intent=%s\n",
                       (unsigned)i, esp_err_to_name(err),
                       starter_voice_intent_name(parsed.intent));
                return 1;
            }
        }
        printf("voice parser self-test passed: %u wake suffixes map to AI\n",
               (unsigned)(sizeof(cases) / sizeof(cases[0])));
        return 0;
    }

    starter_voice_result_t result = {0};
    if (argc == 2) {
        /* 中文输入在支持 UTF-8 argv 的控制台实现上仍可直接使用。 */
        (void)starter_voice_parse(argv[1], &result);
    }
    if (result.intent == STARTER_VOICE_INTENT_NONE) {
        printf("usage: voice-test self-test|你好小钛[，任意后续内容]\n");
        return 1;
    }
    esp_err_t err = starter_product_submit_voice(&result);
    if (err != ESP_OK) {
        printf("voice intent submission failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("voice intent queued: %s\n", starter_voice_intent_name(result.intent));
    return 0;
}

#if CONFIG_IDF_TARGET_ESP32S3
static int command_audio_control(int argc, char **argv)
{
    static const struct {
        const char *name;
        starter_voice_intent_t intent;
    } commands[] = {
        {"volume-up", STARTER_VOICE_INTENT_VOLUME_UP},
        {"volume-down", STARTER_VOICE_INTENT_VOLUME_DOWN},
        {"mic-off", STARTER_VOICE_INTENT_MUTE_UPLINK},
        {"mic-on", STARTER_VOICE_INTENT_UNMUTE_UPLINK},
    };
    if (argc == 2) {
        for (unsigned i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
            if (strcmp(argv[1], commands[i].name) == 0) {
                starter_voice_result_t intent = {.intent = commands[i].intent};
                esp_err_t err = starter_product_submit_voice(&intent);
                printf("audio-control queue: %s\n", esp_err_to_name(err));
                return err == ESP_OK ? 0 : 1;
            }
        }
    }
    printf("usage: audio-control volume-up|volume-down|mic-off|mic-on\n");
    return 1;
}
#endif

static int command_wifi_set(int argc, char **argv)
{
    /* 保存后重启，让 wifi_manager 从单一的正常启动路径应用新配置。 */
    if (argc != 3) {
        printf("usage: wifi-set <ssid> <password>; use \"\" for an open network\n");
        return 1;
    }
    char error[80];
    if (!wifi_manager_credentials_valid(argv[1], argv[2], error, sizeof(error))) {
        printf("invalid Wi-Fi config: %s\n", error);
        return 1;
    }
    esp_err_t err = wifi_manager_recover_credentials(argv[1], argv[2]);
    if (err != ESP_OK) {
        printf("save failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Wi-Fi config saved; restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_wifi_clear(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    esp_err_t err = wifi_manager_recover_credentials(NULL, NULL);
    if (err != ESP_OK) {
        printf("clear failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Wi-Fi config cleared; restarting into SoftAP mode...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_tirtc_set(int argc, char **argv)
{
    /* 仅用于受控联调；正常设备通过验证码绑定获得并保存凭证。 */
    if (argc < 3 || argc > 4) {
        printf("usage: tirtc-set <device_id> <device_secret> [client_id]\n");
        return 1;
    }
    runtime_tirtc_config_t config = {0};
    if (strlen(argv[1]) >= sizeof(config.device_id) ||
        strlen(argv[2]) >= sizeof(config.device_secret) ||
        (argc == 4 && strlen(argv[3]) >= sizeof(config.client_id))) {
        printf("one or more arguments are too long\n");
        return 1;
    }
    (void)snprintf(config.device_id, sizeof(config.device_id), "%s", argv[1]);
    (void)snprintf(config.device_secret, sizeof(config.device_secret), "%s", argv[2]);
    if (argc == 4) {
        (void)snprintf(config.client_id, sizeof(config.client_id), "%s", argv[3]);
    }
    esp_err_t err = runtime_config_recover_tirtc(&config);
    if (err != ESP_OK) {
        printf("save failed: %s\n", err == ESP_ERR_INVALID_STATE ?
               "identity storage busy; retry the command" : esp_err_to_name(err));
        return 1;
    }
    printf("device credentials saved (secret is not displayed); restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_tirtc_clear(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    esp_err_t err = runtime_config_recover_tirtc(NULL);
    if (err != ESP_OK) {
        printf("clear failed: %s\n", err == ESP_ERR_INVALID_STATE ?
               "identity storage busy; retry the command" : esp_err_to_name(err));
        return 1;
    }
    printf("device credentials cleared; restarting into binding flow...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_ntp_show(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("usage: ntp-show\n");
        return 1;
    }
    char url[RUNTIME_NTP_SERVER_MAX] = {0};
    esp_err_t err = runtime_config_load_ntp_server(url, sizeof(url));
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        printf("Primary NTP server: default\n");
        return 0;
    }
    if (err != ESP_OK) {
        printf("NTP read failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Primary NTP server: %s\n", url);
    return 0;
}

static int command_ntp_set(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: ntp-set <hostname-or-IPv4>\n");
        return 1;
    }
    esp_err_t err = runtime_config_save_ntp_server(argv[1]);
    if (err != ESP_OK) {
        printf("NTP rejected or save failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Primary NTP server saved: %s; restarting...\n", argv[1]);
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_ntp_reset(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("usage: ntp-reset\n");
        return 1;
    }
    esp_err_t err = runtime_config_clear_ntp_server();
    if (err != ESP_OK) {
        printf("NTP reset failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Primary NTP server restored to default; restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_ep_show(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("usage: ep-show\n");
        return 1;
    }
    char url[RUNTIME_TIRTC_ENDPOINT_MAX] = {0};
    esp_err_t err = runtime_config_load_endpoint(url, sizeof(url));
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        printf("Platform discovery: default\n");
        return 0;
    }
    if (err != ESP_OK) {
        printf("EP read failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Platform discovery base: %s\n", url);
    return 0;
}

static int command_ep_set(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: ep-set <http(s)://host[:port][/path]>\n");
        return 1;
    }
    esp_err_t err = runtime_config_save_endpoint(argv[1]);
    if (err != ESP_OK) {
        printf("EP rejected or save failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Platform discovery base saved: %s; restarting...\n", argv[1]);
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_ep_reset(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("usage: ep-reset\n");
        return 1;
    }
    esp_err_t err = runtime_config_clear_endpoint();
    if (err != ESP_OK) {
        printf("EP reset failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Platform discovery restored to default; restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static int command_restart(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("restarting...\n");
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}

static int command_face_animation(int argc, char **argv)
{
    if (argc > 2) {
        printf("Usage: face-animation [on|off]\n");
        return 1;
    }
    if (argc == 2) {
        if (strcmp(argv[1], "on") == 0) {
            starter_media_set_face_animation_enabled(true);
        } else if (strcmp(argv[1], "off") == 0) {
            starter_media_set_face_animation_enabled(false);
        } else {
            printf("Usage: face-animation [on|off]\n");
            return 1;
        }
    }
    printf("Face animation: %s\n",
           starter_media_face_animation_enabled() ? "on" : "off");
    /* Read the same public inputs as the face renderer. Do not mask PCM when
     * a TAG wins: seeing both is what distinguishes policy from lost audio.
     * These snapshots are independent; query again across session changes. */
    starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    starter_runtime_face_snapshot_t product = starter_runtime_face_snapshot();
    starter_playback_waveform_t playback;
    starter_media_playback_waveform(&playback);
    bool ai = runtime.state == STARTER_RUNTIME_AI_CONNECTING ||
              runtime.state == STARTER_RUNTIME_AI_ACTIVE;
    if (!product.valid) {
        printf("Face inputs: ai=%d snapshot=unavailable pcm=%d columns=%07lx\n",
               (int)ai, (int)playback.active, (unsigned long)playback.columns);
        return 0;
    }
    printf("Face inputs: ai=%d phase=%d tag=%d emotion=%.15s pcm=%d columns=%07lx\n",
           (int)ai, (int)product.ai_phase, (int)product.emotion_tag_present,
           product.emotion, (int)playback.active, (unsigned long)playback.columns);
    return 0;
}

static int request_result(const char *name, esp_err_t result)
{
    if (result == ESP_OK) {
        printf("%s requested\n", name);
        return 0;
    }
    printf("%s rejected: %s\n", name, esp_err_to_name(result));
    return 1;
}

static int command_wifi_change(int argc, char **argv)
{
    if (argc != 1 || starter_runtime_status_snapshot().state != STARTER_RUNTIME_WAITING)
        return request_result(argv[0], ESP_ERR_INVALID_STATE);
    return request_result(argv[0], wifi_manager_request_provisioning());
}

static int command_service_status(int argc, char **argv)
{
    starter_service_status_t service;
    if (argc != 1 || !starter_runtime_service_status(&service)) return 1;
    starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    if (!strcmp(argv[0], "room-status")) {
        printf("room phase=%u code=%s members=%u online=%u ptt=%u\n",
               (unsigned)service.room_phase, service.room_code, service.members,
               service.online, (unsigned)service.ptt);
    } else {
        bool call = service.incoming || runtime.state == STARTER_RUNTIME_CALL_ACTIVE ||
                    runtime.state == STARTER_RUNTIME_CALL_CONNECTING;
        printf("call=%s state=%s incoming=%u generation=%lu\n",
               call ? (service.wechat ? "wechat" : "device") : "none",
               starter_runtime_state_name(runtime.state), (unsigned)service.incoming,
               (unsigned long)runtime.session_generation);
    }
    return 0;
}

static int command_dial(int argc, char **argv)
{
    bool wechat = !strcmp(argv[0], "wechat-call");
    if (wechat && argc == 1) return request_result(argv[0], starter_runtime_wechat_quick_call());
    if (argc != 2 || !argv[1][0]) return request_result(argv[0], ESP_ERR_INVALID_ARG);
    return request_result(argv[0], starter_runtime_dial_named(
        wechat ? STARTER_CONTACT_WECHAT : STARTER_CONTACT_DEVICE, argv[1]));
}

static int command_call_control(int argc, char **argv)
{
    if (argc != 1) return request_result(argv[0], ESP_ERR_INVALID_ARG);
    if (!strcmp(argv[0], "call-answer")) return request_result(argv[0], starter_runtime_call_accept());
    if (!strcmp(argv[0], "call-hangup")) return request_result(argv[0], starter_runtime_call_hangup());
    return request_result(argv[0], starter_runtime_accept_from(
        !strcmp(argv[0], "wechat-answer") ? STARTER_CONTACT_WECHAT : STARTER_CONTACT_DEVICE));
}

#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
static int command_call_wideband(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "on") && strcmp(argv[1], "off"))) {
        puts("Usage: call-wideband [on/off]");
        return 1;
    }
    if (argc == 2 &&
        (starter_runtime_status_snapshot().state != STARTER_RUNTIME_WAITING ||
         !starter_tirtc_call_wideband_set(!strcmp(argv[1], "on")))) {
        puts("Change CALL wideband only while idle.");
        return 1;
    }
    printf("CALL wideband: opt-in=%s tx=%s (volatile)\n",
           starter_tirtc_call_wideband_enabled() ? "on" : "off",
           starter_tirtc_call_wideband_ready(starter_tirtc_generation()) ? "16k" : "8k");
    return 0;
}
#endif

static int command_room_control(int argc, char **argv)
{
    const char *name = argv[0];
    if (!strcmp(name, "room-join")) {
        if (argc != 2 && argc != 3) return request_result(name, ESP_ERR_INVALID_ARG);
        return request_result(name, starter_runtime_room_join(argv[1], argc == 3 ? argv[2] : NULL));
    }
    if (argc != 1) return request_result(name, ESP_ERR_INVALID_ARG);
    if (!strcmp(name, "room-sync")) return request_result(name, starter_runtime_room_refresh());
    if (!strcmp(name, "room-leave")) return request_result(name, starter_runtime_room_leave());
    return request_result(name, starter_runtime_room_ptt(!strcmp(name, "room-talk-start")));
}

static int command_log_level(int argc, char **argv)
{
    if (argc == 1) {
        printf("app=%d tirtc=%d compiled-max=%d\n", (int)esp_log_level_get("*"),
               starter_tirtc_log_level(), CONFIG_LOG_MAXIMUM_LEVEL);
        return 0;
    }
    if (argc != 3 || !argv[2][0] || strspn(argv[2], "0123456789") != strlen(argv[2]))
        return request_result(argv[0], ESP_ERR_INVALID_ARG);
    long level = strtol(argv[2], NULL, 10);
    if (!strcmp(argv[1], "app") && level <= 4) {
        esp_log_level_set("*", (esp_log_level_t)level);
        printf("app=%ld compiled-max=%d\n", level, CONFIG_LOG_MAXIMUM_LEVEL);
    } else if (!strcmp(argv[1], "tirtc") && level <= 17) {
        starter_tirtc_set_log_level((int)level);
        printf("tirtc=%ld\n", level);
    } else return request_result(argv[0], ESP_ERR_INVALID_ARG);
    return 0;
}

#ifdef CONFIG_STARTER_AQUARIUM
static int command_aquarium(int argc,char **argv)
{
    if (argc!=1) return request_result(argv[0],ESP_ERR_INVALID_ARG);
    if (!strcmp(argv[0],"aquarium-open"))
        return request_result(argv[0],starter_product_show_aquarium());
    if (!strcmp(argv[0],"aquarium-return"))
        return request_result(argv[0],starter_runtime_aquarium_action(STARTER_AQUARIUM_RETURN,0));
    aquarium_view_t view={0};
    bool visible=starter_runtime_aquarium_snapshot(&view);
    printf("aquarium visible=%u phase=%u fish=%u microphone=%u elements=%u x0=%u y0=%u x1=%u y1=%u"
           " color0=%06lx shape0=%u/%u/%u color1=%06lx shape1=%u/%u/%u"
           " feed=%u fx=%u fy=%u eaten0=%u eaten1=%u snapshots=%lu gap_min_ms=%lu gap_max_ms=%lu\n",
        visible,(unsigned)view.phase,view.fish_count,view.mic_enabled,view.scene.count,
        view.positions[0],view.positions[1],view.positions[2],view.positions[3],
        (unsigned long)view.fish[0].color,view.fish[0].outline[0].y,
        view.fish[0].outline[2].x,view.fish[0].outline[2].y,
        (unsigned long)view.fish[1].color,view.fish[1].outline[0].y,
        view.fish[1].outline[2].x,view.fish[1].outline[2].y,
        view.feed_visible,view.feed_point.x,view.feed_point.y,
           view.eaten[0],view.eaten[1],
        (unsigned long)view.snapshots.count,(unsigned long)view.snapshots.min_gap_ms,
        (unsigned long)view.snapshots.max_gap_ms);
    return 0;
}
#endif

#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
#include "starter_script_app.h"

static int command_script_app(int argc, char **argv)
{
    esp_err_t result = ESP_ERR_INVALID_ARG;
#ifdef CONFIG_STARTER_LUA_APP
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (argc==3 && !strcmp(argv[1],"compare") && !strcmp(argv[2],"off"))
        return request_result(argv[0],starter_script_compare("off",0));
    if ((argc==4 && !strcmp(argv[1],"compare")) ||
        (argc==3 && !strcmp(argv[1],"compare-dump"))) {
        const char *arg=argv[argc-1];
        char *end;
        unsigned long value=strtoul(arg,&end,10);
        if (*arg<'0' || *arg>'9' || *end || value>384)
            return request_result(argv[0],ESP_ERR_INVALID_ARG);
        return request_result(argv[0],argc==4?starter_script_compare(argv[2],value):
                                                       starter_script_compare_dump(value));
    }
#endif
    if (argc==4 && !strcmp(argv[1],"rollback") && !strcmp(argv[2],"companion") && !strcmp(argv[3],"rom"))
        return request_result(argv[0],starter_script_rollback_rom());
    if (argc==3 && !strcmp(argv[1],"profile")) return request_result(argv[0],starter_script_set_frame_detail(argv[2]));
#endif
    if (argc == 3 && !strcmp(argv[1], "rollback")) {
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (!strcmp(argv[2], "local")) result = starter_script_rollback(SCRIPT_LOCAL);
        else
#endif
        if (!strcmp(argv[2], "companion")) result = starter_script_rollback(SCRIPT_COMPANION);
        return request_result(argv[0], result);
    }
#endif
    if (argc == 4 && !strcmp(argv[1], "begin")) {
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (!strcmp(argv[2], "local"))
            result = starter_script_begin(SCRIPT_LOCAL, argv[3]);
        else
#endif
        if (!strcmp(argv[2], "companion"))
            result = starter_script_begin(SCRIPT_COMPANION, argv[3]);
    } else if (argc == 4 && !strcmp(argv[1], "append")) {
        result = starter_script_append(argv[2], argv[3]);
    } else if (argc == 2) {
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (!strcmp(argv[1], "switch-status")) {
            starter_product_script_switch_status();
            return 0;
        }
#endif
        if (!strcmp(argv[1], "install")) result = starter_script_install();
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
        else if (!strcmp(argv[1], "open")) result = starter_product_show_script(false);
        else if (!strcmp(argv[1], "open-companion")) result = starter_product_show_script(true);
#endif
        else if (!strcmp(argv[1], "status")) result = starter_product_script_status(false);
        else if (!strcmp(argv[1], "metrics-reset")) result = starter_product_script_status(true);
        else if (!strcmp(argv[1], "native")) result = starter_product_script_companion(false);
        else if (!strcmp(argv[1], "companion")) result = starter_product_script_companion(true);
    }
    return request_result(argv[0], result);
}
#endif

typedef struct {
    const char *name;
    esp_console_cmd_func_t function;
} console_entry_t;
static console_entry_t s_command_entries[48];
static size_t s_command_count;
static atomic_bool s_runtime_ready;
static bool s_repl_started;

void starter_console_set_runtime_ready(bool ready)
{
    atomic_store_explicit(&s_runtime_ready, ready, memory_order_release);
}

static int dispatch_command(int argc, char **argv)
{
    if (argc < 1 || argv == NULL || argv[0] == NULL) return 1;
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    /* A verified local package can run before Wi-Fi, TiRTC, or MQTT start. */
    if (!strcmp(argv[0], "script-app"))
        return starter_product_script_ready() ? command_script_app(argc, argv)
                                              : request_result(argv[0], ESP_ERR_INVALID_STATE);
#endif
    if (!atomic_load_explicit(&s_runtime_ready, memory_order_acquire) &&
        !xiaotai_console_recovery_command(argv[0])) {
        printf("Local runtime not ready; recovery configuration commands remain available.\n");
        return strcmp(argv[0], "status") == 0 ? 0 : 1;
    }
    for (size_t i = 0; i < s_command_count; ++i)
        if (strcmp(argv[0], s_command_entries[i].name) == 0)
            return s_command_entries[i].function(argc, argv);
    return 1;
}

#include "starter_panel_commands.inc"

static esp_err_t start_repl(void)
{
    esp_err_t err = esp_console_start_repl(s_repl);
    /* The SDK task waits for the start notification. Its delete API does not
     * release that waiting task, so retain the object for a later retry. */
    if (err == ESP_OK) {
        s_repl_started = true;
        atomic_store(&panel_ready, true);
    }
    return err;
}

static esp_err_t register_command(const char *name,
                                  const char *help,
                                  esp_console_cmd_func_t function)
{
    for (size_t i = 0; i < s_command_count; ++i)
        if (strcmp(name, s_command_entries[i].name) == 0) return ESP_OK;
    if (s_command_count >= sizeof(s_command_entries)/sizeof(s_command_entries[0]))
        return ESP_ERR_NO_MEM;
    const esp_console_cmd_t command = {
        .command = name,
        .help = help,
        .func = dispatch_command,
    };
    esp_err_t err = esp_console_cmd_register(&command);
    if (err == ESP_OK)
        s_command_entries[s_command_count++] = (console_entry_t){name, function};
    return err;
}

static esp_err_t register_console_commands(void)
{
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    ESP_RETURN_ON_ERROR(register_command("script-app", "Install, open or inspect a script app", command_script_app),
                        "starter_console", "register script-app");
#endif
#ifdef CONFIG_STARTER_AQUARIUM
    ESP_RETURN_ON_ERROR(register_command("aquarium-open", "Open local aquarium", command_aquarium),
                        "starter_console", "register aquarium-open");
    ESP_RETURN_ON_ERROR(register_command("aquarium-status", "Show aquarium phase, microphone, and growth", command_aquarium),
                        "starter_console", "register aquarium-status");
    ESP_RETURN_ON_ERROR(register_command("aquarium-return", "Return to own aquarium", command_aquarium),
                        "starter_console", "register aquarium-return");
#endif
    ESP_RETURN_ON_ERROR(register_command("ota-check", "Check for firmware updates now", command_ota),
                        "starter_console", "register ota-check");
    ESP_RETURN_ON_ERROR(register_command("ota-status", "Show firmware update status", command_ota),
                        "starter_console", "register ota-status");
    ESP_RETURN_ON_ERROR(register_command("wifi-change", "Open Wi-Fi provisioning and retain credentials", command_wifi_change),
                        "starter_console", "register wifi-change");
    ESP_RETURN_ON_ERROR(register_command("wificlear", "Alias for wifi-clear", command_wifi_clear),
                        "starter_console", "register wificlear");
    ESP_RETURN_ON_ERROR(register_command("log-level", "log-level [app <0..4>|tirtc <0..17>]", command_log_level),
                        "starter_console", "register log-level");
    ESP_RETURN_ON_ERROR(register_command("call-status", "Show call status", command_service_status),
                        "starter_console", "register call-status");
    ESP_RETURN_ON_ERROR(register_command("room-status", "Show room status", command_service_status),
                        "starter_console", "register room-status");
    ESP_RETURN_ON_ERROR(register_command("wechat-call", "wechat-call [name]", command_dial),
                        "starter_console", "register wechat-call");
    ESP_RETURN_ON_ERROR(register_command("device-call", "device-call <name>", command_dial),
                        "starter_console", "register device-call");
    ESP_RETURN_ON_ERROR(register_command("call-answer", "call-answer", command_call_control),
                        "starter_console", "register call-answer");
    ESP_RETURN_ON_ERROR(register_command("wechat-answer", "wechat-answer", command_call_control),
                        "starter_console", "register wechat-answer");
    ESP_RETURN_ON_ERROR(register_command("device-answer", "device-answer", command_call_control),
                        "starter_console", "register device-answer");
    ESP_RETURN_ON_ERROR(register_command("call-hangup", "call-hangup", command_call_control),
                        "starter_console", "register call-hangup");
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
    ESP_RETURN_ON_ERROR(register_command("call-wideband", "Volatile CALL-wideband opt-in", command_call_wideband),
                        "starter_console", "register call-wideband");
#endif
    ESP_RETURN_ON_ERROR(register_command("room-join", "room-join <code> [password]", command_room_control),
                        "starter_console", "register room-join");
    ESP_RETURN_ON_ERROR(register_command("room-sync", "room-sync", command_room_control),
                        "starter_console", "register room-sync");
    ESP_RETURN_ON_ERROR(register_command("room-leave", "room-leave", command_room_control),
                        "starter_console", "register room-leave");
    ESP_RETURN_ON_ERROR(register_command("room-talk-start", "room-talk-start", command_room_control),
                        "starter_console", "register room-talk-start");
    ESP_RETURN_ON_ERROR(register_command("room-talk-stop", "room-talk-stop", command_room_control),
                        "starter_console", "register room-talk-stop");
    ESP_RETURN_ON_ERROR(register_command("version", "Show firmware identity", command_version),
                        "starter_console", "register version");
    ESP_RETURN_ON_ERROR(register_command("video-submit", "Development probe: pause|resume|show encoded video submission", command_video_submit),
                        "starter_console", "register video-submit");
    ESP_RETURN_ON_ERROR(register_command("media-diag", "Development pipeline counters: on|off|show|reset", command_media_diag),
                        "starter_console", "register media-diag");
#if CONFIG_STARTER_AUDIO_PACKET_TRACE
    ESP_RETURN_ON_ERROR(register_command("audio-trace", "AI packet boundary evidence", command_audio_trace),
                        "starter_console", "register audio-trace");
#endif
    ESP_RETURN_ON_ERROR(register_command("status", "Show starter status", command_status),
                        "starter_console", "register status");
#if CONFIG_STARTER_AUDIO_PACKET_TRACE
    ESP_RETURN_ON_ERROR(register_command("audio-capture", "Opt-in private AI audio evidence (arm while idle)", command_audio_capture),
                        "starter_console", "register audio capture");
#endif
    ESP_RETURN_ON_ERROR(register_command("face-animation", "face-animation [on|off]; volatile A/B control", command_face_animation),
                        "starter_console", "register face-animation");
    ESP_RETURN_ON_ERROR(register_command("voice-config", "Set volatile Voicute threshold (50..990)", command_voice_config),
                        "starter_console", "register voice-config");
    ESP_RETURN_ON_ERROR(register_command("voice-diag", "Observe audio levels for 5..30 seconds", command_voice_diag),
                        "starter_console", "register voice-diag");
    ESP_RETURN_ON_ERROR(register_command("task-diag", "Sample selected tasks on each core for 5 seconds", command_task_diag),
                        "starter_console", "register task-diag");
    ESP_RETURN_ON_ERROR(register_command("ai-start", "Start AI talk", command_ai_start),
                        "starter_console", "register ai-start");
    ESP_RETURN_ON_ERROR(register_command("ai-stop", "Stop AI talk", command_ai_stop),
                        "starter_console", "register ai-stop");
    ESP_RETURN_ON_ERROR(register_command(
                            "voice-test",
                            "Manual text injection only; not acoustic recognition",
                            command_voice_test),
                        "starter_console", "register voice-test");
#if CONFIG_IDF_TARGET_ESP32S3
    ESP_RETURN_ON_ERROR(register_command("audio-control", "Queue a local audio setting", command_audio_control),
                        "starter_console", "register audio-control");
#endif
    ESP_RETURN_ON_ERROR(register_command("wifi-set", "wifi-set <ssid> <password>", command_wifi_set),
                        "starter_console", "register wifi-set");
    ESP_RETURN_ON_ERROR(register_command("wifi-clear", "Clear Wi-Fi and use SoftAP", command_wifi_clear),
                        "starter_console", "register wifi-clear");
    ESP_RETURN_ON_ERROR(register_command("tirtc-set", "Pre-load device credentials", command_tirtc_set),
                        "starter_console", "register tirtc-set");
    ESP_RETURN_ON_ERROR(register_command("tirtc-clear", "Clear device credentials", command_tirtc_clear),
                        "starter_console", "register tirtc-clear");
    ESP_RETURN_ON_ERROR(register_command("ntp-show", "NTP show", command_ntp_show),
                        "starter_console", "register ntp-show");
    ESP_RETURN_ON_ERROR(register_command("ntp-set", "NTP set <hostname-or-IPv4>", command_ntp_set),
                        "starter_console", "register ntp-set");
    ESP_RETURN_ON_ERROR(register_command("ntp-reset", "NTP reset", command_ntp_reset),
                        "starter_console", "register ntp-reset");
    ESP_RETURN_ON_ERROR(register_command("ep-show", "Show platform discovery base", command_ep_show),
                        "starter_console", "register ep-show");
    ESP_RETURN_ON_ERROR(register_command("ep-set", "ep-set <http(s)://host[:port][/path]", command_ep_set),
                        "starter_console", "register ep-set");
    ESP_RETURN_ON_ERROR(register_command("ep-reset", "Clear platform discovery override", command_ep_reset),
                        "starter_console", "register ep-reset");
    ESP_RETURN_ON_ERROR(register_command("restart", "Restart the device", command_restart),
                        "starter_console", "register restart");

    return ESP_OK;
}

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
static esp_err_t create_usb_repl(const esp_console_repl_config_t *repl)
{
    /* IDF 5.5 leaves the USB driver installed if REPL allocation fails after
     * driver installation. Only unwind a driver acquired by this attempt. */
    bool driver_existed = usb_serial_jtag_is_driver_installed();
    esp_console_dev_usb_serial_jtag_config_t device =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&device, repl, &s_repl);
    if (err != ESP_OK && !driver_existed && usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_vfs_use_nonblocking();
        (void)usb_serial_jtag_driver_uninstall();
    }
    return err;
}
#endif

esp_err_t starter_console_start(void)
{
    if (s_repl != NULL) return s_repl_started ? ESP_OK : start_repl();
    /* Register before creating the SDK's waiting REPL task: registration
     * failure can then be retried without leaking a task or its stack.
     * The constructor registers help itself. */
    ESP_RETURN_ON_ERROR(register_console_commands(), "starter_console", "register commands");
    esp_err_t err;
    /* sdkconfig.defaults 默认走 USB Serial/JTAG，UART 分支便于其他板型复用。 */
    esp_console_repl_config_t repl = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl.prompt = "starter> ";
    repl.max_cmdline_length = 512;
#ifdef CONFIG_STARTER_LUA_APP
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    repl.task_stack_size = 16384;
#else
    repl.task_stack_size = 8192;
#endif
#endif
#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
    err = create_usb_repl(&repl);
#elif defined(CONFIG_ESP_CONSOLE_UART_DEFAULT) || defined(CONFIG_ESP_CONSOLE_UART_CUSTOM)
    esp_console_dev_uart_config_t device = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    err = esp_console_new_repl_uart(&device, &repl, &s_repl);
#else
#error Unsupported console transport
#endif
    if (err != ESP_OK) {
        /* Constructors may already have cleared the command registry. */
        (void)esp_console_deinit();
        s_repl = NULL;
        s_command_count = 0;
        return err;
    }
    return start_repl();
}
