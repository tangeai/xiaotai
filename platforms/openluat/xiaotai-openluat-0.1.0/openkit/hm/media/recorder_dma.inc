/* SPDX-License-Identifier: MIT
 * HM recorder only. The 3A path serves all duplex clients unchanged.
 * Keep I2S running between blocks. Stopping at every boundary can produce
 * a click, and waiting for the next 20-ms application callback loses audio
 * while the internal file system is busy. */
#include "liot_i2s.h"

#define REC_DMA_FRAMES 12U
#define REC_DMA_SAMPLES (REC_DMA_FRAMES * DEMO_AI_AUDIO_FRAME_SAMPLES)
#define REC_DMA_WAIT_MS 750U
_Static_assert(DEMO_AI_AUDIO_FRAME_SAMPLES == 320U &&
               REC_DMA_SAMPLES * sizeof(int16_t) < 8192U, "F9 I2S descriptor size");

static liot_sem_t s_rec_complete;
static bool s_rec_attach;

/* F9D_D 1.7.0: 3A stop releases the ES8311 bus, but non-3A close
 * only stops the codec. Keep one control reference across mode switches:
 * after a full 3A teardown the SDK cannot reacquire the bus reliably.
 * These functions manage only the control bus, never the PCM stream. */
extern int recorder_bus_acquire(unsigned lock);
extern int recorder_bus_release(unsigned lock);
static bool s_bus_ready;
static struct {
    bool open, running, worker;
    unsigned used, valid;
    uint32_t start_ms, stop_ms;
    int error;
} s_rec_dma;

static void recorder_irq(uint32_t event, uint32_t arg)
{
    (void)arg;
    if (event == 1U && s_rec_complete)
        (void)liot_rtos_semaphore_release(s_rec_complete);
}

/* The audio SDK installs a private callback with an unbounded wait for
 * Liot_AudioRecord. Substitute our completion only during this owner's
 * non-3A init. The SDK still owns codec setup and teardown. */
extern Liot_I2sErr_e __real_Liot_I2sInit(int8_t, Liot_I2sConfig_e *);
Liot_I2sErr_e __wrap_Liot_I2sInit(int8_t port, Liot_I2sConfig_e *cfg)
{
    if (s_rec_attach && !port && cfg && s_audio_owner == DEMO_AI_AUDIO_OWNER_RECORDER) {
        static Liot_I2sConfig_e input;
        input = *cfg;
        input.rxCb = recorder_irq;
        s_rec_attach = false;
        return __real_Liot_I2sInit(port, &input);
    }
    return __real_Liot_I2sInit(port, cfg);
}

/* OP_CONTROL and the recorder lease are held. Ask the existing AEC worker
 * to return idle RX through its normal verified stop barrier first. */
static int recorder_quiesce(void)
{
    if (!s_aec_hw_ready) return 0;
    liot_rtos_enter_critical();
    if (!s_stopped || s_aec_stop_requested || s_aec_worker_busy ||
        s_aec_stopping || s_aec_retiring || s_aec_capture_call_busy ||
        s_aec_play_active || s_recorder_rx_reset || s_aec_fault) {
        liot_rtos_exit_critical();
        return DEMO_AI_AUDIO_ERR_BUSY;
    }
    if (s_aec_running && !s_bus_ready) {
        /* OP_CONTROL excludes competing prepare/stop calls. Do not
         * invoke the vendor API while holding the scheduler lock. */
        liot_rtos_exit_critical();
        if (recorder_bus_acquire(1U)) return AEC_ERR_FAULT;
        s_bus_ready = true;
        liot_rtos_enter_critical();
    }
    if (s_aec_running) {
        s_recorder_rx_retire = true;
        s_recorder_rx_reset = true;
    }
    liot_rtos_exit_critical();
    uint32_t start = liot_rtos_get_running_time();
    while (s_recorder_rx_reset) {
        if (liot_rtos_get_running_time() - start >= AEC_START_TIMEOUT_MS)
            return AEC_ERR_TIMEOUT;
        liot_rtos_task_sleep_ms(2U);
    }
    if (s_aec_fault || s_aec_running || s_aec_worker_busy) return AEC_ERR_FAULT;
    if (Liot_AudioDeInit()) return AEC_ERR_FAULT;
    s_audio_ready = s_aec_hw_ready = false;
    return 0;
}

