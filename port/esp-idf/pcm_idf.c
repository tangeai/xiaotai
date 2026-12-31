// SPDX-License-Identifier: MIT
#include "pcm_device.h"
#include <string.h>
#include "streams_idf.h"
#include "xiaotai/port/os.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#if CONFIG_ESP_IPC_ENABLE
#include "esp_private/esp_ipc.h"
#include "xiaotai/port/atomic.h"
#endif
#include "driver/i2s_std.h"
#include "hal/i2s_ll.h"
#if SOC_I2S_SUPPORTS_TDM
#include "driver/i2s_tdm.h"
#endif

typedef struct {
    i2s_chan_handle_t handle;
    uint32_t rate, channels;
    bool enabled;
} channel_t;

/* Basic routes remain owned by their original provider. Only the duplex
 * channels below are allocated and deleted by this backend. */
static channel_t basic_tx, basic_rx, tx, rx;
const xiaotai_pcm_duplex_config_t *pcm_config;
static DRAM_ATTR portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR uint32_t rx_overruns, tx_underruns;

const xiaotai_chip_cap_t *pcm_query(void)
{
    static const xiaotai_chip_cap_t cap = {
        sizeof(cap), XIAOTAI_CHIP_PCM, XIAOTAI_PCM_API_VERSION_MAJOR, XIAOTAI_PCM_API_VERSION_MINOR,
        XIAOTAI_PCM_API_VERSION_PATCH, PCM_MODES | XIAOTAI_PCM_STEREO_64FS
#if SOC_I2S_SUPPORTS_TDM
        | XIAOTAI_PCM_TDM4
#endif
#ifdef PCM_HAS_ADC
        | PCM_ADC
#endif
#ifdef PCM_HAS_AMP
        | PCM_AMP | XIAOTAI_PCM_VOLUME
#endif
        , PCM_LIMIT, sizeof(pcm_duplex), &pcm_duplex
    };
    return &cap;
}

static int mapped(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
    case ESP_ERR_NO_MEM:
    case ESP_ERR_INVALID_ARG:
    case ESP_ERR_INVALID_STATE:
    case ESP_ERR_NOT_SUPPORTED:
    case ESP_ERR_TIMEOUT:
    case ESP_ERR_NOT_FOUND:
        return err;
    default: return XIAOTAI_FAIL;
    }
}

int bus_route_pcm(uint32_t mode, void *channel, uint32_t rate, uint32_t channels)
{
    if (mode != XIAOTAI_PCM_CAPTURE && mode != XIAOTAI_PCM_PLAYBACK) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (pcm_reserved(mode)) return XIAOTAI_ERR_BUSY;
    channel_t *p = mode == XIAOTAI_PCM_CAPTURE ? &basic_rx : &basic_tx;
    if (channel) {
        i2s_chan_info_t info = {0};
        int err = i2s_channel_get_info(channel, &info);
        if (err) return mapped(err);
        if (info.is_enabled) return XIAOTAI_ERR_BUSY;
        if (!rate || !channels || !info.total_dma_buf_size ||
            info.dir != (p == &basic_rx ? I2S_DIR_RX : I2S_DIR_TX)) return XIAOTAI_ERR_INVALID_ARG;
        bool supported = info.mode == I2S_COMM_MODE_STD && channels <= 2;
#if SOC_I2S_SUPPORTS_TDM
        supported |= info.mode == I2S_COMM_MODE_TDM && channels == 4 && p == &basic_rx;
#endif
        if (!supported) return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    *p = (channel_t){.handle = channel, .rate = rate, .channels = channels};
    return 0;
}

static int enable(channel_t *channel)
{
    int err = i2s_channel_enable(channel->handle);
    if (!err) channel->enabled = true;
    return mapped(err);
}

static int disable(channel_t *channel)
{
    if (!channel->enabled) return 0;
    int err = i2s_channel_disable(channel->handle);
    if (!err) channel->enabled = false;
    return mapped(err);
}

int pcm_hw_basic(const xiaotai_stream_config_t *c)
{
    channel_t *p = c->mode == XIAOTAI_PCM_CAPTURE ? &basic_rx : &basic_tx;
    if (!p->handle) return XIAOTAI_ERR_NOT_FOUND;
    if (p->rate != c->rate_hz || p->channels != c->channels) return XIAOTAI_ERR_NOT_SUPPORTED;
    return enable(p);
}

static bool IRAM_ATTR overflow(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    (void)handle;
    (void)event;
    portENTER_CRITICAL_ISR(&mux);
    ++*(uint32_t *)ctx;
    portEXIT_CRITICAL_ISR(&mux);
    return false;
}

void pcm_hw_counters(xiaotai_pcm_status_t *status)
{
    portENTER_CRITICAL(&mux);
    status->rx_overruns = rx_overruns;
    status->tx_underruns = tx_underruns;
    portEXIT_CRITICAL(&mux);
}

static int init_rx(const xiaotai_pcm_duplex_config_t *c, i2s_std_config_t std)
{
#if SOC_I2S_SUPPORTS_TDM
    if (c->rx_slots == 4) {
        i2s_tdm_config_t tdm = {
            .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(c->rate_hz),
            .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                          I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
            .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = c->bclk_pin, .ws = c->ws_pin,
                         .dout = I2S_GPIO_UNUSED, .din = c->din_pin},
        };
        tdm.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_16BIT;
        tdm.slot_cfg.total_slot = 4;
        tdm.slot_cfg.ws_width = 32;
        tdm.slot_cfg.left_align = true;
        tdm.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)c->mclk_multiple;
        return i2s_channel_init_tdm_mode(rx.handle, &tdm);
    }
