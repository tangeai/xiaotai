// SPDX-License-Identifier: MIT
#include "xiaotai/port/pcm.h"
#include "chip_suite.h"
#include <stddef.h>
#include <stdbool.h>
#if defined(__STDC_HOSTED__) && __STDC_HOSTED__
#include <stdio.h>
#endif

#ifdef __cplusplus
#define STATIC_ASSERT static_assert
#define ALIGNOF alignof
#else
#define STATIC_ASSERT _Static_assert
#define ALIGNOF _Alignof
#endif

STATIC_ASSERT(XIAOTAI_PCM_API_VERSION_MAJOR == 1 && XIAOTAI_PCM_API_VERSION_MINOR == 3U,
              "PCM 1.3");
STATIC_ASSERT(XIAOTAI_PCM_STEREO_64FS == (1U << 10) &&
              XIAOTAI_PCM_ENDPOINT_STEREO_64FS == 64U, "stereo 64fs IDs");
STATIC_ASSERT(XIAOTAI_PCM_DUPLEX == 64 && XIAOTAI_PCM_TDM4 == 128 &&
              XIAOTAI_PCM_EXTERNAL_ADC == 256 && XIAOTAI_PCM_EXTERNAL_AMP == 512, "feature IDs");
STATIC_ASSERT(offsetof(xiaotai_pcm_duplex_ops_t, base) == 0 &&
              offsetof(xiaotai_pcm_duplex_ops_t, open_duplex) == sizeof(xiaotai_pcm_control_ops_t) &&
              sizeof(xiaotai_pcm_duplex_ops_t) == 17 * sizeof(void *) &&
              ALIGNOF(xiaotai_pcm_duplex_ops_t) == ALIGNOF(void *), "complete PCM 1.1 prefix");
STATIC_ASSERT(sizeof(xiaotai_pcm_duplex_config_t) == 76 &&
              ALIGNOF(xiaotai_pcm_duplex_config_t) == ALIGNOF(uint32_t) &&
              offsetof(xiaotai_pcm_duplex_config_t, external) == 72, "wire config");
STATIC_ASSERT(sizeof(xiaotai_pcm_device_t) == 24 + 2 * sizeof(void *) &&
              ALIGNOF(xiaotai_pcm_device_t) == ALIGNOF(void *) &&
              offsetof(xiaotai_pcm_device_t, bus) == 24, "borrowed control bus");
STATIC_ASSERT(sizeof(xiaotai_pcm_status_t) == 32 &&
              ALIGNOF(xiaotai_pcm_status_t) == ALIGNOF(uint32_t), "duplex snapshot");

/* A single-controller fixture. Keep the old open path live to test exclusion. */
struct xiaotai_stream { bool live, stopping; };
struct xiaotai_i2c { unsigned transfers; };
struct xiaotai_loan { bool live; };
struct xiaotai_job { const uint8_t *payload; };

static xiaotai_stream_t tx, rx, basic;
static xiaotai_loan_t loan;
static xiaotai_job_t job;
static xiaotai_pcm_duplex_config_t config;
static xiaotai_pcm_status_t state;
static xiaotai_pcm_device_t amp, adc;
static uint32_t started, releases, writes, basic_mode;
static uint32_t measured_bclk;
static uint32_t supported = XIAOTAI_PCM_TDM4 | XIAOTAI_PCM_EXTERNAL_ADC | XIAOTAI_PCM_EXTERNAL_AMP;
static int volume_half_db, fault;
static bool synced, hardware_muted;
static const uint16_t samples[4] = {1, 3, 2, 4};

#define ADC XIAOTAI_PCM_EXTERNAL_ADC
#define AMP XIAOTAI_PCM_EXTERNAL_AMP
#define VOLUME XIAOTAI_PCM_VOLUME
#define TDM XIAOTAI_PCM_TDM4
#define DUPLEX XIAOTAI_PCM_DUPLEX
#define STEREO XIAOTAI_PCM_STEREO_64FS
#define ENDPOINT64 XIAOTAI_PCM_ENDPOINT_STEREO_64FS
#define ARG XIAOTAI_ERR_INVALID_ARG
#define SIZE XIAOTAI_ERR_INVALID_SIZE
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUPPORTED XIAOTAI_ERR_NOT_SUPPORTED
#define BUSY XIAOTAI_ERR_BUSY
#define TIMEOUT XIAOTAI_ERR_TIMEOUT
#define REQUIRE(expr) do { if (!(expr)) return __LINE__; } while (0)

static int open_basic(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    if (!c || !s || !align) return ARG;
    if (c->struct_size < sizeof(*c)) return SIZE;
    if (c->endpoint) return XIAOTAI_ERR_NOT_FOUND;
    if (c->mode == STEREO) return ARG;
    if (tx.live || basic.live) return BUSY;
    basic_mode = c->mode;
    basic.live = true;
    *s = &basic;
    *align = 2;
    return XIAOTAI_OK;
}

