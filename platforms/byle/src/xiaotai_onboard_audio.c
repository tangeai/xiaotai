#include "xiaotai_start209.h"
#include "xiaotai_build_identity.h"
/* Board audio adapter for the Byle ACE86S: ADC MIC_0 capture + DAC H1 play.
 *
 * The ADC output handler runs from the audio IRQ; it only copies into a ring
 * buffer guarded by a critical section. read_pcm() polls the ring at the Byle
 * 10 ms tick, which is below the 20 ms frame period used by every codec. */
#include "xiaotai_board_audio.h"

#include "byle_compat.h"
#include "byle_osal.h"
#include "xiaotai_audio_arbiter.h"
#include "xiaotai_log.h"
#include "xiaotai_wake.h"
#include "xiaotai_capture142.h"
#include "xiaotai_audio_blackbox.h"
#include "xiaotai_quiet_log.h"

#include <string.h>
#include <stdatomic.h>

#include "media/includes.h"
#include "audio_config.h"
#include "audio_def.h"
#include "audio_enc.h"
#include "audio_pa_app/byle_audio_pa.h"
#include "audio_way.h"
#ifdef XIAOTAI_PERF195
#include "clock_cfg.h"
#include "asm/clock.h"
#if (XIAOTAI_DIAG_PROFILE < 195 || XIAOTAI_DIAG_PROFILE > 209) || !defined(XIAOTAI_AEC194) || (!defined(XIAOTAI_DIAG191) && !defined(XIAOTAI_LEAN205))
#error 195 requires the existing DAC, task timing and diagnostic adapters
#endif
#endif

#define TAG "xiaotai_board_audio"
#define RING_FRAMES 16U
#define CAPTURE_GAIN_DEFAULT 10U
#define CAPTURE_GAIN_MAX 19U

extern struct audio_adc_hdl adc_hdl;

typedef struct {
    struct adc_mic_ch mic;
    struct audio_adc_output_hdl output;
    bool adc_open;
    bool adc_handler_added;
    bool mic_powered;
    atomic_bool dac_open;
    bool dialogue_pa_active;
    bool started;
    uint32_t sample_rate;
    size_t frame_samples;
    s16 *adc_buffer;
    s16 *ring;
    size_t ring_samples;
    volatile size_t head;
    volatile size_t tail;
    volatile size_t count;
    volatile uint32_t overflows;
    volatile bool capture_running;
    unsigned capture_gain;
    bool capture_gain_set;
    atomic_uint volume;
    atomic_bool muted;
} byle_audio_t;

static byle_audio_t s_audio;

/* Raw DAC streams bypass the SDK decoder. Reapply after each open. The SDK
 * derives its own network tones from the music level, even while idle.
 * Keep the full-scale PCM and internal DAC reference on the same gain path. */
static int8_t apply_prompt_volume(byle_audio_t *audio, bool manual)
{
    unsigned limit = get_max_sys_vol();
    if (limit > SYS_MAX_VOL) limit = SYS_MAX_VOL;
    unsigned percent = atomic_load(&audio->volume);
    if (atomic_load(&audio->muted)) percent = 0U;
    /* Explicit key request only. Never persist this level in product settings. */
    if (manual && !percent) percent = 40U;
    unsigned level = (percent * limit + 50U) / 100U;
    if (percent && limit && !level) level = 1U;
    app_audio_set_volume(audio->dac_open ? APP_AUDIO_CURRENT_STATE : APP_AUDIO_STATE_MUSIC,
                         (int8_t)level, 1);
    return (int8_t)level;
}

static int8_t apply_output_volume(byle_audio_t *audio)
{
    return apply_prompt_volume(audio, false);
}

#ifdef XIAOTAI_204D1
#include "tone_player.h"
#include "xiaotai_net_prompt.h"

