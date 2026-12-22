#include "xiaotai_start209.h"
#include "xiaotai_build_identity.h"
#include "br28_observe.h"
#include "xiaotai_audio.h"
#include "xiaotai_uplink_coarse143.h"
#include "xiaotai_page_diag.h"
#include "xiaotai_session_diag.h"
#include "xiaotai_uplink_pause_diag.h"
#include "xiaotai_prompt_assets.h"
#include "starter_audio_resampler.h"
#include "xiaotai_audio_agc.h"
#include "xiaotai_audio_ns.h"
#include "xiaotai_byle_playout.h"
#include "xiaotai_audio_pause.h"
#include "xiaotai_audio_policy.h"
#include "board_audio.h"

#include <common/bk_err.h>
#include "xiaotai_log.h"
#include "xiaotai_diag_log.h"
#include "xiaotai_mem_diag.h"
#include "xiaotai_handoff202.h"
#include "xiaotai_audio_blackbox.h"
/* The board adapter owns ansA and the internal DAC reference. */
#include <modules/g711.h>
#include <modules/opus.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdatomic.h>
#include <string.h>

#define XIAOTAI_MEDIA_PROFILE 1
#include "../../../common/include/xiaotai_media_policy.h"

#if XIAOTAI_SESSION_DIAG
/* os/mem.h loads byle_compat.h: override only after all compat includes. */
#undef psram_malloc
#undef psram_free
#define psram_malloc xsd_audio_malloc
#define psram_free xsd_audio_free
#endif

#define TAG "xiaotai_audio"

#define AUDIO_RING_FRAMES XIAOTAI_LIVE_RX_SLOTS
#define AUDIO_MAX_FRAME_SAMPLES XIAOTAI_AUDIO_OPUS_FRAME_SAMPLES
#define AUDIO_ALAW_FRAME_BYTES XIAOTAI_AUDIO_ALAW_FRAME_SAMPLES
#define AUDIO_RING_BYTES (AUDIO_RING_FRAMES * AUDIO_ALAW_FRAME_BYTES)
#define AUDIO_TASK_PRIORITY 5
#define AUDIO_TASK_STACK 4096
/* Leave room for the Opus SILK encoder and the CELT transform on task stacks. */
#define OPUS_CAPTURE_TASK_STACK (40U * 1024U)
#define OPUS_PLAYBACK_TASK_STACK (16U * 1024U)
/* BR28 remaps the whole [stack base, page-aligned SP] window on every switch-in,
 * so a task's reserved stack is also its transient free-physical-page demand.
 * Build 40 measured the AI session low-water pool at 35712..39808 bytes and
 * asserted on a 38016-byte request for this task's 40 KiB stack. Keep the
 * window inside that floor with room for the switch that follows it. */
#define BYLE_AI_SESSION_PHYSICAL_FLOOR_BYTES (40U * 1024U)
#define BYLE_STACK_REMAP_GUARD_BYTES (8U * 1024U)
#if OPUS_PLAYBACK_TASK_STACK + BYLE_STACK_REMAP_GUARD_BYTES > \
    BYLE_AI_SESSION_PHYSICAL_FLOOR_BYTES
#error "Opus playback stack exceeds the BR28 physical-page floor measured in build 40"
#endif
#define AUDIO_TASK_STOP_TIMEOUT_MS 1000U
#define OPUS_SAMPLE_RATE_HZ 16000U
#define OPUS_FRAME_SAMPLES XIAOTAI_AUDIO_OPUS_FRAME_SAMPLES
#define OPUS_BITRATE_BPS 16000
#define OPUS_MAX_PACKET_BYTES 512U
/* Retain AI TTS bursts; the playout gate separately bounds startup delay. */
#define OPUS_PACKET_SLOTS XIAOTAI_AI_PACKET_CAPACITY
#define OPUS_MAX_DECODE_SAMPLES 960U
#define ALAW_CAPTURE_TASK_STACK (8U * 1024U)
#define UPLINK_LEVEL_LOG_INTERVAL_FRAMES 250U
#define AI_NS_SUPPRESSION_DB (-25)

static const xiaotai_board_audio_adapter_t *s_board_audio;
static beken_thread_t s_capture_thread;
static beken_thread_t s_play_thread;
static beken_semaphore_t s_capture_stopped;
static beken_semaphore_t s_play_stopped;
static bool s_capture_joined;
static bool s_play_joined;
static beken_mutex_t s_ring_mutex;
static bool s_ring_mutex_ready;
static atomic_bool s_capture_run;
static atomic_bool s_play_run;
static atomic_bool s_running;
static atomic_bool s_playback_in_progress;
static atomic_bool s_pcm_sink_fault;
static atomic_uint s_last_downlink_ms;
static atomic_uint s_playback_tail_ms;
static atomic_uint s_opus_received_frames;
/* Diagnostic counters only, protected by the existing ring mutex. */
static uint32_t s_alaw_received_packets;
static size_t s_alaw_queue_peak_bytes;
static uint32_t s_audio_diag_epoch;
static atomic_uint s_first_diag_state;
static struct {
    uint32_t epoch, at_ms, heap_free, heap_min, physical_free;
} s_first_diag;
static atomic_uint s_admission_busy;
static atomic_uint s_playback_pcm_ms;
static atomic_uint s_playback_columns;
static atomic_uint s_playback_columns_at_ms;
static atomic_uint s_last_opus_rx_ms;
static atomic_bool s_prompt_run;
static atomic_bool s_prompt_active;
static atomic_uint s_volume = 7U;
static atomic_bool s_speaker_muted;
static atomic_bool s_microphone_muted;
static atomic_bool s_uplink_enabled = true;
static atomic_uint s_uplink_epoch;

/* Seven short-time amplitude slices drive the compact dot mouth. This is a
 * display hint only; the audio worker never waits for the UI. */
static uint32_t playback_columns_pack(const int16_t *pcm, size_t samples)
{
    if (pcm == NULL || samples == 0U) return 0U;
    static const uint16_t thresholds[7] = {
        160U, 320U, 640U, 1200U, 2400U, 4800U, 9600U,
    };
    uint32_t packed = 0U;
    for (size_t column = 0U; column < 7U; ++column) {
        size_t begin = column * samples / 7U;
        size_t end = (column + 1U) * samples / 7U;
        uint32_t peak = 0U;
        for (size_t i = begin; i < end; i += 2U) {
            int32_t value = pcm[i];
            uint32_t magnitude = (uint32_t)(value < 0 ? -value : value);
            if (magnitude > peak) peak = magnitude;
        }
        uint32_t height = 0U;
        while (height < 7U && peak >= thresholds[height]) ++height;
        packed |= height << (column * 4U);
    }
    return packed;
}
static xiaotai_audio_codec_t s_codec = XIAOTAI_AUDIO_CODEC_ALAW_8K;
static size_t s_frame_samples = XIAOTAI_AUDIO_ALAW_FRAME_SAMPLES;
static xiaotai_audio_agc_t s_uplink_agc;
static xiaotai_audio_ns_t s_uplink_ns;
/* Wire formats are independent of the board clock. Only set between workers. */
static uint32_t s_pcm_rate_hz = 8000U;
static bool s_wechat_ansa;
#ifdef XIAOTAI_WECHAT_ANS
#if !defined(XIAOTAI_AEC194) || !defined(XIAOTAI_195D2) || defined(XIAOTAI_195D2_COMPARE)
#error WeChat requires the fixed ansA profile
#endif
int x195_is_wechat(void) { return s_wechat_ansa; }
#ifdef XIAOTAI_WX196
#ifdef XIAOTAI_PACE206
extern unsigned x196_paced(void);
#define PACED_CAPTURE() (s_wechat_ansa || x196_paced())
#else
#define PACED_CAPTURE() s_wechat_ansa
#endif
extern unsigned x196_prepare(unsigned read,unsigned ready);
extern void x196_sent(unsigned enter,unsigned done,unsigned stamp,int rc);
extern void x196_stop(void);
extern void x196_net(unsigned at,unsigned gen,const unsigned *values,unsigned pending_drop);
#endif
#endif
static xiaotai_audio_codec_t s_uplink_codec;
static starter_audio_resampler_16k_to_8k_t s_uplink_resampler;
static OpusEncoder *s_opus_encoder;
static OpusDecoder *s_opus_decoder;
static beken_thread_t s_prompt_thread;
static beken_semaphore_t s_prompt_stopped;
static bool s_prompt_sync_ready;
/* Built-in clips have firmware lifetime. Dynamic verification clips keep
 * their existing ownership and never alias this source. */
static const int16_t *s_prompt_pcm;
static xiaotai_pcm_clip_t *s_prompt_clip;
static size_t s_prompt_samples;
static unsigned s_prompt_repeats;
static atomic_int s_prompt_result;
static atomic_uint s_prompt_generation;
static atomic_int s_call_ring_kind;
static atomic_uint s_call_ring_started_ms;
static unsigned s_ring_prompt_generation;
/* Serialize prompt creation and media device transitions on SMP. Workers never
 * take this lock, so cancellation can wait for their completion safely. */
static atomic_flag s_audio_control_lock = ATOMIC_FLAG_INIT;

static bool audio_control_enter(bool wait)
{
    uint32_t start=rtos_get_time();
    for (;;) {
        if (!atomic_flag_test_and_set_explicit(&s_audio_control_lock,
                                               memory_order_acquire)) return true;
        if (!wait || (uint32_t)(rtos_get_time()-start)>=AUDIO_TASK_STOP_TIMEOUT_MS) return false;
        rtos_delay_milliseconds(1);
    }
}

static void audio_control_leave(void)
{
    atomic_flag_clear_explicit(&s_audio_control_lock, memory_order_release);
}

static xiaotai_audio_uplink_fn s_uplink;
static void *s_uplink_context;
#if XIAOTAI_UPLINK_PAUSE_DIAG
static xup_diag_t s_uplink_pause;
#endif

static uint8_t s_alaw_ring[AUDIO_RING_BYTES];
/* ACE86S stores arrival times in internal RAM, one per A-law frame. */
static uint32_t s_alaw_arrival_ms[AUDIO_RING_FRAMES];
static uint8_t *s_opus_ring;
static uint16_t s_opus_lengths[OPUS_PACKET_SLOTS];
static uint16_t s_opus_samples[OPUS_PACKET_SLOTS];
static uint32_t s_opus_queued_samples;
static xiaotai_audio_buffer_t s_ai_buffer;
static bool s_ai_buffer_ended;
static size_t s_opus_head;
static size_t s_opus_count;
static size_t s_opus_queue_peak;
static size_t s_ring_head;
static size_t s_ring_count;
static uint32_t s_dropped_bytes;
static uint32_t s_drop_reported_bytes;
static uint32_t s_uplink_frames;
static uint32_t s_uplink_rejected;
static uint32_t s_uplink_level_frames;
static uint32_t s_uplink_agc_failures;
static uint32_t s_uplink_ns_speech_frames;
static uint32_t s_uplink_ns_noise_frames;
static uint32_t s_uplink_ns_failures;
static atomic_uint s_downlink_frames;

void xiaotai_audio_diag_poll(void)
{
    if (atomic_load_explicit(&s_first_diag_state, memory_order_acquire) == 2U &&
        xiaotai_diag_memory_latch(s_first_diag.epoch, s_first_diag.at_ms,
            s_first_diag.heap_free, s_first_diag.heap_min, s_first_diag.physical_free)) {
        atomic_store_explicit(&s_first_diag_state, 3U, memory_order_release);
    }
}

static void audio_diag_first_packet(uint32_t at_ms)
{
    unsigned waiting = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_first_diag_state,
            &waiting, 1U, memory_order_acquire, memory_order_relaxed)) return;
    s_first_diag.epoch = s_audio_diag_epoch;
    s_first_diag.at_ms = at_ms;
    s_first_diag.heap_free = rtos_get_free_heap_size();
    s_first_diag.heap_min = rtos_get_minimum_free_heap_size();
    s_first_diag.physical_free = byle_get_free_physical_bytes();
    atomic_store_explicit(&s_first_diag_state, 2U, memory_order_release);
}