static int open_duplex(const xiaotai_pcm_duplex_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    if (!c || !s || !align) return ARG;
    if (c->struct_size < sizeof(*c)) return SIZE;
    const bool stereo64 = c->endpoint == ENDPOINT64;
    if (c->controller || (c->endpoint && !(stereo64 && (supported & STEREO))))
        return XIAOTAI_ERR_NOT_FOUND;
    if (stereo64 && (c->rx_slots != 2 || c->rx_mask != 3 || c->external)) return ARG;
    if (!c->rate_hz || !c->mclk_multiple || c->sample_bits != 16 ||
        (c->rx_slots != 2 && c->rx_slots != 4) || c->rx_mask != (1U << c->rx_slots) - 1 ||
        !c->mic_mask || (!stereo64 && !c->reference_mask) ||
        (c->reference_mask & (c->reference_mask - 1)) ||
        (c->mic_mask & c->reference_mask) || ((c->mic_mask | c->reference_mask) & ~c->rx_mask) ||
        !c->dma_descriptors || !c->dma_frames || c->settle_ms == UINT32_MAX ||
        (c->external && c->rx_slots != 4)) return ARG;
    const int32_t pins[] = {c->mclk_pin, c->bclk_pin, c->ws_pin, c->din_pin, c->dout_pin};
    for (unsigned i = 0; i < 5; ++i) {
        if (pins[i] < 0) return ARG;
        for (unsigned j = 0; j < i; ++j) if (pins[i] == pins[j]) return ARG;
    }
    if (c->rate_hz > UINT32_MAX / c->mclk_multiple ||
        c->rate_hz > UINT32_MAX / (stereo64 ? 64U : 16U * c->rx_slots) ||
        c->dma_frames > UINT32_MAX / c->dma_descriptors / (2 * c->rx_slots)) return SIZE;
    if ((c->rate_hz != 8000 && c->rate_hz != 16000) || c->mclk_multiple != 256 ||
        (c->rx_slots == 4 && !(supported & TDM)) ||
        (c->external & ~(supported & (AMP | ADC)))) return UNSUPPORTED;
    if (basic.live || tx.live) return BUSY;
    if (fault) return fault;
    config = *c;
    const xiaotai_pcm_status_t initial = {sizeof(state), 0, 0, 0, 0, 0, 0, 0};
    state = initial;
    started = 0;
    synced = false;
    tx.live = true;
    *s = &tx;
    *align = 2;
    return XIAOTAI_OK;
}

static int owner(xiaotai_stream_t *s)
{
    if (!s) return ARG;
    return s == &tx && tx.live && !tx.stopping ? XIAOTAI_OK : STATE;
}

static int bind_device(xiaotai_stream_t *s, const xiaotai_pcm_device_t *d)
{
    if (owner(s)) return owner(s);
    if (!d) return ARG;
    if (d->struct_size < sizeof(*d)) return SIZE;
    if (!d->bus || !d->i2c || !d->i2c->transfer || (d->role != AMP && d->role != ADC) ||
        d->address < 8 || d->address > 119 || !d->hz || d->hz > 400000 ||
        d->gain_db < 0 || d->gain_db > 30) return ARG;
    if (!(config.external & d->role)) return UNSUPPORTED;
    xiaotai_pcm_device_t *target = d->role == AMP ? &amp : &adc;
    if (target->bus) return BUSY;
    const xiaotai_pcm_device_t *other = d->role == AMP ? &adc : &amp;
    if (other->bus && other->controller == d->controller && other->address == d->address) return ARG;
    *target = *d;
    return XIAOTAI_OK;
}

/* This fixture models a microphone gain control with 3 dB steps. */
static int32_t applied_gain(int32_t db) { return db / 3 * 3; }

static int start_device(xiaotai_stream_t *s, uint32_t role)
{
    if (owner(s)) return owner(s);
    if (role != AMP && role != ADC) return ARG;
    if (!(config.external & role)) return UNSUPPORTED;
    const xiaotai_pcm_device_t *d = role == AMP ? &amp : &adc;
    if (!d->bus || (started & role) || (role == ADC && (config.external & AMP) && !(started & AMP)))
        return STATE;
    if (role == AMP) hardware_muted = true;
    const uint8_t command = 0;
    int err = d->i2c->transfer(d->bus, d->address, &command, 1, NULL, 0, 100);
    if (err) { tx.stopping = true; return err; }
    started |= role;
    state.known |= role;
    if (role == ADC) state.mic_gain_db = applied_gain(d->gain_db);
    return XIAOTAI_OK;
}

