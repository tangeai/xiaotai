// SPDX-License-Identifier: MIT
/* Board-level switches and portable codecs share the serialized control
 * bus. The discovered PCM endpoint owns clocks, DMA and delegated devices. */
#include "../drivers/es8311/es8311.h"
#include "../drivers/es8389/es8389.h"
#include "xiaotai/drivers/audio_es8389.h"
#include "../drivers/es7210/es7210.h"
#include "i2c_bus_esp.h"
#include "audio_pcm.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/hal.h"
#include "xiaotai/drivers/audio_aw88298.h"

#include <stdio.h>
#include <string.h>

#define AUDIO_LOG_TAG "audio_codec"
#define CODEC_I2C_TIMEOUT_MS 100
#define READ_TIMEOUT_MS 100
#define ADC_SETTLE_MS 30
#define GAIN_MAX_DB 30
#define ADC_SLOTS 4U
#define TX_ALIGNMENT 32U

typedef struct {
    xiaotai_i2c_bus_t *bus;
    void *dev;
    uint8_t address;
} route_t;

enum { PAIR_STOPPED, PAIR_RUNNING, PAIR_CLEANUP };

typedef struct {
    xiaotai_audio_input_t input;
    xiaotai_audio_output_t output;
    xiaotai_audio_es8311_config_t config;
    route_t output_route, input_route;
    es8311_t dac;
    es8389_t stereo;
    bool es8389;
    es7210_t capture;
    const xiaotai_pcm_ops_t *pcm;
    const xiaotai_pcm_duplex_ops_t *duplex;
    uint32_t limit, rx_alignment;
    uint8_t *payload;
    xiaotai_stream_t *playback, *record;
    xiaotai_loan_t *loan;
    const uint8_t *samples;
    uint32_t available;
    /* A timed-out read must survive caller buffer reuse. Reserve one maximum
     * PCM block up front because the RT reader cannot allocate. */
    uint8_t prefix[4096];
    size_t saved;
    xiaotai_job_t *pending;
    bool input_open, output_open;
    bool rx_first_read, restart_rx;
    uint32_t rx_open_overruns;
    bool amp_known, amp_on;
    /* Retain the requested mute across reopen. The engine reapplies it
     * before enabling the amplifier, which always starts powered down. */
    bool aw88298, muted;
    uint8_t amp_gain_db;
    /* Keep the pin driven off between streams. GPIO close would reset it. */
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *amp_pin;
    /* The entire pair, including these task-shared fields, lives in
     * internal RAM. Diagnostics never borrow a stream during teardown. */
    atomic_bool managing;
    atomic_uint phase, resolved_adc_address;
    atomic_int last_error;
    atomic_uint rx_overruns, tx_underruns;
    atomic_uint rx_errors, tx_errors, opens;
    uint8_t tx_data[]; /* retained until wait or cancel succeeds */
} audio_pair_t;

/* Serialize management across the two parts. Only engine operations may
 * wait. The RT reader tries once on first read, and [any] stats return the
 * last published counters on contention. Never hold this across stream I/O
 * or a diagnostic sink callback. */
static void begin_management(audio_pair_t *a)
{
    while (atomic_exchange(&a->managing, true)) xiaotai_delay_ms(1);
}

static int end_management(audio_pair_t *a, int result)
{
    atomic_store(&a->managing, false);
    return result;
}

static int counters(audio_pair_t *a)
{
    if (!a->playback) return 0;
    xiaotai_pcm_status_t status = {.struct_size = sizeof(status)};
    int err = a->duplex->status(a->playback, &status);
    if (!err) {
        a->rx_overruns = status.rx_overruns;
        a->tx_underruns = status.tx_underruns;
    }
    return err;
}

static void refresh(audio_pair_t *a)
{
    if (atomic_exchange(&a->managing, true)) return;
    if (a->phase == PAIR_RUNNING) (void)counters(a);
    atomic_store(&a->managing, false);
}

static xiaotai_err_t first_error(xiaotai_err_t first, xiaotai_err_t next);

static int stereo_amp(audio_pair_t *a, bool on)
{
    if (!a->gpio) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_audio_es8311_config_t *c = &a->config;
    int err = a->stereo.bus ? es8389_dac_mute(&a->stereo, true) : 0;
    if (!a->amp_pin) {
        int rc = a->gpio->open(c->amp_pin, XIAOTAI_GPIO_OUTPUT, 0, UINT32_MAX, &a->amp_pin);
        if (rc) {
            if (c->amp) (void)c->amp(c->amp_ctx, false);
            return first_error(err, rc);
        }
    }
    err = first_error(err, a->gpio->write(a->amp_pin, 0, UINT32_MAX));
    if (!err && on && c->amp) err = c->amp(c->amp_ctx, true);
    if (!err && on) err = a->gpio->write(a->amp_pin, 1, UINT32_MAX);
    if (!err && on && !a->muted) err = es8389_dac_mute(&a->stereo, false);
    if (err && on) (void)a->gpio->write(a->amp_pin, 0, UINT32_MAX);
    if ((!on || err) && c->amp) err = first_error(err, c->amp(c->amp_ctx, false));
    return err;
}

