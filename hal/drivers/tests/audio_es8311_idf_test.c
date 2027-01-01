// SPDX-License-Identifier: MIT
/* Exercise the board driver through the public PCM 1.2 table. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "i2c_bus_esp.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/hal.h"
#include "audio_pcm.h"
#include "xiaotai/drivers/audio_aw88298.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/drivers/audio_es8389.h"

enum { AMP_PIN = 10, ENABLE_MS = 120, ADC_SETTLE_MS = 30 };
static struct xiaotai_i2c_bus { int port; } bus;
static void *part;
static unsigned handles, audio_errors;
bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    assert(level == XIAOTAI_LOG_LEVEL_ERROR && !strcmp(tag, "audio_codec"));
    ++audio_errors;
    return false;
}

static struct {
    unsigned writes, delays, adc_settle_delays, configs;
    bool level, applied;
    xiaotai_err_t gpio_error;
    xiaotai_err_t board_error;
} amp;

typedef struct {
    bool enabled;
    int enable_error, disable_error;
    unsigned enables, disables;
} channel_t;

static struct {
    channel_t tx, rx;
    bool fail_remove, fail_gain, fail_close, fail_adc_stop, fail_codec_stop;
    unsigned closes, adc_stops;
} fault;

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    assert(kind == XIAOTAI_MEM_INTERNAL && !part);
    part = calloc(count, size);
    return part;
}

static struct {
    unsigned probe_calls;
    uint8_t probed[16];
    uint8_t present_mask;      /* bit (addr - 0x40) for 0x40..0x43 */
    uint8_t timeout_mask;      /* bit (addr - 0x40) returning TIMEOUT */
    unsigned add_calls;
    uint8_t added[16];
} i2c_stub;

static struct {
    unsigned constructors, unmutes;
    bool muted, corrupt, fail_mute, fail_start, adc_ready;
} aw;

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *b) { return b ? b->port : -1; }
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *b) { (void)b; return 100000; }

xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *b, uint8_t address)
{
    assert(b == &bus);
    if (i2c_stub.probe_calls < sizeof(i2c_stub.probed)) {
        i2c_stub.probed[i2c_stub.probe_calls] = address;
    }
    ++i2c_stub.probe_calls;
    if (address >= 0x40u && address <= 0x43u) {
        const uint8_t bit = (uint8_t)(1u << (address - 0x40u));
        if (i2c_stub.timeout_mask & bit) return XIAOTAI_ERR_TIMEOUT;
        if (i2c_stub.present_mask & bit) return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

void *fake_handle_new(void);
void fake_handle_delete(const void *handle);

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *b, uint8_t address, uint32_t hz, void **out_dev)
{
    (void)b; (void)hz;
    if (i2c_stub.add_calls < sizeof(i2c_stub.added)) {
        i2c_stub.added[i2c_stub.add_calls] = address;
    }
    ++i2c_stub.add_calls;
    *out_dev = fake_handle_new();
    *(uint8_t *)*out_dev = address;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *b, void *dev)
{
    (void)b;
    fake_handle_delete(dev);
    return fault.fail_remove ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static struct {
    bool fail_reference;
} adc_gain;

static uint8_t dac_regs[256], adc_regs[256];
static bool wrong_id, fail_stereo_mute;
static int64_t now;
static unsigned read_count, write_count;
static bool pcm_data, last_block;

int64_t xiaotai_time_us(void) { return now; }
xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *b, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    if (tx_size == 2) {
        assert(fault.tx.enabled);
        if (*(uint8_t *)dev >= 0x40) {
            if (*tx == 0x43) assert(!fault.rx.enabled || aw.adc_ready);
            if (*tx == 0x45 && adc_gain.fail_reference) return XIAOTAI_FAIL;
            if (*tx == 0x15 && tx[1] == 0) aw.adc_ready = true;
            if (*tx == 0x40 && tx[1] == 0xc0) {
                ++fault.adc_stops;
                if (fault.fail_adc_stop) return XIAOTAI_FAIL;
            }
            adc_regs[*tx] = tx[1];
        } else {
            if (*tx == 0x16 && fault.fail_gain) return XIAOTAI_FAIL;
            if (*tx == 0x0d && tx[1] == 0xfc) {
                ++fault.closes;
                if (fault.fail_close) return XIAOTAI_FAIL;
            }
            if (*tx == 0x12 && (tx[1] & 2) && fault.fail_codec_stop) return XIAOTAI_FAIL;
            if (*tx == 0x40 && fail_stereo_mute) return XIAOTAI_ERR_TIMEOUT;
            dac_regs[*tx] = tx[1];
        }
        return 0;
    }
    (void)b; (void)timeout_ms;
    abort();
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *b, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    if (rx_size == 1) {
        if (*(uint8_t *)dev >= 0x40)
            *rx = *tx == 0x3d ? 0x72 : *tx == 0x3e ? 0x10 : adc_regs[*tx];
        else
            *rx = *tx == 0xfd ? (wrong_id ? 0 : 0x83) : *tx == 0xfe ? 0x11 : dac_regs[*tx];
        return 0;
    }
    (void)b; (void)tx_size; (void)timeout_ms;
    abort();
}

void *fake_handle_new(void)
{
    void *handle = calloc(1, 1);
    assert(handle);
    ++handles;
    return handle;
}

void fake_handle_delete(const void *handle)
{
    assert(handle && handles);
    free((void *)handle);
    --handles;
}

static bool fail_pa_high;
static xiaotai_err_t amp_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t timeout)
{
    assert(pin == (xiaotai_gpio_t *)&amp && amp.configs == 1 && timeout);
    ++amp.writes;
    amp.level = level;
    if (level && fail_pa_high) return XIAOTAI_ERR_TIMEOUT;
    if (amp.gpio_error == XIAOTAI_OK) amp.applied = level;
    return amp.gpio_error;
}

static xiaotai_err_t amp_open(uint32_t pin, uint32_t mode, uint32_t initial, uint32_t timeout,
                              xiaotai_gpio_t **out)
{
    assert(pin == AMP_PIN && mode == XIAOTAI_GPIO_OUTPUT && !amp.configs);
    ++amp.configs;
    xiaotai_err_t err = amp_write((xiaotai_gpio_t *)&amp, initial, timeout);
    if (err) --amp.configs;
    else *out = (xiaotai_gpio_t *)&amp;
    return err;
}

static xiaotai_err_t board_amp(void *ctx, bool on)
{
    assert(ctx == &amp && !amp.configs);
    ++amp.writes;
    amp.level = on;
    if (amp.board_error == XIAOTAI_OK) amp.applied = on;
    return amp.board_error;
}

void xiaotai_delay_ms(uint32_t ticks)
{
    now += 1000LL * ticks;
    if (ticks == 1 || ticks == 5 || ticks == 10 || ticks == 70 || ticks == 130) return;
    assert(ticks == ENABLE_MS);
    ++amp.delays;
}