#endif
    std.gpio_cfg.mclk = std.gpio_cfg.dout = I2S_GPIO_UNUSED;
    std.gpio_cfg.din = c->din_pin;
    return i2s_channel_init_std_mode(rx.handle, &std);
}

int pcm_hw_validate(const xiaotai_pcm_duplex_config_t *c)
{
    if (c->controller >= I2S_LL_GET(INST_NUM)) return XIAOTAI_ERR_NOT_FOUND;
    const unsigned frame = c->endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS ? 8 : 2 * c->rx_slots;
    if (c->dma_descriptors < 2 || c->dma_frames > 4092 / frame)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    return 0;
}

static uint32_t ws_width(const xiaotai_pcm_duplex_config_t *c)
{
    return c->rx_slots == 4 || c->endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS ? 32 : 16;
}

int pcm_hw_open(const xiaotai_pcm_duplex_config_t *c)
{
    pcm_config = c;
    rx_overruns = tx_underruns = 0;
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(c->controller, I2S_ROLE_MASTER);
    chan.dma_desc_num = c->dma_descriptors;
    chan.dma_frame_num = c->dma_frames;
    chan.auto_clear = true;
    int err = i2s_new_channel(&chan, &tx.handle, NULL);
    chan.role = I2S_ROLE_SLAVE;
    if (!err) err = i2s_new_channel(&chan, NULL, &rx.handle);
    if (err == ESP_ERR_INVALID_ARG) return XIAOTAI_ERR_NOT_FOUND;
    if (err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_STATE) return XIAOTAI_ERR_BUSY;
    if (err) return mapped(err);
    const bool wide = c->endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS;
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(c->rate_hz),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            (wide ? I2S_DATA_BIT_WIDTH_32BIT : I2S_DATA_BIT_WIDTH_16BIT), I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = c->mclk_pin, .bclk = c->bclk_pin, .ws = c->ws_pin,
                     .dout = c->dout_pin, .din = I2S_GPIO_UNUSED},
    };
    std.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)c->mclk_multiple;
    std.slot_cfg.slot_bit_width = ws_width(c) == 32 ? I2S_SLOT_BIT_WIDTH_32BIT : I2S_SLOT_BIT_WIDTH_16BIT;
    std.slot_cfg.ws_width = ws_width(c);
    err = i2s_channel_init_std_mode(tx.handle, &std);
    if (!err) err = init_rx(c, std);
    const i2s_event_callbacks_t r = {.on_recv_q_ovf = overflow}, t = {.on_send_q_ovf = overflow};
    if (!err) err = i2s_channel_register_event_callback(rx.handle, &r, &rx_overruns);
    if (!err) err = i2s_channel_register_event_callback(tx.handle, &t, &tx_underruns);
    return err ? mapped(err) : enable(&tx);
}