static xiaotai_err_t set_amp(audio_pair_t *a, bool on)
{
    xiaotai_err_t err = XIAOTAI_OK;
    if (a->es8389) {
        err = stereo_amp(a, on);
    } else if (a->aw88298) {
        if (a->phase == PAIR_RUNNING) err = a->duplex->set_amp(a->playback, on, a->muted);
    } else if (a->config.amp_pin >= 0) {
        const uint32_t level = on != a->config.amp_active_low;
        if (!a->gpio) return XIAOTAI_ERR_INVALID_STATE;
        if (a->amp_pin)
            err = a->gpio->write(a->amp_pin, level, UINT32_MAX);
        else
            err = a->gpio->open(a->config.amp_pin, XIAOTAI_GPIO_OUTPUT, level, UINT32_MAX, &a->amp_pin);
    } else if (a->config.amp)
        err = a->config.amp(a->config.amp_ctx, on);

    /* A failed write leaves even the previously confirmed level uncertain. */
    a->amp_known = err == XIAOTAI_OK;
    if (err != XIAOTAI_OK) {
        a->last_error = err;
        return err;
    }
    a->amp_on = on;
    return XIAOTAI_OK;
}

static bool uses_adc_list(const xiaotai_audio_es8311_config_t *c) { return c->adc_address_count > 0u; }

static bool has_adc(const xiaotai_audio_es8311_config_t *c) { return c->adc_address != 0u || uses_adc_list(c); }

static uint8_t capture_slots(const audio_pair_t *a) { return has_adc(&a->config) ? ADC_SLOTS : 2U; }

/* Physical TDM4 order is MIC1, MIC3, MIC2, MIC4. Convert to the portable
 * codec's channel mask only when this layer owns the ADC. */
static uint32_t mic_slots(const audio_pair_t *a)
{
    if (!has_adc(&a->config)) return 1;
    return uses_adc_list(&a->config) ? 1U << a->config.mic_slot : 5U;
}

static uint32_t reference_slot(const audio_pair_t *a)
{
    if (a->es8389) return 0;
    return uses_adc_list(&a->config) ? 1U << a->config.reference_slot : 2U;
}

static unsigned inputs(unsigned slots)
{
    return (slots & 9U) | ((slots & 2U) << 1) | ((slots & 4U) >> 1);
}

static xiaotai_err_t resolve_adc_address(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    if (!uses_adc_list(c)) {
        a->resolved_adc_address = c->adc_address;
        return XIAOTAI_OK;
    }
    xiaotai_err_t err = XIAOTAI_ERR_NOT_FOUND;
    for (uint8_t i = 0u; i < c->adc_address_count; ++i) {
        const uint8_t addr = c->adc_addresses[i];
        const xiaotai_err_t probe_err = xiaotai_i2c_bus_probe(c->bus, addr);
        if (probe_err == XIAOTAI_OK) {
            a->resolved_adc_address = addr;
            return XIAOTAI_OK;
        }
        if (probe_err != XIAOTAI_ERR_NOT_FOUND) err = probe_err;
    }
    a->resolved_adc_address = 0u;
    return err;
}

static int attach(audio_pair_t *a, route_t *route, uint8_t address)
{
    route->bus = a->config.bus;
    route->address = address;
    return xiaotai_i2c_bus_esp_add_device(route->bus, address, a->config.i2c_hz, &route->dev);
}

static void detach(audio_pair_t *a, route_t *route)
{
    if (!route->dev) return;
    /* Removal transfers ownership even on error. The bus retains and retries. */
    int err = xiaotai_i2c_bus_esp_rm_device(route->bus, route->dev);
    route->dev = NULL;
    if (err) {
        XIAOTAI_LOGE(AUDIO_LOG_TAG, "retiring audio control route failed (%d)", err);
        if (!a->last_error) a->last_error = err;
    }
}

/* Borrow an already serialized device at its configured bus speed. */
static int transfer(xiaotai_i2c_t *handle, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t count, uint32_t ms)
{
    route_t *c = (route_t *)handle;
    if (!c->dev || address != c->address) return XIAOTAI_ERR_INVALID_ARG;
    int timeout = ms < CODEC_I2C_TIMEOUT_MS ? (int)ms : CODEC_I2C_TIMEOUT_MS;
    return count ? xiaotai_i2c_bus_esp_transmit_receive(c->bus, c->dev, tx, n, rx, count, timeout)
                 : xiaotai_i2c_bus_esp_transmit(c->bus, c->dev, tx, n, timeout);
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 2, .ops_size = sizeof(ops), .ops = &ops,
    };
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

static void gains(const audio_pair_t *a, int db, int values[4])
{
    const int mics = (int)inputs(mic_slots(a));
    for (int i = 0; i < 4; ++i) values[i] = (mics & (1 << i)) ? 2 * (db / 3 * 3) : 0;
}

static int delegate(audio_pair_t *a, route_t *route, uint32_t role, int gain)
{
    const xiaotai_pcm_device_t device = {
        .struct_size = sizeof(device), .role = role, .address = route->address, .gain_db = gain,
        .controller = xiaotai_i2c_bus_port(route->bus), .hz = a->config.i2c_hz,
        .bus = (xiaotai_i2c_t *)route, .i2c = query(XIAOTAI_CHIP_I2C)->ops,
    };
    int err = a->duplex->bind_device(a->playback, &device);
    return err ? err : a->duplex->start_device(a->playback, role);
}