#include "xiaotai_handoff202.h"
#include "xiaotai_net_tone209.inc"
#endif
#if XIAOTAI_AUDIO_BLACKBOX
#if !XIAOTAI_QUIET_LOG
#error "blackbox comparison requires quiet logging"
#endif
#define XBB_STORAGE __attribute__((used,section(".sram_spinlock_section")))
#define XBB_NATIVE 1
#define XBB6_ENABLED 1
#define XBB7_ENABLED 1
#include "xiaotai_xbb6.inc"
#define XBB_OUTPUT(text) xiaotai_quiet_summary_text(text)
#define XBB_BUFFER() (s_audio.dac_open ? sound_pcm_device_buffered_len((void *)AUDIO_WAY_TYPE_DAC) : -1)
#define XBB_CLOCK() jiffies_msec()
#define XBB_PHYSICAL() byle_get_free_physical_bytes()
#define XBB_HEAP() rtos_get_free_heap_size()
#define XBB_START_MEMORY_TIMER(cb) sys_timer_add(NULL,(cb),1000)
#define XBB_PAUSE_OUTPUT() rtos_delay_milliseconds(10)
#if XIAOTAI_XBB_SUMMARY_TASK
static OS_SEM s_xbb_summary_sem;
static beken_thread_t s_xbb_summary_thread;
static int xbb_start_summary_task(void (*entry)(void *))
{
    int rc=os_sem_create(&s_xbb_summary_sem,0);
    if(rc)return rc;
    rc=rtos_create_sram_thread(&s_xbb_summary_thread,4,"xbb_summary",entry,4096,NULL);
    if(rc)(void)os_sem_del(&s_xbb_summary_sem,0);
    return rc;
}
#define XBB_START_SUMMARY_TASK(cb) xbb_start_summary_task(cb)
#ifdef XIAOTAI_DIAG193
/* A lost cross-core notification must not strand the one-slot handoff.
 * Recheck it once per second in the existing worker, without a timer. */
#define XBB_SUMMARY_WAIT() os_sem_pend(&s_xbb_summary_sem,100)
#define XBB_SUMMARY_WAKE() os_sem_post(&s_xbb_summary_sem)
#else
#define XBB_SUMMARY_WAIT() ((void)os_sem_pend(&s_xbb_summary_sem,0))
#define XBB_SUMMARY_WAKE() ((void)os_sem_post(&s_xbb_summary_sem))
#endif
#endif
#include "xiaotai_audio_blackbox.inc"
/* Same ABI as the SDK weak definition. Driver spinlock is already held.
 * Preserve SDK resume FIRST; then only publish counters/timestamps. */
void audio_dac_wakeup_irq_handler(void *priv)
{
    (void)priv;
    audio_way_resume();
    xbb_irq_at(jiffies_msec());
}
#else
#include "byle_transport.inc"
#endif
static byle_capture142_t s_capture142 __attribute__((section(".sram_spinlock_section"))); /* existing ADC critical section */

/* PA state the prompt inherited, plus whether this prompt holds the SDK
 * auto-mute off. */
static bool s_prompt_pa_muted;
static bool s_prompt_pa_hold, s_prompt_manual;

static void audio_capture_handler(void *priv, s16 *data, int len)
{
    byle_audio_t *audio = (byle_audio_t *)priv;
    if (audio == NULL || data == NULL || len <= 0) return;
    size_t samples = (size_t)len / sizeof(s16);
    CPU_CRITICAL_ENTER();
    if (!audio->capture_running) {
        CPU_CRITICAL_EXIT();
        return;
    }
    uint32_t now=jiffies_msec();
    if(!s_capture142.callbacks){s_capture142.first_ms=now;s_capture142.first_samples=(uint32_t)samples;}
    s_capture142.last_ms=now;s_capture142.callbacks++;s_capture142.produced+=(uint32_t)samples;
    if (audio->count + samples > audio->ring_samples) {
        s_capture142.overflow_samples+=(uint32_t)samples;
        ++audio->overflows;
        CPU_CRITICAL_EXIT();
        return;
    }
    for (size_t i = 0; i < samples; ++i) {
        audio->ring[audio->head] = data[i];
        audio->head = (audio->head + 1U) % audio->ring_samples;
    }
    audio->count += samples;
    CPU_CRITICAL_EXIT();
}

static int adapter_configure(void *context, uint32_t sample_rate_hz,
                             size_t frame_samples)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || audio->started) return -2;
    if ((sample_rate_hz != 8000U && sample_rate_hz != 16000U) ||
        frame_samples == 0U || frame_samples > 960U) {
        return -2;
    }
    audio->sample_rate = sample_rate_hz;
    audio->frame_samples = frame_samples;
    return 0;
}