static const xiaotai_audio_input_t *in;
static const xiaotai_audio_output_t *out;
static bool cancel_error, release_error, loan_live;
static const uint8_t *pending;
static uint32_t pending_size;
static xiaotai_pcm_duplex_config_t config;
static xiaotai_pcm_status_t status;
static xiaotai_pcm_device_t devices[2];

static int basic(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    (void)c; (void)s; (void)align;
    abort();
}

static int pair_open(const xiaotai_pcm_duplex_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    assert(!fault.tx.enabled && !fault.rx.enabled && !pending && !loan_live);
    assert(c->struct_size == sizeof(*c) && c->sample_bits == 16 && c->mclk_multiple == 256);
    assert(c->mclk_pin == 0 && c->bclk_pin == 1 && c->ws_pin == 2 && c->din_pin == 3 && c->dout_pin == 4);
    assert(c->dma_descriptors == 6 && c->dma_frames == 240);
    assert(c->rx_slots == in->desc.channels && c->rx_mask == (1U << c->rx_slots) - 1);
    assert(c->settle_ms == (c->rx_slots == 4 ? ADC_SETTLE_MS : 0));
    for (unsigned i = 0; i < c->rx_slots; ++i) {
        assert(!!(c->mic_mask & (1U << i)) == (in->desc.roles[i] == XIAOTAI_CHANNEL_MIC));
        assert(!!(c->reference_mask & (1U << i)) == (in->desc.roles[i] == XIAOTAI_CHANNEL_REFERENCE));
    }
    if (fault.tx.enable_error) return fault.tx.enable_error;
    config = *c;
    status = (xiaotai_pcm_status_t){.struct_size = sizeof(status)};
    memset(devices, 0, sizeof(devices));
    *s = (xiaotai_stream_t *)&fault.tx;
    *align = 32;
    fault.tx.enabled = true;
    ++fault.tx.enables;
    return 0;
}

static int bind(xiaotai_stream_t *s, const xiaotai_pcm_device_t *d)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && fault.tx.enabled && !fault.rx.enabled);
    assert(d->role & config.external);
    assert(d->hz == 100000 && d->bus && d->i2c && d->i2c->transfer && !d->i2c->close);
    if (d->role == XIAOTAI_PCM_EXTERNAL_AMP) assert(d->address == 54 && d->gain_db == 15);
    else assert(d->address == 64 && d->gain_db == 30 && config.rate_hz == 8000 && aw.muted);
    devices[d->role == XIAOTAI_PCM_EXTERNAL_ADC] = *d;
    return 0;
}

static int device_start(xiaotai_stream_t *s, uint32_t role)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && devices[role == XIAOTAI_PCM_EXTERNAL_ADC].role == role);
    if (role == XIAOTAI_PCM_EXTERNAL_AMP) {
        if (aw.fail_start) return XIAOTAI_FAIL;
        aw.muted = true;
        ++aw.constructors;
    } else {
        if (adc_gain.fail_reference) return XIAOTAI_FAIL;
        aw.adc_ready = true;
        status.mic_gain_db = 30;
    }
    status.known |= role;
    return 0;
}

static int capture_open(xiaotai_stream_t *s, xiaotai_stream_t **r, uint32_t *align)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && fault.tx.enabled && !fault.rx.enabled);
    assert((status.known & config.external) == config.external);
    if (aw.corrupt) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (fault.rx.enable_error) return fault.rx.enable_error;
    if (config.settle_ms && !amp.adc_settle_delays) ++amp.adc_settle_delays;
    fault.rx.enabled = true;
    ++fault.rx.enables;
    *r = (xiaotai_stream_t *)&fault.rx;
    *align = 2;
    return 0;
}

static atomic_int observing;
static bool congested;
static unsigned close_ms;
static int snapshot(xiaotai_stream_t *s, xiaotai_pcm_status_t *st)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && fault.tx.enabled && st->struct_size == sizeof(*st));
    /* Hold the first-read management snapshot while the other thread
     * writes and reads both sets of nonblocking diagnostics. */
    int state = atomic_load(&observing);
    assert(state != 2);
    if (state == 1) {
        atomic_store(&observing, 2);
        while (atomic_load(&observing) == 2) sched_yield();
    }
    if (congested) now += 37000;
    *st = status;
    return 0;
}

static int gain(xiaotai_stream_t *s, int32_t db)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && (config.external & XIAOTAI_PCM_EXTERNAL_ADC));
    status.mic_gain_db = db / 3 * 3;
    return 0;
}

static int volume(xiaotai_stream_t *s, uint32_t percent)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && (config.external & XIAOTAI_PCM_EXTERNAL_AMP));
    status.percent = percent;
    return 0;
}

static int gate(xiaotai_stream_t *s, uint32_t enabled, uint32_t muted)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && fault.tx.enabled);
    if (aw.fail_mute) return XIAOTAI_FAIL;
    status.enabled = enabled;
    status.muted = muted;
    aw.muted = !enabled || muted;
    if (!aw.muted) ++aw.unmutes;
    return 0;
}

