#include "starter_media_startup.h"
/*
 * Shared ESP32-S3 media pipeline. Board adapters own pins, clocks and codecs.
 * RGB565 capture -> complete software JPEG -> H5 stream 11.
 * Normalized MIC/reference PCM -> ESP-SR AEC at 16 kHz;
 * AI uplink selects G.711 A-law at 8 or 16 kHz; downlink is Opus at 16 kHz.
 * Downlink PCM is normalized to stereo at 16 kHz for the board audio adapter.
 */
#include "starter_media.h"
#include "starter_ai_playout.h"
#include "starter_audio_capture.h"
#include "starter_audio_trace.h"
#include "starter_recognition_player.h"
#include "starter_playback_scope.h"
#include "starter_aec.h"
#include "starter_voice.h"
#include "starter_preroll.h"
#if defined(XIAOTAI_S3_RAW_RECOGNITION)
#include "starter_raw_recognition.h"
#endif
#include "board_config.h"
#include "board_adapter.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "decoder/impl/esp_g711_dec.h"
#include "decoder/impl/esp_opus_dec.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "encoder/impl/esp_g711_enc.h"
#include "encoder/impl/esp_opus_enc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "starter_send_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#if BOARD_HAS_CAMERA
#include "esp_camera.h"
#include "img_converters.h"
#include "starter_jpeg_collector.h"
#endif

#if CONFIG_STARTER_AQUARIUM
#include "starter_speech_envelope.h"
static atomic_uint_fast32_t s_call_loud[2];
#endif

#define XIAOTAI_MEDIA_PROFILE 2
#include "xiaotai_media_policy.h"

#define AUDIO_TRANSPORT_SAMPLE_RATE_HZ 8000U
#define AUDIO_PACKET_MS 20U
#define AUDIO_PACKET_SAMPLES \
    ((AUDIO_TRANSPORT_SAMPLE_RATE_HZ * AUDIO_PACKET_MS) / 1000U)
#define OPUS_SAMPLE_RATE_HZ 16000U
#define OPUS_PACKET_SAMPLES ((OPUS_SAMPLE_RATE_HZ * AUDIO_PACKET_MS) / 1000U)
#define AUDIO_PACKET_SAMPLES_MAX OPUS_PACKET_SAMPLES
#define OPUS_MAX_PACKET_BYTES 512U
/* SILK/CELT require the same stack budget already validated on the P4 port. */
#define OPUS_WORKER_TASK_STACK_BYTES (40U * 1024U)
#define AUDIO_RX_BYTES 1500U
/* Compressed AI capacity is independent of adaptive startup watermarks.
 * Real-time audio uses the shared local-age and queue-capacity budget. */
#define AUDIO_RX_QUEUE_DEPTH XIAOTAI_AI_PACKET_CAPACITY
#define AUDIO_RX_LIVE_QUEUE_DEPTH XIAOTAI_LIVE_RX_SLOTS
#define AUDIO_TX_QUEUE_DEPTH XIAOTAI_UPLINK_SLOTS
#define AUDIO_PLAYBACK_UPSAMPLE 2U
#define AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT (AUDIO_PLAYBACK_UPSAMPLE * 2U)
#define AUDIO_PLAYBACK_IDLE_MS 60U
#define MEDIA_CPU_YIELD_MS 1U
#define MEDIA_REALTIME_CORE 1

_Static_assert(AUDIO_HW_SAMPLE_RATE_HZ == STARTER_AEC_SAMPLE_RATE_HZ,
               "I2S and AEC sample rates must match");
_Static_assert(AUDIO_TRANSPORT_SAMPLE_RATE_HZ ==
                   STARTER_AEC_TRANSPORT_RATE_HZ,
               "AEC output and TiRTC sample rates must match");
#if !BOARD_AUDIO_STANDARD_I2S
_Static_assert(AUDIO_TDM_SLOTS == 4U,
               "ES7210 physical TDM wire layout must remain four-slot");
#endif
_Static_assert(STARTER_AEC_CAPTURE_DMA_CHANNELS == 2U,
               "selected ES7210 slot mask must be compacted to MIC1/MIC3 DMA pairs");

#define CAMERA_JPEG_QUALITY 80U
/* 实时查看只需要顺畅的状态感知；限制为 8 FPS，给 AEC、语音和网络控制
 * 留出确定的 CPU 预算，禁止以提高帧率牺牲通话稳定性。 */
#define CAMERA_TARGET_FPS 8U
#define CAMERA_FRAME_INTERVAL_MS (1000U / CAMERA_TARGET_FPS)
#define VIDEO_BACKPRESSURE_BYTES (192U * 1024U)
#define JPEG_BUFFER_BYTES (128U * 1024U)


typedef struct {
    starter_tirtc_mode_t mode;
    uint32_t generation;
    starter_tirtc_frame_t frame;
    uint32_t received_at_ms;
    uint16_t pcm_samples;
    uint8_t payload[AUDIO_RX_BYTES];
} audio_rx_item_t;

/*
 * 采集/AEC 是硬实时任务，不能直接进入 TiRTC SDK。每个项目固定为一个
 * 20 ms、16-bit 单声道 PCM 包；AI 为 16 kHz，其余为 8 kHz。
 * 池放在 PSRAM，队列只传递索引。
 */
typedef struct {
    starter_tirtc_mode_t mode;
    uint32_t generation;
    uint32_t timestamp_ms;
    uint32_t queued_at_ms;
    unsigned mute_epoch;
    size_t sample_count;
    int16_t pcm[AUDIO_PACKET_SAMPLES_MAX];
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
    bool has_wide_pcm;
    int16_t wide_pcm[OPUS_PACKET_SAMPLES];
#endif
} audio_tx_item_t;

static const char *TAG = "starter_media";

static atomic_bool s_ready;
static atomic_bool s_initializing;
static starter_media_worker_t s_media_workers[4];
static const xiaotai_board_audio_adapter_t *s_audio_adapter;
static xiaotai_board_audio_format_t s_board_audio_format;
#if BOARD_HAS_CAMERA
static const xiaotai_board_camera_adapter_t *s_camera_adapter;
#endif
static atomic_bool s_camera_available;
static atomic_bool s_wake_allowed = true;
static SemaphoreHandle_t s_preroll_mutex;
static starter_preroll_t s_preroll;
#if defined(XIAOTAI_S3_RAW_RECOGNITION)
static int16_t *s_recognition_raw_pcm;
#endif
static uint32_t s_expected_wake_token; /* protected by preroll mutex */
static atomic_uint s_mute_epoch;
static atomic_bool s_preroll_gap;
static atomic_uint s_capture_epoch;
static atomic_bool s_active;
static starter_playback_scope_t s_playback_scope = {.lock = ATOMIC_FLAG_INIT};
static atomic_bool s_video_refresh_requested;
static atomic_bool s_call_video;
static atomic_int s_mode;
static atomic_uint_fast32_t s_generation;
static atomic_uint_fast32_t s_audio_sent;
static atomic_uint_fast32_t s_video_sent;
static atomic_uint_fast32_t s_audio_received;
/* Includes the slot held by the sink, even during prefill. Never reset this
 * counter on session start: an old worker may still own its final slot. */
static atomic_uint s_audio_playback_pending;
static atomic_bool s_audio_playback_active;
static atomic_uint_fast32_t s_audio_rx_last_ms;
/* Xtensa has no lock-free 64-bit atomics. Hold this lock only for bounded
 * scalar updates, never across decoding, I2S writes or output-mutex waits. */
static portMUX_TYPE s_playback_timing_lock = portMUX_INITIALIZER_UNLOCKED;
static uint64_t s_audio_pcm_frames;
static int64_t s_audio_dma_until_us;
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
static atomic_uint s_call_dma_gap_count, s_call_dma_gap_us;
static int64_t s_call_dma_until_us;
static uint32_t s_call_dma_generation;

static void audio_call_write_probe(uint32_t generation, int64_t started_us)
{
    /* Compare the next write start with the previous write's latest possible
     * exhaustion. This is a lower bound and deliberately excludes pauses
     * within a blocking codec write. The probe never changes pacing. */
    int64_t now = esp_timer_get_time();
    const int64_t capacity_us = (int64_t)AUDIO_I2S_DMA_DESC_NUM *
        AUDIO_I2S_DMA_FRAME_NUM * 1000000 / AUDIO_HW_SAMPLE_RATE_HZ;
    if (generation == s_call_dma_generation && started_us > s_call_dma_until_us) {
        atomic_fetch_add(&s_call_dma_gap_count, 1);
        atomic_fetch_add(&s_call_dma_gap_us, (uint32_t)(started_us - s_call_dma_until_us));
    }
    s_call_dma_generation = generation;
    s_call_dma_until_us = now + capacity_us;
}
#endif

/* Caller holds the output mutex, excluding an old in-flight PCM write. */
static void audio_playback_timing_reset(bool reset_total)
{
    portENTER_CRITICAL(&s_playback_timing_lock);
    s_audio_dma_until_us = 0;
    if (reset_total) s_audio_pcm_frames = 0;
    portEXIT_CRITICAL(&s_playback_timing_lock);
}

static void audio_playback_track_write(size_t frames)
{
    int64_t now_us = esp_timer_get_time();
    /* A blocking codec write has copied all PCM into the TX ring. Its whole
     * capacity is a conservative tail bound, not a measured DMA fill level.
     * Rebase after each write: adding frame durations would accumulate error
     * during scheduler stalls. No pacing or sample-rate changes here. */
    int64_t tail_us = (int64_t)AUDIO_I2S_DMA_DESC_NUM *
        AUDIO_I2S_DMA_FRAME_NUM * 1000000 / AUDIO_HW_SAMPLE_RATE_HZ;
    portENTER_CRITICAL(&s_playback_timing_lock);
    s_audio_pcm_frames += frames;
    s_audio_dma_until_us = now_us + tail_us;
    portEXIT_CRITICAL(&s_playback_timing_lock);
}

static void audio_playback_timing(uint32_t *pcm_ms, uint32_t *dma_ms)
{
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_playback_timing_lock);
    uint64_t frames = s_audio_pcm_frames;
    int64_t remaining_us = s_audio_dma_until_us - now_us;
    portEXIT_CRITICAL(&s_playback_timing_lock);
    *pcm_ms = (uint32_t)(frames * 1000 / AUDIO_HW_SAMPLE_RATE_HZ);
    *dma_ms = remaining_us > 0 ? (uint32_t)((remaining_us + 999) / 1000) : 0;
}
static atomic_uint_fast32_t s_audio_dropped;
static atomic_uint_fast32_t s_audio_rx_overflow;
static atomic_uint_fast32_t s_audio_rx_burst_window;
static atomic_uint_fast32_t s_audio_rx_burst_max;
static atomic_uint_fast32_t s_audio_rx_queue_peak;
static atomic_uint_fast32_t s_audio_decode_max_us;
static atomic_uint_fast32_t s_audio_lock_max_us;
static atomic_uint_fast32_t s_audio_write_max_us;
static atomic_uint_fast32_t s_audio_pcm_last_samples;
static atomic_uint_fast32_t s_audio_encode_max_us;
static atomic_uint_fast32_t s_audio_encode_avg_us;
static atomic_uint_fast32_t s_audio_decode_avg_us;
static atomic_uint_fast32_t s_audio_lock_avg_us;
static atomic_uint_fast32_t s_audio_write_avg_us;
typedef struct {
    uint32_t generation;
    uint32_t count;
    uint64_t total_us;
} audio_timing_average_t;
/* Each accumulator has exactly one worker owner; status reads published
 * atomic averages, never these 64-bit accumulators. */
static audio_timing_average_t s_encode_average;
static audio_timing_average_t s_decode_average;
static audio_timing_average_t s_lock_average;
static audio_timing_average_t s_write_average;
static atomic_uint_fast32_t s_audio_decoded;
static atomic_uint_fast32_t s_audio_played;
static atomic_uint_fast32_t s_audio_decode_failed;
static atomic_uint_fast32_t s_audio_playback_blocked;
static atomic_uint_fast32_t s_audio_write_failed;
static atomic_uint_fast32_t s_aec_processed;
/* Capture-owned accumulator, fixed-size published snapshot. */
static starter_media_audio_diagnostics_t s_audio_diag_acc, s_audio_diag;
static portMUX_TYPE s_audio_diag_lock = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    uint32_t at_ms, generation, mode, sent, received, dropped, overflows;
    uint32_t pending, dma_ms;
    bool active, worker, overflow_supported;
} audio_observation_sample_t;
static audio_observation_sample_t s_audio_observation_first, s_audio_observation_last;

/* Sample at both ends of the capture read, before AEC. These are software
 * boundaries, not the acquisition timestamps of possibly buffered DMA data. */
static audio_observation_sample_t audio_observation_sample(void)
{
    audio_observation_sample_t sample = {
        .at_ms = (uint32_t)(esp_timer_get_time() / 1000),
        .generation = (uint32_t)atomic_load(&s_generation),
        .mode = (uint32_t)atomic_load(&s_mode),
        .active = atomic_load(&s_active),
        .sent = (uint32_t)atomic_load(&s_audio_sent),
        .received = (uint32_t)atomic_load(&s_audio_received),
        .dropped = (uint32_t)atomic_load(&s_audio_dropped),
        .pending = (uint32_t)atomic_load(&s_audio_playback_pending),
        .worker = atomic_load(&s_audio_playback_active),
    };
    uint32_t pcm_ms;
    audio_playback_timing(&pcm_ms, &sample.dma_ms);
    if (s_audio_adapter != NULL && s_audio_adapter->capture_overflows != NULL) {
        sample.overflow_supported = s_audio_adapter->capture_overflows(
            s_audio_adapter->context, &sample.overflows);
    }
    return sample;
}