#ifdef XIAOTAI_AEC194
static bool want194,using194;
#ifdef XIAOTAI_VOICE204
static unsigned last_write204;
extern void x204_gain(unsigned,unsigned);
extern void x204_resume(unsigned);
#endif
#ifdef XIAOTAI_195D1
unsigned x195d_boot_hz(void){return x195_hz();}
#endif
extern int x194_open(unsigned rate,void (*sink)(s16 *,unsigned));
extern void x194_feed(s16 *,int);
extern void x194_close(void);
extern unsigned x194_take(unsigned,unsigned);
extern void x194_write(unsigned);
void x194_select(int ai){want194=ai!=0;}
static void x194_pcm(s16 *pcm,unsigned len){audio_capture_handler(&s_audio,pcm,(int)len);}
static void x194_adc(void *context,s16 *pcm,int len)
{
    byle_audio_t *audio=context;
    if(audio->capture_running)x194_feed(pcm,len);
}
#endif
static int adapter_start_adc(byle_audio_t *audio)
{
    unsigned dma_points=audio->frame_samples;
#ifdef XIAOTAI_AEC194
    if(using194)dma_points=256;
#endif
    int rc = audio_adc_mic_set_buffs(&audio->mic, audio->adc_buffer,
                                (u16)(dma_points * 2U), 2);
    if (rc != 0) {
        BK_LOGE(TAG, "mic DMA setup failed rc=%d\n", rc);
        return rc;
    }
    audio->output.priv = audio;
    audio->output.handler = audio_capture_handler;
#ifdef XIAOTAI_AEC194
    if(using194)audio->output.handler=x194_adc;
#endif
    audio_adc_add_output_handler(&adc_hdl, &audio->output);
    audio->adc_handler_added = true;
    rc = audio_adc_mic_start(&audio->mic);
    if (rc != 0) {
        BK_LOGE(TAG, "mic start failed rc=%d\n", rc);
        return rc;
    }
    audio->capture_running = true;
    return 0;
}

static int adapter_start(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || audio->started) return 0;
    if (audio->sample_rate == 0U) audio->sample_rate = 8000U;
    if (audio->frame_samples == 0U) audio->frame_samples = 320U;

    size_t ring_samples = audio->frame_samples * RING_FRAMES;
    if (audio->ring == NULL || audio->ring_samples < ring_samples) {
        free(audio->ring);
        audio->ring = (s16 *)calloc(ring_samples, sizeof(s16));
        if (audio->ring == NULL) return -3;
        audio->ring_samples = ring_samples;
    }
    audio->head = audio->tail = audio->count = 0;
    memset(&s_capture142,0,sizeof(s_capture142));audio->overflows=0;

    audio->adc_buffer = (s16 *)calloc(audio->frame_samples * 2U, sizeof(s16));
    if (audio->adc_buffer == NULL) return -3;
#ifdef XIAOTAI_PERF195
    unsigned wake_hz=want194?x195_hz():0;
    if(want194){X195D("take");}
#endif
    int rc = xiaotai_wake_release_mic();
    if (rc != 0) return rc;
#ifdef XIAOTAI_PERF195
    if(want194){
        X195D("released");
        x195_begin(wake_hz);
#ifdef XIAOTAI_195D1
        if(p195.after==192000000U){X195D("clk192");}else{X195D("clk_other");}
#endif
    }
#endif
    audio_mic_pwr_ctl(MIC_PWR_ON);
    audio->mic_powered = true;
    rc = audio_adc_mic_open(&audio->mic, AUDIO_ADC_MIC_CH, &adc_hdl);
    if (rc != 0) {
        BK_LOGE(TAG, "mic open failed rc=%d\n", rc);
        return rc;
    }
    audio->adc_open = true;
    rc = audio_adc_mic_set_sample_rate(&audio->mic, (int)audio->sample_rate);
    if (rc != 0) {
        BK_LOGE(TAG, "mic rate configuration failed rc=%d\n", rc);
        return rc;
    }
    unsigned gain=audio->capture_gain_set?audio->capture_gain:CAPTURE_GAIN_DEFAULT;
    rc=audio_adc_mic_set_gain(&audio->mic,(int)gain);
    if(rc!=0){BK_LOGE(TAG,"mic gain failed level=%u rc=%d\n",gain,rc);return rc;}
    audio->capture_gain=gain;audio->capture_gain_set=true;