static int start_adc(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    int err = resolve_adc_address(a);
    if (err) return err;
    const uint8_t address = a->resolved_adc_address;
    err = attach(a, &a->input_route, address);
    if (err) return err;
    if (c->rate_hz != 16000) return delegate(a, &a->input_route, XIAOTAI_PCM_EXTERNAL_ADC, c->mic_gain_db);
    es7210_config_t adc = {
        .address = address, .rate_hz = c->rate_hz, .mclk_hz = c->rate_hz * c->mclk_multiple,
        .sclk_hz = c->rate_hz * 64, .bits = 16, .format = ES7210_TDM_I2S,
        .mask = inputs(mic_slots(a) | reference_slot(a)),
    };
    gains(a, c->mic_gain_db, adc.gain_half_db);
    err = es7210_driver.open(&a->capture, query, (xiaotai_i2c_t *)&a->input_route, &adc, UINT32_MAX);
    return err ? err : es7210_mute(&a->capture, false, UINT32_MAX);
}

static int start_output(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    if (a->aw88298) return delegate(a, &a->output_route, XIAOTAI_PCM_EXTERNAL_AMP, a->amp_gain_db);
    if (a->es8389) {
        const es8389_config_t cfg = {c->address, c->rate_hz, c->rate_hz * 64, c->mic_gain_db};
        return es8389_driver.open(&a->stereo, query, (xiaotai_i2c_t *)&a->output_route, &cfg);
    }
    const es8311_config_t dac = {
        .address = c->address ? c->address : 0x18, .rate_hz = c->rate_hz,
        .external_mclk_hz = c->rate_hz * c->mclk_multiple, .bits = 16, .format = ES8311_PHILIPS,
        .mode = has_adc(c) ? ES8311_DAC : ES8311_BOTH, .settle_ms = 10,
    };
    int err = es8311_driver.open(&a->dac, query, (xiaotai_i2c_t *)&a->output_route, &dac, UINT32_MAX);
    if (!err && !has_adc(c)) err = es8311_gain(&a->dac, c->mic_gain_db / 6 * 6, UINT32_MAX);
    if (!err && !has_adc(c)) err = es8311_adc_mute(&a->dac, false, UINT32_MAX);
    return err ? err : es8311_dac_mute(&a->dac, false, UINT32_MAX);
}

static xiaotai_err_t first_error(xiaotai_err_t first, xiaotai_err_t next)
{
    return first != XIAOTAI_OK ? first : next;
}