bool xiaotai_audio_prompts_audible(void)
{
    return atomic_load(&s_volume) != 0U && !atomic_load(&s_speaker_muted);
}

#include "xiaotai_binding_stream.inc"

#ifdef XIAOTAI_204D1
#include "xiaotai_net_prompt.h"
#ifdef XIAOTAI_203D1
#include "xiaotai_wake.h"

/* The control task holds no runtime mutex here. Recheck all audio owners
 * under the same lifecycle lock used for media start and prompt creation. */
int xiaotai_audio_refresh_kws(void)
{
    if (!audio_control_enter(false)) return 1;
    int rc = 1;
    if (!s_running && !atomic_load(&s_prompt_active) && !s_binding_phase_open &&
        !s_binding_producer_refs && !atomic_load(&s_stream_active) &&
        !atomic_load(&s_stream_dac_open) && !xiaotai_board_tone_active() &&
        xiaotai_wake_kws_running()) {
        rc = xiaotai_wake_release_mic();
        /* A partially completed teardown may also need a restore. */
        xiaotai_wake_restore_mic();
    }
    audio_control_leave();
    return rc;
}
#endif

/* Also run before RTC is ready. A verification worker may itself be
 * waiting for a network tone to finish, without holding audio_control. */
void xiaotai_audio_net_watch(void)
{
    if (!audio_control_enter(false)) return;
    if (!s_running && !atomic_load(&s_prompt_active) &&
        !atomic_load(&s_stream_active) && !atomic_load(&s_stream_dac_open))
        xiaotai_board_net_watch(rtos_get_time());
    audio_control_leave();
}

/* The verification producer takes its lease under this same lock BEFORE
 * checking for an in-flight SDK tone. No network prompt can slip in between
 * that check and the first PCM frame. Keep the guard through DAC drain. */
int xiaotai_audio_net_prompt(unsigned kind)
{
    if (!audio_control_enter(false)) return 1;
    int rc = 1;
    if (!s_running && !atomic_load(&s_prompt_active) && !s_binding_producer_refs &&
        !atomic_load(&s_stream_active) && !atomic_load(&s_stream_dac_open) &&
        !atomic_load(&s_speaker_muted) && atomic_load(&s_volume))
        rc = xiaotai_board_net_prompt(kind);
    audio_control_leave();
    return rc;
}
#endif

/* Build 73 diagnostic: the AI session loses roughly 50 KB of page pool per
 * second once playback starts, and by the time an allocation fails the request
 * is tiny. Sampling both media tasks at 200 ms gives the slope and shows which
 * side (decode/write or capture) coincides with each drop. */
void xiaotai_audio_trace_memory(const char *who) {(void)who;}

static bool play_prompt_pcm(size_t *written)
{
    size_t consumed = 0;
    unsigned waited_ms = 0;
    while (consumed < s_prompt_samples && s_prompt_run) {
        size_t samples = s_prompt_samples - consumed;
        const int16_t *pcm;
        if (s_prompt_clip != NULL) {
            pcm = xiaotai_pcm_clip_frame(s_prompt_clip, consumed, &samples);
            if (pcm == NULL || samples == 0U) return false;
        } else {
            pcm = s_prompt_pcm + consumed;
        }
        if (samples > AUDIO_MAX_FRAME_SAMPLES) {
            samples = AUDIO_MAX_FRAME_SAMPLES;
        }
        /* Keep the original 20 ms flash read bound. The DAC owns gain. */
        if (!s_prompt_clip && samples > 160U) samples = 160U;
        int rc = xiaotai_board_prompt_audio_write(pcm, samples);
        if (rc < 0 || (size_t)rc > samples * sizeof(int16_t) ||
            (rc & 1) != 0 || waited_ms >= 500U) {
            BK_LOGE(TAG, "audio prompt DAC write failed rc=%d requested_samples=%u offset=%u waited_ms=%u\n",
                    rc, (unsigned)samples, (unsigned)consumed, waited_ms);
            return false;
        }
        if (rc == 0) {
            rtos_delay_milliseconds(10);
            waited_ms += 10U;
            continue;
        }
        waited_ms = 0;
        consumed += (size_t)rc / sizeof(int16_t);
        *written += (size_t)rc / sizeof(int16_t);
    }
    return s_prompt_run;
}

static void prompt_task(beken_thread_arg_t argument)
{
    (void)argument;
    byle_log_runtime_memory("pcm_prompt_begin");
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_phase("prompt_begin");
#endif
    int result = xiaotai_board_prompt_audio_start(false);
    bool ready = result == BK_OK;
    size_t written = 0U;
    unsigned completed = 0U;
    if (!ready) X202("dac_err", 0, result);
    if (!ready) BK_LOGE(TAG, "audio prompt DAC start failed rc=%d\n", result);

    if (ready) {
        BK_LOGI(TAG, "audio prompt DAC started rate=8000 channels=1 samples=%u repeats=%u\n",
                (unsigned)s_prompt_samples, s_prompt_repeats);
        for (unsigned repeat = 0; repeat < s_prompt_repeats && s_prompt_run; ++repeat) {
            if (!play_prompt_pcm(&written)) {
                result = BK_FAIL;
                break;
            }
            ++completed;
            if (repeat + 1U < s_prompt_repeats) {
                for (unsigned waited = 0; waited < 700U && s_prompt_run; waited += 20U)
                    rtos_delay_milliseconds(20);
            }
        }
    }
    bool cancelled = !atomic_load_explicit(&s_prompt_run, memory_order_acquire);
    xiaotai_board_prompt_audio_stop();
    s_prompt_pcm = NULL;
    xiaotai_pcm_clip_free(s_prompt_clip);
    s_prompt_clip = NULL;
    s_prompt_samples = 0U;
    atomic_store(&s_prompt_result, result);
    atomic_store_explicit(&s_prompt_run, false, memory_order_release);
    s_prompt_thread = NULL;
    rtos_set_semaphore(&s_prompt_stopped);
    BK_LOGI(TAG, "audio prompt DAC stopped rc=%d cancelled=%d repeats=%u written_samples=%u\n",
            result, cancelled, completed, (unsigned)written);
    byle_log_runtime_memory("pcm_prompt_end");
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_phase(NULL);
#endif
    atomic_store_explicit(&s_prompt_active, false, memory_order_release);
    rtos_delete_thread(NULL);
}

bool xiaotai_audio_prompt_result(int *result)
{
    if (result == NULL || atomic_load(&s_prompt_active)) return false;
    *result = atomic_load(&s_prompt_result);
    return true;
}

static void cancel_prompt_locked(void)
{
#ifdef XIAOTAI_204D1
    xiaotai_board_net_stop();
#endif
    if (!atomic_load_explicit(&s_prompt_active, memory_order_acquire)) return;
    atomic_store_explicit(&s_prompt_run, false, memory_order_release);
    if (s_prompt_sync_ready) {
        int rc = rtos_get_semaphore(&s_prompt_stopped,
                                     AUDIO_TASK_STOP_TIMEOUT_MS);
        /* The worker signals before publishing inactive. On SMP, waking from
         * the semaphore alone does not mean that publication is visible yet. */
        for (unsigned waited = 0U; rc == BK_OK &&
             atomic_load_explicit(&s_prompt_active, memory_order_acquire) &&
             waited < AUDIO_TASK_STOP_TIMEOUT_MS; ++waited)
            rtos_delay_milliseconds(1);
    }
}

void xiaotai_audio_cancel_prompt(void)
{
    if (!audio_control_enter(true)) return;
    cancel_prompt_locked();
    audio_control_leave();
}

static int start_prompt_locked(const int16_t *pcm, xiaotai_pcm_clip_t *clip,
                               size_t sample_count, unsigned repeats)
{
    /* 250 ms to 20 seconds is deliberately bounded.  The API contract is
     * 8 kHz mono S16LE, so longer or empty responses are not accepted. */
    if ((pcm == NULL && clip == NULL) || sample_count < 2000U ||
        sample_count > XIAOTAI_PCM_CLIP_MAX_BYTES / sizeof(int16_t)) {
        return BK_ERR_PARAM;
    }
    /* The binding worker can still own the DAC after the grant arrived. */
    if (s_running || s_binding_producer_refs || atomic_load(&s_stream_active) ||
        atomic_load(&s_stream_dac_open) ||
        atomic_load_explicit(&s_prompt_active, memory_order_acquire)) {
        return BK_ERR_BUSY;
    }
#ifdef XIAOTAI_204D1
    xiaotai_board_net_stop();
#endif
    if (!s_prompt_sync_ready) {
        int rc = rtos_init_semaphore(&s_prompt_stopped, 1);
        if (rc != BK_OK) return rc;
        s_prompt_sync_ready = true;
    } else {
        (void)rtos_get_semaphore(&s_prompt_stopped, 0);
    }
    atomic_fetch_add(&s_prompt_generation, 1U);
    s_prompt_pcm = pcm;
    s_prompt_clip = clip;
    s_prompt_samples = sample_count;
    s_prompt_repeats = repeats;
    atomic_store_explicit(&s_prompt_run, true, memory_order_release);
    atomic_store_explicit(&s_prompt_active, true, memory_order_release);
    int rc = rtos_create_psram_thread(&s_prompt_thread, AUDIO_TASK_PRIORITY,
                                      "xiaotai_prompt", prompt_task,
                                      AUDIO_TASK_STACK, NULL);
    if (rc != BK_OK) {
        atomic_store_explicit(&s_prompt_run, false, memory_order_release);
        atomic_store_explicit(&s_prompt_active, false, memory_order_release);
        s_prompt_pcm = NULL;
        s_prompt_clip = NULL;
        s_prompt_samples = 0U;
    }
    return rc;
}

static int start_prompt(const int16_t *pcm, xiaotai_pcm_clip_t *clip,
                        size_t sample_count, unsigned repeats)
{
    if (!audio_control_enter(false)) return BK_ERR_BUSY;
    int rc = start_prompt_locked(pcm, clip, sample_count, repeats);
    audio_control_leave();
    return rc;
}

int xiaotai_audio_announce_verification_clip(xiaotai_pcm_clip_t *clip, size_t sample_count)
{
    return start_prompt(NULL, clip, sample_count, 3U);
}

/* Three descending tones at 8 kHz. Keep the entire clip in flash, just
 * like the ringtones. Silent mode also applies to contact feedback. */
int xiaotai_audio_contact_hint(void)
{
    if (!xiaotai_audio_prompts_audible()) return BK_OK;
#define FOUR(...) __VA_ARGS__, __VA_ARGS__, __VA_ARGS__, __VA_ARGS__
#define SIXTEEN(...) FOUR(FOUR(__VA_ARGS__))
    static const int16_t tone[2400] = {
        FOUR(SIXTEEN(0,2896,4096,2896,0,-2896,-4096,-2896)),
        [800] = FOUR(SIXTEEN(0,2408,3896,3896,2408,0,-2408,-3896,-3896,-2408)),
        [1600] = FOUR(SIXTEEN(0,2048,3547,4096,3547,2048,0,-2048,-3547,-4096,-3547,-2048))
    };
#undef SIXTEEN
#undef FOUR
    return start_prompt(tone, NULL, sizeof(tone) / sizeof(*tone), 1U);
}

int xiaotai_audio_preview_acknowledgement(bool male)
{
    if (s_running || s_speaker_muted || atomic_load(&s_prompt_active))
        return BK_ERR_BUSY;
    const int16_t *source = male ? xiaotai_ack_male : xiaotai_ack_female;
    size_t bytes = male ? sizeof(xiaotai_ack_male) : sizeof(xiaotai_ack_female);
    return start_prompt(source, NULL, bytes / sizeof(*source), 1U);
}

/* Only the control task owns prompt generation; playback reads the atomic view. */
static const int16_t *call_ringtone_pcm(xiaotai_call_ring_t kind, size_t *samples)
{
    if (kind == XIAOTAI_CALL_RING_INCOMING) {
        *samples = sizeof(xiaotai_ring_incoming) / sizeof(int16_t);
        return xiaotai_ring_incoming;
    }
    *samples = sizeof(xiaotai_ring_outgoing) / sizeof(int16_t);
    return xiaotai_ring_outgoing;
}

