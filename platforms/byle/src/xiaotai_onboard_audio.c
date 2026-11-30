/* Board audio adapter for the Byle ACE86S: ADC MIC_0 capture + DAC H1 play.
 *
 * The ADC output handler runs from the audio IRQ; it only copies into a ring
 * buffer guarded by a critical section. read_pcm() polls the ring at the Byle
 * 10 ms tick, which is below the 20 ms frame period used by every codec. */
#include "xiaotai_board_audio.h"

#include "byle_compat.h"
#include "xiaotai_log.h"

#include <string.h>

#include "media/includes.h"
#include "audio_def.h"
#include "audio_way.h"

#define TAG "xiaotai_board_audio"
#define RING_FRAMES 16U
#define CAPTURE_GAIN_DEFAULT 0x2d
#define CAPTURE_GAIN_MAX 0x3f

extern struct audio_adc_hdl adc_hdl;

typedef struct {
    struct adc_mic_ch mic;
    struct audio_adc_output_hdl output;
    bool adc_open;
    bool dac_open;
    bool started;
    uint32_t sample_rate;
    size_t frame_samples;
    s16 *ring;
    size_t ring_samples;
    volatile size_t head;
    volatile size_t tail;
    volatile size_t count;
    volatile uint32_t overflows;
    volatile bool capture_running;
    unsigned capture_gain;
    unsigned volume;
    bool muted;
} byle_audio_t;

static byle_audio_t s_audio;

static void audio_capture_handler(void *priv, s16 *data, int len)
{
    byle_audio_t *audio = (byle_audio_t *)priv;
    if (audio == NULL || data == NULL || len <= 0) return;
    size_t samples = (size_t)len / sizeof(s16);
    CPU_CRITICAL_ENTER();
    if (audio->count + samples > audio->ring_samples) {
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

    int rc = audio_adc_mic_open(&audio->mic, AUDIO_ADC_MIC_CH, &adc_hdl);
    if (rc != 0) {
        BK_LOGE(TAG, "mic open failed rc=%d\n", rc);
        return rc;
    }
    audio->adc_open = true;
    (void)audio_adc_mic_set_sample_rate(&audio->mic, (int)audio->sample_rate);
    (void)audio_adc_mic_set_gain(&audio->mic,
                                 audio->capture_gain == 0U ? CAPTURE_GAIN_DEFAULT
                                                          : (int)audio->capture_gain);
    s16 *adc_buf = (s16 *)calloc(audio->frame_samples * 2U, sizeof(s16));
    if (adc_buf == NULL) return -3;
    (void)audio_adc_mic_set_buffs(&audio->mic, adc_buf,
                                  (u16)(audio->frame_samples * 2U), 2);
    audio->output.priv = audio;
    audio->output.handler = audio_capture_handler;
    audio_adc_add_output_handler(&adc_hdl, &audio->output);
    rc = audio_adc_mic_start(&audio->mic);
    if (rc != 0) {
        BK_LOGE(TAG, "mic start failed rc=%d\n", rc);
        return rc;
    }
    audio->capture_running = true;

    rc = audio_way_open(AUDIO_WAY_TYPE_DAC);
    if (rc != 0 && rc != -100 /* already open */) {
        BK_LOGW(TAG, "dac open rc=%d\n", rc);
    } else {
        audio->dac_open = true;
    }
    (void)audio_way_set_channel_num(AUDIO_WAY_TYPE_DAC, 1);
    (void)audio_way_set_sample_rate(AUDIO_WAY_TYPE_DAC, audio->sample_rate);
    (void)audio_way_start(AUDIO_WAY_TYPE_DAC);
    audio->started = true;
    BK_LOGI(TAG, "started rate=%u frame=%u\n", (unsigned)audio->sample_rate,
            (unsigned)audio->frame_samples);
    return 0;
}

static int adapter_request_stop(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL) return -1;
    audio->capture_running = false;
    return 0;
}

static int adapter_stop(void *context)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL) return -1;
    if (audio->adc_open) {
        audio_adc_del_output_handler(&adc_hdl, &audio->output);
        (void)audio_adc_mic_close(&audio->mic);
        audio->adc_open = false;
    }
    if (audio->dac_open) {
        (void)audio_way_stop(AUDIO_WAY_TYPE_DAC);
        (void)audio_way_close(AUDIO_WAY_TYPE_DAC);
        audio->dac_open = false;
    }
    audio->started = false;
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
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || samples == NULL || bytes_read == NULL) return -2;
    *bytes_read = 0;
    size_t wanted = frames;
    unsigned waited = 0;
    while (waited < 1000U) {
        CPU_CRITICAL_ENTER();
        size_t available = audio->count;
        size_t take = available < wanted ? available : wanted;
        for (size_t i = 0; i < take; ++i) {
            samples[i] = audio->ring[audio->tail];
            audio->tail = (audio->tail + 1U) % audio->ring_samples;
        }
        audio->count -= take;
        CPU_CRITICAL_EXIT();
        if (take > 0U) {
            *bytes_read = take * sizeof(int16_t);
            return 0;
        }
        os_time_dly(1);
        waited += 10U;
    }
    return -1;
}

static int adapter_write_pcm(void *context, const int16_t *samples,
                             size_t frames, size_t *bytes_written)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || samples == NULL || bytes_written == NULL) return -2;
    *bytes_written = 0;
    if (!audio->started) return -1;
    if (audio->muted) {
        *bytes_written = frames * sizeof(int16_t);
        return 0;
    }
    int rc = audio_way_output_write((s16 *)samples, (int)(frames * sizeof(int16_t)));
    if (rc < 0) return rc;
    *bytes_written = frames * sizeof(int16_t);
    return 0;
}

static int adapter_set_capture_gain(void *context, unsigned gain)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || gain > CAPTURE_GAIN_MAX) return -2;
    audio->capture_gain = gain;
    if (audio->adc_open) (void)audio_adc_mic_set_gain(&audio->mic, (int)gain);
    return 0;
}

static int adapter_set_volume(void *context, unsigned percent)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL || percent > 100U) return -2;
    audio->volume = percent;
    return 0;
}

static int adapter_set_muted(void *context, bool muted)
{
    byle_audio_t *audio = (byle_audio_t *)context;
    if (audio == NULL) return -2;
    audio->muted = muted;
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

bk_err_t xiaotai_board_prompt_audio_start(void)
{
    if (!s_audio.dac_open) {
        int rc = audio_way_open(AUDIO_WAY_TYPE_DAC);
        if (rc != 0 && rc != -100) return rc;
        s_audio.dac_open = true;
    }
    (void)audio_way_set_channel_num(AUDIO_WAY_TYPE_DAC, 1);
    (void)audio_way_set_sample_rate(AUDIO_WAY_TYPE_DAC, 8000U);
    (void)audio_way_start(AUDIO_WAY_TYPE_DAC);
    return 0;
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
    if (s_audio.sample_rate != 0U) {
        (void)audio_way_set_sample_rate(AUDIO_WAY_TYPE_DAC, s_audio.sample_rate);
        (void)audio_way_start(AUDIO_WAY_TYPE_DAC);
    }
}