static int open_capture(audio_pair_t *a, int64_t deadline)
{
    /* Neither synchronous port call takes a timeout. Do not start another
     * step once the read budget has expired. A later read can retry. */
    if (deadline && xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
    int err = counters(a);
    if (err) return err;
    if (deadline && xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
    a->rx_open_overruns = a->rx_overruns;
    err = a->duplex->open_capture(a->playback, &a->record, &a->rx_alignment);
    if (!err && (a->rx_alignment < 2 || (a->rx_alignment & (a->rx_alignment - 1))))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return err;
}

static int release_samples(audio_pair_t *a)
{
    if (a->loan) {
        int err = a->pcm->release(a->loan);
        if (err) return err;
        a->loan = NULL;
        a->available = 0;
    }
    return 0;
}

static int close_capture(audio_pair_t *a, int64_t deadline)
{
    int release = release_samples(a);
    if (release || !a->record) return release;
    uint32_t timeout = READ_TIMEOUT_MS;
    if (deadline) {
        int64_t left = deadline - xiaotai_time_us();
        if (left < 1000) return XIAOTAI_ERR_TIMEOUT;
        timeout = (uint32_t)(left / 1000);
    }
    int err = a->pcm->close(a->record, timeout);
    if (!err) a->record = NULL;
    return err;
}

static int cancel_pending(audio_pair_t *a)
{
    if (!a->pending) return XIAOTAI_OK;
    int err = a->pcm->cancel(a->pending, READ_TIMEOUT_MS);
    if (!err) a->pending = NULL;
    return err;
}

static xiaotai_err_t teardown(audio_pair_t *a)
{
    if (a->phase == PAIR_RUNNING) (void)counters(a);
    a->restart_rx = false;
    a->phase = a->playback ? PAIR_CLEANUP : PAIR_STOPPED;
    a->rx_first_read = false;
    /* Keep both routes alive until TX close succeeds, even after a failed
     * device start. A failed close must resume at the first unfinished step. */
    int err = close_capture(a, 0);
    if (!err) err = cancel_pending(a);
    if (!err) err = es7210_close(&a->capture, UINT32_MAX);
    if (!err && a->es8389) err = es8389_close(&a->stereo);
    else if (!err && !a->aw88298) err = es8311_close(&a->dac, UINT32_MAX);
    if (!err && a->playback) err = a->pcm->close(a->playback, READ_TIMEOUT_MS);
    if (err) return err;
    a->playback = NULL;
    a->phase = PAIR_STOPPED;
    detach(a, &a->input_route);
    detach(a, &a->output_route);
    a->resolved_adc_address = 0;
    return 0;
}

static xiaotai_err_t stop_if_idle(audio_pair_t *a, xiaotai_err_t first)
{
    if (!a->input_open && !a->output_open)
        first = first_error(first, teardown(a));
    if (first != XIAOTAI_OK) a->last_error = first;
    return first;
}

/* Starts the codec and both directions; the amplifier stays off. */
static xiaotai_err_t start(audio_pair_t *a)
{
    if (!a->pcm) return XIAOTAI_ERR_INVALID_STATE;
    if (a->phase == PAIR_RUNNING) return XIAOTAI_OK;
    if (a->playback) {
        const xiaotai_err_t pending = stop_if_idle(a, XIAOTAI_OK);
        if (pending != XIAOTAI_OK) return pending;
    }
    const xiaotai_audio_es8311_config_t *c = &a->config;
    /* Confirm silence before allocating any I2S or codec handles. */
    const xiaotai_err_t amp_err = set_amp(a, false);
    if (amp_err != XIAOTAI_OK) return amp_err;
    const bool tdm = has_adc(c);
    const xiaotai_pcm_duplex_config_t config = {
        .endpoint = a->es8389 ? XIAOTAI_PCM_ENDPOINT_STEREO_64FS : 0,
        .struct_size = sizeof(config), .controller = c->i2s_port, .mclk_pin = c->mclk_pin,
        .bclk_pin = c->bclk_pin, .ws_pin = c->ws_pin, .din_pin = c->din_pin, .dout_pin = c->dout_pin,
        .rate_hz = c->rate_hz, .mclk_multiple = c->mclk_multiple, .sample_bits = 16,
        .rx_slots = capture_slots(a), .rx_mask = tdm ? 15U : 3U, .mic_mask = mic_slots(a),
        .reference_mask = reference_slot(a), .dma_descriptors = c->dma_descriptors,
        .dma_frames = c->dma_frames, .settle_ms = tdm ? ADC_SETTLE_MS : 0,
        .external = (a->aw88298 ? XIAOTAI_PCM_EXTERNAL_AMP : 0) |
                    (tdm && c->rate_hz != 16000 ? XIAOTAI_PCM_EXTERNAL_ADC : 0),
    };
    uint32_t alignment;
    int result = a->duplex->open_duplex(&config, &a->playback, &alignment);
    if (!result && (alignment < 2 || (alignment & (alignment - 1)))) result = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!result && alignment > TX_ALIGNMENT) result = XIAOTAI_ERR_NOT_SUPPORTED;
    if (!result) result = attach(a, &a->output_route, c->address ? c->address : 0x18);
    if (!result) result = start_output(a);
    if (!result && tdm) result = start_adc(a);
    if (!result) result = open_capture(a, 0);
    a->last_error = result;
    if (result != XIAOTAI_OK) return stop_if_idle(a, result);
    a->phase = PAIR_RUNNING;
    ++a->opens;
    return XIAOTAI_OK;
}

/* ---- capture ---- */

static xiaotai_err_t input_open(void *self)
{
    audio_pair_t *a = self;
    begin_management(a);
    xiaotai_err_t err = start(a);
    /* RX kept filling while the shared output owned the clocks. A loan
     * release cannot discard descriptors queued below it. Cycle RX only. */
    if (!err && a->restart_rx) {
        err = close_capture(a, 0);
        if (!err) err = open_capture(a, 0);
        if (!err) a->restart_rx = false;
    }
    if (err == XIAOTAI_OK) {
        if (!a->input_open) a->rx_first_read = has_adc(&a->config);
        a->input_open = true;
    }
    return end_management(a, err);
}

static xiaotai_err_t input_read(void *self, void *data, size_t capacity, size_t *size)
{
    audio_pair_t *a = self;
    if (size) *size = 0;
    if (!a->input_open) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || !capacity || capacity % (capture_slots(a) * sizeof(int16_t))) return XIAOTAI_ERR_INVALID_ARG;
    if (capacity > sizeof(a->prefix)) return XIAOTAI_ERR_INVALID_SIZE;
    const int64_t deadline = xiaotai_time_us() + 1000LL * a->input.info.read_timeout_ms;
    if (a->rx_first_read) {
        if (atomic_exchange(&a->managing, true)) return XIAOTAI_ERR_TIMEOUT;
        a->rx_first_read = false;
        /* If RX DMA overflowed during PA power-up or camera startup before the
         * first read, cycle RX alone (keeping TX clocks continuous) so capture
         * begins on a clean descriptor ring synced to the settled TDM4 stream. */
        int status = a->record ? counters(a) : XIAOTAI_OK;
        if (status) {
            a->rx_first_read = true;
            return end_management(a, status);
        }
        if (!a->record || a->rx_overruns != a->rx_open_overruns) {
            int err = close_capture(a, deadline);
            if (!err) err = open_capture(a, deadline);
            if (err) {
                a->rx_first_read = true;
                ++a->rx_errors;
                a->last_error = err;
                return end_management(a, err);
            }
        }
        end_management(a, 0);
    }
    /* A port loan may span several caller blocks. Hold the unconsumed tail
     * until the next read, releasing it before a restart or final close. */
    size_t done = a->saved < capacity ? a->saved : capacity;
    if (done) {
        memcpy(data, a->prefix, done);
        a->saved -= done;
        if (a->saved) memmove(a->prefix, a->prefix + done, a->saved);
    }
    while (done < capacity) {
        if (!a->loan) {
            xiaotai_buffer_t b = {.struct_size = sizeof(b)};
            const int64_t left = deadline - xiaotai_time_us();
            int err = left <= 0 ? XIAOTAI_ERR_TIMEOUT :
                      a->pcm->acquire(a->record, &a->loan, &a->samples, &b, (uint32_t)(left / 1000));
            if (err == XIAOTAI_ERR_TIMEOUT && done) {
                memcpy(a->prefix, data, done);
                a->saved = done;
            }
            if (err) {
                if (err != XIAOTAI_ERR_TIMEOUT) ++a->rx_errors;
                return err;
            }
            const uint32_t frame = capture_slots(a) * 2;
            if (!a->loan || !a->samples || (uintptr_t)a->samples % a->rx_alignment || !b.bytes ||
                b.bytes > b.capacity || b.capacity > a->limit || b.bytes % frame || b.capacity % frame) {
                ++a->rx_errors;
                (void)release_samples(a);
                return XIAOTAI_ERR_INVALID_RESPONSE;
            }
            a->available = b.bytes;
        }
        size_t n = capacity - done;
        if (n > a->available) n = a->available;
        memcpy((uint8_t *)data + done, a->samples, n);
        done += n;
        a->samples += n;
        a->available -= n;
        if (!a->available) {
            int err = release_samples(a);
            if (err) return err;
        }
    }
    *size = done;
    return XIAOTAI_OK;
}