static void service_call_ringtone_locked(xiaotai_call_ring_t kind)
{
    if (kind < XIAOTAI_CALL_RING_NONE || kind > XIAOTAI_CALL_RING_OUTGOING) return;
    /* Call-active media wins even before the runtime callback is serviced. */
    if (kind == XIAOTAI_CALL_RING_OUTGOING && s_running)
        kind = XIAOTAI_CALL_RING_NONE;
    unsigned volume = atomic_load(&s_volume);
    bool muted = atomic_load(&s_speaker_muted) || volume == 0U;
    bool changed = kind != atomic_load(&s_call_ring_kind);
    bool owns_prompt = s_ring_prompt_generation != 0U &&
                       s_ring_prompt_generation == atomic_load(&s_prompt_generation);
    if (owns_prompt && (changed || kind == XIAOTAI_CALL_RING_NONE || muted || s_running)) {
        cancel_prompt_locked();
        if (!atomic_load_explicit(&s_prompt_active, memory_order_acquire))
            s_ring_prompt_generation = 0U;
    }
    static bool deferred;
    if (changed) {
        deferred = false;
        X202("ring", 0, kind);
        atomic_store(&s_call_ring_started_ms, rtos_get_time());
        atomic_store_explicit(&s_call_ring_kind, kind, memory_order_release);
        BK_LOGI(TAG, "call ringtone %s\n",
                kind == XIAOTAI_CALL_RING_INCOMING ? "incoming" :
                kind == XIAOTAI_CALL_RING_OUTGOING ? "outgoing" : "stopped");
    }
    if (kind == XIAOTAI_CALL_RING_NONE || s_running || muted ||
        atomic_load_explicit(&s_prompt_active, memory_order_acquire)) return;
    size_t samples;
    const int16_t *source = call_ringtone_pcm(kind, &samples);
    /* Leave room for a 12 KiB RTC restore plus a new prompt stack.
     * Advisory only. Retry on maintenance without delaying call signalling. */
    if (byle_get_free_physical_bytes() < 12U * 1024U + AUDIO_TASK_STACK) {
        if (!deferred) X202("ring_low", 0, kind);
        deferred = true;
        return;
    }
    int rc = start_prompt_locked(source, NULL, samples, 1U);
    if (!deferred && rc != BK_OK) X202("ring_err", 0, rc);
    if (rc == BK_OK && (changed || deferred)) X202("ring_ok", 0, kind);
    deferred = rc != BK_OK;
    if (rc == BK_OK) {
        s_ring_prompt_generation = atomic_load(&s_prompt_generation);
    }
}

void xiaotai_audio_service_call_ringtone(xiaotai_call_ring_t kind)
{
    /* A busy handoff is retried by the next control maintenance iteration. */
    if (!audio_control_enter(false)) return;
    service_call_ringtone_locked(kind);
    audio_control_leave();
}

/* Called only by the existing playback task, including gaps in remote audio.
 * Mix before volume/mute and feed the resulting speaker PCM to AEC. */
static void mix_call_ringtone(int16_t *pcm, size_t samples, uint32_t rate)
{
    xiaotai_call_ring_t kind = atomic_load_explicit(&s_call_ring_kind, memory_order_acquire);
    if (kind == XIAOTAI_CALL_RING_NONE) return;
    size_t length;
    const int16_t *ring = call_ringtone_pcm(kind, &length);
    uint32_t elapsed = rtos_get_time() - atomic_load(&s_call_ring_started_ms);
    size_t period = length + 5600U; /* 700 ms between repetitions, at 8 kHz. */
    size_t position = ((uint64_t)elapsed * 8U) % period;
    for (size_t i = 0; i < samples; ++i) {
        size_t index = (position + i * 8000U / rate) % period;
        int32_t value = pcm[i] / 2 + (index < length ? ring[index] / 2 : 0);
        if (value > 32767) value = 32767;
        if (value < -32768) value = -32768;
        pcm[i] = (int16_t)value;
    }
}

/* Functional oldest-arrival clock used by the unchanged playback gate. */
static uint32_t s_opus_rx_ms[OPUS_PACKET_SLOTS];
/* Arrival time drives the local gate. Sender time belongs to the queued
 * packet, including when an old reply drains after the next one starts. */
static uint32_t s_opus_ts[OPUS_PACKET_SLOTS];
static uint8_t s_opus_stream[OPUS_PACKET_SLOTS];
static bool s_opus_boundary[OPUS_PACKET_SLOTS], s_round_boundary;


static void ring_reset(void)
{
    if (!s_ring_mutex_ready) return;
    rtos_lock_mutex(&s_ring_mutex);
    s_ring_head = 0;
    s_ring_count = 0;
    s_opus_head = 0;
    s_opus_count = 0;
    s_opus_queued_samples = 0U;
    s_ai_buffer_ended = false;
    s_round_boundary = true;
    xiaotai_audio_buffer_reset(&s_ai_buffer);
    rtos_unlock_mutex(&s_ring_mutex);
}

void xiaotai_audio_gate_diag_poll(void) {}

static size_t opus_ring_take(uint8_t *output, size_t capacity,
                             xiaotai_audio_pause_t *pause, uint32_t *gap_ms)
{
    if (!s_ring_mutex_ready || rtos_trylock_mutex(&s_ring_mutex) != BK_OK) {
        xbb_take(s_ring_mutex_ready?2U:4U,rtos_get_time(),-1);
        return 0U;
    }
    uint32_t now_ms = rtos_get_time();
    uint32_t tail_ms = atomic_load_explicit(&s_playback_tail_ms, memory_order_acquire);
    bool ready = xiaotai_audio_buffer_ready(&s_ai_buffer, now_ms,
        s_opus_queued_samples / (OPUS_SAMPLE_RATE_HZ / 1000U),
        s_opus_count == 0U ? now_ms : s_opus_rx_ms[s_opus_head],
        tail_ms, s_ai_buffer_ended, s_opus_count == OPUS_PACKET_SLOTS);
    if (!ready || s_opus_count == 0U) {
        xbb_take(s_opus_count==0U?1U:3U,now_ms,(int)s_opus_count);
        rtos_unlock_mutex(&s_ring_mutex);
        return 0U;
    }
    size_t size = s_opus_lengths[s_opus_head];
    if (size > capacity) size = capacity;
    memcpy(output, s_opus_ring + s_opus_head * OPUS_MAX_PACKET_BYTES, size);
    if (s_opus_boundary[s_opus_head]) xiaotai_audio_pause_reset(pause);
    *gap_ms = xiaotai_audio_pause_plan(pause, s_opus_ts[s_opus_head],
        s_opus_stream[s_opus_head], s_opus_samples[s_opus_head], 0U);
    /* Don't play a pause twice when the DAC already ran dry waiting for RX. */
    int32_t idle_ms = (int32_t)(now_ms - tail_ms);
    if (idle_ms > 0)
        *gap_ms = *gap_ms > (uint32_t)idle_ms ? *gap_ms - (uint32_t)idle_ms : 0U;
    s_opus_queued_samples -= s_opus_samples[s_opus_head];
    s_opus_head = (s_opus_head + 1U) % OPUS_PACKET_SLOTS;
    --s_opus_count;
    xbb_take(0,now_ms,(int)s_opus_count);
    /* Dequeue transfers ownership to the decoder, before write_pcm begins. */
    atomic_store_explicit(&s_playback_in_progress, true, memory_order_release);
    rtos_unlock_mutex(&s_ring_mutex);
    return size;
}

#include "xiaotai_wechat_pcm.inc"
_Static_assert(OPUS_MAX_DECODE_SAMPLES >= 328U, "reserve corrected playback frame");

static size_t ring_take(uint8_t *output, size_t size, xiaotai_live_clock_t *clock)
{
    if (!s_ring_mutex_ready || rtos_trylock_mutex(&s_ring_mutex) != BK_OK) {
        xbb_take(s_ring_mutex_ready?2U:4U,rtos_get_time(),-1);
        return 0;
    }
    uint32_t now = rtos_get_time();
    while (s_ring_count != 0U && xiaotai_media_expired(now,
            s_alaw_arrival_ms[s_ring_head / AUDIO_ALAW_FRAME_BYTES], XIAOTAI_LIVE_RX_MS)) {
        s_ring_head = (s_ring_head + 1U) % AUDIO_RING_BYTES;
        --s_ring_count;
        ++s_dropped_bytes;
    }
    unsigned frames = (unsigned)(s_ring_count / AUDIO_ALAW_FRAME_BYTES);
    if (clock) {
        uint32_t stamp = s_alaw_arrival_ms[s_ring_head / AUDIO_ALAW_FRAME_BYTES];
        uint32_t tail = atomic_load_explicit(&s_playback_tail_ms, memory_order_acquire);
        if (!xiaotai_live_ready(clock, now, tail, frames, now - stamp,
                                 s_ring_count == AUDIO_RING_BYTES)) {
            xbb_take(frames ? 3U : 1U, now, (int)frames);
            rtos_unlock_mutex(&s_ring_mutex);
            return 0;
        }
    }
    if (s_ring_count < size) {
        xbb_take(1U,now,(int)frames);
        rtos_unlock_mutex(&s_ring_mutex);
        return 0;
    }
    size_t first = AUDIO_RING_BYTES - s_ring_head;
    if (first > size) first = size;
    memcpy(output, &s_alaw_ring[s_ring_head], first);
    if (first < size) memcpy(output + first, s_alaw_ring, size - first);
    s_ring_head = (s_ring_head + size) % AUDIO_RING_BYTES;
    s_ring_count -= size;
    xbb_take(0,now,(int)(s_ring_count/AUDIO_ALAW_FRAME_BYTES));
    rtos_unlock_mutex(&s_ring_mutex);
    return size;
}

#include "xiaotai_capture142.inc"