static int acquire(xiaotai_stream_t *r, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *b, uint32_t ms)
{
    static _Alignas(2) const uint8_t samples[] = "abcdefgh";
    assert(!loan_live && r == (xiaotai_stream_t *)&fault.rx && fault.rx.enabled);
    if (!pcm_data) {
        now += 1000LL * ms;
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (last_block) {
        now += 60000;
        pcm_data = last_block = false;
    }
    ++read_count;
    b->bytes = b->capacity = 8;
    *loan = (xiaotai_loan_t *)&fault.rx;
    *data = samples;
    loan_live = true;
    return 0;
}

static int release(xiaotai_loan_t *loan)
{
    assert(loan_live && loan == (xiaotai_loan_t *)&fault.rx);
    if (release_error) return XIAOTAI_FAIL;
    loan_live = false;
    return 0;
}

static int submit(xiaotai_stream_t *s, const uint8_t *src, const xiaotai_buffer_t *b, const uint8_t *ref,
                  uint8_t *dst, uint32_t capacity, xiaotai_job_t **job)
{
    assert(s == (xiaotai_stream_t *)&fault.tx && fault.tx.enabled && !pending && ((uintptr_t)src % 32) == 0);
    assert(!ref && !dst && !capacity && b->bytes == b->capacity && b->bytes == 8);
    pending = src;
    pending_size = b->bytes;
    *job = (xiaotai_job_t *)&fault.tx;
    return 0;
}

static int cancel(xiaotai_job_t *job, uint32_t ms)
{
    assert(job == (xiaotai_job_t *)&fault.tx && pending && ms);
    if (cancel_error) return XIAOTAI_FAIL;
    pending = NULL;
    return 0;
}

static int wait_job(xiaotai_job_t *job, uint32_t ms, int *result, uint32_t *produced)
{
    assert(job == (xiaotai_job_t *)&fault.tx && pending && ms);
    if (!pcm_data) return XIAOTAI_ERR_TIMEOUT;
    assert(pending_size == 8 && !memcmp(pending, "abcdefgh", 8));
    ++write_count;
    pending = NULL;
    *result = *produced = 0;
    return 0;
}

static int stream_close(xiaotai_stream_t *s, uint32_t ms)
{
    assert(!loan_live && ms && fault.tx.enabled);
    bool rx = s == (xiaotai_stream_t *)&fault.rx;
    channel_t *ch = rx ? &fault.rx : &fault.tx;
    assert(ch->enabled && s == (xiaotai_stream_t *)ch);
    if (!rx) {
        assert(!fault.rx.enabled && !pending);
        if (devices[0].bus) {
            assert(handles >= 1);
            if (aw.fail_mute || fault.fail_codec_stop) return XIAOTAI_FAIL;
            aw.muted = true;
        }
    }
    if (congested && rx) {
        if (!close_ms) {
            now += 1000LL * ms;
            return XIAOTAI_ERR_TIMEOUT;
        }
        assert(ms >= close_ms);
        now += 1000LL * close_ms;
    }
    ++ch->disables;
    if (ch->disable_error) return ch->disable_error;
    ch->enabled = false;
    return 0;
}

static const xiaotai_pcm_duplex_ops_t ops = {
    {{basic, acquire, release, submit, wait_job, cancel, stream_close}, volume, NULL, NULL},
    pair_open, bind, device_start, capture_open, snapshot, gain, gate
};

static xiaotai_chip_cap_t cap = {
    sizeof(cap), XIAOTAI_CHIP_PCM, 1, 2, 0,
    XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_DUPLEX | XIAOTAI_PCM_TDM4 |
    XIAOTAI_PCM_EXTERNAL_ADC | XIAOTAI_PCM_EXTERNAL_AMP | XIAOTAI_PCM_VOLUME, 4096, sizeof(ops), &ops
};
static const xiaotai_chip_cap_t *query(uint32_t id) { return id == XIAOTAI_CHIP_PCM ? &cap : NULL; }

static const xiaotai_chip_cap_t *test_query(uint32_t id)
{
    static const xiaotai_gpio_ops_t gpio = {.open = amp_open, .write = amp_write};
    static const xiaotai_chip_cap_t pins = {
        .struct_size = sizeof(pins), .id = XIAOTAI_CHIP_GPIO, .major = XIAOTAI_GPIO_API_VERSION_MAJOR,
        .ops = &gpio, .ops_size = sizeof(gpio),
    };
    if (id == XIAOTAI_CHIP_GPIO) return &pins;
    assert(id == XIAOTAI_CHIP_PCM);
    return &cap;
}

static void create(int pin, bool active_low, bool use_board)
{
    memset(&amp, 0, sizeof(amp));
    const xiaotai_audio_es8311_config_t cfg = {
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .rate_hz = 16000, .group = 1, .amp_pin = pin, .amp_active_low = active_low,
        .amp = use_board ? board_amp : NULL, .amp_ctx = &amp, .amp_enable_ms = ENABLE_MS,
    };
    int rc = xiaotai_audio_es8311_create(&cfg, &in, &out);
    assert(rc == XIAOTAI_OK);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    if (pin >= 0) {
        rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
        assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query});
    assert(!rc);
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query});
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    assert(!handles && !amp.writes);
}

static void finish(void)
{
    int rc = out->close(out->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;
}

static void check_report(void *ctx, const char *line)
{
    assert(strstr(line, ctx));
}

static void check_error(xiaotai_err_t error)
{
    char expected[32];
    snprintf(expected, sizeof(expected), "last 0x%x)", (unsigned)error);
    xiaotai_audio_es8311_report(in, check_report, expected);
}


static void portable_codec(void)
{
    create(-1, false, true);
    wrong_id = true;
    int rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_NOT_FOUND && !handles);
    wrong_id = false;
    rc = in->open(in->self);
    assert(rc == 0 && dac_regs[0] == 0x84);
    assert(dac_regs[0x44] == 0x58 && !(dac_regs[0x0a] & 0x40));
    rc = out->open(out->self);
    assert(rc == 0);
    rc = out->set_volume(out->self, 70);
    assert(rc == 0 && dac_regs[0x32] == 168);
    uint16_t buffer[8];
    size_t size;
    pcm_data = true;
    rc = in->read(in->self, buffer, 4, &size);
    assert(!rc && size == 4);
    rc = in->read(in->self, buffer + 2, 4, &size);
    assert(!rc && size == 4);
    assert(read_count == 1 && !memcmp(buffer, "abcdefgh", 8));
    pcm_data = false;
    cancel_error = true;
    rc = out->write(out->self, buffer, 8);
    assert(rc == XIAOTAI_FAIL);
    cancel_error = false;
    rc = out->write(out->self, buffer, 8);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    pcm_data = true;
    rc = out->write(out->self, buffer, 8);
    assert(!rc && write_count == 1);
    rc = in->read(in->self, buffer, 4, &size);
    assert(!rc && size == 4);
    rc = in->close(in->self);
    assert(!rc);
    rc = in->open(in->self);
    assert(!rc);
    rc = in->read(in->self, buffer, 4, &size);
    assert(!rc && !memcmp(buffer, "abcd", 4));
    assert(read_count == 3);
    last_block = true;
    int64_t started = now;
    rc = in->read(in->self, buffer, 16, &size);
    assert(rc == XIAOTAI_ERR_TIMEOUT && !size);
    assert(now - started == 1000LL * in->info.read_timeout_ms);
    memset(buffer, 0, sizeof(buffer));
    rc = in->read(in->self, buffer, 16, &size);
    assert(rc == XIAOTAI_ERR_TIMEOUT && !size);
    rc = in->read(in->self, buffer, 4, &size);
    assert(!rc && size == 4 && !memcmp(buffer, "efgh", 4));
    pcm_data = true;
    rc = in->read(in->self, buffer, 16, &size);
    assert(!rc && size == 16 && !memcmp(buffer, "abcdefghabcdefgh", 16));
    pcm_data = false;
    rc = in->close(in->self);
    assert(rc == 0);
    finish();
}

static void enable_retry(bool board, bool active_low, xiaotai_err_t gpio_error, xiaotai_err_t expected)
{
    create(board ? -1 : AMP_PIN, active_low, board);
    int rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 1 && amp.level == active_low);
    amp.gpio_error = gpio_error;
    amp.board_error = board ? expected : XIAOTAI_OK;
    rc = out->set_enabled(out->self, true);
    assert(rc == expected);
    assert(amp.writes == 2 && amp.level != active_low && !amp.delays);
    check_error(expected);

    amp.gpio_error = XIAOTAI_OK;
    amp.board_error = XIAOTAI_OK;
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 3 && amp.level != active_low && amp.delays == 1);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 3 && amp.delays == 1);
    finish();
}