static bool update_audio_observation(const audio_observation_sample_t *begin,
                                     const audio_observation_sample_t *end,
                                     const starter_aec_output_t *frame)
{
    if (begin->generation != end->generation || begin->mode != end->mode ||
        begin->active != end->active) {
        memset(&s_audio_diag_acc, 0, sizeof(s_audio_diag_acc));
        return false;
    }
    if (s_audio_diag_acc.frames != 0 &&
        (s_audio_diag_acc.generation != begin->generation ||
         s_audio_diag_acc.mode != begin->mode ||
         s_audio_diag_acc.media_active != begin->active)) {
        memset(&s_audio_diag_acc, 0, sizeof(s_audio_diag_acc));
    }
    if (s_audio_diag_acc.frames == 0) {
        s_audio_observation_first = s_audio_observation_last = *begin;
        s_audio_diag_acc.correlated = true;
        s_audio_diag_acc.counters_valid = true;
        s_audio_diag_acc.capture_overflow_supported = begin->overflow_supported;
        s_audio_diag_acc.generation = begin->generation;
        s_audio_diag_acc.mode = begin->mode;
        s_audio_diag_acc.media_active = begin->active;
        s_audio_diag_acc.start_ms = begin->at_ms;
    }
    /* Session counters can reset concurrently with publishing the new context.
     * Never render such an interval as a huge unsigned packet increment. */
    if (begin->sent < s_audio_observation_last.sent ||
        begin->received < s_audio_observation_last.received ||
        begin->dropped < s_audio_observation_last.dropped ||
        end->sent < begin->sent || end->received < begin->received ||
        end->dropped < begin->dropped ||
        end->sent < s_audio_observation_first.sent ||
        end->received < s_audio_observation_first.received ||
        end->dropped < s_audio_observation_first.dropped) {
        s_audio_diag_acc.counters_valid = false;
    }
    s_audio_observation_last = *end;
    s_audio_diag_acc.wall_ms = end->at_ms - s_audio_diag_acc.start_ms;
    s_audio_diag_acc.audio_ms += frame->samples_16k * 1000U / AUDIO_HW_SAMPLE_RATE_HZ;
    s_audio_diag_acc.worker_frames += begin->worker || end->worker;
    s_audio_diag_acc.dma_frames += begin->dma_ms != 0 || end->dma_ms != 0;
    uint32_t pending = begin->pending > end->pending ? begin->pending : end->pending;
    uint32_t dma_ms = begin->dma_ms > end->dma_ms ? begin->dma_ms : end->dma_ms;
    if (pending > s_audio_diag_acc.pending_peak) s_audio_diag_acc.pending_peak = pending;
    if (dma_ms > s_audio_diag_acc.dma_peak_ms) s_audio_diag_acc.dma_peak_ms = dma_ms;
    s_audio_diag_acc.mic_clipped += frame->mic_clipped;
    s_audio_diag_acc.reference_clipped += frame->reference_clipped;
    if (s_audio_diag_acc.counters_valid) {
        s_audio_diag_acc.tx_delta = end->sent - s_audio_observation_first.sent;
        s_audio_diag_acc.rx_delta = end->received - s_audio_observation_first.received;
        s_audio_diag_acc.dropped_delta = end->dropped - s_audio_observation_first.dropped;
    } else {
        s_audio_diag_acc.tx_delta = s_audio_diag_acc.rx_delta = s_audio_diag_acc.dropped_delta = 0;
    }
    s_audio_diag_acc.capture_overflow_supported &= begin->overflow_supported && end->overflow_supported;
    s_audio_diag_acc.capture_overflow_delta = s_audio_diag_acc.capture_overflow_supported
        ? end->overflows - s_audio_observation_first.overflows : 0;
    return true;
}

static void update_audio_diagnostics(const starter_aec_output_t *frame,
                                     uint32_t aec_us, uint32_t captured_ms)
{
    for (unsigned i = 0; i < 3; ++i) {
        s_audio_diag_acc.rms_avg[i] += frame->level[i].rms;
        s_audio_diag_acc.dc_avg[i] += frame->level[i].dc;
        if (frame->level[i].rms > s_audio_diag_acc.rms_max[i])
            s_audio_diag_acc.rms_max[i] = frame->level[i].rms;
        if (frame->level[i].peak > s_audio_diag_acc.peak[i])
            s_audio_diag_acc.peak[i] = frame->level[i].peak;
    }
    s_audio_diag_acc.aec_avg_us += aec_us;
    s_audio_diag_acc.measurement_avg_us += frame->measurement_us;
    if (frame->measurement_us > s_audio_diag_acc.measurement_max_us)
        s_audio_diag_acc.measurement_max_us = frame->measurement_us;
    if (++s_audio_diag_acc.frames < 32U) return;
    for (unsigned i = 0; i < 3; ++i) {
        s_audio_diag_acc.rms_avg[i] /= 32U;
        s_audio_diag_acc.dc_avg[i] /= 32;
    }
    s_audio_diag_acc.aec_avg_us /= 32U;
    s_audio_diag_acc.measurement_avg_us /= 32U;
    s_audio_diag_acc.at_ms = captured_ms;
    portENTER_CRITICAL(&s_audio_diag_lock);
    s_audio_diag_acc.window = s_audio_diag.window + 1U;
    s_audio_diag = s_audio_diag_acc;
    portEXIT_CRITICAL(&s_audio_diag_lock);
    memset(&s_audio_diag_acc, 0, sizeof(s_audio_diag_acc));
}

void starter_media_audio_diagnostics(starter_media_audio_diagnostics_t *out)
{
    if (out == NULL) return;
    portENTER_CRITICAL(&s_audio_diag_lock);
    *out = s_audio_diag;
    portEXIT_CRITICAL(&s_audio_diag_lock);
}
static atomic_uint_fast32_t s_aec_errors;
static atomic_uint_fast32_t s_aec_mic_clipped;
static atomic_uint_fast32_t s_aec_reference_clipped;
static atomic_uint_fast32_t s_aec_max_process_us;
static atomic_uint_fast32_t s_aec_deadline_misses;
static atomic_uint_fast32_t s_jpeg_max_encode_us;
static atomic_uint_fast32_t s_jpeg_deadline_misses;
static atomic_uchar s_audio_activity_level;
static atomic_bool s_voice_active;
static atomic_bool s_prompt_active;
static starter_recognition_player_t s_recognition_player;
static atomic_int_fast64_t s_prompt_guard_ms;
static atomic_uchar s_speaker_volume = 7;
static atomic_bool s_speaker_muted;
static atomic_bool s_microphone_muted;
static atomic_uchar s_microphone_sensitivity = 4;
static atomic_bool s_uplink_enabled;
static atomic_bool s_room_pressed;
/* 单调序号避免“清除取消标志”与新铃声启动之间的竞态。 */
static atomic_uint_fast32_t s_pcm8k_cancel_sequence;

static audio_rx_item_t *s_audio_rx_pool;
static audio_tx_item_t *s_audio_tx_pool;
static QueueHandle_t s_audio_rx_ready_queue;
static QueueHandle_t s_audio_rx_free_queue;
static QueueHandle_t s_audio_tx_ready_queue;
static QueueHandle_t s_audio_tx_free_queue;
static SemaphoreHandle_t s_audio_output_mutex;
static bool s_amp_enabled;
#if CONFIG_STARTER_AQUARIUM
static bool same_session(starter_tirtc_mode_t mode,uint32_t generation);
static void call_speech_observe(unsigned side,uint32_t generation,const int16_t *pcm,size_t count)
{
    static starter_speech_envelope_t envelope[2];
    static uint32_t observed_generation[2];
    if(observed_generation[side]!=generation){
        observed_generation[side]=generation;
        envelope[side]=(starter_speech_envelope_t){0};
    }
    if(starter_speech_sample(&envelope[side],pcm,count))
        atomic_store(&s_call_loud[side],(uint32_t)(esp_timer_get_time()/1000));
}

void starter_media_call_speech(uint32_t now,uint32_t generation,uint8_t *local,uint8_t *remote)
{
    *local=0;*remote=0;
    if(!same_session(STARTER_TIRTC_CALL,generation))return;
    if(!atomic_load(&s_microphone_muted))
        *local=starter_speech_fade((uint32_t)atomic_load(&s_call_loud[0]),now);
    *remote=starter_speech_fade((uint32_t)atomic_load(&s_call_loud[1]),now);
}
#endif

static void *s_g711_encoder;
static void *s_ai_g711_encoder;
static void *s_g711_decoder;
static void *s_opus_encoder;
static void *s_opus_decoder;
static uint8_t *s_jpeg_buffer;

/* 下行会话和启动期绑定播报复用这些缓冲，不放到任务栈上。 */
EXT_RAM_BSS_ATTR static int16_t s_decode_pcm[1920]; /* Opus: up to 120 ms at 16 kHz. */
/* ES8311 consumes ordinary interleaved 16-bit stereo PCM.  Keep this exactly
 * aligned with the validated device-monitor board adapter. */
EXT_RAM_BSS_ATTR static int16_t
    s_play_stereo[AUDIO_RX_BYTES * AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT];
static uint32_t s_playback_resampler_generation;
static int16_t s_playback_previous;

#if CONFIG_STARTER_AUDIO_PACKET_TRACE
/* Allocated only for an explicit idle-console capture. All access is serialized
 * by the output mutex; no recorder allocation or serial output in the sink. */
static starter_audio_capture_t s_audio_capture;

esp_err_t starter_media_audio_capture_arm(void)
{
    if (!s_audio_output_mutex) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_OK;
    if (atomic_load(&s_active)) {
        err = ESP_ERR_INVALID_STATE; /* Start at the next decoder generation. */
    } else {
        uint8_t *storage = s_audio_capture.storage;
        if (!storage) storage = heap_caps_malloc(256U * 1024U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!storage) err = ESP_ERR_NO_MEM;
        else starter_audio_capture_arm(&s_audio_capture, storage, 256U * 1024U);
    }
    xSemaphoreGive(s_audio_output_mutex);
    return err;
}

void starter_media_audio_capture_stop(void)
{
    if (!s_audio_output_mutex) return;
    xSemaphoreTake(s_audio_output_mutex, portMAX_DELAY);
    starter_audio_capture_stop(&s_audio_capture);
    xSemaphoreGive(s_audio_output_mutex);
}

void starter_media_audio_capture_clear(void)
{
    if (!s_audio_output_mutex) return;
    xSemaphoreTake(s_audio_output_mutex, portMAX_DELAY);
    if (s_audio_capture.storage) {
        memset(s_audio_capture.storage, 0, s_audio_capture.capacity);
        free(s_audio_capture.storage);
    }
    s_audio_capture = (starter_audio_capture_t){0};
    xSemaphoreGive(s_audio_output_mutex);
}

void starter_media_audio_capture_status(size_t *bytes, uint32_t *frames,
                                        bool *armed, uint32_t *reason)
{
    *bytes = 0; *frames = 0; *armed = false; *reason = 0;
    if (!s_audio_output_mutex) return;
    xSemaphoreTake(s_audio_output_mutex, portMAX_DELAY);
    *bytes = s_audio_capture.used; *frames = s_audio_capture.count;
    *armed = s_audio_capture.armed; *reason = s_audio_capture.reason;
    xSemaphoreGive(s_audio_output_mutex);
}

size_t starter_media_audio_capture_read(size_t offset, void *out, size_t capacity)
{
    if (!s_audio_output_mutex || !out) return 0;
    xSemaphoreTake(s_audio_output_mutex, portMAX_DELAY);
    size_t size = 0;
    if (!s_audio_capture.armed && offset < s_audio_capture.used) {
        size = s_audio_capture.used - offset;
        if (size > capacity) size = capacity;
        memcpy(out, s_audio_capture.storage + offset, size);
    }
    xSemaphoreGive(s_audio_output_mutex);
    return size;
}


#endif

static void update_max_counter(atomic_uint_fast32_t *counter, uint32_t value)
{
    uint_fast32_t current = atomic_load_explicit(counter, memory_order_relaxed);
    while (current < value &&
           !atomic_compare_exchange_weak_explicit(counter,
                                                  &current,
                                                  value,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed)) {
    }
}

static void update_timing_average(audio_timing_average_t *average,
                                  uint32_t generation,
                                  atomic_uint_fast32_t *published,
                                  uint32_t elapsed_us)
{
    if (average->generation != generation || average->count == UINT32_MAX) {
        *average = (audio_timing_average_t){.generation = generation};
    }
    average->total_us += elapsed_us;
    ++average->count;
    atomic_store_explicit(published, average->total_us / average->count,
                          memory_order_relaxed);
}

static bool same_session(starter_tirtc_mode_t mode, uint32_t generation)
{
    return atomic_load_explicit(&s_active, memory_order_acquire) &&
           atomic_load_explicit(&s_mode, memory_order_acquire) == mode &&
           atomic_load_explicit(&s_generation, memory_order_acquire) == generation;
}