static void capture_task(beken_thread_arg_t argument)
{
    (void)argument;
    int16_t pcm[AUDIO_MAX_FRAME_SAMPLES];
    uint8_t alaw[AUDIO_MAX_FRAME_SAMPLES];
    uint8_t opus[OPUS_MAX_PACKET_BYTES];
    int16_t narrow_pcm[AUDIO_ALAW_FRAME_BYTES];

    BK_LOGI(TAG, "capture task started: uplink=%s rate=%u DSP-samples=%u\n",
            s_uplink_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ? "opus" : "alaw",
            s_uplink_codec == XIAOTAI_AUDIO_CODEC_ALAW_8K ? 8000U : 16000U,
            (unsigned)s_frame_samples);
    uc143_capture_start(rtos_get_time());
    while (s_capture_run) {
#ifdef XIAOTAI_GREETING207
        /* Snapshot before reading. The frame crossing the release stays
         * silent even if the gate opens during read/DSP/pacing. */
        bool quiet207=protect207();
#endif
        bool echo_before=capture142_held();
        unsigned capture_epoch = atomic_load(&s_uplink_epoch);
        bool ns_valid = false, ns_speech = false;
        size_t bytes_read = 0U;
        int rc = s_board_audio->read_pcm(s_board_audio->context, pcm,
                                         s_frame_samples,
                                         &bytes_read);
        capture142_poll();
        if (rc != BK_OK ||
            bytes_read != s_frame_samples * sizeof(*pcm)) {
            if (s_capture_run) {
                BK_LOGW(TAG, "microphone read failed rc=%d bytes=%u\n",
                        rc, (unsigned)bytes_read);
                rtos_delay_milliseconds(10);
            }
            continue;
        }
        uint32_t read_ms = rtos_get_time();
        xiaotai_audio_trace_memory("capture");
        pcm142_add(&s_cap142.raw,pcm,s_frame_samples);
        bool muted = atomic_load_explicit(&s_microphone_muted,
                                          memory_order_acquire);
        xiaotai_audio_agc_stats_t agc_stats = {0};
        if (muted) {
            memset(pcm, 0, s_frame_samples * sizeof(*pcm));
        } else {
            if (s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
                bool speech = false;
                if (xiaotai_audio_ns_process(&s_uplink_ns, pcm,
                                             s_frame_samples, &speech)) {
                    ns_valid = true;
                    ns_speech = speech;
                    if (speech) {
                        ++s_uplink_ns_speech_frames;
                    } else {
                        ++s_uplink_ns_noise_frames;
                    }
                } else {
                    ++s_uplink_ns_failures;
                    if (s_uplink_ns_failures == 1U ||
                        (s_uplink_ns_failures & 0x7fU) == 0U) {
                        BK_LOGW(TAG,
                                "speech meter failed count=%u; using AEC PCM\n",
                                (unsigned)s_uplink_ns_failures);
                    }
                }
            }
            if (!xiaotai_audio_agc_process(&s_uplink_agc, pcm,
                                            s_frame_samples,
                                            &agc_stats)) {
                ++s_uplink_agc_failures;
                if (s_uplink_agc_failures == 1U ||
                    (s_uplink_agc_failures & 0x7fU) == 0U) {
                    BK_LOGW(TAG,
                            "peak meter failed count=%u; using filtered PCM\n",
                            (unsigned)s_uplink_agc_failures);
                }
            }
        }
        ++s_uplink_level_frames;
        if (s_uplink_level_frames == 1U ||
            (s_uplink_level_frames %
             UPLINK_LEVEL_LOG_INTERVAL_FRAMES) == 0U) {
            BK_LOGD(TAG,
                    "PCM level in=%u out=%u limited=%u failures=%u\n",
                    (unsigned)agc_stats.input_peak,
                    (unsigned)agc_stats.output_peak,
                    (unsigned)agc_stats.limited_samples,
                    (unsigned)s_uplink_agc_failures);
            if (s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
                BK_LOGD(TAG,
                        "energy detector frames speech=%u noise=%u failures=%u\n",
                        (unsigned)s_uplink_ns_speech_frames,
                        (unsigned)s_uplink_ns_noise_frames,
                        (unsigned)s_uplink_ns_failures);
            }
        }
        pcm142_add(&s_cap142.encoded,pcm,s_frame_samples);
        const uint8_t *encoded = alaw;
        size_t encoded_size = sizeof(alaw);
        if (s_uplink_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
            int length = opus_encode(s_opus_encoder, pcm, OPUS_FRAME_SAMPLES,
                                     opus, sizeof(opus));
            if (length < 0) {
                BK_LOGW(TAG, "Opus encode failed rc=%d\n", length);
                continue;
            }
            encoded = opus;
            encoded_size = (size_t)length;
        } else {
            const int16_t *wire_pcm = pcm;
            size_t wire_samples = s_frame_samples;
            if (s_pcm_rate_hz == 16000U &&
                s_uplink_codec == XIAOTAI_AUDIO_CODEC_ALAW_8K) {
                wire_samples = starter_audio_resampler_16k_to_8k_process(
                    &s_uplink_resampler, pcm, s_frame_samples,
                    narrow_pcm, AUDIO_ALAW_FRAME_BYTES);
                wire_pcm = narrow_pcm;
            }
            size_t expected_samples = s_uplink_codec == XIAOTAI_AUDIO_CODEC_ALAW_16K
                                          ? OPUS_FRAME_SAMPLES : AUDIO_ALAW_FRAME_BYTES;
            if (wire_samples != expected_samples) continue;
            for (size_t i = 0; i < wire_samples; ++i) {
                alaw[i] = muted ? 0xd5U : linear2alaw((int)wire_pcm[i]);
            }
            encoded_size = wire_samples;
        }
        uint32_t dsp_ms = rtos_get_time();
        uint32_t media_ms = read_ms;
#ifdef XIAOTAI_WX196
        if (PACED_CAPTURE()) {
            media_ms = x196_prepare(read_ms, dsp_ms);
            dsp_ms = rtos_get_time();
            if (!s_capture_run) break;
        }
#endif
        int send_result = 0;
        uint32_t sent_ms = dsp_ms;
        bool expired = xiaotai_media_expired(dsp_ms, read_ms,
                                              XIAOTAI_UPLINK_MAX_AGE_MS);
        if (expired) ++s_uplink_rejected;
        xiaotai_audio_uplink_fn callback = s_uplink;
        bool send_enabled = callback != NULL &&
            atomic_load_explicit(&s_uplink_enabled, memory_order_acquire) &&
            !atomic_load_explicit(&s_microphone_muted, memory_order_acquire) &&
            capture_epoch == atomic_load(&s_uplink_epoch) && !expired;
#if XIAOTAI_UPLINK_PAUSE_DIAG
        if (s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
            bool was_paused=s_uplink_pause.paused;
            bool was_resumed=s_uplink_pause.resumed;
            if (xup_diag_gate(&s_uplink_pause, dsp_ms, send_enabled))
                send_enabled = false; /* no callback, no native send, no fake success */
            bool changed=was_paused!=s_uplink_pause.paused || was_resumed!=s_uplink_pause.resumed;
            if ((s_uplink_pause.paused || s_uplink_pause.resumed) &&
                (changed || s_uplink_pause.last_report == 0U ||
                (uint32_t)(dsp_ms-s_uplink_pause.last_report)>=1000U)) {
                s_uplink_pause.last_report=dsp_ms;
                BK_LOGI(TAG, "[XUP] state=%s at_ms=%u skipped=%u sent=%u heap=%u physical=%u\n",
                        s_uplink_pause.resumed ? "resumed" : "paused",
                        (unsigned)dsp_ms, (unsigned)s_uplink_pause.skipped,
                        (unsigned)s_uplink_frames, (unsigned)rtos_get_free_heap_size(),
                        (unsigned)byle_get_free_physical_bytes());
            }
        }
#endif
#ifdef XIAOTAI_203D1
        if (!send_enabled && s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K) ++s_cap142.status_skips;
#endif
#ifdef XIAOTAI_GREETING207
        bool allowed207=capture142_allow(echo_before);
        if (quiet207) {
            /* Never bypass mute, stale epoch, expiry or transport readiness.
             * Keep the existing 20 ms timestamp and RTC wakeup path. */
            if (encoded!=alaw || encoded_size!=OPUS_FRAME_SAMPLES) {
                ++greeting207.invalid;
                send_enabled=false;
            } else {
                greeting207_silence(alaw,encoded_size);
            }
        } else if (!allowed207) send_enabled=false;
#else
        if (!capture142_allow(echo_before)) send_enabled = false;
#endif
#if XIAOTAI_DIAG_PROFILE == 189 && XIAOTAI_AUDIO_BLACKBOX
        extern int xbb8_pause(unsigned);
        if (send_enabled && s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K && xbb8_pause(dsp_ms))
            send_enabled=false;
#endif
        if (send_enabled) {
#ifdef XIAOTAI_WX196
            uint32_t enter_ms = PACED_CAPTURE() ? rtos_get_time() : 0;
#endif
#ifdef XIAOTAI_K_PACE
            if(s_wechat_ansa && s_uplink_codec==XIAOTAI_AUDIO_CODEC_ALAW_8K &&
               encoded==alaw && encoded_size==160 && !muted){
                extern void xk_submit(unsigned,const unsigned char *);
                if(!s_capture_run || atomic_load(&s_microphone_muted) ||
                   !atomic_load(&s_uplink_enabled) || capture_epoch!=atomic_load(&s_uplink_epoch))
                    continue;
                xk_submit(media_ms,alaw);
            }
#endif
            int rc = callback(encoded, encoded_size, media_ms,
                              s_uplink_context);
            sent_ms = rtos_get_time();
#ifdef XIAOTAI_WX196
            if (PACED_CAPTURE()) x196_sent(enter_ms, sent_ms, media_ms, rc);
#endif
            send_result = rc;
            if(rc>=0)s_cap142.accepted++;else s_cap142.negative++;
#ifdef XIAOTAI_GREETING207
            if (quiet207) {
                if (rc<0) ++greeting207.rejected;
                else if (++greeting207.silent==1) X202("ai207_silent",1,encoded_size);
            } else if (rc>=0 && greeting207.reason && !greeting207.live++) {
                X202("ai207_live",greeting207.reason,sent_ms-greeting207.release_tail);
            }
            if (!quiet207)
#endif
#ifdef XIAOTAI_203D1
            if (s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K && rc>=0) {
                unsigned stamp=atomic_load(&first_dac203);
                if (stamp && s_cap142.greeting_open && !s_cap142.greeting_frames++) {
                    X202("duplex",s_cap142.held,sent_ms-(stamp-1U));
                }
                if (stamp && s_cap142.early_count<300U) {
                    unsigned peak203=0;
                    for(unsigned j=0;j<s_frame_samples;j++){
                        unsigned mag=pcm[j]<0?(unsigned)-(int)pcm[j]:(unsigned)pcm[j];
                        if(mag>peak203)peak203=mag;
                    }
                    if(peak203<128U)s_cap142.early_low++;
                    if(++s_cap142.early_count==300U)
                        X202("mic_early",s_cap142.early_low,s_cap142.held);
                }
            }
#endif
            if (rc >= 0) {
#if defined(XIAOTAI_195D2) && !defined(XIAOTAI_LEAN205)
                if(s_wechat_ansa || (s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K &&
                   s_uplink_codec==XIAOTAI_AUDIO_CODEC_ALAW_16K)){
                    extern void x195q_tx(const int16_t *,const uint8_t *,unsigned);
                    x195q_tx(s_wechat_ansa ? narrow_pcm : pcm,alaw,(unsigned)encoded_size);
                }
#endif
                ++s_uplink_frames;
                if (s_uplink_frames == 1U) {
                    BK_LOGI(TAG, "first uplink frame sent codec=%d bytes=%u capture_ms=%u send_ms=%u\n",
                            s_uplink_codec, (unsigned)encoded_size,
                            (unsigned)read_ms, (unsigned)sent_ms);
                }
            } else {
                ++s_uplink_rejected;
                if (s_uplink_rejected == 1U ||
                    (s_uplink_rejected & 0x7fU) == 0U) {
                    BK_LOGW(TAG, "uplink not ready rc=%d count=%u\n", rc,
                            (unsigned)s_uplink_rejected);
                }
            }
        }
    }
    byle_capture142_t final143;byle_capture142_snapshot(&final143);
#ifdef XIAOTAI_203D1
    if(s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K){
        X202("mic_gate",s_cap142.status_skips,s_cap142.held);
        X202("mic_tx",s_cap142.accepted,s_cap142.negative);
#ifdef XIAOTAI_GREETING207
        X202("ai207_mute",greeting207.silent,greeting207.rejected);
        X202("ai207_voice",greeting207.live,greeting207.invalid);
#endif
    }
#endif
    uc143_emit(rtos_get_time(),s_cap142.seq,final143.produced,final143.read_samples,
        s_pcm_rate_hz,
        s_cap142.raw.samples,s_cap142.encoded.samples,1);
    s_capture_thread = NULL;
    rtos_set_semaphore(&s_capture_stopped);
    rtos_delete_thread(NULL);
}

bool xiaotai_audio_output_fault(void) { return atomic_load(&s_pcm_sink_fault); }

#include "xiaotai_pcm_sink.inc"

/* Keep cancellation and partial writes bounded to one 20 ms block.
 * Synthetic silence advances the DAC tail only, never received media. */
static int write_opus_pause(uint32_t gap_ms, int16_t *pcm)
{
    uint32_t fraction = 0;
    unsigned partial = 0, zero = 0;
    while (gap_ms) {
        if (!s_play_run) return BK_ERR_NOT_INIT;
        if (atomic_load(&s_speaker_muted) || !atomic_load(&s_volume)) break;
        uint32_t ms = gap_ms > 20U ? 20U : gap_ms;
        size_t written;
        /* Reuse the not-yet-decoded frame. Observe ring start/stop per block. */
        memset(pcm, 0, ms * 16U * sizeof(*pcm));
        mix_call_ringtone(pcm, ms * 16U, OPUS_SAMPLE_RATE_HZ);
        int rc = playback_write_frame(pcm, ms * 16U, false, &fraction,
                                      &written, &partial, &zero);
        if (rc != BK_OK) return rc;
        uint32_t tail = atomic_load(&s_playback_tail_ms);
        atomic_store(&s_playback_tail_ms,
                     xiaotai_audio_playback_tail_after_write(tail, rtos_get_time(), ms));
        gap_ms -= ms;
    }
    return BK_OK;
}

