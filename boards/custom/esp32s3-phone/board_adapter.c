#include "board_adapter.h"

#include <string.h>
#include <limits.h>

#include "board_bus.h"
#include "board_config.h"

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "xiaotai_board_audio.h"
#include "xiaotai_board_camera.h"

static const char *TAG = "phone_board";

/* ============ 总线 / 电源 ============ */

static bool s_initialized;
static i2c_master_bus_handle_t s_i2c_bus;

esp_err_t szpi_board_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    /* I2C 主机总线(OLED 0x3C 在总线上;本板无 codec/触摸,总线仅占位) */
    const i2c_master_bus_config_t bus = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus, &s_i2c_bus), TAG, "I2C bus");
    s_initialized = true;
    return ESP_OK;
}

i2c_master_bus_handle_t szpi_board_i2c_bus(void)
{
    return s_i2c_bus;
}

/* 本板无 PCA9557 扩展器/摄像头电源/功放使能脚,全部为空操作 */
esp_err_t szpi_board_select_lcd(bool selected)
{
    (void)selected;
    return ESP_OK;
}

esp_err_t szpi_board_power_camera(bool enabled)
{
    (void)enabled;
    return ESP_OK;
}

esp_err_t szpi_board_power_amplifier(bool enabled)
{
    /* MAX98357A 无 SD 脚接线,常供电 */
    (void)enabled;
    return ESP_OK;
}

/* ============ 音频:INMP441 + MAX98357A 双 I2S ============ */

static i2s_chan_handle_t s_mic_chan;
static i2s_chan_handle_t s_spk_chan;
static bool s_audio_ready;
static volatile unsigned s_mic_gain_cfg = AUDIO_MIC_DEFAULT_GAIN; /* 0~36 */
static unsigned s_volume_percent = 100U;
static bool s_muted;

/* 播放环形缓冲(恒定前导抖动缓冲)与 AEC 参考延迟线,放 PSRAM */
typedef struct {
    int16_t *buf;
    int cap;
    volatile int r;
    volatile int w;
} phone_ring_t;

static phone_ring_t s_spk_ring;  /* 播放队列:spk_task 以恒定延迟消费 */
static phone_ring_t s_ref_ring;  /* AEC 参考延迟线:写 N 读 N = 固定 N 样本延迟 */
static int16_t *s_mic_raw;       /* I2S 32bit 立体声原始帧转 int16 左声道暂存 */

static int ring_used(const phone_ring_t *rg)
{
    int used = rg->w - rg->r;
    if (used < 0) {
        used += rg->cap;
    }
    return used;
}

static void ring_write(phone_ring_t *rg, const int16_t *data, int count)
{
    for (int i = 0; i < count; i++) {
        rg->buf[rg->w] = data[i];
        rg->w = (rg->w + 1) % rg->cap;
        if (rg->w == rg->r) { /* 满则丢最旧 */
            rg->r = (rg->r + 1) % rg->cap;
        }
    }
}

/* 读 n 个样本,不足补 0;返回实际读到的有效样本数 */
static int ring_read_fill(phone_ring_t *rg, int16_t *out, int count)
{
    int used = ring_used(rg);
    int n = count < used ? count : used;
    for (int i = 0; i < n; i++) {
        out[i] = rg->buf[rg->r];
        rg->r = (rg->r + 1) % rg->cap;
    }
    if (n < count) {
        memset(out + n, 0, (size_t)(count - n) * sizeof(int16_t));
    }
    return n;
}

/* 延迟线预填 N 个 0:写 N 读 N 的稳态下,读出的总是 N 个样本之前写入的数据 */
static void ref_ring_reprime(void)
{
    s_ref_ring.r = s_ref_ring.w = 0;
    static int16_t zeros[320];
    memset(zeros, 0, sizeof(zeros));
    for (int off = 0; off < AUDIO_REF_DELAY_SAMPLES; off += 320) {
        int n = AUDIO_REF_DELAY_SAMPLES - off;
        if (n > 320) {
            n = 320;
        }
        ring_write(&s_ref_ring, zeros, n);
    }
}