static void disable_retry(bool retry_on)
{
    create(-1, false, true);
    int rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    rc = out->set_enabled(out->self, false);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(amp.writes == 3 && !amp.level && amp.delays == 1);

    amp.board_error = XIAOTAI_OK;
    rc = out->set_enabled(out->self, retry_on);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 4 && amp.level == retry_on);
    rc = out->set_enabled(out->self, retry_on);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 4 && amp.delays == (retry_on ? 2u : 1u));
    finish();
}

static void failed_open_and_close(bool board)
{
    create(board ? -1 : AMP_PIN, false, board);
    amp.board_error = XIAOTAI_ERR_NOT_FOUND;
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    const xiaotai_err_t expected = board ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_TIMEOUT;
    int rc = out->open(out->self);
    assert(rc == expected);
    assert(amp.writes == 1 && !amp.level && !handles);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_audio_es8311_report(in, check_report, "stopped (opens 0,");
    check_error(expected);

    for (unsigned i = 0; i < 100; ++i) {
        unsigned before = amp.writes;
        amp.board_error = XIAOTAI_OK;
        amp.gpio_error = XIAOTAI_OK;
        rc = out->open(out->self);
        assert(rc == XIAOTAI_OK);
        assert(amp.writes == before + 1 && !amp.level && handles);
        rc = out->set_enabled(out->self, true);
        assert(rc == XIAOTAI_OK);
        amp.board_error = XIAOTAI_ERR_NOT_FOUND;
        amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
        rc = out->close(out->self);
        assert(rc == expected);
        assert(amp.writes == before + 3 && !amp.level && !handles);
        rc = out->set_enabled(out->self, true);
        assert(rc == XIAOTAI_ERR_INVALID_STATE);
        check_error(expected);
    }
    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = XIAOTAI_OK;
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    finish();
}

/* Capture keeps the shared device running. Reopening playback must confirm
 * the amplifier is off without restarting capture. */
static void close_while_capturing(bool board)
{
    create(board ? -1 : AMP_PIN, false, board);
    int rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    const unsigned active_handles = handles;
    assert(active_handles && amp.writes == 1 && !amp.level);
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 1);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 2 && amp.level && amp.delays == 1);

    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    rc = out->close(out->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(handles == active_handles && amp.writes == 3 && !amp.level);

    amp.board_error = XIAOTAI_ERR_NOT_FOUND;
    amp.gpio_error = XIAOTAI_FAIL;
    const xiaotai_err_t expected = board ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_FAIL;
    rc = out->open(out->self);
    assert(rc == expected);
    check_error(expected);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    assert(amp.writes == 4 && !amp.level && amp.delays == 1);
    assert(handles == active_handles);
    xiaotai_audio_es8311_report(in, check_report, "running (opens 1,");
    /* The I2S stub has no samples. A closed input would reject the read. */
    int16_t frame[2];
    size_t size;
    rc = in->read(in->self, frame, sizeof(frame), &size);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(size == 0);

    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = XIAOTAI_OK;
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 5 && !amp.level && amp.delays == 1);
    rc = out->set_enabled(out->self, false);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 5);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    assert(amp.writes == 6 && amp.level && amp.delays == 2);
    xiaotai_audio_es8311_report(in, check_report, "running (opens 1,");
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    finish();
}

static void es7210_reference_gain(void)
{
    memset(&amp, 0, sizeof(amp));
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    const xiaotai_audio_es8311_config_t cfg = {
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .adc_address = 0x41, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 24,
    };
    int rc = xiaotai_audio_es8311_create(&cfg, &in, &out);
    assert(rc == XIAOTAI_OK);
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
    assert(!rc);
    assert(in->desc.channels == 4);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(in->desc.roles[2] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[3] == XIAOTAI_CHANNEL_UNUSED);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    /* Legacy fixed adc_address must never call probe. */
    assert(i2c_stub.probe_calls == 0u);
    assert(adc_regs[0x43] == 0x18 && adc_regs[0x44] == 0x18 && adc_regs[0x45] == 0x10);

    /* Updating mic gain adjusts MIC1|MIC2 only, keeping MIC3 reference at 0 dB. */
    rc = in->set_gain_db(in->self, 18);
    assert(rc == XIAOTAI_OK);
    assert(adc_regs[0x43] == 0x16 && adc_regs[0x44] == 0x16 && adc_regs[0x45] == 0x10);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);

    /* Failure while zeroing MIC3 reference gain fails open and rolls back cleanly. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    adc_gain.fail_reference = true;
    rc = in->open(in->self);
    assert(rc == XIAOTAI_FAIL);
    assert(!handles);
    free(part);
    part = NULL;
}

static void es7210_probe_list_validation(void)
{
    const xiaotai_audio_input_t *tmp_in = NULL;
    const xiaotai_audio_output_t *tmp_out = NULL;
    xiaotai_audio_es8311_config_t cfg = {
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .rate_hz = 16000, .group = 1, .amp_pin = -1, .mic_gain_db = 24,
        .adc_addresses = {0x40, 0x41, 0x42, 0x43}, .adc_address_count = 4,
        .mic_slot = 2, .reference_slot = 1,
    };

    /* Count > 4 rejected. */
    cfg.adc_address_count = 5;
    int rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_address_count = 4;

    /* Mixing legacy fixed adc_address with probe list rejected. */
    cfg.adc_address = 0x41;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_address = 0;

    /* Address outside 0x40..0x43 rejected. */
    cfg.adc_addresses[3] = 0x44;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_addresses[3] = 0x3f;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_addresses[3] = 0x43;

    /* Duplicate probe addresses rejected. */
    cfg.adc_addresses[2] = 0x40;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_addresses[2] = 0x42;

    /* Duplicate or out-of-range TDM4 slots rejected. */
    cfg.mic_slot = 1;
    cfg.reference_slot = 1;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.mic_slot = 4;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.mic_slot = 2;
    cfg.reference_slot = 4;
    rc = xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);

    /* Count 0 ignores probe list and slot fields (ES8311 full duplex zero-init regression). */
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    cfg.adc_address_count = 0;
    cfg.adc_addresses[0] = 0x99;
    cfg.mic_slot = 9;
    cfg.reference_slot = 9;
    rc = xiaotai_audio_es8311_create(&cfg, &in, &out);
    assert(rc == XIAOTAI_OK);
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
    assert(!rc);
    assert(in->desc.channels == 2);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC && in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    assert(i2c_stub.probe_calls == 0u);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;
}