/* Reuse the recorder's capture memory under its exclusive lease. Each
 * descriptor covers 240 ms. A later owner cannot see these samples. */
#define REC_DMA_RING ((CAPTURE_STORAGE_FRAMES / REC_DMA_FRAMES) * REC_DMA_FRAMES)
_Static_assert(REC_DMA_RING >= REC_DMA_FRAMES * 3U, "recorder DMA ring");
static uint8_t *recorder_buffer(unsigned index)
{
    return (uint8_t *)(void *)&s_wx_capture_pcm +
           (index % REC_DMA_RING) * DEMO_AI_AUDIO_FRAME_BYTES;
}

static void recorder_receive(void *arg)
{
    (void)arg;
    int rc = 0;
    for (;;) {
        liot_rtos_enter_critical();
        bool stop = s_recorder_sealed;
        unsigned offset = s_rec_dma.valid;
        unsigned backlog = offset - s_rec_dma.used;
        liot_rtos_exit_critical();
        if (stop) break;
        if (backlog > REC_DMA_RING - REC_DMA_FRAMES) { rc = -1; break; }

        uint8_t *pcm = recorder_buffer(offset);
        uint32_t at = liot_rtos_get_running_time();
        liot_rtos_enter_critical();
        s_rec_dma.start_ms = at;
        liot_rtos_exit_critical();
        if (Liot_I2sReceive(0, pcm, REC_DMA_SAMPLES * sizeof(int16_t)) ||
            liot_rtos_semaphore_wait(s_rec_complete, REC_DMA_WAIT_MS)) {
            rc = -1;
            break;
        }
        liot_rtos_enter_critical();
        stop = s_recorder_sealed;
        uint32_t until = s_rec_dma.stop_ms;
        liot_rtos_exit_critical();
        unsigned samples = REC_DMA_SAMPLES;
        if (stop) {
            int32_t ms = (int32_t)(until - at);
            if (ms <= 0) break;
            if ((uint32_t)ms < REC_DMA_FRAMES * 20U) samples = (unsigned)ms * 16U;
        }
        unsigned frames = (samples + DEMO_AI_AUDIO_FRAME_SAMPLES - 1U) /
                          DEMO_AI_AUDIO_FRAME_SAMPLES;
        if (samples != REC_DMA_SAMPLES)
            memset(pcm + samples * sizeof(int16_t), 0,
                   frames * DEMO_AI_AUDIO_FRAME_BYTES - samples * sizeof(int16_t));
        liot_rtos_enter_critical();
        s_rec_dma.valid += frames;
        liot_rtos_exit_critical();
        if (stop) break;
    }
    liot_rtos_enter_critical();
    s_rec_dma.error = rc;
    s_rec_dma.worker = false;
    liot_rtos_exit_critical();
    liot_rtos_task_delete(NULL);
}