#include "xiaotai_stack146.inc"

static void playback_task(beken_thread_arg_t argument)
{
    (void)argument;
    xbb_begin((unsigned)s_codec,rtos_get_time());
    wechat_playback_t wx = {0};
    uint8_t alaw[AUDIO_ALAW_FRAME_BYTES];
    uint8_t opus[OPUS_MAX_PACKET_BYTES];
    int16_t pcm[OPUS_MAX_DECODE_SAMPLES];
    uint32_t pcm_fraction=0,sink_due=0;
    xiaotai_audio_pause_t pause = {0};
    unsigned sink_parts=0,sink_zeros=0;
    volatile uint32_t stack_canary145[2]={ST145_CANARY_A,ST145_CANARY_B};
    st145_t stack145;
    bool stack145_on=s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K;
    if (stack145_on) st145_begin(&stack145);
    if (stack145_on) st145_check(&stack145,stack_canary145,0U,1);
    atomic_store(&s_pcm_sink_fault,false);
    bool decoded_first_opus = false;
    bool decoded_first_dac = false;
    BK_LOGI(TAG,"AI_FMT rate=%u ch=1 bits=16 lowlog=%u\n",
        s_pcm_rate_hz,(unsigned)XIAOTAI_LOW_LOG);

    BK_LOGI(TAG, "playback task started: codec=%s jitter=%u ms\n",
            s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ? "opus" : "alaw",
            (unsigned)(s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ?
                OPUS_PACKET_SLOTS * 20U : AUDIO_RING_FRAMES * 20U));
    while (s_play_run) {
        if (stack145_on) st145_check(&stack145,stack_canary145,1U,0);
        bool media_frame = true, concealed = false;
        uint32_t decoded_ms = 0U, gap_ms = 0U;
        size_t samples = s_frame_samples;
        size_t encoded_size = sizeof(alaw);
        if (s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
            encoded_size = opus_ring_take(opus, sizeof(opus), &pause, &gap_ms);
            if (encoded_size == 0U) {
                if (atomic_load(&s_call_ring_kind) == XIAOTAI_CALL_RING_NONE) {
                    xbb_take_sleep_before(rtos_get_time());
                    rtos_delay_milliseconds(5);
                    xbb_take_sleep_after(rtos_get_time());
                    continue;
                }
                media_frame = false;
                memset(pcm, 0, samples * sizeof(*pcm));
            }
#if !XIAOTAI_PAGE_BENCH || XIAOTAI_SESSION_DIAG
            if (gap_ms && write_opus_pause(gap_ms, pcm) != BK_OK) {
                atomic_store(&s_playback_in_progress, false);
                if (s_play_run) {
                    atomic_store(&s_pcm_sink_fault, true);
                    s_play_run = false;
                    s_capture_run = false;
                }
                break;
            }
#endif
            if (stack145_on) st146_stage(&stack145,stack_canary145,5U,!decoded_first_opus);
#if XIAOTAI_AUDIO_BLACKBOX
            uint32_t bb_decode_start=rtos_get_time();
#endif
            int decoded = media_frame ? opus_decode(s_opus_decoder, opus,
                                      (opus_int32)encoded_size, pcm,
                                      OPUS_MAX_DECODE_SAMPLES, 0) : (int)samples;
#if XIAOTAI_AUDIO_BLACKBOX
            if(media_frame)xbb_decode(rtos_get_time()-bb_decode_start);
#endif
            if (stack145_on) st146_stage(&stack145,stack_canary145,2U,!decoded_first_opus);
            decoded_ms = rtos_get_time();
            if (decoded <= 0) {
                atomic_store_explicit(&s_playback_in_progress, false,
                                      memory_order_release);
                BK_LOGW(TAG, "Opus decode failed rc=%d bytes=%u\n", decoded,
                        (unsigned)encoded_size);
                continue;
            }
            samples = (size_t)decoded;
            if (media_frame && !decoded_first_opus) {
                decoded_first_opus = true;
#if XIAOTAI_UPLINK_PAUSE_DIAG
                xup_diag_first(&s_uplink_pause, decoded_ms);
                BK_LOGI(TAG, "[XUP] state=armed first_opus_ms=%u pause_after_ms=%u resume_after_ms=%u\n",
                        (unsigned)decoded_ms, (unsigned)XUP_PAUSE_AFTER_MS, (unsigned)XUP_RESUME_AFTER_MS);
#endif
                BK_LOGI(TAG, "first Opus downlink decoded packet_bytes=%u pcm_samples=%u\n",
                        (unsigned)encoded_size, (unsigned)samples);
            }
        } else {
            wx.clock.pending = false;
            if (ring_take(alaw, sizeof(alaw), s_wechat_ansa ? &wx.clock : NULL) != sizeof(alaw)) {
                media_frame = false;
                if (atomic_load(&s_call_ring_kind) != XIAOTAI_CALL_RING_NONE) {
                    memset(pcm, 0, samples * sizeof(*pcm));
                } else if (s_wechat_ansa && wx.clock.pending) {
                    samples = wechat_conceal(&wx, alaw, pcm);
                    concealed = true;
                } else {
                    xbb_take_sleep_before(rtos_get_time());
                    rtos_delay_milliseconds(5);
                    xbb_take_sleep_after(rtos_get_time());
                    continue;
                }
            }
        }
#if XIAOTAI_AUDIO_BLACKBOX
        uint32_t bb_alaw_start=rtos_get_time();
#endif
        if (s_wechat_ansa && media_frame) {
            samples = wechat_decode_16k(&wx, alaw, pcm);
        } else if (s_codec != XIAOTAI_AUDIO_CODEC_OPUS_16K && media_frame) {
            for (size_t i = 0; i < sizeof(alaw); ++i)
                pcm[i] = alaw2linear(alaw[i]);
        }
#if XIAOTAI_AUDIO_BLACKBOX
        if(s_codec!=XIAOTAI_AUDIO_CODEC_OPUS_16K && media_frame)
            xbb_decode(rtos_get_time()-bb_alaw_start);
#endif
        mix_call_ringtone(pcm, samples,
            s_pcm_rate_hz);
        unsigned volume = atomic_load_explicit(&s_volume, memory_order_acquire);
        bool muted = atomic_load_explicit(&s_speaker_muted,
                                          memory_order_acquire);
        unsigned peak = 0;
        for (size_t i = 0; i < samples; ++i) {
            if (muted || !volume) pcm[i] = 0;
            unsigned magnitude = pcm[i] < 0 ? (unsigned)(-(int32_t)pcm[i]) :
                                             (unsigned)pcm[i];
            if (magnitude > peak) peak = magnitude;
        }
        size_t bytes_written = 0U;
        atomic_store_explicit(&s_playback_in_progress, true,
                              memory_order_release);
        if (stack145_on) st146_stage(&stack145,stack_canary145,6U,!decoded_first_dac);
#if XIAOTAI_PAGE_BENCH && !XIAOTAI_SESSION_DIAG
        /* Only the isolated page benchmark simulates output. Session forensics
         * must measure real DAC acceptance and retain normal page reserves. */
        int rc = BK_OK;
        bytes_written = samples * sizeof(*pcm);
        rtos_delay_milliseconds(20);
#else
        unsigned partial_calls=0,zero_calls=0;
        int rc = playback_write_frame(pcm,samples,media_frame,&pcm_fraction,
                                      &bytes_written,&partial_calls,&zero_calls);
        sink_parts+=partial_calls; sink_zeros+=zero_calls;
        xbb_frame_end();
        if ((partial_calls || zero_calls) && (int32_t)(rtos_get_time()-sink_due)>=0) {
            sink_due=rtos_get_time()+1000U;
            BK_LOGI(TAG,"AI_PCM retry part=%u zero=%u accepted=%u wanted=%u rc=%d\n",
                sink_parts,sink_zeros,(unsigned)bytes_written,(unsigned)(samples*2U),rc);
        }
#endif
        if (stack145_on) st146_stage(&stack145,stack_canary145,3U,!decoded_first_dac);
#ifdef XIAOTAI_203D1
        if (rc==BK_OK && bytes_written==samples*sizeof(*pcm) &&
            media_frame && s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K &&
            !atomic_load_explicit(&first_dac203,memory_order_relaxed))
        {
            atomic_store_explicit(&first_dac203,rtos_get_time()+1U,memory_order_release);
            x209_mark(X9_DAC);
        }
#endif
        decoded_first_dac = true;
        xiaotai_page_diag_arm();
        xiaotai_audio_trace_memory("playback");
        if (rc != BK_OK || bytes_written != samples * sizeof(*pcm)) {
            BK_LOGW(TAG, "speaker write failed rc=%d samples=%u written_bytes=%u\n",
                    rc, (unsigned)samples, (unsigned)bytes_written);
        } else if (concealed) {
            /* Cover the actual DAC tail, without crediting synthetic samples
             * to received media or modifying the uplink timeline. */
            uint32_t tail = atomic_load(&s_playback_tail_ms);
            atomic_store(&s_playback_tail_ms,
                xiaotai_audio_playback_tail_after_write(tail, rtos_get_time(), 10U));
        } else if (media_frame) {
            if (s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
                atomic_store_explicit(&s_playback_columns,
                    playback_columns_pack(pcm, samples), memory_order_relaxed);
                atomic_store_explicit(&s_playback_columns_at_ms,
                    rtos_get_time(), memory_order_release);
            }
            ++s_downlink_frames;
            if (s_downlink_frames == 1U) {
                BK_LOGI(TAG, "first downlink frame written to DAC samples=%u bytes=%u volume=%u muted=%d pcm_peak=%u\n",
                        (unsigned)samples, (unsigned)bytes_written, volume, muted, peak);
            }
        }
        atomic_store_explicit(&s_playback_in_progress, false,
                              memory_order_release);
        if (rc!=BK_OK && s_play_run) {
            atomic_store(&s_pcm_sink_fault,true);
            s_play_run=false; s_capture_run=false;
            BK_LOGE(TAG,"AI_PCM fault rc=%d accepted=%u expected=%u\n",rc,
                     (unsigned)bytes_written,(unsigned)(samples*2U));
        }
    }
    BK_LOGI(TAG,"AI_PCM end part=%u zero=%u fault=%u\n",sink_parts,sink_zeros,(unsigned)atomic_load(&s_pcm_sink_fault));
    xbb_end(rtos_get_time(),(unsigned)atomic_load(&s_pcm_sink_fault));
    s_play_thread = NULL;
    if (stack145_on) st145_check(&stack145,stack_canary145,4U,1);
    if (stack145_on) s_st146.active=0U;
    rtos_set_semaphore(&s_play_stopped);
    rtos_delete_thread(NULL);
}

static void destroy_devices(void)
{
    if (s_board_audio != NULL && s_board_audio->stop != NULL) {
        (void)s_board_audio->stop(s_board_audio->context);
    }
}

static void release_opus(void)
{
    /* These states were allocated by XiaoTai. The BR28 archive provides
     * caller-owned init and leaves its create/destroy allocation hooks empty. */
    psram_free(s_opus_encoder);
    s_opus_encoder = NULL;
    psram_free(s_opus_decoder);
    s_opus_decoder = NULL;
    psram_free(s_opus_ring);
    s_opus_ring = NULL;
}

