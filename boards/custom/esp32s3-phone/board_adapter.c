#include "board_adapter.h"

#include <stdatomic.h>
#include <string.h>

#include "board_config.h"

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "phone_board";

/* ============ 音频:INMP441 + MAX98357A 双 I2S ============ */

static i2s_chan_handle_t s_mic_chan;
static i2s_chan_handle_t s_spk_chan;
static atomic_bool s_audio_ready;
static bool s_mic_enabled;
static bool s_spk_enabled;
static atomic_uint s_mic_gain_cfg = AUDIO_MIC_DEFAULT_GAIN;
static atomic_uint s_volume_percent = 100U;
static atomic_bool s_muted;

/* PCM 放在 PSRAM，两个环分别锁住索引和样本；不在锁内调用 I2S。 */
typedef struct {
    int16_t *buf;
    int cap;
    int r;
    int w;
    portMUX_TYPE lock;
} phone_ring_t;

static phone_ring_t s_spk_ring = {.lock = portMUX_INITIALIZER_UNLOCKED};
static phone_ring_t s_ref_ring = {.lock = portMUX_INITIALIZER_UNLOCKED};
static int32_t *s_mic_raw;

static int ring_used_locked(const phone_ring_t *rg)
{
    int used = rg->w - rg->r;
    if (used < 0) {
        used += rg->cap;
    }
    return used;
}

static int ring_used(phone_ring_t *rg)
{
    portENTER_CRITICAL(&rg->lock);
    int used = ring_used_locked(rg);
    portEXIT_CRITICAL(&rg->lock);
    return used;
}

static void ring_write(phone_ring_t *rg, const int16_t *data, int count)
{
    portENTER_CRITICAL(&rg->lock);
    for (int i = 0; i < count; i++) {
        rg->buf[rg->w] = data[i];
        if (++rg->w == rg->cap) rg->w = 0;
        if (rg->w == rg->r) { /* 满则丢最旧 */
            if (++rg->r == rg->cap) rg->r = 0;
        }
    }
    portEXIT_CRITICAL(&rg->lock);
}

/* 读 n 个样本,不足补 0;返回实际读到的有效样本数 */
static int ring_read_fill(phone_ring_t *rg, int16_t *out, int count)
{
    portENTER_CRITICAL(&rg->lock);
    int used = ring_used_locked(rg);
    int n = count < used ? count : used;
    for (int i = 0; i < n; i++) {
        out[i] = rg->buf[rg->r];
        if (++rg->r == rg->cap) rg->r = 0;
    }
    portEXIT_CRITICAL(&rg->lock);
    if (n < count) {
        memset(out + n, 0, (size_t)(count - n) * sizeof(int16_t));
    }
    return n;
}

/* 通过预填静音为播放参考增加软件延迟。 */
static void ref_ring_reprime(void)
{
    /* The worker starts only after allocation and priming succeed. */
    memset(s_ref_ring.buf, 0, AUDIO_REF_DELAY_SAMPLES * sizeof(*s_ref_ring.buf));
    s_ref_ring.r = 0;
    s_ref_ring.w = AUDIO_REF_DELAY_SAMPLES;
}

static void phone_spk_task(void *arg)
{
    (void)arg;
    static int16_t chunk[320];
    static int16_t stereo[640];
    unsigned prefill_samples = 0;
    bool playing = false;
    for (;;) {
        int used = ring_used(&s_spk_ring);
        if (used == 0) {
            prefill_samples = 0;
            playing = false;
        } else if (used >= AUDIO_SPK_LEAD_SAMPLES + 320 ||
                   prefill_samples >= AUDIO_SPK_LEAD_SAMPLES) {
            playing = true;
        } else if (!playing) {
            prefill_samples += 320;
        }

        /* Wait for the 80 ms startup lead. Once playback starts, drain the
         * tail even if no more input arrives, and keep I2S clocked in silence. */
        if (playing) {
            (void)ring_read_fill(&s_spk_ring, chunk, 320);
        } else {
            memset(chunk, 0, sizeof(chunk));
        }
        for (int i = 0; i < 320; ++i) {
            stereo[i * 2] = chunk[i];
            stereo[i * 2 + 1] = chunk[i];
        }
        size_t written = 0;
        (void)i2s_channel_write(s_spk_chan, stereo, sizeof(stereo),
                                &written, pdMS_TO_TICKS(100));
        /* Match the playback reference to the frames accepted by I2S. */
        size_t accepted = written / (2 * sizeof(int16_t));
        memset(chunk + accepted, 0, (320 - accepted) * sizeof(int16_t));
        ring_write(&s_ref_ring, chunk, 320);
    }
}