static void phone_spk_task(void *arg)
{
    static int16_t chunk[320];
    for (;;) {
        int used = ring_used(&s_spk_ring);
        if (used >= AUDIO_SPK_LEAD_SAMPLES + 320) {
            /* 缓冲充足:按实时速率消费,保证播放延迟恒定 */
            (void)ring_read_fill(&s_spk_ring, chunk, 320);
            /* 单声道复制到双声道给 MAX98357A */
            static int16_t stereo[640];
            for (int i = 0; i < 320; i++) {
                stereo[i * 2] = chunk[i];
                stereo[i * 2 + 1] = chunk[i];
            }
            size_t written = 0;
            (void)i2s_channel_write(s_spk_chan, stereo, sizeof(stereo),
                                    &written, pdMS_TO_TICKS(100));
            /* 刚播出的样本按 24ms 延迟入参考线(=DMA 深度+功放延迟) */
            ring_write(&s_ref_ring, chunk, 320);
        } else {
            /* 缓冲未达前导:播静音维持时钟,参考线照常推进(静音) */
            static int16_t silence[320];
            memset(silence, 0, sizeof(silence));
            static int16_t stereo_s[640];
            for (int i = 0; i < 320; i++) {
                stereo_s[i * 2] = 0;
                stereo_s[i * 2 + 1] = 0;
            }
            size_t written = 0;
            (void)i2s_channel_write(s_spk_chan, stereo_s, sizeof(stereo_s),
                                    &written, pdMS_TO_TICKS(100));
            ring_write(&s_ref_ring, silence, 320);
        }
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
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_spk_chan), TAG, "spk enable");
    return ESP_OK;
}