#ifdef XIAOTAI_AEC194
    using194=false;
    if(!want194)
#endif
    {
        rc=adapter_start_adc(audio);
        if(rc)return rc;
    }

    rc = audio_way_open(AUDIO_WAY_TYPE_DAC);
    if (rc != 0 && rc != AUDIO_WAY_ERR_ALREADY_OPEN) {
        BK_LOGE(TAG, "DAC open failed rc=%d\n", rc);
        return rc;
    }
    audio->dac_open = true;
    int channels = audio_way_set_channel_num(AUDIO_WAY_TYPE_DAC, 1);
    int rate = audio_way_set_sample_rate(AUDIO_WAY_TYPE_DAC, audio->sample_rate);
    if (rate < 0) {
        BK_LOGE(TAG, "DAC configure failed channels_rc=%d rate_rc=%d\n",
                channels, rate);
        return rate;
    }
    /* Match audio_app_stream after the stock boot tone has shut down. */
    int power = audio_way_ioctrl(AUDIO_WAY_TYPE_DAC, SNDCTL_IOCTL_POWER_ON, NULL);
    if (power < 0) {
        BK_LOGE(TAG, "DAC power on failed rc=%d\n", power);
        return power;
    }
    int8_t hardware_volume = apply_output_volume(&s_audio);
    (void)hardware_volume;
    rc = audio_way_start(AUDIO_WAY_TYPE_DAC);
    BK_LOGI(TAG, "XAO start rc=%d power=%d ch=%d requested=%d hardware=%d volume=%d\n",
            rc, power, channels, rate, audio_way_get_sample_rate(AUDIO_WAY_TYPE_DAC),
            hardware_volume);
    if (rc < 0) return rc;
#ifdef XIAOTAI_AEC194
    if(want194){
        int actual=audio_way_get_sample_rate(AUDIO_WAY_TYPE_DAC);
        X195D("dac");
        using194=(x194_open((unsigned)actual,x194_pcm)==0);
#ifdef XIAOTAI_VOICE204
        last_write204=0;
        if(using194)x204_gain(audio->capture_gain,(*(volatile unsigned *)16648768u)&31u);
#endif
#if defined(XIAOTAI_195D2) && defined(XIAOTAI_195D2_COMPARE)
        extern unsigned x195q_mode(void);
        if(!using194){X195D("bypass");}
        else if(x195q_mode()==1U){X195D("raw");}
        else if(x195q_mode()==2U){X195D("ans_off");}
        else {X195D("ans_on");}
#else
#ifdef XIAOTAI_WECHAT_ANS
        extern int x195_is_wechat(void);
        if(x195_is_wechat()){
#ifdef XIAOTAI_WX196
            extern unsigned x196_round(void);
            switch(using194?x196_round():0){
            case 1: X195D("wx1_raw");break;
            case 2: X195D("wx2_off");break;
            case 3: X195D("wx3_aec");break;
            case 4: X195D("wx4_pace");break;
            default: X195D("wx_error");return -1;
            }
#else
            if(using194){X195D("wx_aec");}else{X195D("wx_bypass");}
#endif
        }else
#endif
        if(using194){X195D("aec");}
#ifdef XIAOTAI_WX196
        else{X195D("aec_error");return -1;}
#else
        else{X195D("bypass");}
#endif
#endif
        rc=adapter_start_adc(audio);
        if(rc)return rc;
        X195D("adc");
    }
#endif
    /* The raw PCM path bypasses the AI demo's decoder-start event. */
    bool pa_was_muted = is_pa_mute();
    user_unmute(false);
    audio->dialogue_pa_active = true;
    BK_LOGI(TAG, "dialogue PA unmute previous=%d current=%d\n",
            pa_was_muted, is_pa_mute());
    audio->started = true;
    /* Product media owns both the output and the microphone, but only once the
     * wake engine really released the ADC (xiaotai_wake_release_mic ran first). */
    xiaotai_audio_arbiter_note_adc_acquire(XIAOTAI_AUDIO_OWNER_DIALOGUE,
                                           "media-start");
    xiaotai_audio_arbiter_note_dac_acquire(XIAOTAI_AUDIO_OWNER_DIALOGUE,
                                           "media-start");
    BK_LOGI(TAG, "started rate=%u frame=%u\n", (unsigned)audio->sample_rate,
            (unsigned)audio->frame_samples);
    return 0;
}