static int open_capture(xiaotai_stream_t *s, xiaotai_stream_t **out, uint32_t *align)
{
    if (owner(s)) return owner(s);
    if (!out || !align) return ARG;
    if (started != config.external) return STATE;
    if (rx.live) return BUSY;
    if (config.endpoint == ENDPOINT64 && measured_bclk != 64U * config.rate_hz) {
        tx.stopping = true;
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (fault) { tx.stopping = true; return fault; }
    synced = rx.live = true;
    *align = 2;
    *out = &rx;
    return XIAOTAI_OK;
}

static int snapshot(xiaotai_stream_t *s, xiaotai_pcm_status_t *out)
{
    if (owner(s)) return owner(s);
    if (!out) return ARG;
    if (out->struct_size < sizeof(*out)) return SIZE;
    const uint32_t size = out->struct_size;
    *out = state;
    out->struct_size = size;
    return XIAOTAI_OK;
}

static int control(xiaotai_stream_t *s, uint32_t bit)
{
    if (owner(s)) return owner(s);
    if (!synced) return STATE;
    if (!(config.external & (bit == VOLUME ? AMP : bit))) return UNSUPPORTED;
    ++writes;
    if (fault) {
        state.known &= ~bit;
        if (bit == VOLUME) state.percent = 0;
        if (bit == ADC) state.mic_gain_db = 0;
        if (bit == AMP) state.enabled = state.muted = 0;
    } else state.known |= bit;
    return fault;
}

static int set_amp(xiaotai_stream_t *s, uint32_t enabled, uint32_t muted)
{
    if (owner(s)) return owner(s);
    if (enabled > 1 || muted > 1) return ARG;
    if (synced && (state.known & AMP) && enabled == state.enabled && muted == state.muted)
        return XIAOTAI_OK;
    int err = control(s, AMP);
    if (!err) {
        state.enabled = enabled;
        state.muted = muted;
        hardware_muted = !enabled || muted;
    }
    return err;
}

static int set_gain(xiaotai_stream_t *s, int32_t db)
{
    if (db < 0 || db > 30) return ARG;
    int err = control(s, ADC);
    if (!err) state.mic_gain_db = applied_gain(db);
    return err;
}

static int volume(xiaotai_stream_t *s, uint32_t percent)
{
    if (!s || percent > 100 || s == &rx) return ARG;
    /* This port advertises VOLUME for the delegated amplifier only. */
    if (s == &basic) {
        if (basic_mode != XIAOTAI_PCM_PLAYBACK) return ARG;
        return basic.live && !basic.stopping ? UNSUPPORTED : STATE;
    }
    int err = control(s, VOLUME);
    if (!err) {
        state.percent = percent;
        volume_half_db = percent ? (int)percent - 100 : -192;
    }
    return err;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **out, const uint8_t **data,
                   xiaotai_buffer_t *b, uint32_t timeout)
{
    if (!s || !out || !data || !b) return ARG;
    if (b->struct_size < sizeof(*b)) return SIZE;
    if (s != &rx || !rx.live || rx.stopping || tx.stopping) return STATE;
    if (loan.live) return BUSY;
    if (!timeout) return TIMEOUT;
    if (fault) { rx.stopping = tx.stopping = true; return fault; }
    loan.live = true;
    *out = &loan;
    *data = (const uint8_t *)samples;
    const xiaotai_buffer_t frame = {b->struct_size, 2 * config.rx_slots, 0, 2 * config.rx_slots,
                                     0, 0, 0, 0, 0};
    *b = frame;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *l)
{
    if (!l) return ARG;
    if (l != &loan || !loan.live) return STATE;
    if (!fault) loan.live = false;
    return fault;
}

static int submit(xiaotai_stream_t *s, const uint8_t *data, const xiaotai_buffer_t *b,
                  const uint8_t *ref, uint8_t *output, uint32_t capacity, xiaotai_job_t **out)
{
    if (owner(s)) return owner(s);
    if (!data || (uintptr_t)data % 2 || !b || !out || ref || output || capacity) return ARG;
    if (b->struct_size < sizeof(*b)) return SIZE;
    if (b->stride || b->x || b->y || b->width || b->height) return ARG;
    if (!b->bytes || b->bytes > b->capacity || b->capacity > 16 ||
        b->bytes % 4 || b->capacity % 4) return SIZE;
    if (!synced) return STATE;
    if (job.payload) return BUSY;
    job.payload = data;
    *out = &job;
    return XIAOTAI_OK;
}

static int cancel(xiaotai_job_t *j, uint32_t ms)
{
    if (!j) return ARG;
    if (j != &job || !job.payload) return STATE;
    if (!ms) return TIMEOUT;
    job.payload = NULL;
    return XIAOTAI_OK;
}

static int wait_job(xiaotai_job_t *j, uint32_t ms, int *result, uint32_t *produced)
{
    if (!result || !produced) return ARG;
    int err = cancel(j, ms);
    if (err) return err;
    *result = fault;
    *produced = 0;
    if (fault) { tx.stopping = true; rx.stopping = rx.live; }
    return XIAOTAI_OK;
}

static int close_stream(xiaotai_stream_t *s, uint32_t ms)
{
    if (!s) return ARG;
    if (!s->live) return STATE;
    s->stopping = true;
    if ((s == &tx && (rx.live || job.payload)) || (s == &rx && loan.live)) return BUSY;
    if (!ms) return TIMEOUT;
    if (fault) return fault;
    if (s == &tx) {
        if (started & AMP) hardware_muted = true;
        amp.bus = adc.bus = NULL;
        ++releases;
    }
    s->live = s->stopping = false;
    return XIAOTAI_OK;
}

static const xiaotai_pcm_duplex_ops_t ops = {
    {{open_basic, acquire, release, submit, wait_job, cancel, close_stream}, volume, NULL, NULL},
    open_duplex, bind_device, start_device, open_capture, snapshot, set_gain, set_amp
};

static int discovery(void)
{
    const uint32_t modes = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK;
    xiaotai_pcm_duplex_ops_t table = ops;
    xiaotai_chip_cap_t c = {sizeof(c), XIAOTAI_CHIP_PCM, 1, 2, 0,
                            modes | DUPLEX | AMP | ADC | TDM | VOLUME, 16, sizeof(table), &table};
    REQUIRE(chip_check_cap(&c, c.id, 2) == XIAOTAI_OK);
    c.minor = 1;
    REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
    c.minor = 2;
    c.limit = 7;
    REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
    c.limit = 16;
    c.ops_size--;
    REQUIRE(chip_check_cap(&c, c.id, 0) == SIZE);
    c.ops_size++;
    const uint32_t required[] = {DUPLEX, XIAOTAI_PCM_CAPTURE, XIAOTAI_PCM_PLAYBACK, TDM, VOLUME};
    for (unsigned i = 0; i < sizeof(required) / sizeof(*required); ++i) {
        c.features ^= required[i];
        REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
        c.features |= required[i];
    }
#define MISSING(field) do { table.field = NULL; \
    REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED); table = ops; } while (0)
    MISSING(open_duplex);
    MISSING(open_capture);
    MISSING(status);
    MISSING(bind_device);
    MISSING(start_device);
    MISSING(set_gain);
    MISSING(set_amp);
    MISSING(base.set_volume);
    c.features = modes | DUPLEX;
    table.bind_device = NULL;
    table.start_device = NULL;
    table.set_gain = NULL;
    table.set_amp = NULL;
    table.base.set_volume = NULL;
    REQUIRE(chip_check_cap(&c, c.id, 2) == XIAOTAI_OK);
    c.features |= STEREO;
    REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
    c.minor = 3;
    c.limit = 4;
    REQUIRE(chip_check_cap(&c, c.id, 3) == XIAOTAI_OK);
    c.limit = 3;
    REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
    c.limit = 4;
    c.ops_size--;
    REQUIRE(chip_check_cap(&c, c.id, 0) == SIZE);
    c.ops_size++;
    c.ops = NULL;
    REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
    c.ops = &table;
    const uint32_t stereo_required[] = {DUPLEX, XIAOTAI_PCM_CAPTURE, XIAOTAI_PCM_PLAYBACK};
    for (unsigned i = 0; i < sizeof(stereo_required) / sizeof(*stereo_required); ++i) {
        c.features &= ~stereo_required[i];
        REQUIRE(chip_check_cap(&c, c.id, 0) == UNSUPPORTED);
        c.features |= stereo_required[i];
    }
    MISSING(base.stream.acquire);
    MISSING(base.stream.submit);
    MISSING(open_duplex);
    MISSING(open_capture);
    MISSING(status);