static void audio_buffers_alloc(void)
{
    s_spk_ring.buf = heap_caps_malloc(AUDIO_SPK_RING_SAMPLES * sizeof(int16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ref_ring.buf = heap_caps_malloc(AUDIO_REF_RING_SAMPLES * sizeof(int16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* 32bit 立体声原始帧:一次最多读 320 帧 × 8 字节 */
    s_mic_raw = heap_caps_malloc(320 * 2 * sizeof(int32_t),
                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_spk_ring.cap = AUDIO_SPK_RING_SAMPLES;
    s_ref_ring.cap = AUDIO_REF_RING_SAMPLES;
    s_spk_ring.r = s_spk_ring.w = 0;
    ref_ring_reprime();
}

/* 从 INMP441 读 count 个单声道 int16(左声道,>>12 后乘数字增益) */
static esp_err_t mic_read_mono(int16_t *out, int count)
{
    int32_t *raw = (int32_t *)s_mic_raw;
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
        esp_err_t err = i2s_channel_read(s_mic_chan, raw,
                                         (size_t)frames * 2 * sizeof(int32_t),
                                         &bytes_read, pdMS_TO_TICKS(100));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "mic i2s read failed: %s", esp_err_to_name(err));
            return err;
        }
        int got = (int)(bytes_read / (2 * sizeof(int32_t)));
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

esp_err_t szpi_board_audio_init(void)
{
    if (s_audio_ready) {
        return ESP_OK;
    }
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = audio_i2s_init();
    ESP_LOGI(TAG, "mic conversion v5: signed int32 >>18 + DC blocker, gain=%u/8",
             (unsigned)s_mic_gain_cfg);
    if (err == ESP_OK) {
        audio_buffers_alloc();
        if (s_spk_ring.buf == NULL || s_ref_ring.buf == NULL || s_mic_raw == NULL) {
            ESP_LOGE(TAG, "audio PSRAM buffers alloc failed");
            err = ESP_ERR_NO_MEM;
        }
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
    if (!s_audio_ready) {
        ESP_LOGE(TAG, "board audio init failed: %s", esp_err_to_name(err));
    }
    return err;
}

bool szpi_board_audio_ready(void)
{
    return s_audio_ready;
}

xiaotai_board_audio_format_t szpi_board_audio_format(void)
{
    return (xiaotai_board_audio_format_t){
        .sample_rate_hz = AUDIO_HW_SAMPLE_RATE_HZ,
        /* [麦克风, AEC 播放参考] 交织对——小钛 AEC 契约 */
        .capture_channels = 2U,
        .playback_channels = 2U,
        .capture_layout = XIAOTAI_CAPTURE_MIC_PLAYBACK_REFERENCE,
    };
}

esp_err_t szpi_board_audio_capture(int16_t *samples, size_t bytes)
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

esp_err_t szpi_board_audio_play(const int16_t *samples, size_t bytes)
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
    static int16_t mono[320];
    size_t off = 0;
    while (off < frames) {
        size_t n = frames - off;
        if (n > 320) {
            n = 320;
        }
        /* 背压:维持 lead 电平(80ms 前导+1 块)即等待,延迟恒定 ~100ms。
         * 若等"接近满"再阻塞,环会稳态停满 500ms → 通话多半秒延迟。
         * 正常等待 20ms/块(spk_task 每 20ms 消费 320);1 秒兜底防异常死锁 */
        int waited_ms = 0;
        while (ring_used(&s_spk_ring) >= (int)AUDIO_SPK_LEAD_SAMPLES + 320) {
            if (++waited_ms > 1000) {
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

esp_err_t szpi_board_audio_set_volume(unsigned percent)
{
    if (percent > 100U) {
        return ESP_ERR_INVALID_ARG;
    }
    s_volume_percent = percent;
    return ESP_OK;
}

esp_err_t szpi_board_audio_set_muted(bool muted)
{
    s_muted = muted;
    return ESP_OK;
}

/* ============ 音频适配器(xiaotai 接口) ============ */

static int audio_adapter_start(void *context)
{
    (void)context;
    return szpi_board_audio_init();
}

static bool audio_adapter_ready(void *context)
{
    (void)context;
    return szpi_board_audio_ready();
}

static xiaotai_board_audio_format_t audio_adapter_format(void *context)
{
    (void)context;
    return szpi_board_audio_format();
}

static int audio_adapter_read(void *context, int16_t *samples, size_t frames,
                              size_t *bytes_read)
{
    (void)context;
    xiaotai_board_audio_format_t format = szpi_board_audio_format();
    size_t bytes = xiaotai_board_audio_capture_bytes_for_frames(&format, frames);
    int rc = szpi_board_audio_capture(samples, bytes);
    if (bytes_read != NULL) {
        *bytes_read = rc == 0 ? bytes : 0U;
    }
    return rc;
}

static int audio_adapter_write(void *context, const int16_t *samples,
                              size_t frames, size_t *bytes_written)
{
    (void)context;
    xiaotai_board_audio_format_t format = szpi_board_audio_format();
    size_t bytes = xiaotai_board_audio_playback_bytes_for_frames(&format, frames);
    int rc = szpi_board_audio_play(samples, bytes);
    if (bytes_written != NULL) {
        *bytes_written = rc == 0 ? bytes : 0U;
    }
    return rc;
}

static int audio_adapter_set_capture_gain(void *context, unsigned gain)
{
    (void)context;
    /* 上游灵敏度 1..5 传来的是 ES7210 模拟 dB 档位(18/24/30/33/36,默认 33)。
     * INMP441 无模拟增益,映射为电话项目实测健康的数字乘数(×mult8/8):
     * 默认档 33dB → ×2(峰值 12000-20000,不削波);上限 ×2.4 防饱和。 */
    static const unsigned mult8_table[] = {
        8U,  /* ≤18dB ×1.00 静音环境 */
        16U, /* ≤24dB ×2.00 */
        32U, /* ≤30dB ×4.00 */
        64U, /* ≤33dB ×8.00 默认:>>18 缩放后正常音量语音峰值仅 2000-4000
                 * (唤醒模型在 <4000 时概率不足 0.7,须大声贴近才触发)。
                 * ×8 对齐电话项目实测健康区间 12000-20000;大声语音/回声
                 * 峰值实测 ≤10000@×4 → ×8 后 ≤20000,仍不削波。 */
        80U, /* ≤36dB ×10.0 极安静环境的远距拾音 */
    };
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
    return szpi_board_audio_set_volume(percent);
}

static int audio_adapter_set_muted(void *context, bool muted)
{
    (void)context;
    return szpi_board_audio_set_muted(muted);
}

const xiaotai_board_audio_adapter_t *szpi_board_audio_adapter(void)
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

/* ============ 摄像头桩:无摄像头,启动成功但永远取不到帧 ============ */

static int camera_stub_start(void *context)
{
    (void)context;
    ESP_LOGW(TAG, "no camera on this board; video view unavailable");
    return 0; /* ESP_OK */
}

static bool camera_stub_ready(void *context)
{
    (void)context;
    return true; /* 媒体层要求就绪;取帧永远超时 */
}

static int camera_stub_acquire(void *context, xiaotai_board_camera_frame_t *frame)
{
    (void)context;
    if (frame != NULL) {
        *frame = (xiaotai_board_camera_frame_t){0};
    }
    vTaskDelay(pdMS_TO_TICKS(100)); /* 降低无帧警告刷屏频率 */
    return ESP_ERR_TIMEOUT;
}

static void camera_stub_release(void *context, xiaotai_board_camera_frame_t *frame)
{
    (void)context;
    if (frame != NULL) {
        *frame = (xiaotai_board_camera_frame_t){0};
    }
}

const xiaotai_board_camera_adapter_t *szpi_board_camera_adapter(void)
{
    static const xiaotai_board_camera_adapter_t adapter = {
        .start = camera_stub_start,
        .ready = camera_stub_ready,
        .acquire = camera_stub_acquire,
        .release = camera_stub_release,
    };
    return &adapter;
}