int pcm_hw_capture(bool first)
{
    if (first || pcm_config->endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS) {
        i2s_chan_info_t t = {0}, r = {0};
        int err = i2s_channel_get_info(tx.handle, &t);
        if (!err) err = i2s_channel_get_info(rx.handle, &r);
        if (err) return mapped(err);
        const uint32_t bclk = pcm_config->rate_hz * 2 * ws_width(pcm_config);
        if (!t.is_enabled || r.is_enabled || t.bclk_hz != bclk || r.bclk_hz != bclk ||
            t.mclk_hz != pcm_config->rate_hz * pcm_config->mclk_multiple)
            return XIAOTAI_ERR_INVALID_RESPONSE;
        if (!first) return enable(&rx);
        err = pcm_device_clock();
        if (err) return err;
        if (pcm_config->settle_ms) xiaotai_delay_ms(pcm_config->settle_ms);
    }
    return enable(&rx);
}

int pcm_hw_read(void *dst, size_t size, size_t *done)
{
    int err = mapped(i2s_channel_read(pcm_config ? rx.handle : basic_rx.handle, dst, size, done, 0));
    if (err && err != XIAOTAI_ERR_TIMEOUT) return err;
    if (pcm_config && pcm_config->endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS) {
        if (*done > size || *done % 8) return XIAOTAI_ERR_INVALID_RESPONSE;
        /* Compact little-endian DMA slots in place, including unused channels. */
        uint8_t *bytes = dst;
        for (size_t i = 0; i < *done; i += 4) memcpy(bytes + i / 2, bytes + i + 2, 2);
        *done /= 2;
    }
    return err;
}

int pcm_hw_write(const void *src, size_t size, size_t *done)
{
    if (!pcm_config || pcm_config->endpoint != XIAOTAI_PCM_ENDPOINT_STEREO_64FS)
        return mapped(i2s_channel_write(pcm_config ? tx.handle : basic_tx.handle, src, size, done, 0));
    const uint8_t *bytes = src;
    uint32_t slots[64];
    *done = 0;
    while (*done < size) {
        size_t count = (size - *done) / 2;
        if (count > 64) count = 64;
        for (size_t i = 0; i < count; ++i) {
            uint16_t sample;
            memcpy(&sample, bytes + *done + 2 * i, sizeof(sample));
            slots[i] = (uint32_t)sample << 16;
        }
        size_t sent = 0;
        int err = mapped(i2s_channel_write(tx.handle, slots, count * 4, &sent, 0));
        if (sent > count * 4 || sent % 8) return XIAOTAI_ERR_INVALID_RESPONSE;
        *done += sent / 2;
        if (err || sent < count * 4) return err;
    }
    return 0;
}

static int retire(channel_t *p)
{
    if (!p->handle) return 0;
    int err = disable(p);
    if (!err) err = mapped(i2s_del_channel(p->handle));
    if (!err) p->handle = NULL;
    return err;
}

#if CONFIG_ESP_IPC_ENABLE
/* IDF 6.1.1 stops DMA but an EOF ISR on the other core may still be
 * about to enqueue a pointer. Run a task there before enable resets
 * the queue or teardown frees it. No new RX samples are consumed. */
static DRAM_ATTR atomic_bool rx_drained;
static void rx_barrier(void *unused)
{
    (void)unused;
    atomic_store(&rx_drained, true);
}

static int drain_rx(int64_t deadline_us)
{
    /* Management is serialized. A timed-out close retains the disabled
     * channel and its one outstanding request until retry observes the
     * acknowledgement. Never lend the IPC task a caller's stack address. */
    static bool posted;
    while (!posted || !atomic_load(&rx_drained)) {
        if (deadline_us && xiaotai_time_us() >= deadline_us) return XIAOTAI_ERR_TIMEOUT;
        if (!posted) {
            atomic_store(&rx_drained, false);
            int err = esp_ipc_call_nonblocking(1 - xPortGetCoreID(), rx_barrier, NULL);
            if (!err) {
                posted = true;
                continue;
            }
            if (err != ESP_FAIL) return mapped(err); /* ESP_FAIL means occupied. */
        }
        xiaotai_delay_ms(1);
    }
    posted = false;
    return 0;
}
#endif

int pcm_hw_close(bool input, bool duplex, int64_t deadline_us)
{
    if (!duplex) return disable(input ? &basic_rx : &basic_tx);
    if (input) {
        int err = disable(&rx);
#if CONFIG_ESP_IPC_ENABLE
        if (!err) err = drain_rx(deadline_us);
#else
        (void)deadline_us;
#endif
        return err;
    }
    int err = pcm_device_stop();
    if (!err) err = retire(&rx);
    if (!err) err = retire(&tx);
    if (!err) pcm_config = NULL;
    return err;
}