static int prepare_opus(xiaotai_audio_codec_t uplink_codec)
{
    const bool encode = uplink_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K;
    const int decoder_bytes = opus_decoder_get_size(1);
    const int encoder_bytes = encode ? opus_encoder_get_size(1) : 0;
    const size_t queue_bytes = OPUS_PACKET_SLOTS * OPUS_MAX_PACKET_BYTES;
    BK_LOGI(TAG, "Opus state plan uplink=%s decoder_bytes=%d encoder_bytes=%d packet_queue_bytes=%u\n",
            encode ? "opus" : "alaw", decoder_bytes, encoder_bytes, (unsigned)queue_bytes);
    byle_log_runtime_memory("audio_opus_before");
    if (decoder_bytes <= 0 || (encode && encoder_bytes <= 0)) return BK_ERR_PARAM;

    s_opus_ring = psram_malloc(queue_bytes);
    s_opus_decoder = psram_malloc((size_t)decoder_bytes);
    if (encode) s_opus_encoder = psram_malloc((size_t)encoder_bytes);
    if (s_opus_ring == NULL || s_opus_decoder == NULL || (encode && s_opus_encoder == NULL)) {
        BK_LOGE(TAG, "Opus state allocation failed queue_ok=%d decoder_ok=%d encoder_required=%d encoder_ok=%d\n",
                s_opus_ring != NULL, s_opus_decoder != NULL, encode, s_opus_encoder != NULL);
        return BK_ERR_NO_MEM;
    }
    int rc = opus_decoder_init(s_opus_decoder, OPUS_SAMPLE_RATE_HZ, 1);
    BK_LOGI(TAG, "Opus decoder init rate=%u channels=1 rc=%d\n", OPUS_SAMPLE_RATE_HZ, rc);
    if (rc != OPUS_OK) return BK_FAIL;
    if (encode) {
        rc = opus_encoder_init(s_opus_encoder, OPUS_SAMPLE_RATE_HZ, 1, OPUS_APPLICATION_VOIP);
        BK_LOGI(TAG, "Opus encoder init rate=%u channels=1 rc=%d\n", OPUS_SAMPLE_RATE_HZ, rc);
        if (rc != OPUS_OK ||
            opus_encoder_ctl(s_opus_encoder, OPUS_SET_BITRATE(OPUS_BITRATE_BPS)) != OPUS_OK ||
            opus_encoder_ctl(s_opus_encoder, OPUS_SET_COMPLEXITY(3)) != OPUS_OK ||
            opus_encoder_ctl(s_opus_encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)) != OPUS_OK) {
            BK_LOGE(TAG, "Opus encoder setup failed init_rc=%d\n", rc);
            return BK_FAIL;
        }
    }
    byle_log_runtime_memory("audio_opus_ready");
    return BK_OK;
}

static int audio_stop_locked(void);

int xiaotai_audio_start(xiaotai_audio_codec_t codec,
                        xiaotai_audio_uplink_fn uplink, void *context)
{
    return xiaotai_audio_start_duplex(codec, codec, uplink, context);
}

static int audio_start_duplex_locked(bool wechat, xiaotai_audio_codec_t uplink_codec,
                               xiaotai_audio_codec_t codec,
                               xiaotai_audio_uplink_fn uplink, void *context)
{
    if (uplink == NULL ||
        (uplink_codec != XIAOTAI_AUDIO_CODEC_ALAW_8K &&
         uplink_codec != XIAOTAI_AUDIO_CODEC_ALAW_16K &&
         uplink_codec != XIAOTAI_AUDIO_CODEC_OPUS_16K) ||
        ((uplink_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ||
          uplink_codec == XIAOTAI_AUDIO_CODEC_ALAW_16K) &&
         codec != XIAOTAI_AUDIO_CODEC_OPUS_16K)) return BK_ERR_PARAM;
    if (codec != XIAOTAI_AUDIO_CODEC_ALAW_8K &&
        codec != XIAOTAI_AUDIO_CODEC_OPUS_16K) return BK_ERR_PARAM;
    if (s_running) return BK_ERR_BUSY;
    /* Starting call media is the accept boundary, unlike receipt of WHIP parameters. */
    int outgoing_ring = XIAOTAI_CALL_RING_OUTGOING;
    if (atomic_compare_exchange_strong(&s_call_ring_kind, &outgoing_ring,
                                       XIAOTAI_CALL_RING_NONE))
        BK_LOGI(TAG, "call ringtone outgoing stopped for call media\n");
    cancel_prompt_locked();
    X202("prompt_stop", 0, atomic_load(&s_prompt_active));
    if (atomic_load(&s_prompt_active)) return BK_ERR_BUSY;

    if (!s_ring_mutex_ready) {
        int rc = rtos_init_mutex(&s_ring_mutex);
        if (rc != BK_OK) return rc;
        s_ring_mutex_ready = true;
    }
    int rc = rtos_init_semaphore(&s_capture_stopped, 1);
    if (rc != BK_OK) return rc;
    rc = rtos_init_semaphore(&s_play_stopped, 1);
    if (rc != BK_OK) {
        rtos_deinit_semaphore(&s_capture_stopped);
        return rc;
    }

    s_board_audio = xiaotai_board_audio_adapter();
    if (s_board_audio == NULL || s_board_audio->start == NULL ||
        s_board_audio->request_stop == NULL || s_board_audio->stop == NULL ||
        s_board_audio->format == NULL || s_board_audio->read_pcm == NULL ||
        s_board_audio->write_pcm == NULL) {
        rc = BK_ERR_NOT_INIT;
        goto fail;
    }
    xiaotai_board_audio_format_t format =
        s_board_audio->format(s_board_audio->context);
    uint32_t required_rate = (wechat || codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) ?
                             OPUS_SAMPLE_RATE_HZ : 8000U;
    size_t frame_samples =
        xiaotai_audio_frame_samples_for_rate(required_rate);
    if (frame_samples == 0U || frame_samples > AUDIO_MAX_FRAME_SAMPLES) {
        rc = BK_ERR_PARAM;
        goto fail;
    }
    if (s_board_audio->configure != NULL) {
        rc = s_board_audio->configure(s_board_audio->context, required_rate,
                                      frame_samples);
        if (rc != BK_OK) goto fail;
        format = s_board_audio->format(s_board_audio->context);
    }
    if (!xiaotai_board_audio_format_is_valid(&format) ||
        format.sample_rate_hz != required_rate ||
        format.capture_layout != XIAOTAI_CAPTURE_MONO_MIC ||
        format.playback_channels != 1U) {
        BK_LOGE(TAG, "unsupported board audio format rate=%u capture=%u playback=%u layout=%d\n",
                (unsigned)format.sample_rate_hz,
                (unsigned)format.capture_channels,
                (unsigned)format.playback_channels,
                (int)format.capture_layout);
        rc = BK_ERR_PARAM;
        goto fail;
    }
    s_wechat_ansa = wechat;
    s_pcm_rate_hz = required_rate;
    s_codec = codec;
    s_uplink_codec = uplink_codec;
    starter_audio_resampler_16k_to_8k_reset(&s_uplink_resampler);
    s_frame_samples = frame_samples;
    atomic_store(&s_playback_columns, 0U);
    atomic_store(&s_playback_columns_at_ms, 0U);
    if (codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
        rc = prepare_opus(uplink_codec);
        if (rc != BK_OK) goto fail;
        if (!xiaotai_audio_ns_start(&s_uplink_ns, required_rate,
                                    frame_samples,
                                    AI_NS_SUPPRESSION_DB)) {
            BK_LOGE(TAG,
                    "energy detector initialization failed rate=%u frame=%u\n",
                    (unsigned)required_rate, (unsigned)frame_samples);
            rc = BK_FAIL;
            goto fail;
        }
        BK_LOGI(TAG,
                "speech energy detector ready\n");
    }
    uint32_t heap_before = rtos_get_free_heap_size();
    if (!xiaotai_audio_agc_start(&s_uplink_agc, required_rate,
                                 frame_samples)) {
        BK_LOGE(TAG, "PCM peak meter initialization failed rate=%u frame=%u\n",
                (unsigned)required_rate, (unsigned)frame_samples);
        rc = BK_FAIL;
        goto fail;
    }
    BK_LOGI(TAG,
            "PCM peak meter ready rate=%u frame=%u heap=%u->%u\n",
            (unsigned)required_rate, (unsigned)frame_samples,
            (unsigned)heap_before,
            (unsigned)rtos_get_free_heap_size());
#ifdef XIAOTAI_AEC194
    extern void x194_select(int);
    x194_select(wechat || (codec==XIAOTAI_AUDIO_CODEC_OPUS_16K &&
                            uplink_codec==XIAOTAI_AUDIO_CODEC_ALAW_16K));
#endif
    rc = s_board_audio->start(s_board_audio->context);
    if (rc == BK_OK && s_board_audio->set_muted != NULL) {
        rc = s_board_audio->set_muted(
            s_board_audio->context,
            atomic_load_explicit(&s_speaker_muted, memory_order_acquire));
    }
    if (rc != BK_OK) goto fail;

    ring_reset();
    s_dropped_bytes = 0;
    s_alaw_received_packets = 0;
    s_alaw_queue_peak_bytes = 0;
    ++s_audio_diag_epoch;
    /* Preserve a pending first sample across teardown/restart. Its original
     * epoch/time survives even if the event outbox was temporarily full. */
    xiaotai_audio_diag_poll();
    if (atomic_load_explicit(&s_first_diag_state, memory_order_acquire) != 2U)
        atomic_store_explicit(&s_first_diag_state, 0U, memory_order_release);
#if XIAOTAI_UPLINK_PAUSE_DIAG
    xup_diag_reset(&s_uplink_pause); /* both workers stopped, before publication */
    BK_LOGI(TAG, "[XUP] state=reset enabled=%u pause_after_ms=%u resume_after_ms=%u\n",
            (unsigned)XIAOTAI_UPLINK_PAUSE_DIAG, (unsigned)XUP_PAUSE_AFTER_MS, (unsigned)XUP_RESUME_AFTER_MS);
#endif
    s_drop_reported_bytes = 0;
    capture142_init();
    memset(&s_cap142,0,sizeof(s_cap142));s_cap142.part=5;
    echo142_reset(&s_echo142_round);
#ifdef XIAOTAI_GREETING207
    greeting207=(greeting207_t){0};
#endif
#ifdef XIAOTAI_203D1
    atomic_store(&first_dac203,0U);
#endif
    s_uplink_frames = 0;
    s_uplink_rejected = 0;
    s_uplink_level_frames = 0;
    s_uplink_agc_failures = 0;
    s_uplink_ns_speech_frames = 0;
    s_uplink_ns_noise_frames = 0;
    s_uplink_ns_failures = 0;
    s_downlink_frames = 0;
    s_opus_queue_peak = 0U;
    atomic_store(&s_opus_received_frames, 0U);
    atomic_store(&s_admission_busy, 0U);
    atomic_store(&s_playback_pcm_ms, 0U);
    atomic_store(&s_last_opus_rx_ms, rtos_get_time());
    atomic_store_explicit(&s_playback_in_progress, false,
                          memory_order_release);
    atomic_store_explicit(&s_last_downlink_ms, rtos_get_time(),
                          memory_order_release);
    atomic_store_explicit(&s_playback_tail_ms, rtos_get_time(),
                          memory_order_release);
    s_uplink = uplink;
    s_uplink_context = context;
    s_capture_joined = false;
    s_play_joined = false;
    s_play_run = true;
    uint32_t playback_stack = codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ?
                              OPUS_PLAYBACK_TASK_STACK : AUDIO_TASK_STACK;
    uint32_t capture_stack = uplink_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ?
                             OPUS_CAPTURE_TASK_STACK :
                             ALAW_CAPTURE_TASK_STACK;
    BK_LOGI(TAG, "audio worker plan capture_stack=%u playback_stack=%u\n",
            (unsigned)capture_stack, (unsigned)playback_stack);
    byle_log_runtime_memory("audio_workers_before");
#if ((XIAOTAI_DIAG_PROFILE >= 193 && XIAOTAI_DIAG_PROFILE <= 209))
    if (codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
        rc = byle_create_cpu1_thread(&s_play_thread, AUDIO_TASK_PRIORITY,
                                     "xiaotai_spk", playback_task, playback_stack, NULL);
    } else
#endif
    {
        rc = rtos_create_psram_thread(&s_play_thread, AUDIO_TASK_PRIORITY,
                                  "xiaotai_spk", playback_task,
                                  playback_stack, NULL);
    }
    if (rc != BK_OK) goto fail_started;
    byle_log_runtime_memory("audio_workers_playback");

    s_capture_run = true;
    rc = rtos_create_psram_thread(&s_capture_thread, AUDIO_TASK_PRIORITY,
                                  "xiaotai_mic", capture_task,
                                  capture_stack, NULL);
    if (rc != BK_OK) goto fail_started;
    byle_log_runtime_memory("audio_workers_ready");

    s_running = true;
    BK_LOGI(TAG, "full-duplex board audio started uplink=%s/%u downlink=%s/%u DSP=%u\n",
            uplink_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ? "opus" : "alaw",
            uplink_codec == XIAOTAI_AUDIO_CODEC_ALAW_8K ? 8000U : 16000U,
            codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ? "opus" : "alaw",
            codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ? 16000U : 8000U,
            (unsigned)required_rate);
    return BK_OK;

fail_started:
    BK_LOGE(TAG, "audio worker creation failed rc=%d capture_created=%d playback_created=%d\n",
            rc, s_capture_thread != NULL, s_play_thread != NULL);
    s_capture_joined = s_capture_thread == NULL;
    s_play_joined = s_play_thread == NULL;
    s_running = true;
    (void)audio_stop_locked();
    return rc;
fail:
    BK_LOGE(TAG, "audio startup rollback rc=%d\n", rc);
    s_uplink = NULL;
    s_uplink_context = NULL;
    xiaotai_audio_agc_stop(&s_uplink_agc);
    xiaotai_audio_ns_stop(&s_uplink_ns);
    release_opus();
    destroy_devices();
    rtos_deinit_semaphore(&s_capture_stopped);
    rtos_deinit_semaphore(&s_play_stopped);
    return rc;
}