static esp_err_t audio_i2s_init(void)
{
    /* RX:INMP441,32bit 立体声,数据在左声道 */
    i2s_chan_config_t rx_cfg = I2S_CHANNEL_DEFAULT_CONFIG(MIC_I2S_PORT, I2S_ROLE_MASTER);
    rx_cfg.dma_desc_num = MIC_I2S_DMA_DESC_NUM;
    rx_cfg.dma_frame_num = MIC_I2S_DMA_FRAME_NUM;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&rx_cfg, NULL, &s_mic_chan), TAG, "mic channel");

    i2s_std_config_t mic_std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_HW_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = MIC_BCLK,
            .ws = MIC_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = MIC_DIN,
            .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
        },
    };
    mic_std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_mic_chan, &mic_std), TAG, "mic std");

    /* TX:MAX98357A,16bit 立体声 */
    i2s_chan_config_t tx_cfg = I2S_CHANNEL_DEFAULT_CONFIG(SPK_I2S_PORT, I2S_ROLE_MASTER);
    tx_cfg.auto_clear = true; /* DMA 欠载自动补 0,保持时钟连续 */
    tx_cfg.dma_desc_num = SPK_I2S_DMA_DESC_NUM;
    tx_cfg.dma_frame_num = SPK_I2S_DMA_FRAME_NUM;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&tx_cfg, &s_spk_chan, NULL), TAG, "spk channel");

    i2s_std_config_t spk_std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_HW_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = SPK_BCLK,
            .ws = SPK_WS,
            .dout = SPK_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
        },
    };
    spk_std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_spk_chan, &spk_std), TAG, "spk std");

    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_mic_chan), TAG, "mic enable");
    s_mic_enabled = true;
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_spk_chan), TAG, "spk enable");
    s_spk_enabled = true;
    return ESP_OK;
}