static int adapter_request_stop(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL) return -1;
    CPU_CRITICAL_ENTER();
    audio->capture_running = false;
    CPU_CRITICAL_EXIT();
    return 0;
}

static int adapter_stop(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL) return -1;
    (void)adapter_request_stop(audio);
    if (audio->adc_handler_added) {
        audio_adc_del_output_handler(&adc_hdl, &audio->output);
        audio->adc_handler_added = false;
    }
    if (audio->adc_open) {
        int rc = audio_adc_mic_close(&audio->mic);
        BK_LOGI(TAG, "XiaoTai microphone closed rc=%d\n", rc);
        audio->adc_open = false;
    }
#ifdef XIAOTAI_AEC194
    if(using194){x194_close();using194=false;}
#endif
    free(audio->adc_buffer);
    audio->adc_buffer = NULL;
    if (audio->mic_powered) {
        audio_mic_pwr_ctl(MIC_PWR_OFF);
        audio->mic_powered = false;
    }
    if (audio->dialogue_pa_active) {
        /* Match the SDK tone path when the board returns to idle. */
        user_mute(1);
        audio->dialogue_pa_active = false;
        BK_LOGI(TAG, "dialogue PA idle mute=%d\n", is_pa_mute());
    }
    if (audio->dac_open) {
        (void)audio_way_stop(AUDIO_WAY_TYPE_DAC);
        (void)audio_way_close(AUDIO_WAY_TYPE_DAC);
        audio->dac_open = false;
    }
#ifdef XIAOTAI_PERF195
    x195_end();
    if(want194){X195D("stop");}
#endif
    audio->started = false;
    /* Release the media claims before KWS takes the microphone back, otherwise
     * the arbiter sees the handover from the wrong side. */
    xiaotai_audio_arbiter_note_dac_release(XIAOTAI_AUDIO_OWNER_DIALOGUE,
                                          "media-stop");
    xiaotai_audio_arbiter_note_adc_release(XIAOTAI_AUDIO_OWNER_DIALOGUE,
                                          "media-stop");
    xiaotai_wake_restore_mic();
    BK_LOGI(TAG, "stopped overflows=%u\n", (unsigned)audio->overflows);
    return 0;
}

static bool adapter_ready(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    return audio != NULL && audio->started;
}

static xiaotai_board_audio_format_t adapter_format(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    xiaotai_board_audio_format_t format = {
        .sample_rate_hz = audio != NULL && audio->sample_rate != 0U ?
                          audio->sample_rate : 8000U,
        .capture_channels = 1,
        .playback_channels = 1,
        .capture_layout = XIAOTAI_CAPTURE_MONO_MIC,
    };
    return format;
}

static int adapter_read_pcm(void *context, int16_t *samples, size_t frames,
                            size_t *bytes_read)
{
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209)) && XIAOTAI_AUDIO_BLACKBOX
    xbb_store(x10_key+0,X7_SELF());
#endif
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || samples == NULL || bytes_read == NULL) return -2;
    *bytes_read = 0;
    size_t wanted = frames;
    unsigned waited = 0;
    while (waited < 1000U) {
        CPU_CRITICAL_ENTER();
        if (!audio->capture_running) {
            CPU_CRITICAL_EXIT();
            return -1;
        }
        size_t available = audio->count;
        size_t take = available < wanted ? available : wanted;
#ifdef XIAOTAI_AEC194
        if(using194)take=x194_take(available,wanted);
#endif
        for (size_t i = 0; i < take; ++i) {
            samples[i] = audio->ring[audio->tail];
            audio->tail = (audio->tail + 1U) % audio->ring_samples;
        }
        audio->count -= take;
        s_capture142.read_samples+=(uint32_t)take;
        if(take && take<wanted){s_capture142.short_reads++;s_capture142.short_samples+=(uint32_t)take;}
        CPU_CRITICAL_EXIT();
        if (take > 0U) {
#ifdef XIAOTAI_195D1
            /* The first complete read in the microphone task, outside the lock. */
            if(want194 && s_capture142.read_samples==take){X195D("pcm");}
#endif
            *bytes_read = take * sizeof(int16_t);
            return 0;
        }
        os_time_dly(1);
        waited += 10U;
    }
    s_capture142.read_errors++;
    return -1;
}