#ifdef XIAOTAI_WECHAT_ANS
int xiaotai_audio_start_wechat(xiaotai_audio_uplink_fn uplink, void *context)
{
    if (!audio_control_enter(true)) return BK_ERR_BUSY;
    int rc = audio_start_duplex_locked(true, XIAOTAI_AUDIO_CODEC_ALAW_8K,
                                       XIAOTAI_AUDIO_CODEC_ALAW_8K, uplink, context);
    audio_control_leave();
    return rc;
}
#endif

int xiaotai_audio_start_duplex(xiaotai_audio_codec_t uplink_codec,
                               xiaotai_audio_codec_t codec,
                               xiaotai_audio_uplink_fn uplink, void *context)
{
    if (!audio_control_enter(true)) return BK_ERR_BUSY;
    int rc = audio_start_duplex_locked(false, uplink_codec, codec, uplink, context);
    audio_control_leave();
    return rc;
}

int xiaotai_audio_play_alaw_timestamped(const uint8_t *data, size_t size, uint32_t media_ts)
{
#if XIAOTAI_AUDIO_BLACKBOX
    uint32_t bb_rx_at=rtos_get_time();
    unsigned bb_rx_token=xbb_rx_enter(0,bb_rx_at,media_ts),bb_rx_samples=(unsigned)size;
#endif
    if (data == NULL || size == 0) {
        xbb_rx_done(bb_rx_token,bb_rx_at,media_ts,0,0,3,-1);
        return BK_ERR_PARAM;
    }
    if (!s_running || !s_play_run ||
        s_codec != XIAOTAI_AUDIO_CODEC_ALAW_8K) {
        xbb_rx_done(bb_rx_token,bb_rx_at,media_ts,bb_rx_samples,8000,4,-1);
        return BK_ERR_NOT_INIT;
    }
#if !XIAOTAI_AUDIO_BLACKBOX
    byle_transport_rx();
#endif
    /* BR28 rounds the 1 ms retry to one OS tick. Keep the wait bounded. */
    if (rtos_trylock_mutex(&s_ring_mutex) != BK_OK &&
        rtos_lock_mutex_timeout(&s_ring_mutex, 1U) != BK_OK) {
        atomic_fetch_add_explicit(&s_admission_busy, 1U, memory_order_relaxed);
        xbb_rx_done(bb_rx_token,bb_rx_at,media_ts,bb_rx_samples,8000,2,-1);
        return BK_ERR_BUSY;
    }
    if (!s_running || !s_play_run) {
        xbb_rx_done(bb_rx_token,bb_rx_at,media_ts,bb_rx_samples,8000,4,-1);
        rtos_unlock_mutex(&s_ring_mutex);
        return BK_ERR_NOT_INIT;
    }

    if (size > AUDIO_RING_BYTES - s_ring_count &&
        xiaotai_media_overflow(false) == XIAOTAI_QUEUE_REJECT_NEW) {
        s_dropped_bytes += (uint32_t)size;
        xbb_rx_done(bb_rx_token,bb_rx_at,media_ts,bb_rx_samples,8000,1,(int)(s_ring_count/AUDIO_ALAW_FRAME_BYTES));
        rtos_unlock_mutex(&s_ring_mutex);
        return BK_ERR_BUSY;
    }
    if (size > AUDIO_RING_BYTES) {
        data += size - AUDIO_RING_BYTES;
        s_dropped_bytes += (uint32_t)(size - AUDIO_RING_BYTES);
        size = AUDIO_RING_BYTES;
    }
    size_t free_bytes = AUDIO_RING_BYTES - s_ring_count;
    if (size > free_bytes) {
        size_t discard = size - free_bytes;
        s_ring_head = (s_ring_head + discard) % AUDIO_RING_BYTES;
        s_ring_count -= discard;
        s_dropped_bytes += (uint32_t)discard;
    }
    size_t tail = (s_ring_head + s_ring_count) % AUDIO_RING_BYTES;
    size_t first = AUDIO_RING_BYTES - tail;
    if (first > size) first = size;
    memcpy(&s_alaw_ring[tail], data, first);
    if (first < size) memcpy(s_alaw_ring, data + first, size - first);
    uint32_t admitted_ms = rtos_get_time();
    /* One oldest-arrival timestamp per physical 20ms slot. If a write
     * shares a slot with queued bytes, retain the older timestamp. This can
     * expire a partial slot early; it never rejuvenates old audio. */
    for (size_t slot = 0; slot < AUDIO_RING_FRAMES; ++slot) {
        size_t begin = slot * AUDIO_ALAW_FRAME_BYTES;
        bool occupied = s_ring_count &&
            (s_ring_head / AUDIO_ALAW_FRAME_BYTES == slot ||
             (begin + AUDIO_RING_BYTES - s_ring_head) % AUDIO_RING_BYTES < s_ring_count);
        bool written = tail / AUDIO_ALAW_FRAME_BYTES == slot ||
             (begin + AUDIO_RING_BYTES - tail) % AUDIO_RING_BYTES < size;
        if (written && !occupied) s_alaw_arrival_ms[slot] = admitted_ms;
    }
    s_ring_count += size;
    ++s_alaw_received_packets;
    if (s_ring_count > s_alaw_queue_peak_bytes)
        s_alaw_queue_peak_bytes = s_ring_count;
    atomic_store_explicit(&s_last_downlink_ms, rtos_get_time(),
                          memory_order_release);
    xbb_rx_done(bb_rx_token,bb_rx_at,media_ts,bb_rx_samples,8000,0,(int)(s_ring_count/AUDIO_ALAW_FRAME_BYTES));
    uint32_t dropped = s_dropped_bytes;
    bool report_drop = xiaotai_audio_drop_report_due(
        dropped, &s_drop_reported_bytes);
    rtos_unlock_mutex(&s_ring_mutex);

    if (report_drop) {
        BK_LOGW(TAG,
                "downlink jitter exceeded %u ms; cumulative dropped=%u bytes\n",
                (unsigned)(AUDIO_RING_FRAMES * 20U),
                (unsigned)dropped);
    }
    return (int)size;
}

/* Preserve the legacy API for callers without a media timestamp. */
int xiaotai_audio_play_alaw(const uint8_t *data, size_t size)
{
    return xiaotai_audio_play_alaw_timestamped(data,size,UINT32_MAX);
}

int xiaotai_audio_play_opus(const uint8_t *data, size_t size, uint32_t timestamp_ms, uint8_t stream)
{
    uint32_t rx_ms = rtos_get_time();
#if XIAOTAI_AUDIO_BLACKBOX
    unsigned bb_rx_token=xbb_rx_enter(1,rx_ms,timestamp_ms);
#endif
    if (data == NULL || size == 0U || size > OPUS_MAX_PACKET_BYTES) {
        xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,0,0,3,-1);
        return BK_ERR_PARAM;
    }
    if (!s_running || !s_play_run ||
        s_codec != XIAOTAI_AUDIO_CODEC_OPUS_16K) {
        xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,0,0,4,-1);
        return BK_ERR_NOT_INIT;
    }
#if !XIAOTAI_AUDIO_BLACKBOX
    byle_transport_rx();
#endif
    /* Capture at RX, publish later from control. A busy log slot never changes
     * this packet's timestamp or memory values, and does not cause a resample. */
    audio_diag_first_packet(rx_ms);
    int samples = opus_packet_get_nb_samples(data, (opus_int32)size,
                                              OPUS_SAMPLE_RATE_HZ);
    if (samples <= 0 || samples > OPUS_MAX_DECODE_SAMPLES) {
        xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,0,0,3,-1);
        return BK_ERR_PARAM;
    }
    /* BR28 rounds the 1 ms retry to one OS tick. Keep the wait bounded. */
    if (rtos_trylock_mutex(&s_ring_mutex) != BK_OK &&
        rtos_lock_mutex_timeout(&s_ring_mutex, 1U) != BK_OK) {
        atomic_fetch_add_explicit(&s_admission_busy, 1U, memory_order_relaxed);
        xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,(unsigned)samples,OPUS_SAMPLE_RATE_HZ,2,-1);
        return BK_ERR_BUSY;
    }
    if (!s_running || !s_play_run) {
        xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,(unsigned)samples,OPUS_SAMPLE_RATE_HZ,4,-1);
        rtos_unlock_mutex(&s_ring_mutex);
        return BK_ERR_NOT_INIT;
    }
    if (s_opus_count == OPUS_PACKET_SLOTS) {
        ++s_dropped_bytes;
        if (xiaotai_media_overflow(true) == XIAOTAI_QUEUE_REJECT_NEW) {
            xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,(unsigned)samples,OPUS_SAMPLE_RATE_HZ,1,(int)s_opus_count);
            rtos_unlock_mutex(&s_ring_mutex);
            return BK_ERR_BUSY;
        }
        s_opus_queued_samples -= s_opus_samples[s_opus_head];
        s_opus_head = (s_opus_head + 1U) % OPUS_PACKET_SLOTS;
        --s_opus_count;
    }
    size_t tail = (s_opus_head + s_opus_count) % OPUS_PACKET_SLOTS;
    memcpy(s_opus_ring + tail * OPUS_MAX_PACKET_BYTES, data, size);
    s_opus_lengths[tail] = (uint16_t)size;
    s_opus_samples[tail] = (uint16_t)samples;
    s_opus_queued_samples += (uint32_t)samples;
    s_opus_rx_ms[tail] = rx_ms;
    s_opus_ts[tail] = timestamp_ms;
    s_opus_stream[tail] = stream;
    s_opus_boundary[tail] = s_round_boundary;
    s_round_boundary = false;
    ++s_opus_count;
    echo142_offer(&s_echo142_round);
    if (s_opus_count > s_opus_queue_peak) s_opus_queue_peak = s_opus_count;
    atomic_fetch_add_explicit(&s_opus_received_frames, 1, memory_order_relaxed);
    atomic_store_explicit(&s_last_opus_rx_ms, rtos_get_time(), memory_order_release);
    atomic_store_explicit(&s_last_downlink_ms, rtos_get_time(),
                          memory_order_release);
    xbb_rx_done(bb_rx_token,rx_ms,timestamp_ms,(unsigned)samples,OPUS_SAMPLE_RATE_HZ,0,(int)s_opus_count);
    rtos_unlock_mutex(&s_ring_mutex);
    return (int)size;
}