static void *observe_while_reading(void *arg)
{
    (void)arg;
    while (atomic_load(&observing) != 2) sched_yield();
    xiaotai_audio_stats_t stats;
    in->stats(in->self, &stats);
    assert(stats.overruns == 5);
    out->stats(out->self, &stats);
    assert(stats.overruns == 2);
    xiaotai_audio_es8311_report(in, check_report, "capture overruns 5");
    char block[] = "abcdefgh";
    int rc = out->write(out->self, block, 8);
    assert(!rc);
    atomic_store(&observing, 3);
    return NULL;
}

static void es7210_probe_and_tdm4_slots(void)
{
    /* Waveshare P4 4.3C layout: ES8311@0x18 + ES7210 probed on 0x40..0x43,
     * TDM4 physical slot 2 = MIC2 (mic), physical slot 1 = MIC3 (0 dB reference). */
    memset(&amp, 0, sizeof(amp));
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    const xiaotai_audio_es8311_config_t p4_cfg = {
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .address = 0x18, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 24,
        .adc_addresses = {0x40, 0x41, 0x42, 0x43}, .adc_address_count = 4,
        .mic_slot = 2, .reference_slot = 1,
    };
    int rc = xiaotai_audio_es8311_create(&p4_cfg, &in, &out);
    assert(rc == XIAOTAI_OK);
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
    assert(!rc);
    /* create() does not touch the I2C bus. */
    assert(i2c_stub.probe_calls == 0u && i2c_stub.add_calls == 0u);
    assert(in->desc.channels == 4);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(in->desc.roles[2] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[3] == XIAOTAI_CHANNEL_UNUSED);

    /* ES7210 answers at 0x42 -> probes 0x40, 0x41, 0x42 in order and stops. */
    memset(&fault, 0, sizeof(fault));
    i2c_stub.present_mask = (uint8_t)(1u << (0x42u - 0x40u));
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    assert(amp.adc_settle_delays == 1u && fault.tx.enabled && fault.rx.enabled);
    assert(fault.tx.enables == 1u && fault.rx.enables == 1u && fault.rx.disables == 0u);
    assert(i2c_stub.probe_calls == 3u);
    assert(i2c_stub.probed[0] == 0x40u && i2c_stub.probed[1] == 0x41u && i2c_stub.probed[2] == 0x42u);
    assert(i2c_stub.add_calls == 2u && i2c_stub.added[0] == 0x18u && i2c_stub.added[1] == 0x42u);
    xiaotai_audio_es8311_report(in, check_report, "+ es7210 at 0x42");

    /* Simulate startup RX DMA overflows during PA/camera init before first read:
     * first read must cycle RX alone once (leaving TX continuous), second read must not. */
    status.rx_overruns += 3;
    int16_t tdm_frame[4];
    size_t got = 0;
    /* A delayed status query and RX shutdown share one read budget. */
    congested = true;
    int64_t start_us = now;
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    fprintf(stderr, "overflow recovery elapsed_us=%lld\n", (long long)(now - start_us));
    assert(now - start_us == 100000 && !got && fault.tx.enabled && !fault.tx.disables);
    /* A synchronous snapshot can outlast the remaining 3 ms. Do not
     * re-enable RX on that expired read or close the same handle twice. */
    close_ms = 60;
    start_us = now;
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    fprintf(stderr, "overflow snapshot elapsed_us=%lld enabled=%d\n", (long long)(now - start_us), fault.rx.enabled);
    assert(now - start_us == 134000 && !got && !fault.rx.enabled && fault.rx.disables == 1u);
    assert(fault.rx.enables == 1u && fault.tx.enabled && !fault.tx.disables);
    close_ms = 0;
    congested = false;
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u && fault.tx.disables == 0u && fault.tx.enables == 1u);
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u);

    pcm_data = true;
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(!rc);
    assert(got == sizeof(tdm_frame) && !memcmp(tdm_frame, "abcdefgh", got));
    pcm_data = false;

    /* MIC2 gets mic_gain_db (24 dB); MIC3 reference gets 0 dB to prevent clipping. */
    assert(adc_regs[0x44] == 0x18 && adc_regs[0x45] == 0x10);

    /* Runtime gain update touches MIC2 only, leaving MIC3 reference at 0 dB. */
    rc = in->set_gain_db(in->self, 15);
    assert(rc == XIAOTAI_OK);
    assert(adc_regs[0x44] == 0x15 && adc_regs[0x45] == 0x10);

    /* Closing cleans all handles and clears resolved address in report. */
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);
    xiaotai_audio_es8311_report(in, check_report, "+ es7210 (probe)");

    /* Opening output first starts the shared TDM4 RX channel; overflows that
     * occur before input->open() must still trigger the single RX reset on the
     * first input->read(). */
    memset(&fault, 0, sizeof(fault));
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    i2c_stub.present_mask = (uint8_t)(1u << (0x42u - 0x40u));
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    assert(fault.tx.enabled && fault.rx.enabled && fault.rx.enables == 1u && fault.rx.disables == 0u);
    status.rx_overruns += 5;
    status.tx_underruns += 2;
    xiaotai_audio_stats_t stats;
    in->stats(in->self, &stats);
    assert(stats.overruns == 5);
    out->stats(out->self, &stats);
    assert(stats.overruns == 2);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    ++status.rx_overruns;
    pcm_data = true;
    pthread_t observer;
    atomic_store(&observing, 1);
    rc = pthread_create(&observer, NULL, observe_while_reading, NULL);
    assert(!rc);
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(!rc && got == sizeof(tdm_frame));
    rc = pthread_join(observer, NULL);
    assert(!rc);
    pcm_data = false;
    in->stats(in->self, &stats);
    assert(stats.overruns == 6);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u && fault.tx.disables == 0u && fault.tx.enables == 1u);
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    /* A shared output keeps the clock alive across a microphone gate.
     * No overrun is necessary for stale descriptors to remain queued. */
    rc = in->open(in->self);
    assert(!rc);
    pcm_data = true;
    rc = in->read(in->self, tdm_frame, sizeof(tdm_frame), &got);
    assert(!rc);
    pcm_data = false;
    assert(fault.rx.disables == 2u && fault.rx.enables == 3u && !fault.tx.disables && fault.tx.enables == 1u);
    rc = in->close(in->self);
    assert(!rc);
    rc = out->close(out->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);

    /* None of 0x40..0x43 responds -> NOT_FOUND and full rollback. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_NOT_FOUND);
    assert(i2c_stub.probe_calls == 4u && !handles);
    check_error(XIAOTAI_ERR_NOT_FOUND);

    /* Probe timeout without any ACK -> TIMEOUT and full rollback. */
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    i2c_stub.timeout_mask = 1u << 1; /* 0x41 times out */
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(!handles);

    /* Retry succeeds once 0x40 responds. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    i2c_stub.present_mask = 1u << 0; /* 0x40 */
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    assert(i2c_stub.probe_calls == 1u && i2c_stub.probed[0] == 0x40u);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;

    /* Custom order {0x43, 0x41, 0x40} + slot 0 (MIC1) / slot 3 (MIC4) verify slot 0 is valid. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    const xiaotai_audio_es8311_config_t custom_cfg = {
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .address = 0x18, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 12,
        .adc_addresses = {0x43, 0x41, 0x40, 0}, .adc_address_count = 3,
        .mic_slot = 0, .reference_slot = 3,
    };
    rc = xiaotai_audio_es8311_create(&custom_cfg, &in, &out);
    assert(rc == XIAOTAI_OK);
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
    assert(!rc);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->desc.roles[2] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->desc.roles[3] == XIAOTAI_CHANNEL_REFERENCE);

    /* Both 0x41 and 0x40 present: supplied order picks 0x41 after probing 0x43. */
    i2c_stub.present_mask = (1u << 1) | (1u << 0);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    assert(i2c_stub.probe_calls == 2u && i2c_stub.probed[0] == 0x43u && i2c_stub.probed[1] == 0x41u);
    assert(i2c_stub.added[1] == 0x41u);
    assert(adc_regs[0x43] == 0x14 && adc_regs[0x46] == 0x10);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;
}