static xiaotai_err_t input_close(void *self)
{
    audio_pair_t *a = self;
    begin_management(a);
    a->saved = 0;
    a->restart_rx = a->output_open;
    a->input_open = false;
    a->rx_first_read = false;
    a->rx_open_overruns = a->rx_overruns;
    /* A failed mute can outlive teardown. Never touch an unopened amplifier. */
    xiaotai_err_t err = release_samples(a);
    if (err) {
        a->last_error = err;
        return end_management(a, err);
    }
    if (!a->output_open && !a->amp_known && a->opens > 0u) err = first_error(err, set_amp(a, false));
    return end_management(a, stop_if_idle(a, err));
}

static xiaotai_err_t input_set_gain_locked(audio_pair_t *a, int8_t gain_db)
{
    if (a->es8389) return gain_db == 24 ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
    if (gain_db < 0 || gain_db > GAIN_MAX_DB) return XIAOTAI_ERR_INVALID_ARG;
    if (a->phase == PAIR_RUNNING) {
        int err;
        if (a->config.rate_hz != 16000) err = a->duplex->set_gain(a->playback, gain_db);
        else if (has_adc(&a->config)) {
            int values[4];
            gains(a, gain_db, values);
            err = es7210_gain(&a->capture, values, UINT32_MAX);
        } else err = es8311_gain(&a->dac, gain_db / 6 * 6, UINT32_MAX);
        if (err) return err;
    }
    a->config.mic_gain_db = gain_db;
    a->input.info.gain_db = gain_db;
    return XIAOTAI_OK;
}

static xiaotai_err_t input_set_gain(void *self, int8_t gain_db)
{
    audio_pair_t *a = self;
    begin_management(a);
    return end_management(a, input_set_gain_locked(a, gain_db));
}

static void input_stats(void *self, xiaotai_audio_stats_t *stats)
{
    audio_pair_t *a = self;
    if (stats) refresh(a);
    if (stats) *stats = (xiaotai_audio_stats_t){.overruns = a->rx_overruns, .errors = a->rx_errors};
}

/* ---- playback ---- */

static audio_pair_t *of_output(void *self) { return self; }

static xiaotai_err_t output_open(void *self)
{
    audio_pair_t *a = of_output(self);
    begin_management(a);
    xiaotai_err_t err = start(a);
    /* Capture can keep the device running after a failed amplifier shutdown.
     * In that case start() did not confirm the amplifier is off. */
    if (err == XIAOTAI_OK && !a->output_open && (!a->amp_known || a->amp_on))
        err = set_amp(a, false);
    if (err == XIAOTAI_OK) a->output_open = true;
    return end_management(a, err);
}

static xiaotai_err_t output_write(void *self, void *data, size_t size)
{
    audio_pair_t *a = of_output(self);
    if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || size % 4u || size / 4u > a->output.info.max_write_frames) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_buffer_t b = {.struct_size = sizeof(b), .capacity = size, .bytes = size};
    int err = cancel_pending(a);
    if (!err) {
        memcpy(a->payload, data, size);
        xiaotai_job_t *job;
        err = a->pcm->submit(a->playback, a->payload, &b, NULL, NULL, 0, &job);
        if (!err) a->pending = job;
    }
    if (!err) {
        int result;
        uint32_t produced;
        err = a->pcm->wait(a->pending, READ_TIMEOUT_MS, &result, &produced);
        if (err) {
            int cancelled = cancel_pending(a);
            if (cancelled) err = cancelled;
        } else {
            a->pending = NULL;
            err = result;
        }
    }
    if (err) ++a->tx_errors;
    return err;
}

static xiaotai_err_t output_set_volume_locked(audio_pair_t *a, uint8_t percent)
{
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (a->phase != PAIR_RUNNING) return XIAOTAI_ERR_INVALID_STATE;
    if (a->es8389) return es8389_volume(&a->stereo, percent ? (int)percent - 100 : -191);
    if (a->aw88298)
        return a->duplex->base.set_volume(a->playback, percent);
    /* Preserve 0.5 dB steps and 5 V PA / 3.3 V DAC compensation (+3.6 dB). */
    return es8311_volume(&a->dac, percent ? (int)percent - 100 + 7 : -191, UINT32_MAX);
}

static xiaotai_err_t output_set_volume(void *self, uint8_t percent)
{
    audio_pair_t *a = self;
    begin_management(a);
    return end_management(a, output_set_volume_locked(a, percent));
}