#undef MISSING
    c.features = modes;
    c.ops_size = sizeof(table.base.stream);
    REQUIRE(chip_check_cap(&c, c.id, 0) == XIAOTAI_OK);
    return 0;
}

static const xiaotai_pcm_duplex_config_t tdm = {
    sizeof(tdm), 0, 0, 0, 1, 2, 3, 4, 8000, 256, 16, 4, 15, 5, 2, 6, 240, 30, AMP | ADC
};
static const xiaotai_pcm_ops_t *const stream = &ops.base.stream;

static int formats(void)
{
    xiaotai_stream_t *s = NULL, *other = NULL;
    uint32_t align = 99;
    xiaotai_pcm_duplex_config_t c = tdm;
    REQUIRE(ops.open_duplex(NULL, &s, &align) == ARG);
    REQUIRE(ops.open_duplex(&c, NULL, &align) == ARG);
#define REJECT(field, value, code) do { c = tdm; c.field = value; \
    REQUIRE(ops.open_duplex(&c, &s, &align) == code && !s && align == 99); } while (0)
    REJECT(struct_size, sizeof(c) - 1, SIZE);
    REJECT(rate_hz, 0, ARG);
    REJECT(rate_hz, 44100, UNSUPPORTED);
    REJECT(rate_hz, UINT32_MAX, SIZE);
    REJECT(sample_bits, 0, ARG);
    REJECT(sample_bits, 24, ARG);
    REJECT(mclk_multiple, 0, ARG);
    REJECT(rx_slots, 0, ARG);
    REJECT(rx_slots, 5, ARG);
    REJECT(rx_mask, 7, ARG);
    REJECT(mic_mask, 0, ARG);
    REJECT(mic_mask, 16, ARG);
    REJECT(reference_mask, 0, ARG);
    REJECT(reference_mask, 1, ARG);
    REJECT(reference_mask, 10, ARG);
    REJECT(reference_mask, 16, ARG);
    REJECT(dma_frames, UINT32_MAX, SIZE);
    REJECT(dma_descriptors, 0, ARG);
    REJECT(settle_ms, UINT32_MAX, ARG);
    REJECT(ws_pin, 0, ARG);
    REJECT(din_pin, -1, ARG);
    REJECT(endpoint, 1, XIAOTAI_ERR_NOT_FOUND);
    REJECT(external, 1U << 31, UNSUPPORTED);
    supported = 0;
    REJECT(external, 0, UNSUPPORTED);
    supported = TDM;
    REJECT(external, ADC, UNSUPPORTED);
    REJECT(external, AMP, UNSUPPORTED);
    supported = TDM | AMP | ADC;
    fault = XIAOTAI_ERR_NO_MEM;
    REJECT(rate_hz, 16000, XIAOTAI_ERR_NO_MEM);
    fault = 0;