static xiaotai_audio_aw88298_config_t speaker_config(void)
{
    return (xiaotai_audio_aw88298_config_t){
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .rate_hz = 16000, .group = 2, .amp_gain_db = 15, .mic_gain_db = 30,
        .adc_addresses = {0x42, 0x40}, .adc_address_count = 2, .mic_slot = 0, .reference_slot = 1,
    };
}

static void invalid_aw(xiaotai_audio_aw88298_config_t cfg)
{
    const xiaotai_audio_input_t mic = {0}, *input = &mic;
    const xiaotai_audio_output_t speaker = {0}, *output = &speaker;
    int rc = xiaotai_audio_aw88298_create(&cfg, &input, &output);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    assert(input == &mic && output == &speaker && !part);
}

static void reset_aw(void)
{
    memset(&aw, 0, sizeof(aw));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    memset(&adc_gain, 0, sizeof(adc_gain));
    i2c_stub.present_mask = 1;
}

static void aw_pair(void)
{
    reset_aw();
    xiaotai_audio_aw88298_config_t c = speaker_config();
    c.adc_address_count = 0;
    invalid_aw(c);
    c.adc_address_count = 5;
    invalid_aw(c);
    c.adc_address_count = 2;
    c.adc_addresses[0] = 0x40;
    invalid_aw(c);
    c.adc_addresses[0] = 0x44;
    invalid_aw(c);
    c = speaker_config();
    c.address = 0x80;
    invalid_aw(c);
    c.address = 0x40;
    invalid_aw(c);
    c = speaker_config();
    c.mic_slot = 1;
    invalid_aw(c);
    c.mic_slot = 4;
    invalid_aw(c);
    c = speaker_config();
    c.amp_gain_db = 31;
    invalid_aw(c);
    c = speaker_config();
    c.rate_hz = 0;
    invalid_aw(c);
    assert(!i2c_stub.probe_calls && !i2c_stub.add_calls);

    for (int rate = 8000; rate <= 16000; rate *= 2) {
        c = speaker_config();
        c.rate_hz = (uint32_t)rate;
        reset_aw();
        int rc = xiaotai_audio_aw88298_create(&c, &in, &out);
        assert(rc == XIAOTAI_OK);
        rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
        assert(!rc);
        c.adc_addresses[1] = 0x43;
        assert(!i2c_stub.add_calls && !i2c_stub.probe_calls && !handles);
        assert(in->info.group == 2 && out->info.group == 2 && in->desc.channels == 4 && out->desc.channels == 2);
        assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC && in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
        assert(in->desc.roles[2] == XIAOTAI_CHANNEL_UNUSED && in->desc.roles[3] == XIAOTAI_CHANNEL_UNUSED);
        for (int i = 0; i < 100; ++i) {
            reset_aw();
            if (i % 2) {
                rc = out->open(out->self);
                assert(rc == XIAOTAI_OK);
            }
            rc = in->open(in->self);
            assert(rc == XIAOTAI_OK && aw.muted && !aw.unmutes);
            rc = out->open(out->self);
            assert(rc == XIAOTAI_OK && aw.constructors == 1);
            assert(config.rate_hz == (unsigned)rate && config.rx_slots == 4);
            assert(config.mic_mask == 1 && config.reference_mask == 2);
            assert(i2c_stub.added[0] == 0x36 && i2c_stub.added[1] == 0x40);
            assert(i2c_stub.probed[0] == 0x42 && i2c_stub.probed[1] == 0x40);
            if (rate == 16000) {
                assert(adc_regs[0x43] == 0x1a && adc_regs[0x45] == 0x10 && !devices[1].bus);
            } else {
                assert(devices[1].bus && status.mic_gain_db == 30);
                rc = in->set_gain_db(in->self, 25);
                assert(!rc && status.mic_gain_db == 24);
                rc = in->set_gain_db(in->self, 30);
                assert(!rc);
            }
            xiaotai_audio_aw88298_report(in, check_report, "aw88298 at 0x36 + es7210 at 0x40");
            rc = out->set_volume(out->self, 70);
            assert(rc == XIAOTAI_OK && status.percent == 70);
            rc = out->set_muted(out->self, false);
            assert(rc == XIAOTAI_OK && aw.muted && !aw.unmutes);
            rc = out->set_enabled(out->self, true);
            assert(rc == XIAOTAI_OK && !aw.muted);
            rc = out->set_muted(out->self, true);
            assert(rc == XIAOTAI_OK && aw.muted);
            rc = out->set_enabled(out->self, false);
            assert(rc == XIAOTAI_OK);
            rc = out->set_enabled(out->self, true);
            assert(rc == XIAOTAI_OK && aw.muted);
            aw.fail_mute = true;
            rc = out->set_muted(out->self, false);
            assert(rc != XIAOTAI_OK && aw.muted);
            aw.fail_mute = false;
            rc = out->set_muted(out->self, false);
            assert(rc == XIAOTAI_OK && !aw.muted);
            if (!i) {
                aw.fail_mute = true;
                rc = out->close(out->self);
                assert(rc != XIAOTAI_OK && handles);
                rc = out->open(out->self);
                assert(rc != XIAOTAI_OK);
                aw.fail_mute = false;
                rc = out->open(out->self);
                assert(rc == XIAOTAI_OK && aw.muted);
            }
            rc = out->close(out->self);
            assert(rc == XIAOTAI_OK && aw.muted && handles);
            rc = out->set_muted(out->self, false);
            assert(rc == XIAOTAI_ERR_INVALID_STATE && aw.muted);
            rc = in->close(in->self);
            assert(rc == XIAOTAI_OK && !handles);
        }
        reset_aw();
        aw.corrupt = true;
        rc = out->open(out->self);
        assert(rc != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        aw.fail_start = true;
        rc = in->open(in->self);
        assert(rc != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        adc_gain.fail_reference = true;
        rc = in->open(in->self);
        assert(rc != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        i2c_stub.present_mask = 0;
        rc = in->open(in->self);
        assert(rc == XIAOTAI_ERR_NOT_FOUND && !handles && !aw.unmutes);
        reset_aw();
        rc = out->open(out->self);
        assert(rc == XIAOTAI_OK && aw.muted);
        if (rate == 16000) {
            fault.fail_adc_stop = true;
            rc = out->close(out->self);
            assert(rc == XIAOTAI_FAIL && handles == 2 && fault.tx.enabled);
            fault.fail_adc_stop = false;
        }
        fault.fail_codec_stop = true;
        rc = out->close(out->self);
        assert(rc == XIAOTAI_FAIL && handles == 2);
        fault.fail_codec_stop = false;
        finish();
    }
}

static void capture_amp_retry(bool board)
{
    memset(&fault, 0, sizeof(fault));
    create(board ? -1 : AMP_PIN, false, board);
    int rc = in->close(in->self);
    assert(rc == XIAOTAI_OK && !amp.configs && !amp.writes);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK && amp.applied);

    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    rc = out->close(out->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT && handles && amp.writes == 3);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT && !handles && amp.writes == 4);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT && amp.writes == 5);
    assert(!amp.level && amp.applied);
    check_error(XIAOTAI_ERR_TIMEOUT);

    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = XIAOTAI_OK;
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK && amp.writes == 6 && !amp.applied);
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK && amp.writes == 6);
    assert(fault.closes == 1 && fault.rx.disables == 1 && fault.tx.disables == 1);
    finish();
}

