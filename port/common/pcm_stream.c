// SPDX-License-Identifier: MIT
#include "pcm_internal.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"

/* The only cross-direction writer in the data path is the fatal-error
 * latch. Keep it in static internal storage, never in the sample buffers. */
typedef struct {
    uint32_t rate, channels;
    bool open, stopping, pending;
    uint8_t *rx;
    const uint8_t *tx;
    size_t remaining;
    int result;
} pcm_t;
static pcm_t capture, playback;
static atomic_bool failed;
static int64_t close_deadline;

uint32_t pcm_transfer_timeout(void)
{
    if (!close_deadline) return 100;
    int64_t left = close_deadline - xiaotai_time_us();
    if (left <= 0) return 0;
    return left >= 100000 ? 100 : (uint32_t)((left + 999) / 1000);
}

static struct {
    bool duplex, synced, rollback;
    uint32_t started;
    xiaotai_pcm_duplex_config_t config;
    xiaotai_pcm_device_t amp, adc;
    xiaotai_pcm_status_t state;
} pair;

bool pcm_reserved(uint32_t mode)
{
    return pair.duplex || pair.rollback || (mode == XIAOTAI_PCM_CAPTURE ? capture.open : playback.open);
}

static int rollback(void)
{
    if (!pair.rollback) return 0;
    int err = pcm_hw_close(false, true, 0);
    if (!err) pair.rollback = false;
    return err;
}

static int pcm_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint) return XIAOTAI_ERR_NOT_FOUND;
    if ((c->mode != XIAOTAI_PCM_CAPTURE && c->mode != XIAOTAI_PCM_PLAYBACK) ||
        c->format != XIAOTAI_FORMAT_S16LE) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!c->rate_hz || !c->channels || c->width || c->height) return XIAOTAI_ERR_INVALID_ARG;
    if (rollback() || pcm_reserved(c->mode)) return XIAOTAI_ERR_BUSY;
    pcm_t *p = c->mode == XIAOTAI_PCM_CAPTURE ? &capture : &playback;
    uint8_t *rx = NULL;
    if (p == &capture) {
        rx = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, PCM_LIMIT);
        if (!rx) return XIAOTAI_ERR_NO_MEM;
    }
    int err = pcm_hw_basic(c);
    if (err) {
        if (rx) xiaotai_mem_free(rx);
        return err;
    }
    *p = (pcm_t){.rate = c->rate_hz, .channels = c->channels, .open = true, .rx = rx};
    *out = (xiaotai_stream_t *)p;
    *alignment = 2;
    return 0;
}

static int validate(const xiaotai_pcm_duplex_config_t *c)
{
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    const bool wide = c->endpoint == XIAOTAI_PCM_ENDPOINT_STEREO_64FS;
    const uint32_t bits = pcm_query()->features;
    if (wide && !(bits & XIAOTAI_PCM_STEREO_64FS)) return XIAOTAI_ERR_NOT_FOUND;
    if (!c->rate_hz || !c->mclk_multiple || c->sample_bits != 16 || (wide && c->rx_slots != 2) ||
        (c->rx_slots != 2 && c->rx_slots != 4) || c->rx_mask != (1U << c->rx_slots) - 1 ||
        !c->mic_mask || (!wide && !c->reference_mask) || (c->reference_mask & (c->reference_mask - 1)) ||
        (c->mic_mask & c->reference_mask) || ((c->mic_mask | c->reference_mask) & ~c->rx_mask) ||
        !c->dma_descriptors || !c->dma_frames || c->settle_ms == UINT32_MAX ||
        (c->external && c->rx_slots != 4)) return XIAOTAI_ERR_INVALID_ARG;
    const int32_t pins[] = {c->mclk_pin, c->bclk_pin, c->ws_pin, c->din_pin, c->dout_pin};
    for (unsigned i = 0; i < 5; ++i) {
        if (pins[i] < 0) return XIAOTAI_ERR_INVALID_ARG;
        for (unsigned j = 0; j < i; ++j) if (pins[i] == pins[j]) return XIAOTAI_ERR_INVALID_ARG;
    }
    if (c->rate_hz > UINT32_MAX / c->mclk_multiple ||
        c->rate_hz > UINT32_MAX / (wide ? 64 : 16 * c->rx_slots) ||
        c->dma_frames > UINT32_MAX / c->dma_descriptors / (wide ? 8 : 2 * c->rx_slots))
        return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint && !wide) return XIAOTAI_ERR_NOT_FOUND;
    if ((c->rate_hz != 8000 && c->rate_hz != 16000) || c->mclk_multiple != 256 ||
        (c->rx_slots == 4 && !(bits & XIAOTAI_PCM_TDM4)) ||
        (c->external & ~(bits & (PCM_AMP | PCM_ADC)))) return XIAOTAI_ERR_NOT_SUPPORTED;
    return pcm_hw_validate(c);
}