static int audio_stop_locked(void)
{
    if (!s_running) return BK_OK;
#ifdef XIAOTAI_WX196
    if (PACED_CAPTURE()) x196_stop();
#endif
    s_running = false;
    s_uplink = NULL;
    s_uplink_context = NULL;
    s_capture_run = false;
    s_play_run = false;

    if (s_board_audio != NULL && s_board_audio->request_stop != NULL) {
        (void)s_board_audio->request_stop(s_board_audio->context);
    }
    /* Completion signals are one-shot. Retain each successful join when the
     * other worker times out so a retry only waits for unfinished workers. */
    int capture_rc = BK_OK;
    int play_rc = BK_OK;
    if (!s_capture_joined) {
        capture_rc = rtos_get_semaphore(&s_capture_stopped,
                                        AUDIO_TASK_STOP_TIMEOUT_MS);
        s_capture_joined = capture_rc == BK_OK;
    }
    if (!s_play_joined) {
        play_rc = rtos_get_semaphore(&s_play_stopped,
                                     AUDIO_TASK_STOP_TIMEOUT_MS);
        s_play_joined = play_rc == BK_OK;
    }
    if (capture_rc != BK_OK || play_rc != BK_OK) {
        BK_LOGE(TAG, "audio task stop timed out capture=%d play=%d\n",
                capture_rc, play_rc);
        /* Keep the instance owned so a later start cannot reinitialize live
         * synchronization objects or destroy devices still used by a task. */
        s_running = true;
        return BK_FAIL;
    }

    /* Semaphore completion is not kernel deletion. Reap before reusing names/devices. */
    if (byle_wait_thread_deleted("xiaotai_mic", AUDIO_TASK_STOP_TIMEOUT_MS) != 0 ||
        byle_wait_thread_deleted("xiaotai_spk", AUDIO_TASK_STOP_TIMEOUT_MS) != 0) {
        s_running = true;
        BK_LOGE(TAG, "XLC audio join incomplete; retaining devices\n");
        return BK_FAIL;
    }
    release_opus();
    xiaotai_audio_ns_stop(&s_uplink_ns);
    xiaotai_audio_agc_stop(&s_uplink_agc);
    /* Board stop returns the ADC to KWS, whose startup allocates buffers. */
    byle_log_runtime_memory("audio_before_kws_restore");
    destroy_devices();
    byle_log_runtime_memory("audio_after_kws_restore");
    ring_reset();
    rtos_deinit_semaphore(&s_capture_stopped);
    rtos_deinit_semaphore(&s_play_stopped);
    BK_LOGI(TAG,
            "audio stopped up=%u down=%u dropped=%u busy=%u\n",
            (unsigned)s_uplink_frames, (unsigned)s_downlink_frames,
            (unsigned)s_dropped_bytes,
            (unsigned)atomic_load(&s_admission_busy));
    return BK_OK;
}

int xiaotai_audio_stop(void)
{
    if (!audio_control_enter(true)) return BK_ERR_BUSY;
    int rc = audio_stop_locked();
    audio_control_leave();
    return rc;
}

bool xiaotai_audio_running(void)
{
    return s_running;
}

uint32_t xiaotai_audio_media_physical_floor(void)
{
#if XIAOTAI_PAGE_BENCH && !XIAOTAI_SESSION_DIAG
    return s_running ? 0U : BYLE_MEDIA_PHYSICAL_RESERVE_BYTES;
#else
    return s_running ? BYLE_MEDIA_SESSION_PHYSICAL_FLOOR_BYTES
                     : BYLE_MEDIA_PHYSICAL_RESERVE_BYTES;
#endif
}

uint32_t xiaotai_audio_uplink_physical_floor(void)
{
    return s_running ? BYLE_MEDIA_SESSION_UPLINK_FLOOR_BYTES
                     : BYLE_MEDIA_PHYSICAL_RESERVE_BYTES;
}

size_t xiaotai_audio_media_sdk_heap_floor(void)
{
    return s_running ? BYLE_MEDIA_SESSION_SDK_HEAP_FLOOR_BYTES
                     : BYLE_MEDIA_SDK_HEAP_RESERVE_BYTES;
}

void xiaotai_audio_playback_boundary(bool ended)
{
    /* Control/media workers only; never block a transport callback. Session
     * generation is checked by the caller before delivering this boundary. */
    if (!s_ring_mutex_ready) return;
    rtos_lock_mutex(&s_ring_mutex);
    if (s_running && s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K) {
        if (!ended) {
            if (s_ai_buffer_ended) {
                s_round_boundary = true;
                xiaotai_audio_buffer_begin_round(&s_ai_buffer);
            }
            /* A start also clears an unclassified gap when the previous end
             * was lost. Duplicate starts must not restart a pending deadline
             * or interrupt audio already playing. */
            s_ai_buffer.recovering = false;
        }
        s_ai_buffer_ended = ended;
        echo142_boundary(&s_echo142_round,ended);
    }
    rtos_unlock_mutex(&s_ring_mutex);
}

uint32_t xiaotai_audio_last_downlink_ms(void)
{
    return atomic_load_explicit(&s_last_downlink_ms, memory_order_acquire);
}

bool xiaotai_audio_playback_is_drained(uint32_t quiet_ms)
{
    bool running = atomic_load_explicit(&s_running, memory_order_acquire);
    if (!running) return true;
    if (!s_ring_mutex_ready ||
        rtos_trylock_mutex(&s_ring_mutex) != BK_OK) {
        return false;
    }
    size_t queued = s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K ?
                    s_opus_count : s_ring_count;
    rtos_unlock_mutex(&s_ring_mutex);
    /* The worker publishes the new hardware tail before releasing ownership.
     * Snapshot in this order: C does not order function argument evaluation,
     * so inline loads could combine an old tail with a newly idle worker. */
    bool in_progress = atomic_load_explicit(&s_playback_in_progress,
                                            memory_order_acquire);
    uint32_t tail_ms = atomic_load_explicit(&s_playback_tail_ms,
                                           memory_order_acquire);
    return xiaotai_audio_playback_drained(
        running, queued, in_progress, tail_ms, rtos_get_time(), quiet_ms);
}

void xiaotai_audio_log_playback_status(const char *stage)
{
    if (!s_ring_mutex_ready ||
        rtos_trylock_mutex(&s_ring_mutex) != BK_OK) return;
    size_t queued = s_opus_count;
    size_t peak = s_opus_queue_peak;
    uint32_t dropped = s_dropped_bytes; /* Opus mode counts evicted packets. */
    uint32_t queued_ms = s_opus_queued_samples / (OPUS_SAMPLE_RATE_HZ / 1000U);
    xiaotai_audio_buffer_t buffer = s_ai_buffer;
    rtos_unlock_mutex(&s_ring_mutex);
    uint32_t now_ms = rtos_get_time();
    int32_t tail_ms = (int32_t)(atomic_load(&s_playback_tail_ms) - now_ms);
    BK_LOGI(TAG,
            "AI playback stage=%s rx=%u written=%u overflow=%u pending=%u peak=%u slots=%u active=%d pcm-ms=%u tail-ms=%u last-rx-age-ms=%u busy=%u queued-ms=%u target-ms=%u underruns=%u timeout-releases=%u\n",
            stage, (unsigned)atomic_load(&s_opus_received_frames),
            (unsigned)atomic_load(&s_downlink_frames),
            (unsigned)dropped, (unsigned)queued, (unsigned)peak,
            (unsigned)OPUS_PACKET_SLOTS,
            atomic_load(&s_playback_in_progress) ? 1 : 0,
            (unsigned)atomic_load(&s_playback_pcm_ms),
            (unsigned)(tail_ms > 0 ? tail_ms : 0),
            (unsigned)(now_ms - atomic_load(&s_last_opus_rx_ms)),
            (unsigned)atomic_load(&s_admission_busy),
            (unsigned)queued_ms, (unsigned)buffer.target_ms,
            (unsigned)buffer.underruns, (unsigned)buffer.timeout_releases);
}

#if XIAOTAI_NET_DIAG
void xiaotai_audio_netdiag_log(void)
{
    if (xiaotai_diag_net_pending()) return;
    if (!s_ring_mutex_ready || rtos_trylock_mutex(&s_ring_mutex) != BK_OK) return;
    xiaotai_netdiag_snapshot_t sample = {0};
    sample.at_ms = rtos_get_time();
    sample.epoch = s_audio_diag_epoch;
    sample.active = atomic_load(&s_running) && atomic_load(&s_play_run);
    sample.opus = s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K;
    sample.down_rx = sample.opus ? atomic_load(&s_opus_received_frames)
                                 : s_alaw_received_packets;
    sample.down_wr = atomic_load(&s_downlink_frames);
    sample.down_drop = s_dropped_bytes;
    sample.down_q = (uint32_t)(sample.opus ? s_opus_count : s_ring_count);
    sample.down_peak = (uint32_t)(sample.opus ? s_opus_queue_peak
                                              : s_alaw_queue_peak_bytes);
    rtos_unlock_mutex(&s_ring_mutex);
    /* The standalone SDK has no private TGTRP snapshot callback. */
    sample.trp_rc = -1;
#if XIAOTAI_AUDIO_BLACKBOX
    if (sample.active && sample.opus)
        xbb_transport(sample.at_ms, sample.epoch, sample.trp_rc, NULL);
#endif
    (void)xiaotai_diag_net_submit(&sample);
}
#endif

uint32_t xiaotai_audio_playback_columns(void)
{
    if (!atomic_load_explicit(&s_running, memory_order_acquire) ||
        atomic_load_explicit(&s_speaker_muted, memory_order_acquire) ||
        atomic_load_explicit(&s_volume, memory_order_acquire) == 0U)
        return 0U;
    uint32_t at_ms = atomic_load_explicit(&s_playback_columns_at_ms,
                                           memory_order_acquire);
    if (at_ms == 0U || (uint32_t)(rtos_get_time() - at_ms) > 200U)
        return 0U;
    return atomic_load_explicit(&s_playback_columns, memory_order_relaxed);
}

void xiaotai_audio_set_volume(unsigned level)
{
    if (level > 10U) level = 10U;
    atomic_store_explicit(&s_volume, level, memory_order_release);
    const xiaotai_board_audio_adapter_t *board = xiaotai_board_audio_adapter();
    if (board && board->set_volume)
        (void)board->set_volume(board->context, level * 10U);
}

unsigned xiaotai_audio_volume(void)
{
    return atomic_load_explicit(&s_volume, memory_order_acquire);
}

void xiaotai_audio_set_speaker_muted(bool muted)
{
    atomic_store_explicit(&s_speaker_muted, muted, memory_order_release);
    if (s_board_audio == NULL) s_board_audio = xiaotai_board_audio_adapter();
    if (s_board_audio != NULL && s_board_audio->set_muted != NULL) {
        (void)s_board_audio->set_muted(s_board_audio->context, muted);
    }
}

void xiaotai_audio_set_microphone_muted(bool muted)
{
    bool previous = atomic_exchange_explicit(&s_microphone_muted, muted,
                                             memory_order_acq_rel);
    if (previous != muted) atomic_fetch_add(&s_uplink_epoch, 1);
}

int xiaotai_audio_set_microphone_sensitivity(unsigned sensitivity)
{
    if (sensitivity < XIAOTAI_MIC_SENSITIVITY_MIN ||
        sensitivity > XIAOTAI_MIC_SENSITIVITY_MAX) {
        return BK_ERR_PARAM;
    }
    if (s_board_audio == NULL) s_board_audio = xiaotai_board_audio_adapter();
    if (s_board_audio == NULL || s_board_audio->set_capture_gain == NULL) {
        return BK_ERR_NOT_SUPPORT;
    }
    unsigned gain = xiaotai_audio_adc_gain_for_sensitivity(sensitivity);
    int rc = s_board_audio->set_capture_gain(s_board_audio->context, gain);
    BK_LOGI(TAG, "microphone sensitivity=%u adc-gain=0x%02x rc=%d\n",
            sensitivity, gain, rc);
    return rc;
}

void xiaotai_audio_set_uplink_enabled(bool enabled)
{
    bool previous = atomic_exchange_explicit(&s_uplink_enabled, enabled,
                                             memory_order_acq_rel);
    if (previous != enabled) atomic_fetch_add(&s_uplink_epoch, 1);
}

bool xiaotai_audio_uplink_enabled(void)
{
    return atomic_load_explicit(&s_uplink_enabled, memory_order_acquire);
}