static void device_close_retry(void)
{
    memset(&fault, 0, sizeof(fault));
    create(-1, false, true);
    int rc = in->open(in->self);
    assert(rc == XIAOTAI_OK);
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    fault.fail_close = true;
    rc = out->close(out->self);
    assert(rc == XIAOTAI_OK && !amp.level && !fault.closes);
    const unsigned live = handles;
    rc = in->close(in->self);
    assert(rc == XIAOTAI_FAIL);
    assert(fault.closes == 1 && handles == live);
    check_error(XIAOTAI_FAIL);
    xiaotai_audio_es8311_report(in, check_report, "cleanup pending");
    rc = out->set_volume(out->self, 50);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    rc = out->open(out->self);
    assert(rc == XIAOTAI_FAIL && fault.closes == 2 && handles == live);
    fault.fail_close = false;
    fault.fail_remove = true;
    const unsigned before = audio_errors;
    rc = in->close(in->self);
    assert(rc == XIAOTAI_OK && !handles && fault.closes == 3);
    assert(audio_errors > before);
    fault.fail_remove = false;
    assert(fault.tx.disables == 1 && fault.rx.disables == 1);
    rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    fault.fail_codec_stop = true;
    rc = out->close(out->self);
    assert(rc == XIAOTAI_FAIL && fault.closes == 3 && handles == live);
    fault.fail_codec_stop = false;
    rc = out->close(out->self);
    assert(rc == XIAOTAI_OK && !handles);
    finish();
}

static void channel_retry(void)
{
    memset(&fault, 0, sizeof(fault));
    create(-1, false, true);
    fault.tx.enable_error = XIAOTAI_ERR_NO_MEM;
    int rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_NO_MEM && !handles);
    fault.tx.enable_error = 0;
    fault.rx.enable_error = XIAOTAI_ERR_NO_MEM;
    fault.tx.disable_error = XIAOTAI_ERR_TIMEOUT;
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_NO_MEM && handles && !fault.rx.enabled);
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT && handles && fault.tx.enables == 1);
    fault.tx.disable_error = fault.rx.enable_error = 0;
    rc = in->close(in->self);
    assert(!rc && !handles);
    fault.fail_gain = fault.fail_close = true;
    rc = in->open(in->self);
    assert(rc == XIAOTAI_FAIL && handles);
    fault.fail_gain = fault.fail_close = false;
    rc = in->open(in->self);
    assert(!rc);
    pcm_data = true;
    int16_t frame[2];
    size_t bytes;
    rc = in->read(in->self, frame, sizeof(frame), &bytes);
    assert(!rc);
    pcm_data = false;
    release_error = true;
    rc = in->close(in->self);
    assert(rc == XIAOTAI_FAIL && handles && loan_live);
    release_error = false;
    fault.rx.disable_error = XIAOTAI_ERR_TIMEOUT;
    rc = in->close(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT && handles && !loan_live && fault.tx.enabled);
    fault.rx.disable_error = 0;
    fault.tx.disable_error = XIAOTAI_ERR_TIMEOUT;
    rc = in->close(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT && handles && !fault.rx.enabled);
    unsigned closed = fault.rx.disables;
    fault.tx.disable_error = 0;
    rc = in->close(in->self);
    assert(!rc && !handles && fault.rx.disables == closed);
    finish();
}

static void missing_capability(void)
{
    xiaotai_audio_aw88298_config_t c = speaker_config();
    c.rate_hz = 8000;
    int rc = xiaotai_audio_aw88298_create(&c, &in, &out);
    assert(!rc);
    const xiaotai_chip_cap_t original = cap;
    xiaotai_pcm_duplex_ops_t table = ops;
#define REJECT(change) do { cap = original; table = ops; cap.ops = &table; change; \
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query}); \
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED); } while (0)
    REJECT(cap.minor = 1);
    REJECT(cap.limit = 7);
    REJECT(--cap.ops_size);
    REJECT(cap.features &= ~XIAOTAI_PCM_DUPLEX);
    REJECT(cap.features &= ~XIAOTAI_PCM_TDM4);
    REJECT(cap.features &= ~XIAOTAI_PCM_EXTERNAL_ADC);
    REJECT(cap.features &= ~XIAOTAI_PCM_EXTERNAL_AMP);
    REJECT(cap.features &= ~XIAOTAI_PCM_VOLUME);
    REJECT(table.set_gain = NULL);
    REJECT(table.set_amp = NULL);
    REJECT(table.base.set_volume = NULL);
    REJECT(table.base.stream.release = NULL);
    REJECT(table.status = NULL);
    REJECT(table.open_capture = NULL);
    REJECT(table.bind_device = NULL);
#undef REJECT
    cap = original;
    rc = xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){query});
    assert(!rc);
    finish();
}