#undef REJECT
    c = tdm;
    c.rate_hz = 16000;
    xiaotai_stream_config_t base = {sizeof(base), 0, XIAOTAI_PCM_PLAYBACK,
                                    XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 2};
    REQUIRE(!stream->open(&base, &s, &align));
    REQUIRE(ops.open_duplex(&c, &other, &align) == BUSY && !other);
    REQUIRE(ops.open_capture(s, &other, &align) == STATE && !other);
    REQUIRE(ops.set_amp(s, 1, 0) == STATE && ops.set_gain(s, 1) == STATE);
    REQUIRE(ops.base.set_volume(NULL, 50) == ARG);
    REQUIRE(ops.base.set_volume(s, 50) == UNSUPPORTED);
    REQUIRE(!stream->close(s, 1));
    base.mode = XIAOTAI_PCM_CAPTURE;
    REQUIRE(!stream->open(&base, &s, &align));
    REQUIRE(ops.base.set_volume(s, 50) == ARG);
    REQUIRE(!stream->close(s, 1));
    base.mode = XIAOTAI_PCM_PLAYBACK;
    c.rx_slots = 2;
    c.rx_mask = 3;
    c.mic_mask = 1;
    REQUIRE(ops.open_duplex(&c, &other, &align) == ARG);
    c.external = 0;
    c.settle_ms = 0;
    REQUIRE(!ops.open_duplex(&c, &s, &align) && align == 2);
    REQUIRE(ops.base.set_volume(s, 50) == STATE);
    REQUIRE(stream->open(&base, &other, &align) == BUSY && !other);
    REQUIRE(!ops.open_capture(s, &other, &align));
    REQUIRE(ops.base.set_volume(s, 50) == UNSUPPORTED);
    REQUIRE(ops.base.set_volume(other, 50) == ARG);
    REQUIRE(ops.set_gain(s, 0) == UNSUPPORTED && ops.set_amp(s, 1, 0) == UNSUPPORTED);
    xiaotai_buffer_t b = {sizeof(b), 0, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t *data = NULL;
    xiaotai_loan_t *l = NULL;
    REQUIRE(!stream->acquire(other, &l, &data, &b, 1) && b.bytes == 4 && b.capacity == 4);
    REQUIRE(!stream->release(l));
    REQUIRE(stream->close(s, 1) == BUSY && s->live);
    REQUIRE(ops.base.set_volume(s, 50) == STATE && !writes);
    REQUIRE(!stream->close(other, 1) && !stream->close(s, 1));
    return 0;
}

static int stereo64_endpoint(void)
{
    const xiaotai_pcm_duplex_config_t stereo = {
        sizeof(stereo), ENDPOINT64, 0, 0, 1, 2, 3, 4, 16000, 256, 16, 2, 3, 1, 0, 6, 240, 0, 0
    };
    xiaotai_stream_config_t base = {sizeof(base), ENDPOINT64, XIAOTAI_PCM_PLAYBACK,
                                    XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 2};
    xiaotai_stream_t *s = NULL, *r = NULL;
    uint32_t align = 99;
    REQUIRE(ops.open_duplex(&stereo, &s, &align) == XIAOTAI_ERR_NOT_FOUND);
    supported |= STEREO;
    REQUIRE(stream->open(&base, &s, &align) == XIAOTAI_ERR_NOT_FOUND);
    base.endpoint = 0;
    base.mode = STEREO;
    REQUIRE(stream->open(&base, &s, &align) == ARG);
    base.mode = XIAOTAI_PCM_PLAYBACK;
    xiaotai_pcm_duplex_config_t c = stereo;
#define INVALID(field, value) do { c = stereo; c.field = value; \
    REQUIRE(ops.open_duplex(&c, &s, &align) == ARG && !s && align == 99); } while (0)
    INVALID(rx_mask, 1);
    INVALID(external, ADC);
    INVALID(mic_mask, 0);
    INVALID(mic_mask, 4);
    INVALID(reference_mask, 1);
    INVALID(reference_mask, 3);
    INVALID(reference_mask, 4);