static esp_err_t audio_buffers_alloc(void)
{
    s_spk_ring.buf = heap_caps_malloc(AUDIO_SPK_RING_SAMPLES * sizeof(int16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ref_ring.buf = heap_caps_malloc(AUDIO_REF_RING_SAMPLES * sizeof(int16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* 32bit 立体声原始帧:一次最多读 320 帧 × 8 字节 */
    s_mic_raw = heap_caps_malloc(320 * 2 * sizeof(int32_t),
                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (s_spk_ring.buf == NULL || s_ref_ring.buf == NULL || s_mic_raw == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_spk_ring.cap = AUDIO_SPK_RING_SAMPLES;
    s_ref_ring.cap = AUDIO_REF_RING_SAMPLES;
    s_spk_ring.r = s_spk_ring.w = 0;
    ref_ring_reprime();
    return ESP_OK;
}

/* INMP441 左声道以有符号 32 位采集，缩放后应用数字增益。 */
static esp_err_t mic_read_mono(int16_t *out, int count)
{
    const int32_t *raw = s_mic_raw;
    int32_t gain = (int32_t)s_mic_gain_cfg;
    int mult = gain > 0 ? (int)gain : 1;
    int off = 0;
    /* 一阶直流阻塞器:INMP441 有缓慢漂移的直流偏置(等效 ±100~900 计数,与语音
     * 同量级),污染唤醒模型 Mel 低频段。y[n] = x[n] - x[n-1] + (1-1/200)·y[n-1],
     * 约 13Hz @16kHz,只去直流不动语音。 */
    static int32_t s_dc_prev_in;
    static int32_t s_dc_prev_out;
    while (off < count) {
        int frames = count - off;
        if (frames > 320) {
            frames = 320;
        }
        size_t bytes_read = 0;
        esp_err_t err = i2s_channel_read(s_mic_chan, s_mic_raw,
                                         (size_t)frames * 2 * sizeof(int32_t),
                                         &bytes_read, pdMS_TO_TICKS(100));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "mic i2s read failed: %s", esp_err_to_name(err));
            return err;
        }
        int got = (int)(bytes_read / (2 * sizeof(int32_t)));
        if (got == 0) {
            return ESP_ERR_TIMEOUT;
        }
        for (int i = 0; i < got; i++) {
            /* IDF 6.1 already exposes the INMP441 slot as a signed int32
             * (verified on hardware: 0xfffff400 = -3072). Do not mask or
             * re-invent a sign bit; keep the division signed as well — an
             * unsigned /8U wrapped every negative sample to ~0x1fffffff and
             * the clamp then turned it into +32767 DC garbage. */
            int32_t x = (raw[i * 2] >> 18) * mult / 8;
            int32_t y = x - s_dc_prev_in + s_dc_prev_out - s_dc_prev_out / 200;
            s_dc_prev_in = x;
            s_dc_prev_out = y;
            if (y > 32767) {
                y = 32767;
            } else if (y < -32768) {
                y = -32768;
            }
            out[off + i] = (int16_t)y;
        }
        off += got;
    }
    return ESP_OK;
}

static void audio_init_rollback(void)
{
    if (s_spk_enabled) i2s_channel_disable(s_spk_chan);
    if (s_mic_enabled) i2s_channel_disable(s_mic_chan);
    if (s_spk_chan != NULL) i2s_del_channel(s_spk_chan);
    if (s_mic_chan != NULL) i2s_del_channel(s_mic_chan);
    s_spk_enabled = false;
    s_mic_enabled = false;
    s_spk_chan = NULL;
    s_mic_chan = NULL;
    heap_caps_free(s_spk_ring.buf);
    heap_caps_free(s_ref_ring.buf);
    heap_caps_free(s_mic_raw);
    s_spk_ring.buf = NULL;
    s_ref_ring.buf = NULL;
    s_mic_raw = NULL;
}

/* Startup is serialized by starter_media_init(). */
static esp_err_t phone_board_audio_init(void)
{
    if (s_audio_ready) {
        return ESP_OK;
    }
    esp_err_t err = audio_i2s_init();
    if (err == ESP_OK) {
        err = audio_buffers_alloc();
    }
    if (err == ESP_OK) {
        /* spk_task 与 AEC 采集任务(board_audio_tx, 优先级 7)同在 CPU1,而 AEC
         * 单帧处理可占 10~26ms。喇叭 I2S DMA 仅 20ms 深,spk 优先级若低于 AEC,
         * 会被饿到错过喂 DMA 的死线 → DMA 欠载补零(破音),且播放环排空变慢、
         * write_pcm 平均耗时超过实时(实测 27.8ms/20ms 帧),AI 下行队列溢出。
         * 喂 DMA 的工作量极小(拷 640B + 提交),提到 8 只短暂抢占 AEC,
         * 换取喇叭时钟连续与实时播放节拍。 */
        if (xTaskCreatePinnedToCore(phone_spk_task, "phone_spk", 3072, NULL, 8, NULL, 1) != pdPASS) {
            err = ESP_ERR_NO_MEM;
        }
    }
    s_audio_ready = (err == ESP_OK);
    if (err != ESP_OK) {
        audio_init_rollback();
        ESP_LOGE(TAG, "board audio init failed: %s", esp_err_to_name(err));
    }
    return err;
}

static bool phone_board_audio_ready(void)
{
    return s_audio_ready;
}

static xiaotai_board_audio_format_t phone_board_audio_format(void)
{
    return (xiaotai_board_audio_format_t){
        .sample_rate_hz = AUDIO_HW_SAMPLE_RATE_HZ,
        /* [麦克风, AEC 播放参考] 交织对——小钛 AEC 契约 */
        .capture_channels = 2U,
        .playback_channels = 2U,
        .capture_layout = XIAOTAI_CAPTURE_MIC_PLAYBACK_REFERENCE,
    };
}

static esp_err_t phone_board_audio_capture(int16_t *samples, size_t bytes)
{
    /* samples 为交织 [mic, ref] 双通道帧。媒体层按 AEC chunksize(≤1024)整块调用,
     * 本函数按 320 帧(20ms)分块循环,任意帧数都完整处理,不截断。 */
    if (!s_audio_ready || samples == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t frames = bytes / (2 * sizeof(int16_t));
    static int16_t mic[320];
    static int16_t ref[320];
    size_t off = 0;
    while (off < frames) {
        size_t n = frames - off;
        if (n > 320) {
            n = 320;
        }
        if (mic_read_mono(mic, (int)n) != ESP_OK) {
            return ESP_FAIL;
        }
        (void)ring_read_fill(&s_ref_ring, ref, (int)n);
        for (size_t i = 0; i < n; i++) {
            samples[(off + i) * 2] = mic[i];
            samples[(off + i) * 2 + 1] = ref[i];
        }
        off += n;
    }
    return ESP_OK;
}

static esp_err_t phone_board_audio_play(const int16_t *samples, size_t bytes)
{
    /* 媒体层依赖 write_pcm 阻塞在实时速率上做播放节拍(参考板 esp_codec_dev_write
     * 的行为):绑定提示音整段 9.6s 分块连写、块间不 sleep,若非阻塞倾倒,
     * 500ms 播放环会溢出丢数据,出来的是乱码噪音。
     * 按 320 帧分块写入,缓冲满时等 spk_task(恒以实时速率消费)腾出空间。 */
    if (!s_audio_ready || samples == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t frames = bytes / (2 * sizeof(int16_t));
    int32_t vol = s_muted ? 0 : (int32_t)s_volume_percent;
    int16_t mono[320];
    size_t off = 0;
    while (off < frames) {
        size_t n = frames - off;
        if (n > 320) {
            n = 320;
        }
        /* 背压:维持 lead 电平(80ms 前导+1 块)即等待,延迟恒定 ~100ms。
         * 若等"接近满"再阻塞,环会稳态停满 500ms → 通话多半秒延迟。
         * 正常等待 20ms/块(spk_task 每 20ms 消费 320);1 秒兜底防异常死锁 */
        const TickType_t wait_start = xTaskGetTickCount();
        while (ring_used(&s_spk_ring) >= (int)AUDIO_SPK_LEAD_SAMPLES + 320) {
            if (xTaskGetTickCount() - wait_start >= pdMS_TO_TICKS(1000)) {
                return ESP_ERR_TIMEOUT;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        for (size_t i = 0; i < n; i++) {
            /* 立体声下混为单声道,按音量缩放 */
            int32_t v = ((int32_t)samples[(off + i) * 2] +
                         samples[(off + i) * 2 + 1]) / 2;
            v = v * vol / 100;
            if (v > 32767) {
                v = 32767;
            } else if (v < -32768) {
                v = -32768;
            }
            mono[i] = (int16_t)v;
        }
        ring_write(&s_spk_ring, mono, (int)n);
        off += n;
    }
    return ESP_OK;
}

static esp_err_t phone_board_audio_set_volume(unsigned percent)
{
    if (percent > 100U) {
        return ESP_ERR_INVALID_ARG;
    }
    s_volume_percent = percent;
    return ESP_OK;
}

static esp_err_t phone_board_audio_set_muted(bool muted)
{
    s_muted = muted;
    return ESP_OK;
}

/* ============ 音频适配器(xiaotai 接口) ============ */

static int audio_adapter_start(void *context)
{
    (void)context;
    return phone_board_audio_init();
}

static bool audio_adapter_ready(void *context)
{
    (void)context;
    return phone_board_audio_ready();
}

static xiaotai_board_audio_format_t audio_adapter_format(void *context)
{
    (void)context;
    return phone_board_audio_format();
}

static int audio_adapter_read(void *context, int16_t *samples, size_t frames,
                              size_t *bytes_read)
{
    (void)context;
    xiaotai_board_audio_format_t format = phone_board_audio_format();
    size_t bytes = xiaotai_board_audio_capture_bytes_for_frames(&format, frames);
    int rc = phone_board_audio_capture(samples, bytes);
    if (bytes_read != NULL) {
        *bytes_read = rc == 0 ? bytes : 0U;
    }
    return rc;
}

static int audio_adapter_write(void *context, const int16_t *samples,
                              size_t frames, size_t *bytes_written)
{
    (void)context;
    xiaotai_board_audio_format_t format = phone_board_audio_format();
    size_t bytes = xiaotai_board_audio_playback_bytes_for_frames(&format, frames);
    int rc = phone_board_audio_play(samples, bytes);
    if (bytes_written != NULL) {
        *bytes_written = rc == 0 ? bytes : 0U;
    }
    return rc;
}

static int audio_adapter_set_capture_gain(void *context, unsigned gain)
{
    (void)context;
    /* 将产品的 18/24/30/33/36 档位映射到原 PR 的数字倍率 ×1/2/4/8/10。 */
    static const unsigned mult8_table[] = {8U, 16U, 32U, AUDIO_MIC_DEFAULT_GAIN, 80U};
    unsigned level = 0;
    if (gain >= 36U) {
        level = 4U;
    } else if (gain >= 33U) {
        level = 3U;
    } else if (gain >= 30U) {
        level = 2U;
    } else if (gain >= 24U) {
        level = 1U;
    }
    s_mic_gain_cfg = mult8_table[level];
    ESP_LOGI(TAG, "mic gain %u dB -> x%u/8", gain, mult8_table[level]);
    return ESP_OK;
}

static int audio_adapter_set_volume(void *context, unsigned percent)
{
    (void)context;
    return phone_board_audio_set_volume(percent);
}

static int audio_adapter_set_muted(void *context, bool muted)
{
    (void)context;
    return phone_board_audio_set_muted(muted);
}

const xiaotai_board_audio_adapter_t *phone_board_audio_adapter(void)
{
    static const xiaotai_board_audio_adapter_t adapter = {
        .start = audio_adapter_start,
        .ready = audio_adapter_ready,
        .format = audio_adapter_format,
        .read_pcm = audio_adapter_read,
        .write_pcm = audio_adapter_write,
        .set_capture_gain = audio_adapter_set_capture_gain,
        .set_volume = audio_adapter_set_volume,
        .set_muted = audio_adapter_set_muted,
    };
    return &adapter;
}