static xiaotai_err_t output_set_muted_locked(audio_pair_t *a, bool muted)
{
    if (a->phase != PAIR_RUNNING) return XIAOTAI_ERR_INVALID_STATE;
    if (a->es8389) {
        int err = es8389_dac_mute(&a->stereo, muted || !a->amp_known || !a->amp_on);
        if (!err) a->muted = muted;
        else (void)set_amp(a, false);
        return err;
    }
    if (a->aw88298) {
        if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
        int err = a->duplex->set_amp(a->playback, a->amp_on, muted);
        a->amp_known = !err;
        if (err) {
            a->last_error = err;
            return err;
        }
        a->muted = muted;
        return XIAOTAI_OK;
    }
    return es8311_dac_mute(&a->dac, muted, UINT32_MAX);
}

static xiaotai_err_t output_set_muted(void *self, bool muted)
{
    audio_pair_t *a = self;
    begin_management(a);
    return end_management(a, output_set_muted_locked(a, muted));
}

static xiaotai_err_t output_set_enabled_locked(audio_pair_t *a, bool enabled)
{
    if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
    if (a->amp_known && enabled == a->amp_on) return XIAOTAI_OK;
    const xiaotai_err_t err = set_amp(a, enabled);
    if (err != XIAOTAI_OK) return err;
    if (enabled && a->config.amp_enable_ms && (a->config.amp_pin >= 0 || a->config.amp))
        xiaotai_delay_ms(a->config.amp_enable_ms);
    return XIAOTAI_OK;
}

static xiaotai_err_t output_set_enabled(void *self, bool enabled)
{
    audio_pair_t *a = self;
    begin_management(a);
    return end_management(a, output_set_enabled_locked(a, enabled));
}

static size_t output_flush_frames(void *self)
{
    const audio_pair_t *a = of_output(self);
    return (size_t)a->config.dma_descriptors * a->config.dma_frames + a->config.dma_frames;
}

static xiaotai_err_t output_close(void *self)
{
    audio_pair_t *a = of_output(self);
    begin_management(a);
    xiaotai_err_t err = XIAOTAI_OK;
    if (a->output_open || !a->amp_known || a->amp_on) err = set_amp(a, false);
    a->output_open = false;
    return end_management(a, stop_if_idle(a, err));
}

static void output_stats(void *self, xiaotai_audio_stats_t *stats)
{
    audio_pair_t *a = of_output(self);
    if (stats) refresh(a);
    if (stats) *stats = (xiaotai_audio_stats_t){.overruns = a->tx_underruns, .errors = a->tx_errors};
}

xiaotai_err_t xiaotai_audio_bind_pcm(const xiaotai_audio_input_t *input, audio_pcm_binding_t binding)
{
    if (!input || input->open != input_open || !input->self || !binding.query)
        return XIAOTAI_ERR_INVALID_ARG;
    audio_pair_t *a = input->self;
    if (a->pcm) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_chip_cap_t *cap = binding.query(XIAOTAI_CHIP_PCM);
    uint32_t bits = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_DUPLEX;
    if (has_adc(&a->config)) bits |= XIAOTAI_PCM_TDM4;
    if (a->es8389) bits |= XIAOTAI_PCM_STEREO_64FS;
    if (a->aw88298) bits |= XIAOTAI_PCM_EXTERNAL_AMP | XIAOTAI_PCM_VOLUME;
    if (a->config.rate_hz != 16000) bits |= XIAOTAI_PCM_EXTERNAL_ADC;
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_PCM ||
        cap->major != XIAOTAI_PCM_API_VERSION_MAJOR || cap->minor < (a->es8389 ? 3 : 2) ||
        (cap->features & bits) != bits ||
        cap->limit < ((cap->features & XIAOTAI_PCM_TDM4) ? 8U : 4U) || !cap->ops || cap->ops_size < sizeof(xiaotai_pcm_duplex_ops_t))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const uint32_t external = cap->features & (XIAOTAI_PCM_EXTERNAL_ADC | XIAOTAI_PCM_EXTERNAL_AMP);
    const xiaotai_pcm_duplex_ops_t *ops = cap->ops;
    const xiaotai_pcm_ops_t *pcm = &ops->base.stream;
    if (!pcm->open || !pcm->acquire || !pcm->release || !pcm->submit || !pcm->wait || !pcm->cancel || !pcm->close ||
        !ops->open_duplex || !ops->open_capture || !ops->status ||
        (external && (!(cap->features & XIAOTAI_PCM_TDM4) || !ops->bind_device || !ops->start_device)) ||
        ((external & XIAOTAI_PCM_EXTERNAL_AMP) &&
         (!(cap->features & XIAOTAI_PCM_VOLUME) || !ops->set_amp || !ops->base.set_volume)) ||
        ((external & XIAOTAI_PCM_EXTERNAL_ADC) && !ops->set_gain)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (a->config.amp_pin >= 0) {
        const xiaotai_chip_cap_t *pins = binding.query(XIAOTAI_CHIP_GPIO);
        if (!pins || pins->struct_size < sizeof(*pins) || pins->id != XIAOTAI_CHIP_GPIO ||
            pins->major != XIAOTAI_GPIO_API_VERSION_MAJOR || !pins->ops || pins->ops_size < sizeof(xiaotai_gpio_ops_t))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        const xiaotai_gpio_ops_t *gpio = pins->ops;
        if (!gpio->open || !gpio->write) return XIAOTAI_ERR_NOT_SUPPORTED;
        a->gpio = gpio;
    }
    a->pcm = pcm;
    a->duplex = ops;
    a->limit = cap->limit;
    if (a->output.info.max_write_frames > cap->limit / 4)
        a->output.info.max_write_frames = cap->limit / 4;
    return XIAOTAI_OK;
}