static esp_err_t g711_init(void)
{
    esp_g711_enc_config_t encoder = ESP_G711_ENC_CONFIG_DEFAULT();
    encoder.sample_rate = ESP_AUDIO_SAMPLE_RATE_8K;
    encoder.channel = ESP_AUDIO_MONO;
    encoder.bits_per_sample = ESP_AUDIO_BIT16;
    encoder.frame_duration = AUDIO_PACKET_MS;
    if (esp_g711a_enc_open(&encoder, sizeof(encoder), &s_g711_encoder) !=
        ESP_AUDIO_ERR_OK) {
        return ESP_FAIL;
    }
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
    encoder.sample_rate = ESP_AUDIO_SAMPLE_RATE_16K;
    if (esp_g711a_enc_open(&encoder, sizeof(encoder), &s_ai_g711_encoder) !=
        ESP_AUDIO_ERR_OK) {
        esp_g711_enc_close(s_g711_encoder);
        s_g711_encoder = NULL;
        return ESP_FAIL;
    }
#endif
    if (esp_g711_dec_open(NULL, 0, &s_g711_decoder) != ESP_AUDIO_ERR_OK) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t opus_init(void)
{
    esp_opus_enc_config_t encoder = ESP_OPUS_ENC_CONFIG_DEFAULT();
    encoder.sample_rate = ESP_AUDIO_SAMPLE_RATE_16K;
    encoder.channel = ESP_AUDIO_MONO;
    encoder.bits_per_sample = ESP_AUDIO_BIT16;
    encoder.bitrate = 16000;
    encoder.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    encoder.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    /* Use the SDK's lowest-cost setting for the S3 duplex CPU budget. */
    encoder.complexity = 0;
    encoder.enable_vbr = true;
    esp_opus_dec_cfg_t decoder = ESP_OPUS_DEC_CONFIG_DEFAULT();
    decoder.sample_rate = ESP_AUDIO_SAMPLE_RATE_16K;
    decoder.channel = ESP_AUDIO_MONO;
    decoder.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_120_MS;
    if (esp_opus_enc_open(&encoder, sizeof(encoder), &s_opus_encoder) !=
        ESP_AUDIO_ERR_OK) return ESP_FAIL;
    if (esp_opus_dec_open(&decoder, sizeof(decoder), &s_opus_decoder) !=
        ESP_AUDIO_ERR_OK) {
        esp_opus_enc_close(s_opus_encoder);
        s_opus_encoder = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* Wake history is 8 kHz; convert only when the selected uplink needs 16 kHz.
 * Return the actual sample count, including a partial tail at the live join. */
static size_t prepare_ai_preroll_pcm(const int16_t *input, size_t samples,
                                     int16_t *output)
{
#if CONFIG_STARTER_AI_UPLINK_G711A
    memcpy(output, input, samples * sizeof(*input));
    return samples;
#else
    for (size_t i = 0; i < samples; ++i) {
        output[i * 2U] = input[i];
        output[i * 2U + 1U] = input[i];
    }
    return samples * 2U;
#endif
}

/* 调用者必须持有 s_audio_output_mutex。 */
static esp_err_t audio_output_set_locked(bool enabled)
{
    if (enabled == s_amp_enabled) {
        return ESP_OK;
    }
    esp_err_t err = szpi_board_power_amplifier(enabled);
    if (err != ESP_OK) {
        return err;
    }
    s_amp_enabled = enabled;
    return ESP_OK;
}

static bool uplink_allowed(starter_tirtc_mode_t mode)
{
    return atomic_load_explicit(&s_uplink_enabled, memory_order_acquire) &&
        (mode != STARTER_TIRTC_ROOM ||
         atomic_load_explicit(&s_room_pressed, memory_order_acquire));
}

static bool enqueue_uplink_pcm(starter_tirtc_mode_t mode,
                               uint32_t generation,
                               uint32_t timestamp_ms,
                               const int16_t *pcm, size_t sample_count, unsigned mute_epoch
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
                               , const int16_t *wide_pcm
#endif
                               )
{
    if (mute_epoch != atomic_load(&s_mute_epoch) || atomic_load(&s_microphone_muted) ||
        !uplink_allowed(mode)) return false;
    uint8_t slot = 0;
    size_t expected_samples = mode == STARTER_TIRTC_AI ? OPUS_PACKET_SAMPLES : AUDIO_PACKET_SAMPLES;
#if CONFIG_STARTER_AI_UPLINK_G711A
    expected_samples = AUDIO_PACKET_SAMPLES;
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
    if (mode == STARTER_TIRTC_AI) expected_samples = OPUS_PACKET_SAMPLES;
#endif
#endif
    if (pcm == NULL || sample_count != expected_samples ||
        s_audio_tx_free_queue == NULL || s_audio_tx_ready_queue == NULL) {
        atomic_fetch_add_explicit(&s_audio_dropped, 1, memory_order_relaxed);
        return false;
    }
    /* Microphone audio is realtime in every mode. Reclaim only a queued slot,
     * never the worker-held slot; bounded, nonblocking FreeRTOS receive transfers
     * ownership even when the consumer races us. Preserve original timestamps. */
    if (xQueueReceive(s_audio_tx_free_queue, &slot, 0) != pdTRUE) {
        if (xQueueReceive(s_audio_tx_ready_queue, &slot, 0) != pdTRUE) {
            atomic_fetch_add_explicit(&s_audio_dropped, 1, memory_order_relaxed);
            return false;
        }
        atomic_fetch_add_explicit(&s_audio_dropped, 1, memory_order_relaxed);
    }
    audio_tx_item_t *item = &s_audio_tx_pool[slot];
    item->mode = mode;
    item->generation = generation;
    item->timestamp_ms = timestamp_ms;
    item->queued_at_ms = (uint32_t)(esp_timer_get_time() / 1000);
    item->mute_epoch = mute_epoch;
    item->sample_count = sample_count;
    memcpy(item->pcm, pcm, sample_count * sizeof(*pcm));
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
    item->has_wide_pcm = wide_pcm != NULL;
    if (wide_pcm) memcpy(item->wide_pcm, wide_pcm, sizeof(item->wide_pcm));
#endif
    if (xQueueSend(s_audio_tx_ready_queue, &slot, 0) != pdTRUE) {
        memset(item, 0, sizeof(*item));
        (void)xQueueSend(s_audio_tx_free_queue, &slot, 0);
        atomic_fetch_add_explicit(&s_audio_dropped, 1, memory_order_relaxed);
        return false;
    }
    return true;
}

/* Keep TiRTC calls outside the real-time I2S/AEC task, as in device-monitor's
 * rtc_audio_tx worker. The producer only hands off a bounded 20 ms PCM frame. */

static void audio_uplink_task(void *argument)
{
    starter_send_log_t send_log = {0};
    starter_send_log_t encode_log = {0};
    (void)argument;
    uint8_t encoded_packet[OPUS_MAX_PACKET_BYTES];
#if !CONFIG_STARTER_AI_UPLINK_G711A
    uint32_t opus_generation = 0;
#endif
    for (;;) {
        uint8_t slot = 0;
        if (xQueueReceive(s_audio_tx_ready_queue, &slot, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        audio_tx_item_t *item = &s_audio_tx_pool[slot];
        bool expired_before_encode = xiaotai_media_expired(
            (uint32_t)(esp_timer_get_time() / 1000), item->queued_at_ms,
            XIAOTAI_UPLINK_MAX_AGE_MS);
        if (expired_before_encode) atomic_fetch_add(&s_audio_dropped, 1);
        bool ready = same_session(item->mode, item->generation) &&
                     !expired_before_encode &&
                     item->mute_epoch == atomic_load(&s_mute_epoch) &&
                     starter_tirtc_audio_ready() &&
                     !atomic_load_explicit(&s_microphone_muted, memory_order_acquire) &&
                     uplink_allowed(item->mode);
        bool use_opus = item->mode == STARTER_TIRTC_AI;
#if CONFIG_STARTER_AI_UPLINK_G711A
        use_opus = false;
#else
        if (ready && use_opus &&
            opus_generation != item->generation) {
            ready = esp_opus_enc_reset(s_opus_encoder) == ESP_AUDIO_ERR_OK;
            if (ready) opus_generation = item->generation;
        }
#endif
        if (ready) {
            esp_audio_enc_in_frame_t input = {
                .buffer = (uint8_t *)item->pcm,
                .len = item->sample_count * sizeof(*item->pcm),
            };
            esp_audio_enc_out_frame_t output = {
                .buffer = encoded_packet,
                .len = sizeof(encoded_packet),
            };
            int64_t encode_start_us = esp_timer_get_time();
            void *g711_encoder = s_g711_encoder;
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
            if (item->mode == STARTER_TIRTC_AI) g711_encoder = s_ai_g711_encoder;
#endif
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
            bool wide = item->mode == STARTER_TIRTC_CALL && item->has_wide_pcm &&
                        starter_tirtc_call_wideband_ready(item->generation);
            if (wide) {
                g711_encoder = s_ai_g711_encoder;
                input.buffer = (uint8_t *)item->wide_pcm;
                input.len = sizeof(item->wide_pcm);
            }
#endif
            esp_err_t encoded = use_opus
                ? esp_opus_enc_process(s_opus_encoder, &input, &output)
                : esp_g711_enc_process(g711_encoder, &input, &output);
            uint32_t encode_us = (uint32_t)(esp_timer_get_time() - encode_start_us);
            update_max_counter(&s_audio_encode_max_us, encode_us);
            update_timing_average(&s_encode_average, item->generation,
                                  &s_audio_encode_avg_us, encode_us);
            size_t expected_alaw_bytes = AUDIO_PACKET_SAMPLES;
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
            if (item->mode == STARTER_TIRTC_AI) expected_alaw_bytes = OPUS_PACKET_SAMPLES;
#endif
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
            if (wide) expected_alaw_bytes = CALL_WIDE_FRAME_BYTES;
#endif
            bool encoded_ok = encoded == ESP_AUDIO_ERR_OK && output.encoded_bytes > 0U &&
                output.encoded_bytes <= sizeof(encoded_packet) &&
                (use_opus || output.encoded_bytes == expected_alaw_bytes);
            /* Encoding can yield while the runtime stops, mutes or replaces
             * this owner. Do not submit its PCM using the SDK's new owner. */
            bool expired_after_encode = xiaotai_media_expired(
                (uint32_t)(esp_timer_get_time() / 1000), item->queued_at_ms,
                XIAOTAI_UPLINK_MAX_AGE_MS);
            if (expired_after_encode) atomic_fetch_add(&s_audio_dropped, 1);
            if (encoded_ok && same_session(item->mode, item->generation) &&
                !expired_after_encode &&
                item->mute_epoch == atomic_load(&s_mute_epoch) &&
                !atomic_load_explicit(&s_microphone_muted, memory_order_acquire) &&
                uplink_allowed(item->mode) && starter_tirtc_audio_ready()) {
                int ret =
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
                    wide ? starter_tirtc_send_call_wideband(item->generation, item->timestamp_ms,
                                                          encoded_packet, output.encoded_bytes) :
#endif
                    use_opus
                    ? starter_tirtc_send_opus(item->timestamp_ms, encoded_packet,
                                              output.encoded_bytes)
                    : starter_tirtc_send_alaw(item->timestamp_ms, encoded_packet,
                                              output.encoded_bytes);
                starter_send_log_record(&send_log, TAG, item->generation,
                    (int)item->mode, ret, (uint32_t)(esp_timer_get_time() / 1000));
                if (ret >= 0) {
#if CONFIG_STARTER_AQUARIUM
                    if(item->mode==STARTER_TIRTC_CALL)
                        call_speech_observe(0,item->generation,item->pcm,item->sample_count);
#endif
                    uint32_t sent = (uint32_t)atomic_fetch_add_explicit(
                        &s_audio_sent, 1, memory_order_relaxed) + 1U;
                    if (sent == 1U) {
                        ESP_LOGI(TAG,
                                 "uplink first packet mode=%d bytes=%u timestamp=%lu",
                                 (int)item->mode,
                                 (unsigned)output.encoded_bytes,
                                 (unsigned long)item->timestamp_ms);
                    }
                }
            } else if (!encoded_ok && starter_error_log_due(&encode_log, item->generation,
                        (uint32_t)(esp_timer_get_time() / 1000))) {
                ESP_LOGW(TAG, "uplink encode failed mode=%d ret=%s bytes=%u failures=%lu",
                         (int)item->mode,
                         esp_err_to_name(encoded), (unsigned)output.encoded_bytes,
                         (unsigned long)encode_log.failures);
            }
        }
        memset(item, 0, sizeof(*item));
        (void)xQueueSend(s_audio_tx_free_queue, &slot, 0);
    }
}

static void audio_capture_task(void *argument)
{
    (void)argument;
    int16_t packet_pcm[AUDIO_PACKET_SAMPLES_MAX];
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
    int16_t preroll_pcm[OPUS_PACKET_SAMPLES];
    const size_t preroll_packet_samples = OPUS_PACKET_SAMPLES;
#else
    int16_t preroll_pcm[AUDIO_PACKET_SAMPLES];
    const size_t preroll_packet_samples = AUDIO_PACKET_SAMPLES;
#endif
    size_t packet_samples = 0;
    uint32_t packet_generation = 0;
    uint32_t next_timestamp_ms = 0;
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
    static EXT_RAM_BSS_ATTR int16_t packet_wide_pcm[OPUS_PACKET_SAMPLES];
#endif
    uint32_t smoothed_energy = 0;
    uint8_t candidate_level = 0;
    int64_t candidate_since_ms = 0;
    unsigned mute_epoch = 0;
#if defined(XIAOTAI_S3_RAW_RECOGNITION)
    starter_raw_recognition_t raw_recognition = {0};
#endif

    for (;;) {
        starter_tirtc_mode_t mode = (starter_tirtc_mode_t)atomic_load_explicit(
            &s_mode, memory_order_acquire);
        uint32_t generation = (uint32_t)atomic_load_explicit(
            &s_generation, memory_order_acquire);
        unsigned current_mute_epoch = atomic_load(&s_mute_epoch);
        unsigned capture_epoch = atomic_load(&s_capture_epoch);
        if (current_mute_epoch != mute_epoch) {
            packet_samples = 0;
            next_timestamp_ms = 0;
            mute_epoch = current_mute_epoch;
        }
        bool session_ready = same_session(mode, generation) &&
                             starter_tirtc_audio_ready();
        if (!session_ready) {
            packet_samples = 0;
            packet_generation = 0;
            next_timestamp_ms = 0;
        }
        if (session_ready && packet_generation != generation) {
            packet_samples = 0;
            packet_generation = generation;
            next_timestamp_ms = 0;
        }

        int16_t *capture = starter_aec_capture_buffer();
        const size_t capture_bytes = starter_aec_capture_bytes();
        size_t captured_bytes = 0U;
        size_t capture_frames = capture_bytes /
            ((size_t)s_board_audio_format.capture_channels * sizeof(int16_t));
        audio_observation_sample_t observation_begin = audio_observation_sample();
        if (s_audio_adapter->read_pcm(s_audio_adapter->context, capture,
                                      capture_frames, &captured_bytes) != ESP_OK ||
            captured_bytes != capture_bytes) {
            atomic_fetch_add_explicit(&s_aec_errors, 1, memory_order_relaxed);
            atomic_store(&s_preroll_gap, true);
            continue;
        }

        audio_observation_sample_t observation_end = audio_observation_sample();
        const int64_t captured_ms = esp_timer_get_time() / 1000;
        starter_aec_output_t clean = {0};
        int64_t aec_start_us = esp_timer_get_time();
        esp_err_t aec_err = starter_aec_process_capture(capture_bytes, &clean);
        uint32_t aec_elapsed_us = (uint32_t)(esp_timer_get_time() - aec_start_us);
        update_max_counter(&s_aec_max_process_us, aec_elapsed_us);
        uint32_t aec_deadline_us = (uint32_t)(
            starter_aec_frame_samples() * 1000000U / AUDIO_HW_SAMPLE_RATE_HZ);
        if (aec_elapsed_us > aec_deadline_us) {
            atomic_fetch_add_explicit(&s_aec_deadline_misses,
                                      1,
                                      memory_order_relaxed);
        }
        /*
         * AEC 慢于 32 ms 输入节拍时，DMA 会始终有数据，I2S read 不再阻塞。
         * 强制阻塞一个 tick，避免 board_audio_tx 长时间占满所在核心。
         */
        vTaskDelay(pdMS_TO_TICKS(MEDIA_CPU_YIELD_MS));
        if (aec_err != ESP_OK) {
            atomic_fetch_add_explicit(&s_aec_errors, 1, memory_order_relaxed);
            atomic_store(&s_preroll_gap, true);
            continue;
        }
        if (update_audio_observation(&observation_begin, &observation_end, &clean)) {
            update_audio_diagnostics(&clean, aec_elapsed_us, observation_end.at_ms);
        }
        if (mute_epoch != atomic_load(&s_mute_epoch) ||
            capture_epoch != atomic_load(&s_capture_epoch)) continue;
        atomic_fetch_add_explicit(&s_aec_processed, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&s_aec_mic_clipped,
                                  clean.mic_clipped,
                                  memory_order_relaxed);
        atomic_fetch_add_explicit(&s_aec_reference_clipped,
                                  clean.reference_clipped,
                                  memory_order_relaxed);

        /* Bounded PCM copy only under this mutex; never hold it across codec,
         * network or playback calls. A skipped capture invalidates continuity. */
        if (xSemaphoreTake(s_preroll_mutex, 0) == pdTRUE) {
            if (capture_epoch != atomic_load(&s_capture_epoch) ||
                mute_epoch != atomic_load(&s_mute_epoch)) {
                xSemaphoreGive(s_preroll_mutex);
                continue;
            }
            if (s_expected_wake_token == 0 && s_preroll.token != 0 &&
                (s_preroll.failed || captured_ms > s_preroll.expires_ms)) {
                starter_preroll_clear(&s_preroll);
            }
            if (atomic_exchange(&s_preroll_gap, false)) {
                if (starter_preroll_input_ready(&s_preroll)) {
                    if (s_preroll.token != 0) s_preroll.failed = true;
                    else starter_preroll_clear(&s_preroll);
                }
            }
            bool muted = atomic_load(&s_microphone_muted);
            if (muted) {
                starter_preroll_clear(&s_preroll);
            } else if (s_preroll.token != 0 ||
                       (!atomic_load(&s_active) && atomic_load(&s_wake_allowed))) {
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
                starter_preroll_append(&s_preroll, clean.pcm_16k, clean.samples_16k, captured_ms);
#else
                starter_preroll_append(&s_preroll, clean.pcm_8k, clean.samples, captured_ms);
#endif
            }
            if (s_preroll.failed && s_preroll.generation != 0) {
                /* Already admitted: lose damaged backlog, never the AI session.
                 * The current clean frame goes through the normal live path. */
                starter_preroll_clear(&s_preroll);
                s_expected_wake_token = 0;
                packet_samples = 0;
                next_timestamp_ms = 0;
                atomic_fetch_add(&s_audio_dropped, 1);
                ESP_LOGW(TAG, "AI replay interrupted after admission; recovering live audio");
            }
            xSemaphoreGive(s_preroll_mutex);
        } else {
            atomic_store(&s_preroll_gap, true);
        }

        /* Only copy to the dedicated wake worker; never run TFLite in capture. */
        bool wake_listen = !atomic_load(&s_active) && atomic_load(&s_wake_allowed) &&
                           !atomic_load(&s_microphone_muted);
        starter_voice_set_listening(wake_listen);
        if (wake_listen && starter_voice_ready())
            (void)starter_voice_feed_pcm16k(clean.pcm_16k, clean.samples_16k, captured_ms);

        /*
         * 产品 UI 只把 RMS 当作“有声音”提示，绝不据此推断情绪。用 IIR 平滑，
         * 并要求档位保持 300 ms 才发布，避免 20~40 ms 抖动让屏幕反复跳变。
         */
        uint64_t square_sum = 0;
        for (size_t i = 0; i < clean.samples; ++i) {
            int32_t sample = clean.pcm_8k[i];
            square_sum += (uint64_t)((int64_t)sample * sample);
        }
        uint32_t energy = clean.samples == 0U ? 0U :
                          (uint32_t)sqrtf((float)square_sum /
                                          (float)clean.samples);
        smoothed_energy = (smoothed_energy * 3U + energy) / 4U;
        uint8_t measured_level = smoothed_energy < 100U ? 0U :
                                 smoothed_energy < 300U ? 1U :
                                 smoothed_energy < 850U ? 2U : 3U;
        int64_t activity_now_ms = esp_timer_get_time() / 1000;
        if (measured_level != candidate_level) {
            candidate_level = measured_level;
            candidate_since_ms = activity_now_ms;
        } else if (activity_now_ms - candidate_since_ms >= 300) {
            atomic_store_explicit(&s_audio_activity_level,
                                  candidate_level,
                                  memory_order_release);
            atomic_store_explicit(&s_voice_active,
                                  candidate_level >= 2U,
                                  memory_order_release);
        }

#if defined(XIAOTAI_S3_RAW_RECOGNITION)
        /* Recognition receives the original MIC1 samples. AEC-clean still owns
         * wake, preroll, UI activity and every live uplink path. */
        bool recognition_safe = wake_listen &&
            !atomic_load(&s_prompt_active) &&
            !starter_recognition_player_busy(&s_recognition_player) &&
            captured_ms >= atomic_load(&s_prompt_guard_ms);
        bool recognition_sound = starter_raw_recognition_feed(&raw_recognition,
            capture, clean.samples_16k, STARTER_AEC_CAPTURE_DMA_CHANNELS,
            STARTER_AEC_MIC_SLOT, s_recognition_raw_pcm,
            starter_aec_frame_samples(), recognition_safe, captured_ms);
        starter_media_observe_pcm(s_recognition_raw_pcm, clean.samples_16k,
            recognition_sound, recognition_safe, captured_ms);
#else
        starter_media_observe_pcm(clean.pcm_16k, clean.samples_16k,
            atomic_load(&s_voice_active), wake_listen &&
            !atomic_load(&s_prompt_active) &&
            !starter_recognition_player_busy(&s_recognition_player) && captured_ms >= atomic_load(&s_prompt_guard_ms), captured_ms);
#endif
        mode = (starter_tirtc_mode_t)atomic_load_explicit(&s_mode,
                                                           memory_order_acquire);
        generation = (uint32_t)atomic_load_explicit(&s_generation,
                                                     memory_order_acquire);
        session_ready = same_session(mode, generation) &&
                        starter_tirtc_audio_ready() &&
                        !atomic_load_explicit(&s_microphone_muted,
                                              memory_order_acquire) &&
                        uplink_allowed(mode);
        if (!session_ready) {
            continue;
        }

        bool ai_opus = mode == STARTER_TIRTC_AI;
#if CONFIG_STARTER_AI_UPLINK_G711A
        ai_opus = false;
#endif
        bool ai_16k = ai_opus;
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
        ai_16k = mode == STARTER_TIRTC_AI;
#endif
        bool replay = false;
        if (mode == STARTER_TIRTC_AI) {
            /* Catch up, then transfer the partial packet exactly once to live. */
            if (xSemaphoreTake(s_preroll_mutex, 0) != pdTRUE) continue;
            replay = s_expected_wake_token != 0;
            if (replay) {
                packet_samples = 0;
                for (unsigned packet = 0; packet < 3U; ++packet) {
                    uint32_t timestamp;
                    if (!starter_preroll_peek(&s_preroll, generation, preroll_pcm,
                                              preroll_packet_samples, &timestamp)) break;
                    size_t replay_samples = prepare_ai_preroll_pcm(
                        preroll_pcm, preroll_packet_samples, packet_pcm);
                    if (!enqueue_uplink_pcm(mode, generation, timestamp, packet_pcm,
                                              replay_samples, mute_epoch
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
                                              , NULL
#endif
                                              )) break;
                    starter_preroll_consume(&s_preroll, preroll_packet_samples);
                }
                if (starter_preroll_finish_replay(&s_preroll, generation, preroll_pcm,
                                                 preroll_packet_samples, &packet_samples,
                                                 &next_timestamp_ms)) {
                    packet_samples = prepare_ai_preroll_pcm(preroll_pcm, packet_samples, packet_pcm);
                    s_expected_wake_token = 0;
                    /* Keep replay=true for this iteration: clean was already
                     * appended above and must not be transmitted a second time. */
                    ESP_LOGI(TAG, "AI preroll complete; live audio generation=%lu",
                             (unsigned long)generation);
                }
            }
            xSemaphoreGive(s_preroll_mutex);
        }
        if (replay) continue;

        const int16_t *live_pcm = ai_16k ? clean.pcm_16k : clean.pcm_8k;
        size_t live_samples = ai_16k ? clean.samples_16k : clean.samples;
        size_t packet_target = ai_16k ? OPUS_PACKET_SAMPLES : AUDIO_PACKET_SAMPLES;
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
        bool keep_wide = mode == STARTER_TIRTC_CALL &&
                         starter_tirtc_call_wideband_enabled();
#endif
        for (size_t i = 0; i < live_samples; ++i) {
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
            if (keep_wide) {
                packet_wide_pcm[2U * packet_samples] = clean.pcm_16k[2U * i];
                packet_wide_pcm[2U * packet_samples + 1U] = clean.pcm_16k[2U * i + 1U];
            }
#endif
            packet_pcm[packet_samples++] = live_pcm[i];
            if (packet_samples != packet_target) {
                continue;
            }
            packet_samples = 0;
            if (!same_session(mode, generation) || !starter_tirtc_audio_ready()) {
                continue;
            }
            if (next_timestamp_ms == 0U) {
                next_timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000);
            }
            (void)enqueue_uplink_pcm(mode, generation, next_timestamp_ms, packet_pcm,
                                     packet_target, mute_epoch
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
                                     , keep_wide ? packet_wide_pcm : NULL
#endif
                                     );
            next_timestamp_ms += AUDIO_PACKET_MS;
        }
    }
}

/* Renders silence the sender left out between words. Each 20 ms write holds
 * the output mutex alone, so volume/stop requests wait at most one write, and
 * a new session or mute ends the pause immediately. A failure only skips the
 * remaining silence; the packet itself still goes through the normal checks. */
static bool play_ai_pause(uint32_t generation, uint32_t pause_ms)
{
    while (pause_ms != 0U) {
        uint32_t chunk_ms = pause_ms < AUDIO_PACKET_MS ? pause_ms : AUDIO_PACKET_MS;
        size_t frames = (size_t)chunk_ms * (OPUS_SAMPLE_RATE_HZ / 1000U);
        size_t bytes = frames * 2U * sizeof(int16_t);
        if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
            return false;
        }
        size_t written = 0U;
        bool ok = same_session(STARTER_TIRTC_AI, generation) && s_amp_enabled &&
            !atomic_load_explicit(&s_speaker_muted, memory_order_acquire);
        if (ok) {
            memset(s_play_stereo, 0, bytes);
            ok = s_audio_adapter->write_pcm(s_audio_adapter->context,
                                            s_play_stereo, frames, &written) == ESP_OK &&
                 written == bytes;
        }
        if (ok) audio_playback_track_write(frames);
        xSemaphoreGive(s_audio_output_mutex);
        if (!ok) return false;
        pause_ms -= chunk_ms;
    }
    return true;
}

static bool play_audio_item(const audio_rx_item_t *item)
{
    /* Only the sink worker uses this decoder; reset its prediction state at
     * each admitted AI generation before decoding the first packet. */
    static uint32_t opus_generation;
    if (item == NULL || !same_session(item->mode, item->generation)) {
        return false;
    }
#if CONFIG_STARTER_AUDIO_PACKET_TRACE
    if (item->mode == STARTER_TIRTC_AI) starter_audio_trace_record(AUDIO_TRACE_DEQUEUE,
        item->generation, item->frame.timestamp_ms, item->frame.length,
        item->frame.media, item->frame.flags, item->frame.stream_id, item->payload,
        (uint32_t)(esp_timer_get_time()/1000), 0);
#endif
    if (item->mode == STARTER_TIRTC_AI && opus_generation != item->generation) {
        if (esp_opus_dec_reset(s_opus_decoder) != ESP_AUDIO_ERR_OK) {
            atomic_fetch_add_explicit(&s_audio_decode_failed, 1, memory_order_relaxed);
            return false;
        }
        opus_generation = item->generation;
    }
    esp_audio_dec_in_raw_t input = {
        .buffer = (uint8_t *)item->payload,
        .len = item->frame.length,
    };
    esp_audio_dec_out_frame_t output = {
        .buffer = (uint8_t *)s_decode_pcm,
        .len = sizeof(s_decode_pcm),
    };
    esp_audio_dec_info_t info = {0};
    int64_t decode_start_us = esp_timer_get_time();
    esp_audio_err_t result = item->mode == STARTER_TIRTC_AI
        ? esp_opus_dec_decode(s_opus_decoder, &input, &output, &info)
        : esp_g711a_dec_decode(s_g711_decoder, &input, &output, &info);
    uint32_t decode_us = (uint32_t)(esp_timer_get_time() - decode_start_us);
    update_max_counter(&s_audio_decode_max_us, decode_us);
    update_timing_average(&s_decode_average, item->generation,
                          &s_audio_decode_avg_us, decode_us);
    if (result != ESP_AUDIO_ERR_OK || output.decoded_size == 0U ||
        output.decoded_size > sizeof(s_decode_pcm) ||
        output.decoded_size % sizeof(int16_t) != 0U ||
        (item->mode == STARTER_TIRTC_AI &&
         (input.consumed != input.len || info.sample_rate != 16000 ||
          info.channel != 1 || info.bits_per_sample != 16))) {
        atomic_fetch_add_explicit(&s_audio_decode_failed, 1, memory_order_relaxed);
        return false;
    }
    atomic_fetch_add_explicit(&s_audio_decoded, 1, memory_order_relaxed);

    size_t mono_samples = output.decoded_size / sizeof(int16_t);
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
    bool wide = item->mode == STARTER_TIRTC_CALL && item->frame.stream_id == CALL_WIDE_AUDIO_STREAM;
    if (wide && (mono_samples != OPUS_PACKET_SAMPLES || input.consumed != item->frame.length)) {
        atomic_fetch_add_explicit(&s_audio_decode_failed, 1, memory_order_relaxed);
        return false;
    }
    bool upsample = item->mode != STARTER_TIRTC_AI && !wide;
#else
    bool upsample = item->mode != STARTER_TIRTC_AI;
#endif
    atomic_store_explicit(&s_audio_pcm_last_samples, mono_samples, memory_order_relaxed);
    size_t expansion = upsample ? AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT : 2U;
    if (mono_samples > sizeof(s_play_stereo) / sizeof(s_play_stereo[0]) / expansion) {
        atomic_fetch_add_explicit(&s_audio_decode_failed, 1, memory_order_relaxed);
        return false;
    }
#if CONFIG_STARTER_AQUARIUM
    if(item->mode==STARTER_TIRTC_CALL&&same_session(item->mode,item->generation))
        call_speech_observe(1,item->generation,s_decode_pcm,mono_samples);
#endif
    if (item->mode == STARTER_TIRTC_AI) {
        /* The sender drops silent frames; keep its pauses between words. */
        uint16_t pause_ms = starter_ai_playout_pause_ms(
            item->generation, item->frame.timestamp_ms, item->frame.stream_id,
            (uint16_t)mono_samples);
        if (pause_ms != 0U) (void)play_ai_pause(item->generation, pause_ms);
    }
    int64_t lock_start_us = esp_timer_get_time();
    bool locked = xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) == pdTRUE;
    uint32_t lock_us = (uint32_t)(esp_timer_get_time() - lock_start_us);
    update_max_counter(&s_audio_lock_max_us, lock_us);
    update_timing_average(&s_lock_average, item->generation,
                          &s_audio_lock_avg_us, lock_us);
    if (!locked) {
        return false;
    }
    bool played = false;
    if ((item->mode == STARTER_TIRTC_AI ||
         !xiaotai_media_expired((uint32_t)(esp_timer_get_time() / 1000),
             item->received_at_ms, XIAOTAI_LIVE_RX_MS)) &&
        same_session(item->mode, item->generation) && s_amp_enabled &&
        !atomic_load_explicit(&s_speaker_muted, memory_order_acquire)) {
        bool needs_upsample = upsample;
#if CONFIG_STARTER_CALL_WIDEBAND_TRIAL
        if (wide) s_playback_resampler_generation = 0;
#endif
        if (needs_upsample && s_playback_resampler_generation != item->generation) {
            s_playback_resampler_generation = item->generation;
            s_playback_previous = s_decode_pcm[0];
        }
        for (size_t i = 0; i < mono_samples; ++i) {
            int16_t current = s_decode_pcm[i];
            int16_t midpoint = (int16_t)(((int32_t)s_playback_previous + current) / 2);
            size_t values_per_sample = needs_upsample ? AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT : 2U;
            size_t output_index = i * values_per_sample;
            s_play_stereo[output_index] = needs_upsample ? midpoint : current;
            s_play_stereo[output_index + 1U] = needs_upsample ? midpoint : current;
            if (needs_upsample) {
                s_play_stereo[output_index + 2U] = current;
                s_play_stereo[output_index + 3U] = current;
            }
            s_playback_previous = current;
        }
        size_t values_per_sample = needs_upsample ? AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT : 2U;
        size_t bytes = mono_samples * values_per_sample * sizeof(int16_t);
        size_t frames = bytes /
            ((size_t)s_board_audio_format.playback_channels * sizeof(int16_t));
        size_t written = 0U;
        int64_t write_start_us = esp_timer_get_time();
        played = s_audio_adapter->write_pcm(
            s_audio_adapter->context, s_play_stereo, frames, &written) == ESP_OK &&
            written == bytes;
        uint32_t write_us = (uint32_t)(esp_timer_get_time() - write_start_us);
        update_max_counter(&s_audio_write_max_us, write_us);
        update_timing_average(&s_write_average, item->generation,
                              &s_audio_write_avg_us, write_us);
        if (played) {
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
            if (item->mode == STARTER_TIRTC_CALL)
                audio_call_write_probe(item->generation, write_start_us);
#endif
            if (item->mode == STARTER_TIRTC_AI)
                starter_ai_playout_written(item->generation, mono_samples,
                                          (uint32_t)(esp_timer_get_time() / 1000));
#if CONFIG_STARTER_AUDIO_PACKET_TRACE
            if (item->mode == STARTER_TIRTC_AI) starter_audio_trace_record(AUDIO_TRACE_WRITTEN,
                item->generation, item->frame.timestamp_ms, item->frame.length,
                item->frame.media, item->frame.flags, item->frame.stream_id, item->payload,
                (uint32_t)(esp_timer_get_time()/1000), mono_samples);
#endif
            audio_playback_track_write(frames);
            if (item->mode == STARTER_TIRTC_AI) {
                starter_playback_scope_publish_dots(&s_playback_scope, s_decode_pcm,
                    mono_samples, (uint32_t)(esp_timer_get_time() / 1000),
                    item->generation);
            }
            atomic_fetch_add_explicit(&s_audio_played, 1, memory_order_relaxed);
        } else {
            atomic_fetch_add_explicit(&s_audio_write_failed, 1,
                                      memory_order_relaxed);
        }
    } else {
        atomic_fetch_add_explicit(&s_audio_playback_blocked, 1,
                                  memory_order_relaxed);
    }
#if CONFIG_STARTER_AUDIO_PACKET_TRACE
    if (item->mode == STARTER_TIRTC_AI && s_audio_capture.armed) {
        starter_audio_capture_meta_t meta = {
            .generation=item->generation, .timestamp_ms=item->frame.timestamp_ms,
            .sample_rate=info.sample_rate, .channels=info.channel,
            .bits=info.bits_per_sample, .consumed=input.consumed,
            .decode_ms=(uint32_t)(decode_start_us/1000),
            .write_ms=(uint32_t)(esp_timer_get_time()/1000), .played=played,
        };
        starter_audio_capture_record(&s_audio_capture, &meta, item->payload,
            item->frame.length, s_decode_pcm, output.decoded_size);
    }
#endif
    xSemaphoreGive(s_audio_output_mutex);
    return played;
}

static uint32_t audio_playback_tail_ms(void)
{
    portENTER_CRITICAL(&s_playback_timing_lock);
    int64_t tail_us = s_audio_dma_until_us;
    portEXIT_CRITICAL(&s_playback_timing_lock);
    return (uint32_t)(tail_us / 1000);
}

static bool audio_rx_prefill(const audio_rx_item_t *item)
{
    if (!same_session(item->mode, item->generation)) return false;
    if (item->mode != STARTER_TIRTC_AI) {
        bool expired = xiaotai_media_expired(
            (uint32_t)(esp_timer_get_time() / 1000), item->received_at_ms,
            XIAOTAI_LIVE_RX_MS);
        if (expired) atomic_fetch_add(&s_audio_dropped, 1);
        return !expired;
    }
    while (same_session(item->mode, item->generation) &&
           !atomic_load(&s_speaker_muted)) {
        if (starter_ai_playout_ready(item->generation,
                (uint32_t)(esp_timer_get_time() / 1000),
                item->received_at_ms, audio_playback_tail_ms())) return true;
        /* Never wait with the output mutex held. A zero-tick conversion must
         * still yield so stop/new generation and ingress can make progress. */
        vTaskDelay(pdMS_TO_TICKS(5) > 0 ? pdMS_TO_TICKS(5) : 1);
    }
    return false;
}


static void audio_sink_task(void *argument)
{
    (void)argument;
    for (;;) {
        uint8_t slot = 0;
        if (xQueueReceive(s_audio_rx_ready_queue, &slot, portMAX_DELAY) != pdTRUE ||
            slot >= AUDIO_RX_QUEUE_DEPTH) {
            continue;
        }
        do {
            audio_rx_item_t *item = &s_audio_rx_pool[slot];
            atomic_store(&s_audio_playback_active, true);
            if (audio_rx_prefill(item)) (void)play_audio_item(item);
            atomic_store(&s_audio_playback_active, false);
            atomic_fetch_sub(&s_audio_playback_pending, 1);
            starter_ai_playout_retire(item->generation, item->pcm_samples);
            memset(item, 0, sizeof(*item));
            if (xQueueSend(s_audio_rx_free_queue, &slot, 0) != pdTRUE) {
                ESP_LOGE(TAG, "audio RX slot %u could not be returned",
                         (unsigned)slot);
            }
        } while (xQueueReceive(s_audio_rx_ready_queue,
                               &slot,
                               pdMS_TO_TICKS(AUDIO_PLAYBACK_IDLE_MS)) == pdTRUE);

    }
}

bool starter_media_camera_available(void)
{
    return atomic_load_explicit(&s_ready, memory_order_acquire) &&
           atomic_load_explicit(&s_camera_available, memory_order_acquire);
}

void starter_media_set_call_video(bool video)
{
    atomic_store_explicit(&s_call_video, video, memory_order_release);
}

static bool video_enabled_for_mode(starter_tirtc_mode_t mode)
{
    return starter_media_camera_available() &&
           (mode == STARTER_TIRTC_H5 ||
            (mode == STARTER_TIRTC_VOIP &&
             atomic_load_explicit(&s_call_video, memory_order_acquire)));
}

#if BOARD_HAS_CAMERA
static bool camera_frame_valid(const xiaotai_board_camera_frame_t *frame)
{
    const resolution_info_t *geometry = &resolution[BOARD_CAMERA_FRAME_SIZE];
    return xiaotai_board_camera_frame_is_valid(frame) &&
           frame->format == XIAOTAI_CAMERA_FRAME_RGB565 &&
           frame->width == geometry->width && frame->height == geometry->height &&
           frame->size == (size_t)geometry->width * geometry->height * sizeof(uint16_t);
}

static void camera_stream_stop(void)
{
    s_camera_adapter->stop(s_camera_adapter->context);
    heap_caps_free(s_jpeg_buffer);
    s_jpeg_buffer = NULL;
}

static bool camera_stream_start(void)
{
    s_jpeg_buffer = heap_caps_malloc(JPEG_BUFFER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_jpeg_buffer == NULL || !esp_ptr_external_ram(s_jpeg_buffer)) {
        heap_caps_free(s_jpeg_buffer);
        s_jpeg_buffer = NULL;
        return false;
    }
    if (s_camera_adapter->start(s_camera_adapter->context) != ESP_OK) {
        heap_caps_free(s_jpeg_buffer);
        s_jpeg_buffer = NULL;
        return false;
    }
    return true;
}

static void camera_task(void *argument)
{
    (void)argument;
    int64_t last_frame_ms = 0;
    uint32_t capture_generation = 0;
    unsigned consecutive_bad_frames = 0;
    bool validated_frame = false;
    for (;;) {
        starter_tirtc_mode_t mode = (starter_tirtc_mode_t)atomic_load_explicit(
            &s_mode, memory_order_acquire);
        uint32_t generation = (uint32_t)atomic_load_explicit(
            &s_generation, memory_order_acquire);
        bool refresh = atomic_exchange_explicit(&s_video_refresh_requested,
                                                 false,
                                                 memory_order_acq_rel);
        int64_t now_ms = esp_timer_get_time() / 1000;
        const bool wanted = generation != 0U && same_session(mode, generation) &&
                            video_enabled_for_mode(mode) && starter_tirtc_video_ready();
        if (capture_generation != 0U && (!wanted || capture_generation != generation)) {
            camera_stream_stop();
            capture_generation = 0;
        }
        if (!wanted) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (capture_generation == 0U) {
            if (!camera_stream_start()) {
                if (same_session(mode, generation) && starter_tirtc_video_ready()) {
                    ESP_LOGW(TAG, "camera could not start for video; audio retained");
                    atomic_store(&s_camera_available, false);
                }
                continue;
            }
            capture_generation = generation;
            consecutive_bad_frames = 0;
            validated_frame = false;
            refresh = true;
        }
        if (!refresh && now_ms - last_frame_ms < CAMERA_FRAME_INTERVAL_MS) {
            /* Keep the 20 ms cancellation polling bound, but do not sleep
             * past the next frame deadline when less than 20 ms remains. */
            uint32_t remaining_ms = (uint32_t)(CAMERA_FRAME_INTERVAL_MS -
                                              (now_ms - last_frame_ms));
            uint32_t wait_ms = remaining_ms < 20U ? remaining_ms : 20U;
            TickType_t ticks = pdMS_TO_TICKS(wait_ms);
            vTaskDelay(ticks != 0 ? ticks : 1);
            continue;
        }
        if (starter_tirtc_send_buffer_used() > VIDEO_BACKPRESSURE_BYTES) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        xiaotai_board_camera_frame_t frame = {0};
        esp_err_t err = s_camera_adapter->acquire(s_camera_adapter->context, &frame);
        if (err != ESP_OK || !camera_frame_valid(&frame)) {
            if (frame.token != NULL) s_camera_adapter->release(s_camera_adapter->context, &frame);
            if ((++consecutive_bad_frames >= 3U || !validated_frame) &&
                same_session(mode, generation) &&
                video_enabled_for_mode(mode) && starter_tirtc_video_ready()) {
                ESP_LOGW(TAG, "camera frame validation failed; audio retained");
                atomic_store(&s_camera_available, false);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        camera_fb_t native_frame = {
            .buf = (uint8_t *)frame.data,
            .len = frame.size,
            .width = frame.width,
            .height = frame.height,
            .format = PIXFORMAT_RGB565,
        };
        starter_jpeg_collector_t jpeg = {
            .buffer = s_jpeg_buffer,
            .capacity = JPEG_BUFFER_BYTES,
        };
        int64_t jpeg_start_us = esp_timer_get_time();
        bool converted = frame2jpg_cb(&native_frame,
                                      CAMERA_JPEG_QUALITY,
                                      starter_jpeg_collect,
                                      &jpeg);
        uint32_t jpeg_elapsed_us = (uint32_t)(esp_timer_get_time() - jpeg_start_us);
        update_max_counter(&s_jpeg_max_encode_us, jpeg_elapsed_us);
        if (jpeg_elapsed_us > CAMERA_FRAME_INTERVAL_MS * 1000U) {
            atomic_fetch_add_explicit(&s_jpeg_deadline_misses,
                                      1,
                                      memory_order_relaxed);
        }
        s_camera_adapter->release(s_camera_adapter->context, &frame);
        /* 软件 JPEG 达不到 8 fps 时也必须给 IDLE/RTC 留出调度窗口。 */
        vTaskDelay(pdMS_TO_TICKS(MEDIA_CPU_YIELD_MS));
        if (!converted || jpeg.length == 0U || jpeg.overflow) {
            if ((++consecutive_bad_frames >= 3U || !validated_frame) &&
                same_session(mode, generation) &&
                video_enabled_for_mode(mode) && starter_tirtc_video_ready()) {
                ESP_LOGW(TAG, "camera JPEG validation failed; audio retained");
                atomic_store(&s_camera_available, false);
            }
            continue;
        }
        consecutive_bad_frames = 0;
        if (!validated_frame) {
            validated_frame = true;
            ESP_LOGI(TAG, "camera ready for video: %ux%u", (unsigned)native_frame.width, (unsigned)native_frame.height);
        }
        if (same_session(mode, generation) && video_enabled_for_mode(mode) &&
            starter_tirtc_video_ready() &&
            starter_tirtc_send_mjpeg((uint32_t)now_ms,
                                      s_jpeg_buffer,
                                      jpeg.length) >= 0) {
            atomic_fetch_add_explicit(&s_video_sent, 1, memory_order_relaxed);
            last_frame_ms = now_ms;
        }
    }
}

#endif

static void drain_audio_rx_ready_queue(void)
{
    if (s_audio_rx_ready_queue == NULL || s_audio_rx_free_queue == NULL ||
        s_audio_rx_pool == NULL) {
        return;
    }
    uint8_t slot = 0;
    while (xQueueReceive(s_audio_rx_ready_queue, &slot, 0) == pdTRUE) {
        if (slot < AUDIO_RX_QUEUE_DEPTH) {
            atomic_fetch_sub(&s_audio_playback_pending, 1);
            starter_ai_playout_retire(s_audio_rx_pool[slot].generation,
                                     s_audio_rx_pool[slot].pcm_samples);
            memset(&s_audio_rx_pool[slot], 0, sizeof(s_audio_rx_pool[slot]));
            (void)xQueueSend(s_audio_rx_free_queue, &slot, 0);
        }
    }
}

/* Application-owned resources only. Board buses/camera/audio singletons are
 * retained by their adapters and reused; partial hardware start rolls back there. */
static void media_init_rollback(void)
{
    starter_media_workers_abort(s_media_workers, 4);
    if (s_audio_rx_ready_queue) { vQueueDelete(s_audio_rx_ready_queue); s_audio_rx_ready_queue = NULL; }
    if (s_audio_rx_free_queue) { vQueueDelete(s_audio_rx_free_queue); s_audio_rx_free_queue = NULL; }
    if (s_audio_tx_ready_queue) { vQueueDelete(s_audio_tx_ready_queue); s_audio_tx_ready_queue = NULL; }
    if (s_audio_tx_free_queue) { vQueueDelete(s_audio_tx_free_queue); s_audio_tx_free_queue = NULL; }
    if (s_audio_output_mutex) { vSemaphoreDelete(s_audio_output_mutex); s_audio_output_mutex = NULL; }
    if (s_preroll_mutex) { vSemaphoreDelete(s_preroll_mutex); s_preroll_mutex = NULL; }
    heap_caps_free(s_audio_rx_pool); s_audio_rx_pool = NULL;
    heap_caps_free(s_audio_tx_pool); s_audio_tx_pool = NULL;
    heap_caps_free(s_preroll.pcm); s_preroll.pcm = NULL;
    heap_caps_free(s_jpeg_buffer); s_jpeg_buffer = NULL;
#if defined(XIAOTAI_S3_RAW_RECOGNITION)
    heap_caps_free(s_recognition_raw_pcm); s_recognition_raw_pcm = NULL;
#endif
    if (s_g711_encoder) { esp_g711_enc_close(s_g711_encoder); s_g711_encoder = NULL; }
    if (s_ai_g711_encoder) { esp_g711_enc_close(s_ai_g711_encoder); s_ai_g711_encoder = NULL; }
    if (s_g711_decoder) { esp_g711_dec_close(s_g711_decoder); s_g711_decoder = NULL; }
    if (s_opus_encoder) { esp_opus_enc_close(s_opus_encoder); s_opus_encoder = NULL; }
    if (s_opus_decoder) { esp_opus_dec_close(s_opus_decoder); s_opus_decoder = NULL; }
    starter_aec_deinit();
    memset(&s_preroll, 0, sizeof(s_preroll));
}

esp_err_t starter_media_init(void)
{
    if (atomic_load_explicit(&s_ready, memory_order_acquire)) {
        return ESP_OK;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_initializing, &expected, true))
        return ESP_ERR_INVALID_STATE;
    /* Another initializer may have committed between the fast-path load and
     * acquiring ownership. Recheck before allocating a second instance. */
    if (atomic_load_explicit(&s_ready, memory_order_acquire)) {
        atomic_store(&s_initializing, false);
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
    s_audio_output_mutex = xSemaphoreCreateMutex();
    if (s_audio_output_mutex == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    err = szpi_board_init();
    s_audio_adapter = szpi_board_audio_adapter();
    if (err == ESP_OK && s_audio_adapter == NULL) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        err = s_audio_adapter->start(s_audio_adapter->context);
    }
    if (err == ESP_OK) {
        s_board_audio_format =
            s_audio_adapter->format(s_audio_adapter->context);
        if (!s_audio_adapter->ready(s_audio_adapter->context) ||
            !xiaotai_board_audio_format_is_valid(&s_board_audio_format) ||
            s_board_audio_format.sample_rate_hz != STARTER_AEC_SAMPLE_RATE_HZ ||
            s_board_audio_format.capture_channels != STARTER_AEC_CAPTURE_DMA_CHANNELS ||
            s_board_audio_format.playback_channels != 2U ||
            s_board_audio_format.capture_layout !=
                XIAOTAI_CAPTURE_MIC_PLAYBACK_REFERENCE) {
            err = ESP_ERR_INVALID_STATE;
        }
    }
    if (err == ESP_OK) {
        err = g711_init();
    }
    if (err == ESP_OK) {
        err = opus_init();
    }
    if (err == ESP_OK) {
        err = starter_aec_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "board media initialization failed: %s", esp_err_to_name(err));
        goto fail;
    }

#if defined(XIAOTAI_S3_RAW_RECOGNITION)
    s_recognition_raw_pcm = heap_caps_malloc(
        starter_aec_frame_samples() * sizeof(*s_recognition_raw_pcm),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_recognition_raw_pcm == NULL || !esp_ptr_external_ram(s_recognition_raw_pcm)) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
#endif

    s_audio_rx_pool = heap_caps_calloc(AUDIO_RX_QUEUE_DEPTH,
                                       sizeof(*s_audio_rx_pool),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_audio_tx_pool = heap_caps_calloc(AUDIO_TX_QUEUE_DEPTH,
                                       sizeof(*s_audio_tx_pool),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
    const uint32_t preroll_rate = 16000U;
#else
    const uint32_t preroll_rate = PREROLL_RATE;
#endif
    const size_t preroll_capacity = (size_t)preroll_rate * 20U;
    s_preroll.pcm = heap_caps_calloc(preroll_capacity,
                                           sizeof(int16_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_preroll_mutex = xSemaphoreCreateMutex();
    if (s_preroll.pcm == NULL || s_preroll_mutex == NULL) { err = ESP_ERR_NO_MEM; goto fail; }
    starter_preroll_init_rate(&s_preroll, s_preroll.pcm, preroll_capacity, preroll_rate);
    s_audio_rx_ready_queue = xQueueCreate(AUDIO_RX_QUEUE_DEPTH, sizeof(uint8_t));
    s_audio_rx_free_queue = xQueueCreate(AUDIO_RX_QUEUE_DEPTH, sizeof(uint8_t));
    s_audio_tx_ready_queue = xQueueCreate(AUDIO_TX_QUEUE_DEPTH, sizeof(uint8_t));
    s_audio_tx_free_queue = xQueueCreate(AUDIO_TX_QUEUE_DEPTH, sizeof(uint8_t));
    if (s_audio_rx_pool == NULL || s_audio_tx_pool == NULL ||
        !esp_ptr_external_ram(s_audio_rx_pool) ||
        !esp_ptr_external_ram(s_audio_tx_pool) ||
        !esp_ptr_external_ram(s_decode_pcm) ||
        !esp_ptr_external_ram(s_play_stereo) ||
        s_audio_rx_ready_queue == NULL || s_audio_rx_free_queue == NULL ||
        s_audio_tx_ready_queue == NULL || s_audio_tx_free_queue == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    for (uint8_t slot = 0; slot < AUDIO_RX_QUEUE_DEPTH; ++slot) {
        if (xQueueSend(s_audio_rx_free_queue, &slot, 0) != pdTRUE) {
            err = ESP_FAIL;
            goto fail;
        }
    }
    for (uint8_t slot = 0; slot < AUDIO_TX_QUEUE_DEPTH; ++slot) {
        if (xQueueSend(s_audio_tx_free_queue, &slot, 0) != pdTRUE) {
            err = ESP_FAIL;
            goto fail;
        }
    }
    /* These long-running workers use only PSRAM-backed frame pools and board
     * drivers. Keeping their stacks in PSRAM preserves internal/DMA SRAM for
     * Wi-Fi and TiRTC bootstrap allocations. */
    s_media_workers[0].function = audio_sink_task;
    s_media_workers[1].function = audio_uplink_task;
    s_media_workers[2].function = audio_capture_task;
    if (xTaskCreateWithCaps(starter_media_worker_entry,
                            "board_audio_rx",
                            OPUS_WORKER_TASK_STACK_BYTES,
                            &s_media_workers[0],
                            8,
                            &s_media_workers[0].handle,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS ||
        xTaskCreateWithCaps(starter_media_worker_entry,
                            "rtc_audio_tx",
                            OPUS_WORKER_TASK_STACK_BYTES,
                            &s_media_workers[1],
                            7,
                            &s_media_workers[1].handle,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS ||
        xTaskCreatePinnedToCoreWithCaps(starter_media_worker_entry,
                            "board_audio_tx",
                            6144,
                            &s_media_workers[2],
                            7,
                            &s_media_workers[2].handle,
                                        MEDIA_REALTIME_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    /* Advertise the configured camera. Its worker opens and validates it only
     * after video is requested, independently of audio initialization. */
#if BOARD_HAS_CAMERA
    s_camera_adapter = szpi_board_camera_adapter();
    s_media_workers[3].function = camera_task;
    const bool video_configured = xiaotai_board_camera_adapter_is_valid(s_camera_adapter) &&
        xTaskCreatePinnedToCoreWithCaps(starter_media_worker_entry,
            "board_mjpeg", 8192, &s_media_workers[3], 5, &s_media_workers[3].handle,
            MEDIA_REALTIME_CORE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    atomic_store(&s_camera_available, video_configured);
    if (!video_configured) {
        ESP_LOGW(TAG, "configured camera worker unavailable; audio retained");
    }
#endif
    atomic_store_explicit(&s_ready, true, memory_order_release);
#if CONFIG_IDF_TARGET_ESP32S3
    starter_tirtc_set_video_admission(video_enabled_for_mode);
#endif
    starter_media_workers_commit(s_media_workers, s_camera_available ? 4 : 3);
    atomic_store(&s_initializing, false);
    ESP_LOGI(TAG,
             "S3 media ready: camera=%s MJPEG target=%u fps, "
             "PSRAM audio pools rx/tx=%u/%u bytes, active-video JPEG budget=%u bytes, "
#if CONFIG_STARTER_AI_UPLINK_G711A
#if CONFIG_STARTER_AI_UPLINK_G711A_16K
             "AI up=G711A/16k down=Opus/16k mono/20ms, "
#else
             "AI up=G711A/8k down=Opus/16k mono/20ms, "
#endif
#else
             "AI up=Opus/16k down=Opus/16k mono/20ms, "
#endif
             "other sessions G.711 A-law/8k, "
             "full-duplex AEC=%u Hz->%u Hz chunk=%u media-core=%d yield=%u ms",
             s_camera_available ? "declared, pending video request" : "disabled",
             s_camera_available ? CAMERA_TARGET_FPS : 0U,
             (unsigned)(AUDIO_RX_QUEUE_DEPTH * sizeof(*s_audio_rx_pool)),
             (unsigned)(AUDIO_TX_QUEUE_DEPTH * sizeof(*s_audio_tx_pool)),
             s_camera_available ? (unsigned)JPEG_BUFFER_BYTES : 0U,
             AUDIO_HW_SAMPLE_RATE_HZ,
             AUDIO_TRANSPORT_SAMPLE_RATE_HZ,
             (unsigned)starter_aec_frame_samples(),
             MEDIA_REALTIME_CORE,
             MEDIA_CPU_YIELD_MS);
    return ESP_OK;
fail:
    media_init_rollback();
    atomic_store(&s_initializing, false);
    return err;
}

i2c_master_bus_handle_t starter_media_i2c_bus(void)
{
    return atomic_load_explicit(&s_ready, memory_order_acquire) ?
               szpi_board_i2c_bus() : NULL;
}

esp_err_t starter_media_select_lcd(bool selected)
{
    if (!atomic_load_explicit(&s_ready, memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = szpi_board_select_lcd(selected);
    xSemaphoreGive(s_audio_output_mutex);
    return err;
}

esp_err_t starter_media_set_speaker_volume(uint8_t volume)
{
    if (volume > 10U || s_audio_adapter == NULL ||
        !s_audio_adapter->ready(s_audio_adapter->context) ||
        s_audio_adapter->set_volume == NULL || s_audio_output_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = s_audio_adapter->set_volume(s_audio_adapter->context,
                                                volume * 10U);
    if (err == ESP_OK) {
        atomic_store_explicit(&s_speaker_volume, volume, memory_order_release);
    }
    xSemaphoreGive(s_audio_output_mutex);
    return err;
}

esp_err_t starter_media_set_speaker_muted(bool muted)
{
    if (s_audio_adapter == NULL ||
        !s_audio_adapter->ready(s_audio_adapter->context) ||
        s_audio_adapter->set_muted == NULL || s_audio_output_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = s_audio_adapter->set_muted(s_audio_adapter->context, muted);
    if (err == ESP_OK) {
        atomic_store_explicit(&s_speaker_muted, muted, memory_order_release);
        err = audio_output_set_locked(!muted &&
            (atomic_load_explicit(&s_active, memory_order_acquire) || starter_recognition_player_busy(&s_recognition_player)));
    }
    xSemaphoreGive(s_audio_output_mutex);
    return err;
}

esp_err_t starter_media_set_microphone_sensitivity(uint8_t sensitivity)
{
    static const unsigned gains_db[] = {18U, 24U, 30U, 33U, 36U};
    if (sensitivity < 1U || sensitivity > 5U) return ESP_ERR_INVALID_ARG;
    if (s_audio_adapter == NULL || !s_audio_adapter->ready(s_audio_adapter->context))
        return ESP_ERR_INVALID_STATE;
    if (s_audio_adapter->set_capture_gain == NULL) return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err = s_audio_adapter->set_capture_gain(
        s_audio_adapter->context, gains_db[sensitivity - 1U]);
    if (err != ESP_OK) return err;
    atomic_store_explicit(&s_microphone_sensitivity, sensitivity, memory_order_release);
    ESP_LOGI(TAG, "microphone sensitivity=%u gain=%udB", sensitivity,
             gains_db[sensitivity - 1U]);
    return ESP_OK;
}

void starter_media_set_microphone_muted(bool muted)
{
#if CONFIG_STARTER_AQUARIUM
    if(muted)atomic_store(&s_call_loud[0],0);
#endif

    bool previous = atomic_exchange_explicit(&s_microphone_muted, muted, memory_order_acq_rel);
    if (previous != muted) atomic_fetch_add(&s_mute_epoch, 1);
    if (muted) {
        starter_voice_set_listening(false);
        if (s_preroll_mutex != NULL && xSemaphoreTake(s_preroll_mutex, portMAX_DELAY) == pdTRUE) {
            bool was_bound = s_preroll.generation != 0;
            starter_preroll_clear(&s_preroll);
            if (was_bound) s_expected_wake_token = 0;
            /* Keep expected token so the pending AI start fails instead of
             * silently pretending it received the continuous utterance. */
            xSemaphoreGive(s_preroll_mutex);
        }
    }
}

void starter_media_set_wake_allowed(bool allowed)
{
    atomic_store(&s_wake_allowed, allowed);
    if (!allowed) starter_voice_set_listening(false);
}

uint32_t starter_media_prepare_ai_preroll(int64_t captured_ms)
{
    if (s_preroll_mutex == NULL || xSemaphoreTake(s_preroll_mutex, pdMS_TO_TICKS(20)) != pdTRUE) return 0;
    uint32_t token = 0;
    if (!atomic_load(&s_microphone_muted) && !atomic_load(&s_active) &&
        atomic_load(&s_wake_allowed)) {
        token = starter_preroll_prepare(&s_preroll, captured_ms, esp_timer_get_time() / 1000);
        starter_preroll_hold_ack(&s_preroll, token, esp_timer_get_time() / 1000);
    }
    xSemaphoreGive(s_preroll_mutex);
    return token;
}

void starter_media_cancel_ai_preroll(uint32_t token)
{
    if (token == 0 || s_preroll_mutex == NULL) return;
    xSemaphoreTake(s_preroll_mutex, portMAX_DELAY);
    if (s_preroll.token == token && s_preroll.generation == 0 &&
        s_expected_wake_token != token) starter_preroll_clear(&s_preroll);
    xSemaphoreGive(s_preroll_mutex);
}

bool starter_media_begin_ai_ack(uint32_t token)
{
    if (!token || s_preroll_mutex == NULL) return false;
    xSemaphoreTake(s_preroll_mutex, portMAX_DELAY);
    bool accepted = starter_preroll_begin_ack(&s_preroll, token, esp_timer_get_time() / 1000);
    xSemaphoreGive(s_preroll_mutex);
    return accepted;
}

void starter_media_finish_ai_ack(uint32_t token)
{
    if (!token || s_preroll_mutex == NULL) return;
    xSemaphoreTake(s_preroll_mutex, portMAX_DELAY);
    starter_preroll_finish_ack(&s_preroll, token, esp_timer_get_time() / 1000);
    xSemaphoreGive(s_preroll_mutex);
}

bool starter_media_ai_input_ready(void)
{
    if (s_preroll_mutex == NULL || xSemaphoreTake(s_preroll_mutex, 0) != pdTRUE) return false;
    bool ready = s_expected_wake_token == 0 ||
        (starter_preroll_valid(&s_preroll, s_expected_wake_token, esp_timer_get_time() / 1000) &&
         starter_preroll_input_ready(&s_preroll));
    xSemaphoreGive(s_preroll_mutex);
    return ready;
}

bool starter_media_ai_preroll_failed(void)
{
    if (s_preroll_mutex == NULL || xSemaphoreTake(s_preroll_mutex, 0) != pdTRUE) return false;
    bool failed = starter_preroll_failure_requires_abort(&s_preroll,
        s_expected_wake_token, esp_timer_get_time() / 1000);
    xSemaphoreGive(s_preroll_mutex);
    return failed;
}

bool starter_media_preroll_status(starter_media_preroll_status_t *out)
{
    if (out == NULL || s_preroll_mutex == NULL ||
        xSemaphoreTake(s_preroll_mutex, 0) != pdTRUE) return false;
    *out = (starter_media_preroll_status_t){
        .buffered_ms = (uint32_t)(s_preroll.count * 1000U / s_preroll.sample_rate_hz),
        .owned = s_preroll.token != 0,
        .bound = s_preroll.generation != 0,
        .failed = s_preroll.failed,
    };
    xSemaphoreGive(s_preroll_mutex);
    return true;
}

void starter_media_cancel_pcm8k_playback(void)
{
    atomic_fetch_add_explicit(&s_pcm8k_cancel_sequence, 1, memory_order_acq_rel);
}

esp_err_t starter_media_play_pcm8k(const int16_t *pcm, size_t sample_count)
{
    return starter_media_play_pcm8k_at_epoch(pcm, sample_count, starter_media_playback_epoch());
}

uint32_t starter_media_playback_epoch(void)
{
    return (uint32_t)atomic_load_explicit(&s_pcm8k_cancel_sequence, memory_order_acquire);
}


/* Recognition-only output port. Every chunk releases the hardware lock so
 * product volume/mute intents and foreground admission can run between blocks. */
static bool recognition_output_allowed(unsigned epoch)
{
    return atomic_load(&s_ready) && !atomic_load(&s_active) &&
        !atomic_load(&s_speaker_muted) &&
        starter_recognition_player_epoch(&s_recognition_player)==epoch;
}
static int recognition_output_begin(void *context, unsigned epoch)
{
    (void)context;
    if(xSemaphoreTake(s_audio_output_mutex,pdMS_TO_TICKS(500))!=pdTRUE) return ESP_ERR_TIMEOUT;
    int err=ESP_ERR_INVALID_STATE;
    if(recognition_output_allowed(epoch) && !atomic_load(&s_prompt_active)) {
        err=audio_output_set_locked(true);
        if(err!=ESP_OK) (void)audio_output_set_locked(false);
    }
    xSemaphoreGive(s_audio_output_mutex);
    return err;
}
static int recognition_output_write(void *context, const int16_t *stereo,
                                    size_t frames, unsigned epoch)
{
    (void)context;
    if(xSemaphoreTake(s_audio_output_mutex,pdMS_TO_TICKS(500))!=pdTRUE) return ESP_ERR_TIMEOUT;
    int err=ESP_ERR_INVALID_STATE;
    if(recognition_output_allowed(epoch)) {
        size_t written=0;
        size_t bytes=frames*2U*sizeof(int16_t);
        err=s_audio_adapter->write_pcm(s_audio_adapter->context,stereo,frames,&written);
        if(err==ESP_OK && written!=bytes) err=ESP_FAIL;
    }
    xSemaphoreGive(s_audio_output_mutex);
    vTaskDelay(pdMS_TO_TICKS(1));
    return err;
}
static int recognition_output_end(void *context)
{
    (void)context;
    xSemaphoreTake(s_audio_output_mutex,portMAX_DELAY);
    /* A foreground owner may already have taken over between chunks. Its amp
     * state belongs to that owner; stale recognition cleanup must not mute it. */
    int err=ESP_OK;
    if(!atomic_load(&s_active)) {
        vTaskDelay(pdMS_TO_TICKS(40));
        err=audio_output_set_locked(false);
    }
    atomic_store(&s_prompt_guard_ms,esp_timer_get_time()/1000+1000);
    xSemaphoreGive(s_audio_output_mutex);
    return err;
}
uint32_t starter_media_recognition_playback_epoch(void)
{ return starter_recognition_player_epoch(&s_recognition_player); }
void starter_media_cancel_recognition_playback(void)
{ starter_recognition_player_cancel(&s_recognition_player); }
esp_err_t starter_media_play_recognition_pcm16k(const int16_t *pcm, size_t samples,
                                               uint32_t epoch)
{
    if(!atomic_load(&s_ready) || s_audio_output_mutex==NULL || s_audio_adapter==NULL)
        return ESP_ERR_INVALID_STATE;
    const starter_recognition_output_t output={.begin=recognition_output_begin,
        .write=recognition_output_write,.end=recognition_output_end};
    int err=starter_recognition_player_play(&s_recognition_player,&output,pcm,samples,epoch);
    return err<0?ESP_ERR_INVALID_STATE:err;
}

esp_err_t starter_media_play_pcm8k_at_epoch(const int16_t *pcm, size_t sample_count,
                                           uint32_t cancel_sequence)
{
    if (pcm == NULL || sample_count == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!atomic_load_explicit(&s_ready, memory_order_acquire) ||
        s_audio_adapter == NULL ||
        !s_audio_adapter->ready(s_audio_adapter->context) ||
        s_audio_output_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (starter_recognition_player_busy(&s_recognition_player) ||
        atomic_load_explicit(&s_active, memory_order_acquire) ||
        atomic_load_explicit(&s_speaker_muted, memory_order_acquire) ||
        cancel_sequence != atomic_load_explicit(&s_pcm8k_cancel_sequence,
                                                 memory_order_acquire)) {
        xSemaphoreGive(s_audio_output_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    atomic_store(&s_prompt_active, true);
    esp_err_t err = audio_output_set_locked(true);
    int16_t previous = pcm[0];
    size_t offset = 0;
    while (err == ESP_OK && offset < sample_count) {
        size_t chunk_samples = sample_count - offset;
        if (chunk_samples > AUDIO_RX_BYTES) {
            chunk_samples = AUDIO_RX_BYTES;
        }
        for (size_t i = 0; i < chunk_samples; ++i) {
            int16_t current = pcm[offset + i];
            int16_t midpoint = (int16_t)(((int32_t)previous + current) / 2);
            size_t output_index = i * AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT;
            s_play_stereo[output_index] = midpoint;
            s_play_stereo[output_index + 1U] = midpoint;
            s_play_stereo[output_index + 2U] = current;
            s_play_stereo[output_index + 3U] = current;
            previous = current;
        }
        size_t bytes = chunk_samples * AUDIO_PLAYBACK_I2S_VALUES_PER_INPUT *
                       sizeof(int16_t);
        size_t frames = bytes /
            ((size_t)s_board_audio_format.playback_channels * sizeof(int16_t));
        size_t written = 0U;
        if (s_audio_adapter->write_pcm(s_audio_adapter->context, s_play_stereo,
                                       frames, &written) != ESP_OK ||
            written != bytes) {
            err = ESP_FAIL;
        }
        offset += chunk_samples;
        if ((uint32_t)atomic_load_explicit(&s_pcm8k_cancel_sequence,
                                           memory_order_acquire) !=
            cancel_sequence) {
            /* 至多等待一个 PCM 块，实时通话随后可获得 I2S 输出锁。 */
            err = ESP_ERR_INVALID_STATE;
            ESP_LOGI(TAG, "PCM8k prompt interrupted for realtime media");
            break;
        }
    }
    if (err == ESP_OK) {
        /* 等待最后一小段 DMA 数据移出，避免关闭功放时切掉尾音。 */
        vTaskDelay(pdMS_TO_TICKS(40));
    }
    atomic_store(&s_prompt_guard_ms, esp_timer_get_time()/1000+1000);
    atomic_store(&s_prompt_active, false);
    esp_err_t disable_err = audio_output_set_locked(false);
    xSemaphoreGive(s_audio_output_mutex);
    if (err == ESP_OK) {
        err = disable_err;
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG,
                 "verification prompt played samples=%u rate=%u",
                 (unsigned)sample_count,
                 AUDIO_TRANSPORT_SAMPLE_RATE_HZ);
    }
    return err;
}

esp_err_t starter_media_start(starter_tirtc_mode_t mode, uint32_t generation)
{
    if (!atomic_load_explicit(&s_ready, memory_order_acquire) ||
        generation == 0U ||
        (mode != STARTER_TIRTC_H5 && mode != STARTER_TIRTC_AI &&
         mode != STARTER_TIRTC_VOIP && mode != STARTER_TIRTC_CALL &&
         mode != STARTER_TIRTC_ROOM)) {
        return ESP_ERR_INVALID_STATE;
    }
    starter_media_cancel_recognition_playback();
    int64_t recognition_deadline=esp_timer_get_time()+500000;
    while(starter_recognition_player_busy(&s_recognition_player)) {
        if(esp_timer_get_time()>=recognition_deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    xSemaphoreTake(s_preroll_mutex, portMAX_DELAY);
    bool preroll_ok = true;
    if (mode == STARTER_TIRTC_AI && s_expected_wake_token != 0) {
        preroll_ok = !atomic_load(&s_microphone_muted) &&
            starter_preroll_bind(&s_preroll, s_expected_wake_token, generation,
                                 esp_timer_get_time() / 1000);
    } else {
        starter_preroll_clear(&s_preroll);
        s_expected_wake_token = 0;
    }
    xSemaphoreGive(s_preroll_mutex);
    if (!preroll_ok) return ESP_ERR_INVALID_STATE;
    if (mode == STARTER_TIRTC_AI) {
        ESP_LOGI(TAG, "AI audio admitted generation=%lu", (unsigned long)generation);
    }
    /* 铃声/验证码提示音是可中断的；实时通话不能因其占用 I2S 而启动失败。 */
    starter_media_cancel_pcm8k_playback();
    drain_audio_rx_ready_queue();
    starter_ai_playout_reset(mode == STARTER_TIRTC_AI ? generation : 0U);
    atomic_store_explicit(&s_audio_sent, 0, memory_order_release);
    atomic_store_explicit(&s_video_sent, 0, memory_order_release);
    atomic_store_explicit(&s_audio_received, 0, memory_order_release);
    atomic_store(&s_audio_rx_last_ms, 0);
    atomic_store_explicit(&s_audio_dropped, 0, memory_order_release);
    atomic_store_explicit(&s_audio_rx_overflow, 0, memory_order_release);
    atomic_store(&s_audio_rx_burst_window, 0);
    atomic_store(&s_audio_rx_burst_max, 0);
    atomic_store(&s_audio_rx_queue_peak, 0);
    atomic_store(&s_audio_decode_max_us, 0);
    atomic_store(&s_audio_lock_max_us, 0);
    atomic_store(&s_audio_write_max_us, 0);
    atomic_store(&s_audio_pcm_last_samples, 0);
    atomic_store(&s_audio_encode_max_us, 0);
    atomic_store(&s_audio_encode_avg_us, 0);
    atomic_store(&s_audio_decode_avg_us, 0);
    atomic_store(&s_audio_lock_avg_us, 0);
    atomic_store(&s_audio_write_avg_us, 0);
    atomic_store_explicit(&s_audio_decoded, 0, memory_order_release);
    atomic_store_explicit(&s_audio_played, 0, memory_order_release);
    atomic_store_explicit(&s_audio_decode_failed, 0, memory_order_release);
    atomic_store_explicit(&s_audio_playback_blocked, 0, memory_order_release);
    atomic_store_explicit(&s_audio_write_failed, 0, memory_order_release);
    atomic_store_explicit(&s_aec_processed, 0, memory_order_release);
    atomic_store_explicit(&s_aec_errors, 0, memory_order_release);
    atomic_store_explicit(&s_aec_mic_clipped, 0, memory_order_release);
    atomic_store_explicit(&s_aec_reference_clipped, 0, memory_order_release);
    atomic_store_explicit(&s_aec_max_process_us, 0, memory_order_release);
    atomic_store_explicit(&s_aec_deadline_misses, 0, memory_order_release);
#if CONFIG_STARTER_AQUARIUM
    atomic_store(&s_call_loud[0],0);atomic_store(&s_call_loud[1],0);
#endif
    atomic_store_explicit(&s_jpeg_max_encode_us, 0, memory_order_release);
    atomic_store_explicit(&s_jpeg_deadline_misses, 0, memory_order_release);
    atomic_store_explicit(&s_mode, mode, memory_order_release);
    atomic_store_explicit(&s_uplink_enabled, mode != STARTER_TIRTC_ROOM,
                          memory_order_release);
    atomic_store_explicit(&s_generation, generation, memory_order_release);
    atomic_store_explicit(&s_video_refresh_requested, video_enabled_for_mode(mode),
                          memory_order_release);
    if (xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGE(TAG, "media start output lock timeout mode=%d generation=%lu",
                 (int)mode, (unsigned long)generation);
        atomic_store_explicit(&s_active, false, memory_order_release);
        atomic_store_explicit(&s_generation, 0, memory_order_release);
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = audio_output_set_locked(
        !atomic_load_explicit(&s_speaker_muted, memory_order_acquire));
    audio_playback_timing_reset(true);
    xSemaphoreGive(s_audio_output_mutex);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "media start output enable failed mode=%d generation=%lu err=%s",
                 (int)mode, (unsigned long)generation, esp_err_to_name(err));
        atomic_store_explicit(&s_active, false, memory_order_release);
        atomic_store_explicit(&s_generation, 0, memory_order_release);
        drain_audio_rx_ready_queue();
        return err;
    }
    /* Publish admission only after output and drain accounting are ready. */
    atomic_store_explicit(&s_active, true, memory_order_release);
    ESP_LOGI(TAG,
             "media session started mode=%d generation=%lu video=%s",
             (int)mode,
             (unsigned long)generation,
             video_enabled_for_mode(mode) ? "mjpeg" : "disabled");
    return ESP_OK;
}

static esp_err_t stop_media(uint32_t preserve_token)
{
    if (preserve_token == 0) atomic_fetch_add(&s_capture_epoch, 1);
    starter_media_cancel_pcm8k_playback();
    atomic_store_explicit(&s_active, false, memory_order_release);
    atomic_store_explicit(&s_uplink_enabled, false, memory_order_release);
    atomic_store_explicit(&s_generation, 0, memory_order_release);
    bool preserved = preserve_token == 0;
    if (s_preroll_mutex != NULL) {
        xSemaphoreTake(s_preroll_mutex, portMAX_DELAY);
        preserved = preserve_token == 0 ||
                    (!atomic_load(&s_microphone_muted) &&
                     starter_preroll_valid(&s_preroll, preserve_token, esp_timer_get_time() / 1000));
        if (preserve_token == 0 || !preserved) starter_preroll_clear(&s_preroll);
        s_expected_wake_token = preserved ? preserve_token : 0;
        xSemaphoreGive(s_preroll_mutex);
    }
    drain_audio_rx_ready_queue();
    if (s_audio_output_mutex != NULL &&
        xSemaphoreTake(s_audio_output_mutex, pdMS_TO_TICKS(600)) == pdTRUE) {
        (void)audio_output_set_locked(false);
        audio_playback_timing_reset(false);
        xSemaphoreGive(s_audio_output_mutex);
    }
    return preserved ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void starter_media_stop(void) { (void)stop_media(0); }
void starter_media_set_uplink_enabled(bool enabled)
{
    bool previous = atomic_exchange_explicit(&s_uplink_enabled, enabled,
                                             memory_order_acq_rel);
    if (previous != enabled) atomic_fetch_add(&s_mute_epoch, 1);
}
void starter_media_set_room_pressed(bool pressed)
{
    /* This gate is independent of AI/call/H5, including during owner changes. */
    bool previous = atomic_exchange_explicit(&s_room_pressed, pressed,
                                             memory_order_acq_rel);
    /* Invalidate queued and partially captured PCM across PTT release/repress.
     * Existing pre/post-encode epoch checks also reject a worker-held frame. */
    if (previous != pressed) atomic_fetch_add(&s_mute_epoch, 1);
}
esp_err_t starter_media_stop_for_ai(uint32_t token) { return stop_media(token); }

void starter_media_request_key_frame(uint32_t generation)
{
    if (starter_media_camera_available() && generation != 0U &&
        generation == atomic_load_explicit(&s_generation, memory_order_acquire)) {
        atomic_store_explicit(&s_video_refresh_requested, true,
                              memory_order_release);
    }
}

static void audio_rx_record_arrival(void)
{
    /* One atomic word holds a 10ms time bucket and its saturating count.
     * No logging, payload inspection or blocking work in the SDK callback. */
    uint32_t bucket = ((uint32_t)(esp_timer_get_time() / 10000) & 0x00ffffffU) << 8;
    uint_fast32_t old = atomic_load_explicit(&s_audio_rx_burst_window, memory_order_relaxed);
    uint_fast32_t next;
    do {
        uint32_t count = (old & 0xffffff00U) == bucket ? (old & 0xffU) : 0U;
        next = bucket | (count < 255U ? count + 1U : 255U);
    } while (!atomic_compare_exchange_weak_explicit(&s_audio_rx_burst_window,
                                                    &old, next,
                                                    memory_order_relaxed,
                                                    memory_order_relaxed));
    update_max_counter(&s_audio_rx_burst_max, next & 0xffU);
}

void starter_media_submit_audio(starter_tirtc_mode_t mode,
                                uint32_t generation,
                                const starter_tirtc_frame_t *frame,
                                const void *data)
{
    if (s_audio_rx_ready_queue == NULL || s_audio_rx_free_queue == NULL ||
        s_audio_rx_pool == NULL || frame == NULL || data == NULL ||
        frame->length == 0U || frame->length > AUDIO_RX_BYTES ||
        !same_session(mode, generation)) {
        atomic_fetch_add_explicit(&s_audio_dropped, 1, memory_order_relaxed);
        return;
    }
    uint8_t slot = 0;
    audio_rx_record_arrival();
    bool acquired = false;
    if (mode == STARTER_TIRTC_AI) {
        /* AI owns the full pool. The free queue is already an atomic capacity
         * reservation; competing callbacks must not cause a false overflow. */
        acquired = xQueueReceive(s_audio_rx_free_queue, &slot, 0) == pdTRUE;
        if (acquired) atomic_fetch_add(&s_audio_playback_pending, 1);
    } else {
        /* Reserve before taking a free slot. Checking free-queue depth alone races
         * another callback and can exceed the live budget. Pending includes ingress
         * reservations, queued items and the sink-held slot. Two bounded attempts;
         * no lock, wait or unbounded CAS loop in the SDK callback. */
        for (unsigned attempt = 0; attempt < 2U && !acquired; ++attempt) {
            unsigned pending = atomic_load(&s_audio_playback_pending);
            if (pending < AUDIO_RX_LIVE_QUEUE_DEPTH) {
                if (!atomic_compare_exchange_strong(&s_audio_playback_pending,
                                                      &pending, pending + 1U))
                    continue;
                if (xQueueReceive(s_audio_rx_free_queue, &slot, 0) == pdTRUE) {
                    acquired = true;
                    break;
                }
                atomic_fetch_sub(&s_audio_playback_pending, 1);
            }
            if (xiaotai_media_overflow(false) ==
                    XIAOTAI_QUEUE_REPLACE_OLDEST &&
                xQueueReceive(s_audio_rx_ready_queue, &slot, 0) == pdTRUE) {
                /* Atomic queue receive transfers the old pending reservation.
                 * A worker-held slot is never present in this queue. */
                starter_ai_playout_retire(s_audio_rx_pool[slot].generation,
                                          s_audio_rx_pool[slot].pcm_samples);
                atomic_fetch_add(&s_audio_rx_overflow, 1);
                atomic_fetch_add(&s_audio_dropped, 1);
                acquired = true;
            }
        }
    }
    if (!acquired || slot >= AUDIO_RX_QUEUE_DEPTH) {
        atomic_fetch_add(&s_audio_rx_overflow, 1);
        atomic_fetch_add(&s_audio_dropped, 1);
        return;
    }
    audio_rx_item_t *item = &s_audio_rx_pool[slot];
    *item = (audio_rx_item_t) {
        .mode = mode,
        .generation = generation,
        .frame = *frame,
        .received_at_ms = (uint32_t)(esp_timer_get_time() / 1000),
    };
    memcpy(item->payload, data, frame->length);
    if (mode == STARTER_TIRTC_AI) {
        item->pcm_samples = starter_ai_playout_admit(generation, data, frame->length);
        if (item->pcm_samples == 0U) {
            atomic_fetch_sub(&s_audio_playback_pending, 1);
            atomic_fetch_add(&s_audio_dropped, 1);
            memset(item, 0, sizeof(*item));
            (void)xQueueSend(s_audio_rx_free_queue, &slot, 0);
            return;
        }
    }
    /* Admission already owns a pending reservation before publication. */
    if (xQueueSend(s_audio_rx_ready_queue, &slot, 0) == pdTRUE) {
#if CONFIG_STARTER_AUDIO_PACKET_TRACE
        /* Use callback-owned bytes: the sink may already have recycled item. */
        if (mode == STARTER_TIRTC_AI) starter_audio_trace_record(AUDIO_TRACE_ENQUEUE,
            generation, frame->timestamp_ms, frame->length, frame->media,
            frame->flags, frame->stream_id, data, (uint32_t)(esp_timer_get_time()/1000), 0);
#endif
        atomic_store(&s_audio_rx_last_ms, (uint32_t)(esp_timer_get_time() / 1000));
        update_max_counter(&s_audio_rx_queue_peak,
                           uxQueueMessagesWaiting(s_audio_rx_ready_queue));
        atomic_fetch_add_explicit(&s_audio_received, 1, memory_order_relaxed);
    } else {
        atomic_fetch_sub(&s_audio_playback_pending, 1);
        starter_ai_playout_retire(item->generation, item->pcm_samples);
        memset(item, 0, sizeof(*item));
        atomic_fetch_add_explicit(&s_audio_rx_overflow, 1, memory_order_relaxed);
        (void)xQueueSend(s_audio_rx_free_queue, &slot, 0);
        atomic_fetch_add_explicit(&s_audio_dropped, 1, memory_order_relaxed);
    }
}

starter_media_status_t starter_media_status(void)
{
    starter_ai_playout_status_t playout = starter_ai_playout_status();
    /* Read ownership before the tail snapshot. Otherwise the final writer
     * could publish a new DMA tail and release its slot between these reads,
     * producing a false-empty combination of two different instants. */
    uint32_t pending = (uint32_t)atomic_load(&s_audio_playback_pending);
    bool playing = atomic_load(&s_audio_playback_active);
    uint32_t pcm_ms, dma_ms;
    audio_playback_timing(&pcm_ms, &dma_ms);
    return (starter_media_status_t) {
        .audio_playback_pending = pending,
        .audio_playback_active = playing || dma_ms > 0,
        .audio_rx_last_ms = (uint32_t)atomic_load(&s_audio_rx_last_ms),
        .audio_playback_pcm_ms = pcm_ms,
        .audio_playback_dma_ms = dma_ms,
        .active = atomic_load_explicit(&s_active, memory_order_acquire),
        .mode = (starter_tirtc_mode_t)atomic_load_explicit(&s_mode,
                                                            memory_order_acquire),
        .generation = (uint32_t)atomic_load_explicit(&s_generation,
                                                      memory_order_acquire),
        .audio_sent = (uint32_t)atomic_load_explicit(&s_audio_sent,
                                                      memory_order_acquire),
        .video_sent = (uint32_t)atomic_load_explicit(&s_video_sent,
                                                      memory_order_acquire),
        .audio_received = (uint32_t)atomic_load_explicit(&s_audio_received,
                                                          memory_order_acquire),
        .audio_dropped = (uint32_t)atomic_load_explicit(&s_audio_dropped,
                                                         memory_order_acquire),
        .audio_rx_overflow = (uint32_t)atomic_load(&s_audio_rx_overflow),
        .audio_rx_prefill_waits = playout.waits,
        .audio_rx_rebuffers = playout.underruns,
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
        .call_dma_gap_count = atomic_load(&s_call_dma_gap_count),
        .call_dma_gap_us = atomic_load(&s_call_dma_gap_us),
#endif
        .audio_rx_prefill_target_ms = playout.target_ms,
        .audio_rx_buffered_ms = playout.queued_samples / 16U,
        .audio_rx_timeout_releases = playout.timeout_releases,
        .audio_pause_ms = playout.pause_ms,
        .audio_pause_count = playout.pause_count,
        .audio_pause_max_ms = playout.pause_max_ms,
        .audio_rx_queue_capacity =
            atomic_load_explicit(&s_mode, memory_order_acquire) == STARTER_TIRTC_AI
                ? AUDIO_RX_QUEUE_DEPTH : AUDIO_RX_LIVE_QUEUE_DEPTH,
        .audio_rx_burst_max = (uint32_t)atomic_load(&s_audio_rx_burst_max),
        .audio_rx_queue_peak = (uint32_t)atomic_load(&s_audio_rx_queue_peak),
        .audio_decode_max_us = (uint32_t)atomic_load(&s_audio_decode_max_us),
        .audio_lock_max_us = (uint32_t)atomic_load(&s_audio_lock_max_us),
        .audio_write_max_us = (uint32_t)atomic_load(&s_audio_write_max_us),
        .audio_pcm_last_samples = (uint32_t)atomic_load(&s_audio_pcm_last_samples),
        .audio_encode_max_us = (uint32_t)atomic_load(&s_audio_encode_max_us),
        .audio_encode_avg_us = (uint32_t)atomic_load(&s_audio_encode_avg_us),
        .audio_decode_avg_us = (uint32_t)atomic_load(&s_audio_decode_avg_us),
        .audio_lock_avg_us = (uint32_t)atomic_load(&s_audio_lock_avg_us),
        .audio_write_avg_us = (uint32_t)atomic_load(&s_audio_write_avg_us),
        .audio_decoded = (uint32_t)atomic_load_explicit(&s_audio_decoded,
                                                         memory_order_acquire),
        .audio_played = (uint32_t)atomic_load_explicit(&s_audio_played,
                                                        memory_order_acquire),
        .audio_decode_failed = (uint32_t)atomic_load_explicit(
            &s_audio_decode_failed, memory_order_acquire),
        .audio_playback_blocked = (uint32_t)atomic_load_explicit(
            &s_audio_playback_blocked, memory_order_acquire),
        .audio_write_failed = (uint32_t)atomic_load_explicit(
            &s_audio_write_failed, memory_order_acquire),
        .aec_processed = (uint32_t)atomic_load_explicit(&s_aec_processed,
                                                         memory_order_acquire),
        .aec_errors = (uint32_t)atomic_load_explicit(&s_aec_errors,
                                                      memory_order_acquire),
        .aec_mic_clipped = (uint32_t)atomic_load_explicit(&s_aec_mic_clipped,
                                                           memory_order_acquire),
        .aec_reference_clipped = (uint32_t)atomic_load_explicit(
            &s_aec_reference_clipped, memory_order_acquire),
        .aec_max_process_us = (uint32_t)atomic_load_explicit(
            &s_aec_max_process_us, memory_order_acquire),
        .aec_deadline_misses = (uint32_t)atomic_load_explicit(
            &s_aec_deadline_misses, memory_order_acquire),
        .jpeg_max_encode_us = (uint32_t)atomic_load_explicit(
            &s_jpeg_max_encode_us, memory_order_acquire),
        .jpeg_deadline_misses = (uint32_t)atomic_load_explicit(
            &s_jpeg_deadline_misses, memory_order_acquire),
        .audio_activity_level = atomic_load_explicit(
            &s_audio_activity_level, memory_order_acquire),
        .voice_active = atomic_load_explicit(&s_voice_active,
                                              memory_order_acquire),
        .speaker_volume = atomic_load_explicit(&s_speaker_volume,
                                                memory_order_acquire),
        .speaker_muted = atomic_load_explicit(&s_speaker_muted,
                                               memory_order_acquire),
        .microphone_sensitivity = atomic_load_explicit(&s_microphone_sensitivity, memory_order_acquire),
        .microphone_muted = atomic_load_explicit(&s_microphone_muted,
                                                  memory_order_acquire),
        .uplink_enabled = uplink_allowed((starter_tirtc_mode_t)atomic_load(&s_mode)),
    };
}

void starter_media_playback_waveform(starter_playback_waveform_t *out)
{
    if (out == NULL) return;
    bool enabled = atomic_load_explicit(&s_active, memory_order_acquire) &&
        atomic_load_explicit(&s_mode, memory_order_acquire) == STARTER_TIRTC_AI &&
        !atomic_load_explicit(&s_speaker_muted, memory_order_acquire) &&
        atomic_load_explicit(&s_speaker_volume, memory_order_acquire) != 0U;
    starter_playback_scope_read(&s_playback_scope,
        (uint32_t)(esp_timer_get_time() / 1000),
        (uint32_t)atomic_load_explicit(&s_generation, memory_order_acquire),
        enabled, out);
}

void starter_media_set_face_animation_enabled(bool enabled)
{
    atomic_store_explicit(&s_playback_scope.disabled, !enabled, memory_order_relaxed);
}

bool starter_media_face_animation_enabled(void)
{
    return !atomic_load_explicit(&s_playback_scope.disabled, memory_order_relaxed);
}