static int adapter_write_pcm(void *context, const int16_t *samples,
                             size_t frames, size_t *bytes_written)
{
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209)) && XIAOTAI_AUDIO_BLACKBOX
    xbb_store(x10_key+1,X7_SELF());
#endif
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || samples == NULL || bytes_written == NULL) return -2;
    *bytes_written = 0;
    if (!audio->started) return -1;
    CPU_CRITICAL_ENTER();
    bool stopping=!audio->capture_running;
    CPU_CRITICAL_EXIT();
    if (stopping) return -1;
    size_t wanted=frames*sizeof(*samples);
    xbb_write_before(jiffies_msec());
    int rc=audio_way_output_write((s16 *)samples,(int)wanted);
#ifdef XIAOTAI_AEC194
    if(using194 && rc>0){
        unsigned now=jiffies_msec();
#ifdef XIAOTAI_VOICE204
        if(!last_write204 || now-last_write204>=400U)x204_resume(is_pa_mute());
        last_write204=now;
#endif
        x194_write(now);
    }
#endif
    xbb_write_after(jiffies_msec(),(unsigned)wanted,rc);
    if (rc<0) return rc;
    if ((size_t)rc>wanted || (rc%sizeof(*samples))!=0) return -2;
    *bytes_written=(size_t)rc; /* legal partial/zero; caller owns retry/deadline */
    return 0;
}

static int adapter_set_capture_gain(void *context, unsigned gain)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || gain > CAPTURE_GAIN_MAX) return -2;
    int rc=audio->adc_open?audio_adc_mic_set_gain(&audio->mic,(int)gain):0;
    if(rc!=0)return rc;
    audio->capture_gain=gain;audio->capture_gain_set=true;
    return rc;
}

static int adapter_set_volume(void *context, unsigned percent)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || percent > 100U) return -2;
    atomic_store(&audio->volume, percent);
    apply_output_volume(audio);
    return 0;
}

static int adapter_set_muted(void *context, bool muted)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL) return -2;
    if (atomic_exchange(&audio->muted, muted) != muted)
        apply_output_volume(audio);
    return 0;
}

static bool adapter_capture_overflows(void *context, uint32_t *events)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || events == NULL) return false;
    *events = audio->overflows;
    return true;
}

const xiaotai_board_audio_adapter_t *xiaotai_board_audio_adapter(void)
{
    static const xiaotai_board_audio_adapter_t adapter = {
        .context = &s_audio,
        .configure = adapter_configure,
        .start = adapter_start,
        .request_stop = adapter_request_stop,
        .stop = adapter_stop,
        .ready = adapter_ready,
        .format = adapter_format,
        .read_pcm = adapter_read_pcm,
        .write_pcm = adapter_write_pcm,
        .set_capture_gain = adapter_set_capture_gain,
        .set_volume = adapter_set_volume,
        .set_muted = adapter_set_muted,
        .capture_overflows = adapter_capture_overflows,
    };
    return &adapter;
}