static xiaotai_err_t create_pair(const xiaotai_audio_es8311_config_t *config, bool aw88298, bool es8389, uint8_t amp_gain_db,
                                 const xiaotai_audio_input_t **input, const xiaotai_audio_output_t **output)
{
    if (!config || !config->bus || !input || !output || !config->rate_hz || !config->group ||
        config->mic_gain_db < 0 || config->mic_gain_db > GAIN_MAX_DB || config->address > 0x7f ||
        config->adc_address > 0x7f || config->adc_address_count > 4u)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t hz = config->i2c_hz ? config->i2c_hz : xiaotai_i2c_bus_hz(config->bus);
    if (!hz || hz > 400000 || (!aw88298 && config->rate_hz != 16000) ||
        (config->rate_hz == 16000 && config->mclk_multiple && config->mclk_multiple != 256) ||
        (!aw88298 && !es8389 && config->address && config->address != 0x18 && config->address != 0x19) ||
        (config->adc_address && (config->adc_address < 0x40 || config->adc_address > 0x43)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (config->adc_address_count > 0u) {
        if (config->adc_address != 0u ||
            config->mic_slot >= ADC_SLOTS || config->reference_slot >= ADC_SLOTS ||
            config->mic_slot == config->reference_slot)
            return XIAOTAI_ERR_INVALID_ARG;
        uint8_t seen = 0u;
        for (uint8_t i = 0u; i < config->adc_address_count; ++i) {
            const uint8_t addr = config->adc_addresses[i];
            if (addr < 0x40u || addr > 0x43u || (aw88298 && addr == config->address))
                return XIAOTAI_ERR_INVALID_ARG;
            const uint8_t bit = (uint8_t)(1u << (addr - 0x40u));
            if (seen & bit) return XIAOTAI_ERR_INVALID_ARG;
            seen |= bit;
        }
    }
    const uint16_t block = config->dma_frames ? config->dma_frames : 240;
    audio_pair_t *a = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*a) + 4u * block + TX_ALIGNMENT - 1);
    if (!a) return XIAOTAI_ERR_NO_MEM;
    atomic_init(&a->managing, false);
    atomic_init(&a->phase, PAIR_STOPPED);
    atomic_init(&a->resolved_adc_address, 0);
    atomic_init(&a->last_error, 0);
    atomic_init(&a->rx_overruns, 0);
    atomic_init(&a->tx_underruns, 0);
    atomic_init(&a->rx_errors, 0);
    atomic_init(&a->tx_errors, 0);
    atomic_init(&a->opens, 0);
    a->payload = (uint8_t *)(((uintptr_t)a->tx_data + TX_ALIGNMENT - 1) & ~(uintptr_t)(TX_ALIGNMENT - 1));
    a->config = *config;
    a->config.i2c_hz = hz;
    a->aw88298 = aw88298;
    a->es8389 = es8389;
    a->amp_gain_db = amp_gain_db;
    if (!a->config.mclk_multiple) a->config.mclk_multiple = 256;
    if (!a->config.dma_descriptors) a->config.dma_descriptors = 6;
    a->config.dma_frames = block;
    a->input = (xiaotai_audio_input_t){
        .desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = config->rate_hz, .channels = 2,
                 .roles = {XIAOTAI_CHANNEL_MIC, XIAOTAI_CHANNEL_REFERENCE}},
        .info = {.gain_db = config->mic_gain_db, .gain_min_db = 0, .gain_max_db = GAIN_MAX_DB, .gain_step_db = 1,
                 .echo_coupling_db = XIAOTAI_AUDIO_COUPLING_UNKNOWN, .group = config->group, .settle_ms = 100,
                 .read_timeout_ms = READ_TIMEOUT_MS, .block_frames = block},
        .open = input_open, .read = input_read, .close = input_close, .set_gain_db = input_set_gain,
        .stats = input_stats, .self = a,
    };
    a->output = (xiaotai_audio_output_t){
        .desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = config->rate_hz, .channels = 2,
                 .roles = {XIAOTAI_CHANNEL_LEFT, XIAOTAI_CHANNEL_RIGHT}},
        .info = {.latency_ms = (uint16_t)((uint32_t)a->config.dma_descriptors * block * 1000u / config->rate_hz),
                 .enable_ms = config->amp_enable_ms, .max_write_frames = block, .group = config->group,
                 .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = output_open, .write = output_write, .set_volume = output_set_volume,
        .set_muted = output_set_muted, .set_enabled = output_set_enabled, .flush_frames = output_flush_frames,
        .close = output_close, .stats = output_stats, .self = a,
    };
    if (config->adc_address) {
        /* ES7210 wire order MIC1, MIC3, MIC2, MIC4. */
        a->input.desc.channels = ADC_SLOTS;
        a->input.desc.roles[0] = XIAOTAI_CHANNEL_MIC;
        a->input.desc.roles[1] = XIAOTAI_CHANNEL_REFERENCE;
        a->input.desc.roles[2] = XIAOTAI_CHANNEL_MIC;
        a->input.desc.roles[3] = XIAOTAI_CHANNEL_UNUSED;
    } else if (uses_adc_list(config)) {
        a->input.desc.channels = ADC_SLOTS;
        for (uint8_t i = 0u; i < ADC_SLOTS; ++i) a->input.desc.roles[i] = XIAOTAI_CHANNEL_UNUSED;
        a->input.desc.roles[config->mic_slot] = XIAOTAI_CHANNEL_MIC;
        a->input.desc.roles[config->reference_slot] = XIAOTAI_CHANNEL_REFERENCE;
    }
    if (es8389) {
        a->input.desc.roles[1] = XIAOTAI_CHANNEL_UNUSED;
        a->input.info.gain_min_db = a->input.info.gain_max_db = 24;
        a->input.info.gain_step_db = 0;
    }
    *input = &a->input;
    *output = &a->output;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *config,
                                          const xiaotai_audio_input_t **input,
                                          const xiaotai_audio_output_t **output)
{
    return create_pair(config, false, false, 0, input, output);
}