#undef INVALID
    c = tdm;
    c.endpoint = ENDPOINT64;
    c.external = 0;
    REQUIRE(ops.open_duplex(&c, &s, &align) == ARG);
    c = stereo;
    c.mclk_multiple = 1; /* Only BCLK overflows, not MCLK or 32fs. */
    c.rate_hz = UINT32_MAX / 64U + 1;
    REQUIRE(ops.open_duplex(&c, &s, &align) == SIZE && !s && align == 99);

    REQUIRE(!stream->open(&base, &s, &align));
    REQUIRE(ops.open_duplex(&stereo, &r, &align) == BUSY && !r);
    REQUIRE(!stream->close(s, 1));
    REQUIRE(!ops.open_duplex(&tdm, &s, &align));
    REQUIRE(ops.open_duplex(&stereo, &r, &align) == BUSY && !r);
    REQUIRE(!stream->close(s, 1));
    REQUIRE(!ops.open_duplex(&stereo, &s, &align));
    REQUIRE(stream->open(&base, &r, &align) == BUSY && !r);
    REQUIRE(ops.open_duplex(&tdm, &r, &align) == BUSY && !r);
    measured_bclk = 32U * stereo.rate_hz;
    align = 99;
    REQUIRE(ops.open_capture(s, &r, &align) == XIAOTAI_ERR_INVALID_RESPONSE && !r && align == 99);
    REQUIRE(!stream->close(s, 1));

    measured_bclk = 1024000;
    REQUIRE(!ops.open_duplex(&stereo, &s, &align) && !ops.open_capture(s, &r, &align));
    xiaotai_buffer_t b = {sizeof(b), 0, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t *data = NULL;
    xiaotai_loan_t *l = NULL;
    xiaotai_job_t *j = NULL;
    REQUIRE(!stream->acquire(r, &l, &data, &b, 1) && b.bytes == 4 && b.capacity == 4);
    b.bytes = 2;
    REQUIRE(stream->submit(s, data, &b, NULL, NULL, 0, &j) == SIZE && !j);
    b.bytes = 4;
    REQUIRE(!stream->submit(s, data, &b, NULL, NULL, 0, &j) && !stream->cancel(j, 1));
    REQUIRE(!stream->release(l) && !stream->close(r, 1) && !stream->close(s, 1));
    c = stereo;
    c.reference_mask = 2;
    REQUIRE(!ops.open_duplex(&c, &s, &align) && !stream->close(s, 1));
    supported &= ~STEREO;
    return 0;
}

static int transfer(xiaotai_i2c_t *bus, uint32_t address, const uint8_t *input, uint32_t bytes,
                    uint8_t *output, uint32_t capacity, uint32_t ms)
{
    if (!bus || !address || !input || !bytes || output || capacity || !ms) return ARG;
    ++bus->transfers;
    return fault;
}

static xiaotai_i2c_t route;
static const xiaotai_i2c_ops_t i2c = {NULL, transfer, NULL};
static const xiaotai_pcm_device_t pa = {sizeof(pa), AMP, 0, 54, 100000, 15, &route, &i2c};
static const xiaotai_pcm_device_t mic = {sizeof(mic), ADC, 0, 64, 100000, 30, &route, &i2c};