static int open_duplex(const xiaotai_pcm_duplex_config_t *c, xiaotai_stream_t **out, uint32_t *align)
{
    if (!c || !out || !align) return XIAOTAI_ERR_INVALID_ARG;
    int err = validate(c);
    if (err) return err;
    if (capture.open || playback.open || rollback()) return XIAOTAI_ERR_BUSY;
    uint8_t *rx = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, PCM_LIMIT);
    if (!rx) return XIAOTAI_ERR_NO_MEM;
    pair.config = *c;
    err = pcm_hw_open(&pair.config);
    if (err) {
        pair.rollback = true;
        (void)rollback();
        xiaotai_mem_free(rx);
        return err;
    }
    pair.duplex = true;
    atomic_store(&failed, false);
    capture = (pcm_t){.rate = c->rate_hz, .channels = c->rx_slots, .rx = rx};
    playback = (pcm_t){.rate = c->rate_hz, .channels = 2, .open = true};
    *out = (xiaotai_stream_t *)&playback;
    *align = 2;
    return 0;
}

static bool stopped(const pcm_t *p)
{
    return !p->open || p->stopping || (pair.duplex && (playback.stopping || atomic_load(&failed)));
}

static int owner(xiaotai_stream_t *s)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s != (xiaotai_stream_t *)&playback || !pair.duplex || stopped(&playback))
        return XIAOTAI_ERR_INVALID_STATE;
    return 0;
}

static int bind_device(xiaotai_stream_t *s, const xiaotai_pcm_device_t *d)
{
    int err = owner(s);
    if (err) return err;
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->struct_size < sizeof(*d)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!d->bus || !d->i2c || !d->i2c->transfer || (d->role != PCM_AMP && d->role != PCM_ADC) ||
        d->address < 8 || d->address > 119 || !d->hz || d->hz > 400000 ||
        d->gain_db < 0 || d->gain_db > 30) return XIAOTAI_ERR_INVALID_ARG;
    if (!(pair.config.external & d->role)) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_pcm_device_t *target = d->role == PCM_AMP ? &pair.amp : &pair.adc;
    const xiaotai_pcm_device_t *other = d->role == PCM_AMP ? &pair.adc : &pair.amp;
    if (target->bus) return XIAOTAI_ERR_BUSY;
    if (other->bus && other->controller == d->controller && other->address == d->address)
        return XIAOTAI_ERR_INVALID_ARG;
    *target = *d;
    if (d->role == PCM_ADC) target->gain_db = d->gain_db / 3 * 3;
    return 0;
}