xiaotai_err_t xiaotai_audio_es8389_create(const xiaotai_audio_es8389_config_t *c,
                                          const xiaotai_audio_input_t **input,
                                          const xiaotai_audio_output_t **output)
{
    if (!c || c->i2s_port < 0 || c->amp_pin < 0 || c->amp_active_low || c->mic_gain_db != 24 ||
        (c->address && c->address != 0x10)) return XIAOTAI_ERR_INVALID_ARG;
    const int pins[] = {c->mclk_pin, c->bclk_pin, c->ws_pin, c->din_pin, c->dout_pin};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        if (pins[i] < 0) return XIAOTAI_ERR_INVALID_ARG;
        for (size_t j = 0; j < i; ++j)
            if (pins[j] == pins[i]) return XIAOTAI_ERR_INVALID_ARG;
    }
    const xiaotai_audio_es8311_config_t pair = {
        .bus = c->bus, .address = 0x10, .i2c_hz = c->i2c_hz, .i2s_port = c->i2s_port,
        .mclk_pin = c->mclk_pin, .bclk_pin = c->bclk_pin, .ws_pin = c->ws_pin,
        .din_pin = c->din_pin, .dout_pin = c->dout_pin, .rate_hz = c->rate_hz,
        .mclk_multiple = c->mclk_multiple, .dma_descriptors = c->dma_descriptors,
        .dma_frames = c->dma_frames, .amp_pin = c->amp_pin, .amp_active_low = c->amp_active_low,
        .amp = c->amp, .amp_ctx = c->amp_ctx, .amp_enable_ms = c->amp_enable_ms,
        .mic_gain_db = c->mic_gain_db, .group = c->group,
    };
    return create_pair(&pair, false, true, 0, input, output);
}

xiaotai_err_t xiaotai_audio_aw88298_create(const xiaotai_audio_aw88298_config_t *c,
                                           const xiaotai_audio_input_t **input,
                                           const xiaotai_audio_output_t **output)
{
    if (!c || !c->adc_address_count || c->amp_gain_db > GAIN_MAX_DB) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_audio_es8311_config_t pair = {
        .bus = c->bus, .address = c->address ? c->address : 0x36, .i2c_hz = c->i2c_hz,
        .i2s_port = c->i2s_port, .mclk_pin = c->mclk_pin, .bclk_pin = c->bclk_pin, .ws_pin = c->ws_pin,
        .din_pin = c->din_pin, .dout_pin = c->dout_pin, .rate_hz = c->rate_hz, .mclk_multiple = c->mclk_multiple,
        .dma_descriptors = c->dma_descriptors, .dma_frames = c->dma_frames, .amp_pin = -1,
        .mic_gain_db = c->mic_gain_db, .group = c->group, .adc_address_count = c->adc_address_count,
        .mic_slot = c->mic_slot, .reference_slot = c->reference_slot,
    };
    memcpy(pair.adc_addresses, c->adc_addresses, sizeof(pair.adc_addresses));
    return create_pair(&pair, true, false, c->amp_gain_db, input, output);
}

static void report_pair(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!input || !write) return;
    audio_pair_t *a = input->self;
    refresh(a);
    const unsigned phase = a->phase;
    const unsigned address = a->resolved_adc_address;
    char line[224], adc[32] = "";
    if (a->config.adc_address)
        snprintf(adc, sizeof(adc), " + es7210 at 0x%02x", (unsigned)a->config.adc_address);
    else if (uses_adc_list(&a->config) && address)
        snprintf(adc, sizeof(adc), " + es7210 at 0x%02x", address);
    else if (uses_adc_list(&a->config))
        snprintf(adc, sizeof(adc), " + es7210 (probe)");
    snprintf(line, sizeof(line), "audio %s at 0x%02x%s, i2s%d %u Hz x%u: %s (opens %u, last 0x%x), "
             "capture overruns %u errors %u, playback underruns %u errors %u",
             a->aw88298 ? "aw88298" : a->es8389 ? "es8389" : "es8311",
             (unsigned)(a->config.address ? a->config.address : 0x18), adc,
             a->config.i2s_port, (unsigned)a->config.rate_hz, (unsigned)capture_slots(a),
             phase == PAIR_RUNNING ? "running" : phase == PAIR_CLEANUP ? "cleanup pending" : "stopped", (unsigned)a->opens,
             (unsigned)a->last_error, (unsigned)a->rx_overruns, (unsigned)a->rx_errors,
             (unsigned)a->tx_underruns, (unsigned)a->tx_errors);
    write(ctx, line);
}

void xiaotai_audio_es8389_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    report_pair(input, write, ctx);
}

void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    report_pair(input, write, ctx);
}

void xiaotai_audio_aw88298_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    report_pair(input, write, ctx);
}