static int recorder_dma_start(uint8_t mic)
{
    if (!mic || s_rec_dma.open) return -1;
    if (!s_rec_complete && (liot_rtos_semaphore_create(&s_rec_complete, 0) ||
                            !s_rec_complete)) return -1;
    int rc = recorder_quiesce();
    if (rc) return rc;
    if (s_recorder_sealed) return 0;
    uint32_t pending = 0;
    if (liot_rtos_semaphore_get_cnt(s_rec_complete, &pending) || pending > 1U ||
        (pending && liot_rtos_semaphore_wait(s_rec_complete, 1U))) return -1;
    s_audio_config = (Liot_AudHwConfig_t){
        .i2cNum=0, .i2sNum=0, .paGpioNum=11, .codecType=L_AUD_ES8311,
        .channel=L_AUD_MONO_RIGHT, .role=L_AUD_ROLE_SLAVE, .mode=L_AUD_MODE_I2S,
        .frameSize=L_AUD_FRAMESIZE_16_16, .samples=L_AUD_16K_SAMPLES,
        .callback=audio_callback, .use3A=0
    };
    s_rec_attach = true;
    rc = Liot_AudioInit(&s_audio_config);
    bool attached = !s_rec_attach;
    s_rec_attach = false;
    if (rc) return -1;
    s_rec_dma.open = true;
    /* Raw init also acquires the bus. Balance that extra reference,
     * including the partial-start error paths after this point. */
    if (s_bus_ready) {
        if (recorder_bus_release(1U)) return AEC_ERR_FAULT;
    } else s_bus_ready = true;
    if (!attached || Liot_AudioSetVolume(0) || Liot_AudioSetCodecVolume(0) ||
        Liot_AudioSetMicVolume(s_mic_gain[mic], s_mic_volume[mic]) ||
        Liot_I2sStartStop(0, L_I2S_START_RECV)) return -1;
    s_rec_dma.running = true;
    liot_task_t task = NULL;
    s_rec_dma.worker = true;
    if (liot_rtos_task_create(&task, 8192U, 16, "hm_rx", recorder_receive, NULL) || !task) {
        s_rec_dma.worker = false;
        return -1;
    }
    return 0;
}

/* While Pause/Finish is pending keep every sample up to the event, even
 * when only part of a DMA block has arrived. Round only the last frame. */
static unsigned recorder_dma_seal_locked(void)
{
    if (!s_recorder_sealed) {
        s_rec_dma.stop_ms = liot_rtos_get_running_time();
        s_recorder_sealed = true;
    }
    return s_rec_dma.valid - s_rec_dma.used + (unsigned)s_rec_dma.worker;
}

static int recorder_dma_read(int16_t *pcm)
{
    uint32_t start = liot_rtos_get_running_time();
    for (;;) {
        liot_rtos_enter_critical();
        unsigned pos = s_rec_dma.used;
        bool ready = pos != s_rec_dma.valid;
        bool running = s_rec_dma.worker;
        int error = s_rec_dma.error;
        liot_rtos_exit_critical();
        if (ready) {
            memcpy(pcm, recorder_buffer(pos), DEMO_AI_AUDIO_FRAME_BYTES);
            liot_rtos_enter_critical();
            ++s_rec_dma.used;
            liot_rtos_exit_critical();
            return 0;
        }
        if (!running) return error ? error : DEMO_AI_AUDIO_ERR_CAPTURE_TIMEOUT;
        if (liot_rtos_get_running_time() - start >= REC_DMA_WAIT_MS + 100U) return -1;
        liot_rtos_task_sleep_ms(2U);
    }
}

/* Give the internal Flash operation a full receive window. Never hold
 * a lock across I/O or delay a final sync after Pause or Finish. */
void demo_ai_audio_recorder_sync_window(void)
{
    uint32_t wait = liot_rtos_get_running_time();
    for (;;) {
        liot_rtos_enter_critical();
        bool active = s_rec_dma.worker && !s_recorder_sealed;
        uint32_t at = s_rec_dma.start_ms;
        liot_rtos_exit_critical();
        uint32_t now = liot_rtos_get_running_time();
        if (!active || now - at <= 22U || now - wait >= REC_DMA_FRAMES * 20U + 8U) return;
        liot_rtos_task_sleep_ms(2U);
    }
}

static int recorder_dma_stop(void)
{
    liot_rtos_enter_critical();
    (void)recorder_dma_seal_locked();
    bool busy = s_rec_dma.worker;
    liot_rtos_exit_critical();
    if (busy) return DEMO_AI_AUDIO_ERR_BUSY;
    if (s_rec_dma.running) {
        if (Liot_I2sStartStop(0, L_I2S_STOP_RECV)) return DEMO_AI_AUDIO_ERR_BUSY;
        s_rec_dma.running = false;
    }
    if (Liot_AudioDeInit()) return DEMO_AI_AUDIO_ERR_BUSY;
    memset(s_wx_capture_pcm, 0, sizeof(s_wx_capture_pcm));
    liot_rtos_enter_critical();
    memset(&s_rec_dma, 0, sizeof(s_rec_dma));
    liot_rtos_exit_critical();
    return 0;
}