static void duplex_rx_restart(void)
{
    memset(&fault, 0, sizeof fault);
    create(-1, false, false);
    assert(in->desc.channels == 2 && in->info.settle_ms == 100);
    int rc = in->open(in->self);
    assert(!rc);
    rc = out->open(out->self);
    assert(!rc);
    uint8_t frame[4];
    size_t got;
    pcm_data = true;
    rc = in->read(in->self, frame, sizeof frame, &got);
    assert(!rc && loan_live);
    rc = in->close(in->self);
    assert(!rc && !loan_live);
    fault.rx.disable_error = XIAOTAI_ERR_TIMEOUT;
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    rc = in->read(in->self, frame, sizeof frame, &got);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    fault.rx.disable_error = 0;
    fault.rx.enable_error = XIAOTAI_ERR_NO_MEM;
    rc = in->open(in->self);
    assert(rc == XIAOTAI_ERR_NO_MEM && !fault.rx.enabled);
    rc = in->read(in->self, frame, sizeof frame, &got);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    fault.rx.enable_error = 0;
    rc = in->open(in->self);
    assert(!rc);
    rc = in->read(in->self, frame, sizeof frame, &got);
    assert(!rc && got == sizeof frame);
    assert(!memcmp(frame, "abcd", 4)); /* Not the previous loan's efgh. */
    assert(fault.tx.enabled && fault.tx.enables == 1 && !fault.tx.disables);
    assert(fault.rx.enables == 2 && fault.rx.disables == 2); /* Includes the failed disable. */
    pcm_data = false;
    rc = in->close(in->self);
    assert(!rc);
    finish();
}

static bool rail;
static int power(void *ctx, bool on)
{
    assert(ctx == &amp && !amp.applied);
    if (on) assert(dac_regs[0x40] == 0x63);
    rail = on;
    return on ? amp.board_error : 0;
}

static void stereo_pair(void)
{
    xiaotai_audio_es8389_config_t cfg = {
        .mclk_pin = 0, .bclk_pin = 1, .ws_pin = 2, .din_pin = 3, .dout_pin = 4,
        .bus = &bus, .rate_hz = 16000, .group = 1, .amp_pin = AMP_PIN, .mic_gain_db = 24,
        .amp = power, .amp_ctx = &amp,
    };
    assert(xiaotai_audio_es8389_create(NULL, &in, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_audio_es8389_create(&cfg, NULL, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_audio_es8389_create(&cfg, &in, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_audio_es8389_create(&cfg, &in, &out));
    const xiaotai_audio_input_t *saved_in = in;
    const xiaotai_audio_output_t *saved_out = out;
#define BAD_CONFIG(field, value) do { \
    xiaotai_audio_es8389_config_t bad = cfg; bad.field = value; \
    assert(xiaotai_audio_es8389_create(&bad, &in, &out) == XIAOTAI_ERR_INVALID_ARG); \
    assert(in == saved_in && out == saved_out); \
} while (0)
    BAD_CONFIG(bus, NULL);
    BAD_CONFIG(mic_gain_db, 23);
    BAD_CONFIG(address, 0x11);
    BAD_CONFIG(amp_pin, -1);
    BAD_CONFIG(amp_active_low, true);
    BAD_CONFIG(i2s_port, -1);
    BAD_CONFIG(ws_pin, -1);
    BAD_CONFIG(din_pin, cfg.dout_pin);
#undef BAD_CONFIG
    assert(out->close(out->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(out->open(out->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(in->open(in->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(!amp.writes && !handles);
    assert(in->info.gain_db == 24 && in->info.gain_min_db == 24 &&
           in->info.gain_max_db == 24 && !in->info.gain_step_db);
    assert(!in->set_gain_db(in->self, 24));
    assert(in->set_gain_db(in->self, 23) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query}) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_PCM_STEREO_64FS;
    assert(xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query}) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 3;
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query}));
    rail = true;
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    assert(out->close(out->self) == XIAOTAI_ERR_TIMEOUT && !rail && !amp.configs);
    amp.gpio_error = 0;
    assert(!out->open(out->self) && !rail && !amp.applied);
    xiaotai_audio_es8389_report(in, check_report, "es8389 at 0x10");
    assert(!out->set_volume(out->self, 50) && dac_regs[0x46] == 141 && dac_regs[0x47] == 141);
    assert(out->set_volume(out->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    assert(i2c_stub.added[0] == 0x10 && config.endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS);
    assert(!config.reference_mask && config.rx_slots == 2);
    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_TIMEOUT && !rail && !amp.applied);
    amp.board_error = 0;
    fail_pa_high = true;
    assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_TIMEOUT && !rail && !amp.applied);
    fail_pa_high = false;
    assert(!out->set_muted(out->self, true));
    assert(!out->set_enabled(out->self, true) && rail && amp.applied);
    assert(dac_regs[0x40] == 0x63);
    assert(!out->set_muted(out->self, false) && dac_regs[0x40] == 0x60);
    assert(!out->set_enabled(out->self, false) && !rail && !amp.applied && dac_regs[0x40] == 0x63);
    assert(!out->set_enabled(out->self, true) && rail && amp.applied);
    fail_stereo_mute = true;
    assert(out->set_muted(out->self, true) == XIAOTAI_ERR_TIMEOUT && !rail && !amp.applied);
    fail_stereo_mute = false;
    /* The control plane remains faulted until standby completes. */
    assert(out->close(out->self) == XIAOTAI_ERR_INVALID_STATE && !handles);
    finish();
    memset(&amp, 0, sizeof(amp));
    cfg.amp = NULL;
    assert(!xiaotai_audio_es8389_create(&cfg, &in, &out));
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query}));
    assert(!out->open(out->self));
    assert(!out->set_enabled(out->self, true) && amp.applied && !rail);
    assert(!out->close(out->self) && !amp.applied);
    finish();
    cap.features &= ~XIAOTAI_PCM_STEREO_64FS;
    cap.minor = 2;
    memset(&i2c_stub, 0, sizeof(i2c_stub));
}

int main(void)
{
    stereo_pair();
    portable_codec();
    capture_amp_retry(true);
    capture_amp_retry(false);
    missing_capability();
    device_close_retry();
    channel_retry();
    aw_pair();
    enable_retry(false, false, XIAOTAI_FAIL, XIAOTAI_FAIL);
    enable_retry(false, true, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_TIMEOUT);
    enable_retry(true, false, XIAOTAI_OK, XIAOTAI_ERR_NOT_FOUND);
    enable_retry(true, false, XIAOTAI_OK, XIAOTAI_ERR_TIMEOUT);
    disable_retry(false);
    disable_retry(true);
    failed_open_and_close(true);
    failed_open_and_close(false);
    close_while_capturing(true);
    close_while_capturing(false);
    es7210_reference_gain();
    es7210_probe_list_validation();
    es7210_probe_and_tdm4_slots();
    duplex_rx_restart();

    create(-1, false, false);
    int rc = out->open(out->self);
    assert(rc == XIAOTAI_OK);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    rc = out->set_enabled(out->self, true);
    assert(rc == XIAOTAI_OK);
    assert(!amp.writes && !amp.delays);
    finish();
    return 0;
}