static int devices(void)
{
    xiaotai_stream_t *s = NULL, *r = NULL;
    uint32_t align = 0;
    xiaotai_pcm_duplex_config_t c = tdm;
    REQUIRE(!ops.open_duplex(&c, &s, &align));
    c.external = 0;
    REQUIRE(ops.open_capture(s, &r, &align) == STATE && !r);
    xiaotai_pcm_device_t d = pa;
    d.gain_db = 31;
    REQUIRE(ops.bind_device(s, &d) == ARG);
    d = pa;
    d.hz = 0;
    REQUIRE(ops.bind_device(s, &d) == ARG);
    d = pa;
    d.address = 128;
    REQUIRE(ops.bind_device(s, &d) == ARG);
    REQUIRE(!ops.bind_device(s, &pa) && ops.bind_device(s, &pa) == BUSY);
    d = mic;
    d.address = pa.address;
    REQUIRE(ops.bind_device(s, &d) == ARG);
    d = mic;
    d.gain_db = -1;
    REQUIRE(ops.bind_device(s, &d) == ARG);
    d.gain_db = 31;
    REQUIRE(ops.bind_device(s, &d) == ARG);
    d.gain_db = 29;
    REQUIRE(!ops.bind_device(s, &d) && !route.transfers);
    d.gain_db = 0;
    REQUIRE(ops.start_device(s, ADC) == STATE);
    REQUIRE(!ops.start_device(s, AMP) && hardware_muted);
    REQUIRE(ops.set_amp(s, 1, 0) == STATE);
    REQUIRE(!ops.start_device(s, ADC) && route.transfers == 2);
    REQUIRE(ops.base.set_volume(s, 50) == STATE);
    REQUIRE(!ops.open_capture(s, &r, &align) && align == 2);
    REQUIRE(ops.base.set_volume(r, 50) == ARG && !writes);
    xiaotai_pcm_status_t st = {sizeof(st) - 1, 99, 0, 0, 0, 0, 0, 0};
    REQUIRE(ops.status(s, &st) == SIZE && st.rx_overruns == 99);
    st.struct_size = sizeof(st);
    REQUIRE(ops.status(r, &st) == STATE);
    REQUIRE(!ops.status(s, &st) && st.known == (AMP | ADC) && st.mic_gain_db == 27);
    REQUIRE(!ops.set_gain(s, 0) && !ops.status(s, &st) && st.mic_gain_db == 0);
    REQUIRE(!ops.set_gain(s, 30) && !ops.status(s, &st) && st.mic_gain_db == 30);
    REQUIRE(!ops.set_gain(s, 25) && !ops.status(s, &st) && (st.known & ADC) && st.mic_gain_db == 24);
    REQUIRE(ops.set_gain(s, -1) == ARG && ops.set_gain(s, 31) == ARG);
    REQUIRE(!ops.status(s, &st) && (st.known & ADC) && st.mic_gain_db == 24);
    REQUIRE(ops.base.set_volume(s, 101) == ARG);
    REQUIRE(!ops.base.set_volume(s, 0) && volume_half_db == -192);
    REQUIRE(!ops.base.set_volume(s, 100) && volume_half_db == 0);
    REQUIRE(!ops.base.set_volume(s, 70) && volume_half_db == -30);
    REQUIRE(ops.set_amp(s, 2, 0) == ARG && ops.set_amp(s, 1, 2) == ARG);
    REQUIRE(!ops.set_amp(s, 0, 0) && hardware_muted);
    REQUIRE(!ops.set_amp(s, 1, 0) && !hardware_muted);
    REQUIRE(!ops.set_amp(s, 1, 1) && hardware_muted);
    uint32_t before = writes;
    REQUIRE(!ops.set_amp(s, 1, 1) && writes == before);
    fault = XIAOTAI_FAIL;
    REQUIRE(ops.set_amp(s, 1, 0) == XIAOTAI_FAIL);
    REQUIRE(!ops.status(s, &st) && !(st.known & AMP) && st.percent == 70 && st.mic_gain_db == 24);
    fault = 0;
    REQUIRE(!ops.set_amp(s, 1, 0) && !hardware_muted && writes == before + 2);
    REQUIRE(!ops.set_amp(s, 1, 0) && writes == before + 2);
    fault = TIMEOUT;
    REQUIRE(ops.set_gain(s, 12) == TIMEOUT && ops.base.set_volume(s, 25) == TIMEOUT);
    REQUIRE(!ops.status(s, &st) && st.known == AMP && !st.mic_gain_db && !st.percent);
    fault = 0;
    REQUIRE(!ops.set_gain(s, 12) && !ops.base.set_volume(s, 25));
    state.rx_overruns += 5;
    ++state.tx_underruns;
    REQUIRE(!stream->close(r, 1) && s->live && !ops.open_capture(s, &r, &align));
    REQUIRE(!ops.status(s, &st) && st.rx_overruns == 5 && st.tx_underruns == 1 &&
            st.enabled && !st.muted && st.known == (AMP | ADC | VOLUME));
    REQUIRE(!stream->close(r, 1) && stream->close(s, 0) == TIMEOUT);
    REQUIRE(ops.base.set_volume(s, 50) == STATE);
    REQUIRE(!stream->close(s, 1) && hardware_muted);
    return 0;
}