static int start_device(xiaotai_stream_t *s, uint32_t role)
{
    int err = owner(s);
    if (err) return err;
    if (role != PCM_AMP && role != PCM_ADC) return XIAOTAI_ERR_INVALID_ARG;
    if (!(pair.config.external & role)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_pcm_device_t *d = role == PCM_AMP ? &pair.amp : &pair.adc;
    if (!d->bus || (pair.started & role) ||
        (role == PCM_ADC && (pair.config.external & PCM_AMP) && !(pair.started & PCM_AMP)))
        return XIAOTAI_ERR_INVALID_STATE;
    err = pcm_hw_start(d);
    if (err) atomic_store(&failed, true);
    else {
        pair.started |= role;
        pair.state.known |= role;
        if (role == PCM_ADC) pair.state.mic_gain_db = d->gain_db;
    }
    return err;
}

static int open_capture(xiaotai_stream_t *s, xiaotai_stream_t **out, uint32_t *align)
{
    int err = owner(s);
    if (err) return err;
    if (!out || !align) return XIAOTAI_ERR_INVALID_ARG;
    if (pair.started != pair.config.external) return XIAOTAI_ERR_INVALID_STATE;
    if (capture.open) return XIAOTAI_ERR_BUSY;
    /* TX may submit throughout an RX restart. Publish sync only once,
     * before TX is admitted, and latch restart failure atomically. */
    bool first = !pair.synced;
    err = pcm_hw_capture(first);
    if (err) {
        atomic_store(&failed, true);
        return err;
    }
    if (first) pair.synced = true;
    capture.open = true;
    *out = (xiaotai_stream_t *)&capture;
    *align = 2;
    return 0;
}

static int snapshot(xiaotai_stream_t *s, xiaotai_pcm_status_t *out)
{
    int err = owner(s);
    if (err) return err;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_pcm_status_t state = pair.state;
    state.struct_size = out->struct_size;
    pcm_hw_counters(&state);
    *out = state;
    return 0;
}

static int control(xiaotai_stream_t *s, uint32_t bit, int value)
{
    int err = owner(s);
    if (err) return err;
    if (!pair.synced) return XIAOTAI_ERR_INVALID_STATE;
    if (!(pair.started & (bit == PCM_ADC ? PCM_ADC : PCM_AMP))) return XIAOTAI_ERR_NOT_SUPPORTED;
    err = pcm_hw_control(bit, value);
    if (err) pair.state.known &= ~bit;
    else pair.state.known |= bit;
    return err;
}

static int set_gain(xiaotai_stream_t *s, int32_t db)
{
    if (db < 0 || db > 30) return XIAOTAI_ERR_INVALID_ARG;
    db = db / 3 * 3;
    int err = control(s, PCM_ADC, db);
    if (!(pair.state.known & PCM_ADC)) pair.state.mic_gain_db = 0;
    else if (!err) pair.state.mic_gain_db = db;
    return err;
}

static int set_amp(xiaotai_stream_t *s, uint32_t enabled, uint32_t muted)
{
    int err = owner(s);
    if (err) return err;
    if (enabled > 1 || muted > 1) return XIAOTAI_ERR_INVALID_ARG;
    if (pair.synced && (pair.state.known & PCM_AMP) &&
        pair.state.enabled == enabled && pair.state.muted == muted) return 0;
    err = control(s, PCM_AMP, !enabled || muted);
    if (!err || !(pair.state.known & PCM_AMP)) {
        pair.state.enabled = err ? 0 : enabled;
        pair.state.muted = err ? 0 : muted;
    }
    return err;
}

static int volume(xiaotai_stream_t *s, uint32_t percent)
{
    if (!s || percent > 100 || s == (xiaotai_stream_t *)&capture) return XIAOTAI_ERR_INVALID_ARG;
    if (s == (xiaotai_stream_t *)&playback && !pair.duplex && !stopped(&playback))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    int err = control(s, XIAOTAI_PCM_VOLUME, percent ? (int)percent - 100 : -192);
    if (!err || !(pair.state.known & XIAOTAI_PCM_VOLUME)) pair.state.percent = err ? 0 : percent;
    return err;
}

static int fatal(pcm_t *p, int err)
{
    if (pair.duplex) atomic_store(&failed, true);
    else p->stopping = true;
    return err;
}

static bool expired(int64_t start, uint32_t timeout)
{
    return timeout != UINT32_MAX && xiaotai_time_us() - start >= (int64_t)timeout * 1000;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *info, uint32_t timeout)
{
    pcm_t *p = &capture;
    if (s != (xiaotai_stream_t *)p || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stopped(p)) return XIAOTAI_ERR_INVALID_STATE;
    if (p->pending) return XIAOTAI_ERR_BUSY;
    const int64_t start = xiaotai_time_us();
    size_t bytes = 0;
    for (;;) {
        int err = pcm_hw_read(p->rx, PCM_LIMIT, &bytes);
        if (err && err != XIAOTAI_ERR_TIMEOUT) return fatal(p, err);
        if (bytes) break;
        if (expired(start, timeout)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    if (bytes > PCM_LIMIT || bytes % (2 * p->channels)) return fatal(p, XIAOTAI_ERR_INVALID_RESPONSE);
    int64_t first = xiaotai_time_us() - (int64_t)bytes * 500000 / p->channels / p->rate;
    *info = (xiaotai_buffer_t){.struct_size = info->struct_size, .capacity = PCM_LIMIT,
                              .bytes = bytes, .timestamp_us = first > 0 ? first : 0};
    p->pending = true;
    *data = p->rx;
    *loan = (xiaotai_loan_t *)p;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *loan)
{
    if (loan != (xiaotai_loan_t *)&capture) return XIAOTAI_ERR_INVALID_ARG;
    if (!capture.pending) return XIAOTAI_ERR_INVALID_STATE;
    capture.pending = false;
    return XIAOTAI_OK;
}

static void pump(pcm_t *p)
{
    size_t done = 0;
    int err = pcm_hw_write(p->tx, p->remaining, &done);
    if (err && err != XIAOTAI_ERR_TIMEOUT) {
        p->result = fatal(p, err);
        return;
    }
    if (done > p->remaining || done % (2 * p->channels)) {
        p->result = fatal(p, XIAOTAI_ERR_INVALID_RESPONSE);
        return;
    }
    p->tx += done;
    p->remaining -= done;
    p->result = p->remaining ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static int submit(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *b,
                  const uint8_t *ref, uint8_t *out, uint32_t capacity, xiaotai_job_t **job)
{
    pcm_t *p = &playback;
    if (s != (xiaotai_stream_t *)p || !input || !b || !job || ref || out || capacity ||
        (uintptr_t)input % 2) return XIAOTAI_ERR_INVALID_ARG;
    if (b->struct_size < sizeof(*b)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stopped(p) || (pair.duplex && !pair.synced)) return XIAOTAI_ERR_INVALID_STATE;
    if (p->pending) return XIAOTAI_ERR_BUSY;
    if (b->stride || b->width || b->height || b->x || b->y) return XIAOTAI_ERR_INVALID_ARG;
    if (!b->bytes || b->bytes > b->capacity || b->capacity > PCM_LIMIT ||
        b->bytes % (2 * p->channels) || b->capacity % (2 * p->channels)) return XIAOTAI_ERR_INVALID_SIZE;
    p->tx = input;
    p->remaining = b->bytes;
    p->pending = true;
    pump(p);
    *job = (xiaotai_job_t *)p;
    return XIAOTAI_OK;
}

static int cancel(xiaotai_job_t *job, uint32_t timeout)
{
    (void)timeout;
    if (job != (xiaotai_job_t *)&playback) return XIAOTAI_ERR_INVALID_ARG;
    if (!playback.pending) return XIAOTAI_ERR_INVALID_STATE;
    playback.pending = false;
    playback.tx = NULL;
    return XIAOTAI_OK;
}

static int pcm_wait(xiaotai_job_t *job, uint32_t timeout, int *result, uint32_t *produced)
{
    pcm_t *p = &playback;
    if (job != (xiaotai_job_t *)p || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->pending) return XIAOTAI_ERR_INVALID_STATE;
    const int64_t start = xiaotai_time_us();
    while (p->result == XIAOTAI_ERR_TIMEOUT) {
        pump(p);
        if (p->result != XIAOTAI_ERR_TIMEOUT) break;
        if (expired(start, timeout)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    *result = p->result;
    *produced = 0;
    return cancel(job, 0);
}

static int pcm_close(xiaotai_stream_t *s, uint32_t timeout)
{
    pcm_t *p = (pcm_t *)s;
    if (p != &capture && p != &playback) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) return XIAOTAI_ERR_INVALID_STATE;
    p->stopping = true;
    if (p->pending || (pair.duplex && p == &playback && capture.open)) return XIAOTAI_ERR_BUSY;
    if (pair.duplex && !timeout) return XIAOTAI_ERR_TIMEOUT;
    const int64_t start = xiaotai_time_us();
    const int64_t deadline = timeout == UINT32_MAX ? 0 : start + (int64_t)timeout * 1000;
    if (p == &playback && pair.duplex) close_deadline = deadline;
    int err = pcm_hw_close(p == &capture, pair.duplex, deadline);
    if (p == &playback) close_deadline = 0;
    if (!err && pair.duplex && expired(start, timeout)) err = XIAOTAI_ERR_TIMEOUT;
    if (err) return err;
    p->open = p->stopping = false;
    if (pair.duplex && p == &capture) return 0; /* retain staging for RX restart */
    if (pair.duplex || p == &capture) {
        xiaotai_mem_free(capture.rx);
        capture.rx = NULL;
    }
    if (pair.duplex) {
        pair.duplex = pair.synced = false;
        pair.started = 0;
        pair.amp = pair.adc = (xiaotai_pcm_device_t){0};
        pair.state = (xiaotai_pcm_status_t){0};
    }
    return 0;
}

#define STREAM_OPS {pcm_open, acquire, release, submit, pcm_wait, cancel, pcm_close}
const xiaotai_pcm_ops_t bus_pcm = STREAM_OPS;
const xiaotai_pcm_duplex_ops_t pcm_duplex = {
    {STREAM_OPS, volume, NULL, NULL}, open_duplex, bind_device, start_device,
    open_capture, snapshot, set_gain, set_amp
};