bk_err_t xiaotai_board_prompt_audio_start(bool manual)
{
    /* Every prompt reopens the DAC rather than reusing a previous way. When the
     * SDK auto-mutes an idle board it also parks the output, and a bare
     * audio_way_start() on that stale way accepted only ~35 ms of PCM and then
     * returned 0 forever (build 60, second announcement). */
    if (s_audio.dac_open) {
        (void)audio_way_stop(AUDIO_WAY_TYPE_DAC);
        (void)audio_way_close(AUDIO_WAY_TYPE_DAC);
        s_audio.dac_open = false;
    }
    int rc = audio_way_open(AUDIO_WAY_TYPE_DAC);
    if (rc != 0 && rc != -100) return rc;
    s_audio.dac_open = true;
    int channels_rc = audio_way_set_channel_num(AUDIO_WAY_TYPE_DAC, 1);
    int rate_rc = audio_way_set_sample_rate(AUDIO_WAY_TYPE_DAC, 8000U);
    if (channels_rc < 0) {
        /* The SDK also returns NO_WAY when the requested input is unchanged. */
        BK_LOGI(TAG, "prompt DAC channel config rc=%d hardware_channels=%d\n",
                channels_rc, audio_way_get_channel_num(AUDIO_WAY_TYPE_DAC));
    }
    if (rate_rc < 0) {
        BK_LOGE(TAG, "prompt DAC configure failed channels_rc=%d rate_rc=%d\n",
                channels_rc, rate_rc);
        return rate_rc;
    }
    rc = audio_way_start(AUDIO_WAY_TYPE_DAC);
    if (rc != BK_OK) return rc;
    /* The prompt path bypasses adapter_start, so it owns the amplifier and the
     * hardware volume itself. It must also hold the SDK auto-mute off: our raw
     * way writes are not an SDK audio stream, so the auto-mute timer reads "no
     * audio" about 1.4 s in and mutes the PA for the rest of the announcement
     * (build 59: 3 auto-mutes, 2 brief unmutes, then muted to the end). */
    s_prompt_pa_muted = is_pa_mute();
    s_prompt_pa_hold = true;
    user_disable_auto_mute();
    user_unmute(false);
    s_prompt_manual = manual;
    int8_t hardware_volume = apply_prompt_volume(&s_audio, manual);
    (void)hardware_volume;
    BK_LOGI(TAG, "prompt PA start inherited_mute=%d now_muted=%d volume=%d auto_mute=off\n",
            s_prompt_pa_muted, is_pa_mute(), hardware_volume);
    /* A prompt owns the output only; the wake engine keeps the microphone. */
    xiaotai_audio_arbiter_note_dac_acquire(XIAOTAI_AUDIO_OWNER_PROMPT, "prompt");
    return BK_OK;
}

int xiaotai_board_prompt_audio_write(const int16_t *samples, size_t frames)
{
    if (samples == NULL || frames == 0U) return -2;
    return audio_way_output_write((s16 *)samples,
                                  (int)(frames * sizeof(int16_t)));
}

void xiaotai_board_prompt_audio_stop(void)
{
    if (!s_audio.dac_open) return;
    (void)audio_way_stop(AUDIO_WAY_TYPE_DAC);
    (void)audio_way_close(AUDIO_WAY_TYPE_DAC);
    s_audio.dac_open = false;
    if (s_prompt_manual) {
        s_prompt_manual = false;
        (void)apply_output_volume(&s_audio);
    }
    if (s_prompt_pa_hold) {
        s_prompt_pa_hold = false;
        /* Hand the mute decision back to the SDK. Only re-mute when the prompt
         * inherited a muted PA; otherwise the SDK auto-mute owns it again. */
        if (s_prompt_pa_muted) {
            user_mute(1);
        } else {
            user_enable_auto_mute();
        }
        BK_LOGI(TAG, "prompt PA restored inherited_mute=%d muted=%d auto_mute=on\n",
                s_prompt_pa_muted, is_pa_mute());
    }
    xiaotai_audio_arbiter_note_dac_release(XIAOTAI_AUDIO_OWNER_PROMPT, "prompt");
}

bool xiaotai_board_audio_dac_open(void)
{
    return s_audio.dac_open;
}

bool xiaotai_board_audio_pa_muted(void)
{
    return is_pa_mute();
}


/* Snapshot only; never reprogram ADC/PLL clocks. Raw register encodings are
 * preserved because their full clock-tree interpretation needs vendor data. */
void byle_capture142_snapshot(byle_capture142_t *out)
{
    CPU_CRITICAL_ENTER();
    *out=s_capture142;out->overflow_events=s_audio.overflows;
    out->ring_samples=(uint32_t)s_audio.count;
    out->requested_rate=s_audio.sample_rate;out->handle_rate=s_audio.mic.sample_rate;
    out->gain=s_audio.capture_gain;
    CPU_CRITICAL_EXIT();
    out->adc_con=JL_AUDIO->ADC_CON;out->adc_con1=JL_AUDIO->ADC_CON1;
    out->aud_con=JL_AUDIO->AUD_CON;out->adda_con=JL_ADDA->ADA_CON0;
    out->pll_con=JL_PLL1->CON0;
    out->hardware_gain=(*(volatile unsigned *)16648768u)&31u;
}
void byle_capture142_discard(void)
{
    CPU_CRITICAL_ENTER();
    s_capture142.gate_flush_samples+=(uint32_t)s_audio.count;
    s_audio.tail=s_audio.head;s_audio.count=0;
    CPU_CRITICAL_EXIT();
}