static int buffers(void)
{
    xiaotai_stream_t *s = NULL, *r = NULL;
    uint32_t align = 0;
    xiaotai_pcm_duplex_config_t c = tdm;
    c.external = 0;
    REQUIRE(!ops.open_duplex(&c, &s, &align) && !ops.open_capture(s, &r, &align));
    xiaotai_buffer_t b = {sizeof(b), 0, 0, 0, 0, 0, 0, 0, 0};
    xiaotai_loan_t *l = NULL;
    const uint8_t *data = NULL;
    REQUIRE(stream->acquire(r, &l, &data, &b, 0) == TIMEOUT && !l && !data);
    REQUIRE(!stream->acquire(r, &l, &data, &b, 1) && l && data && (uintptr_t)data % align == 0);
    REQUIRE(b.bytes == 8 && b.capacity == 8 && data == (const uint8_t *)samples);
    REQUIRE(stream->acquire(r, &l, &data, &b, 1) == BUSY);
    uint16_t payload[8] = {0};
    const uint8_t *p = (const uint8_t *)payload;
    xiaotai_job_t *j = NULL;
#define SEND(ptr) stream->submit(s, ptr, &b, NULL, NULL, 0, &j)
    REQUIRE(SEND(NULL) == ARG && SEND(p + 1) == ARG);
    b.bytes = 6;
    REQUIRE(SEND(p) == SIZE);
    b.bytes = 4;
    b.capacity = 6;
    REQUIRE(SEND(p) == SIZE);
    b.capacity = 20;
    REQUIRE(SEND(p) == SIZE && !j);
    b.capacity = 8;
    b.bytes = 12;
    REQUIRE(SEND(p) == SIZE && !j);
    b.bytes = 0;
    REQUIRE(SEND(p) == SIZE && !j);
    b.bytes = 8;
    REQUIRE(!SEND(p) && j && SEND(p) == BUSY);
    int result = 99;
    uint32_t produced = 99;
    REQUIRE(stream->wait(j, 0, &result, &produced) == TIMEOUT && result == 99 && produced == 99);
    REQUIRE(stream->cancel(j, 0) == TIMEOUT && job.payload == p);
    REQUIRE(!stream->cancel(j, 1) && !job.payload);
    REQUIRE(!SEND(p) && !stream->wait(j, 1, &result, &produced) && !result && !produced);
    REQUIRE(!SEND(p));
    uint32_t before = releases;
    REQUIRE(stream->close(r, 1) == BUSY && loan.live && r->live);
    REQUIRE(stream->acquire(r, &l, &data, &b, 1) == STATE);
    fault = XIAOTAI_FAIL;
    REQUIRE(stream->release(l) == XIAOTAI_FAIL && loan.live);
    fault = 0;
    REQUIRE(!stream->release(l) && !stream->close(r, 1));
    REQUIRE(stream->close(s, 1) == BUSY && s->live && job.payload == p);
    REQUIRE(SEND(p) == STATE && !stream->cancel(j, 1));
    REQUIRE(stream->close(s, 0) == TIMEOUT && s->live && releases == before);
    REQUIRE(ops.open_duplex(&c, &r, &align) == BUSY);
    REQUIRE(!stream->close(s, 1) && releases == before + 1);
#undef SEND
    return 0;
}

static int recovery(void)
{
    xiaotai_stream_t *s = NULL, *r = NULL;
    uint32_t align = 0;
    xiaotai_pcm_duplex_config_t c = tdm;
    c.external = AMP;
    for (unsigned i = 0; i < 2; ++i) {
        REQUIRE(!ops.open_duplex(&c, &s, &align) && !ops.bind_device(s, &pa));
        if (!i) {
            fault = XIAOTAI_FAIL;
            REQUIRE(ops.start_device(s, AMP) == fault);
        } else {
            REQUIRE(!ops.start_device(s, AMP));
            fault = XIAOTAI_ERR_INVALID_RESPONSE;
            REQUIRE(ops.open_capture(s, &r, &align) == fault && !r);
        }
        uint32_t before = releases;
        REQUIRE(hardware_muted && stream->close(s, 1) == fault && s->live && amp.bus == &route);
        REQUIRE(releases == before && ops.start_device(s, AMP) == STATE);
        fault = 0;
        REQUIRE(!stream->close(s, 1) && !amp.bus && releases == before + 1);
    }
    c.external = 0;
    for (unsigned i = 0; i < 2; ++i) {
        REQUIRE(!ops.open_duplex(&c, &s, &align) && !ops.open_capture(s, &r, &align));
        xiaotai_buffer_t b = {sizeof(b), 8, 0, 8, 0, 0, 0, 0, 0};
        xiaotai_job_t *j = NULL;
        xiaotai_loan_t *l = NULL;
        const uint8_t *p = (const uint8_t *)samples;
        fault = XIAOTAI_FAIL;
        if (!i) {
            REQUIRE(stream->acquire(r, &l, &p, &b, 1) == fault && !l);
        } else {
            int result = 0;
            uint32_t produced = 1;
            REQUIRE(!stream->submit(s, p, &b, NULL, NULL, 0, &j));
            REQUIRE(!stream->wait(j, 1, &result, &produced) && result == fault && !produced);
        }
        fault = 0;
        REQUIRE(stream->submit(s, p, &b, NULL, NULL, 0, &j) == STATE);
        REQUIRE(stream->acquire(r, &l, &p, &b, 1) == STATE);
        REQUIRE(!stream->close(r, 1) && !stream->close(s, 1));
    }
    return 0;
}

int main(void)
{
    int err = discovery();
    if (!err) err = formats();
    if (!err) err = stereo64_endpoint();
    if (!err) err = devices();
    if (!err) err = buffers();
    if (!err) err = recovery();
#if defined(__STDC_HOSTED__) && __STDC_HOSTED__
    if (err) fprintf(stderr, "PCM contract failure at line %d\n", err);
#endif
    return err != 0;
}
