// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include "mock_pcm.h"
#include "mock_gpio.h"
#include "byle_gpio.h"
#include "pcm_internal.h"
#include "chip_suite.h"
#include "xiaotai/port/os.h"

enum { MIC = XIAOTAI_PCM_CAPTURE, REF = XIAOTAI_PCM_REFERENCE, DAC = XIAOTAI_PCM_PLAYBACK };
struct audio_adc_hdl adc_hdl = {.state = LADC_STATE_INIT};
static struct audio_adc_output_hdl *irq;
static unsigned rate = 16000, fail, resets;
static bool powered, playing, owned, short_read;
static atomic_bool stall, writing;
static int wrote, chunk;
static const xiaotai_pcm_ops_t *io;
static xiaotai_stream_t *mic, *ref, *dac;
static s16 input[320];
static _Thread_local bool in_callback;
static bool priming;
static int64_t service_us = 250;
static atomic_bool block_close, closing;

/* The enabled query must not touch PB1. */
struct mock_port_b mock_b;
void spin_lock(unsigned *p) { (void)p; assert(0); }
void spin_unlock(unsigned *p) { (void)p; assert(0); }
int gpio_read(uint32_t pin) { (void)pin; assert(0); }
int gpio_set_die(uint32_t pin, int x) { (void)pin; (void)x; assert(0); }
int gpio_set_direction(uint32_t pin, uint32_t x) { (void)pin; (void)x; assert(0); }
int gpio_set_pull_down(uint32_t pin, int x) { (void)pin; (void)x; assert(0); }
int gpio_set_pull_up(uint32_t pin, int x) { (void)pin; (void)x; assert(0); }

static xiaotai_critical_t *capture_lock;
static _Thread_local bool locked;
static unsigned wakes;
static atomic_bool hold_wake, waking, detached;
static int64_t prime_cost;

void __real_xiaotai_critical_init(xiaotai_critical_t *);
void __wrap_xiaotai_critical_init(xiaotai_critical_t *lock)
{
    assert(!capture_lock && !in_callback);
    capture_lock = lock;
    __real_xiaotai_critical_init(lock);
}

void __real_xiaotai_critical_enter(xiaotai_critical_t *);
void __wrap_xiaotai_critical_enter(xiaotai_critical_t *lock)
{
    assert(lock == capture_lock && !locked);
    __real_xiaotai_critical_enter(lock);
    locked = true;
}

void __real_xiaotai_critical_exit(xiaotai_critical_t *);
void __wrap_xiaotai_critical_exit(xiaotai_critical_t *lock)
{
    assert(lock == capture_lock && locked);
    locked = false;
    __real_xiaotai_critical_exit(lock);
}

bool __wrap_xiaotai_in_isr(void) { return in_callback; }

void __real_xiaotai_signal_deinit(xiaotai_signal_t *);
void __wrap_xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    assert(!waking);
    __real_xiaotai_signal_deinit(signal);
}

void __real_xiaotai_delay_ms(uint32_t);
void __real_xiaotai_signal_give_from_isr(xiaotai_signal_t *);
void __wrap_xiaotai_signal_give_from_isr(xiaotai_signal_t *wake)
{
    assert(in_callback && !locked);
    ++wakes;
    waking = true;
    while (hold_wake) __real_xiaotai_delay_ms(1);
    __real_xiaotai_signal_give_from_isr(wake);
    waking = false;
}

/* Simulate a single 100 Hz tick on the caller only. Synchronize on the
 * worker returning to its wait or exiting, not wall-clock sleeps. */
static _Thread_local void (*on_tick)(void);
static _Thread_local int64_t tick_us;
static atomic_uint idle, exits;
static xiaotai_task_fn_t output_entry;

void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    assert(!locked && !in_callback);
    if (!on_tick) {
        __real_xiaotai_delay_ms(ms);
        return;
    }
    assert(ms == 1);
    void (*step)(void) = on_tick;
    on_tick = NULL;
    step();
    tick_us += 10000;
}

bool __real_xiaotai_task_wait_notify(uint32_t);
bool __wrap_xiaotai_task_wait_notify(uint32_t ms)
{
    ++idle;
    return __real_xiaotai_task_wait_notify(ms);
}

static void output(void *arg)
{
    output_entry(arg);
    ++exits;
}

int __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
int __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    assert(cfg->stack == XIAOTAI_MEM_INTERNAL);
    if ((fail == 5 && !strcmp(cfg->name, "pcm_in")) ||
        (fail == 6 && !strcmp(cfg->name, "pcm_out"))) return XIAOTAI_ERR_NO_MEM;
    if (strcmp(cfg->name, "pcm_out")) return __real_xiaotai_task_create(cfg, task);
    xiaotai_task_config_t wrapped = *cfg;
    output_entry = cfg->entry;
    wrapped.entry = output;
    return __real_xiaotai_task_create(&wrapped, task);
}

void audio_mic_pwr_ctl(uint8_t state) { powered = state == MIC_PWR_ON; }
int audio_adc_mic_open(struct adc_mic_ch *m, int ch, struct audio_adc_hdl *a)
{
    assert(m && powered && ch == AUDIO_ADC_MIC_CH && a == &adc_hdl);
    if (fail == 1) return -1;
    a->state = LADC_STATE_OPEN;
    return 0;
}
int audio_adc_mic_set_sample_rate(struct adc_mic_ch *m, int hz)
{
    assert(hz == 16000);
    m->sample_rate = hz;
    return 0;
}
int audio_adc_mic_set_gain(struct adc_mic_ch *m, int g) { assert(m && g == 10); return 0; }
int audio_adc_mic_set_buffs(struct adc_mic_ch *m, s16 *p, uint16_t bytes, uint8_t n)
{
    assert(m && p && !((uintptr_t)p % 4) && bytes == 512 && n == 2);
    return fail == 2 ? -1 : 0;
}
void audio_adc_add_output_handler(struct audio_adc_hdl *a, struct audio_adc_output_hdl *h)
{
    assert(a == &adc_hdl && !irq);
    unsigned before = wakes;
    irq = h;
    h->handler(h->priv, input, 512); /* Not published yet. */
    assert(wakes == before);
}
void audio_adc_del_output_handler(struct audio_adc_hdl *a, struct audio_adc_output_hdl *h)
{
    assert(a == &adc_hdl && h == irq);
    irq = NULL;
    detached = true;
}
int audio_adc_mic_start(struct adc_mic_ch *m)
{
    assert(m && irq && playing && resets);
    if (fail == 3) return -1;
    adc_hdl.state = LADC_STATE_START;
    return 0;
}
int audio_adc_mic_close(struct adc_mic_ch *m)
{
    assert(m && !irq);
    closing = true;
    while (block_close) xiaotai_delay_ms(1);
    if (fail == 4) return -1;
    adc_hdl.state = LADC_STATE_STOP;
    return 0;
}
int audio_way_open(uint32_t way)
{
    assert(way == AUDIO_WAY_TYPE_DAC);
    if (owned) return AUDIO_WAY_ERR_ALREADY_OPEN;
    owned = true;
    return 0;
}
int audio_way_set_channel_num(uint32_t way, uint8_t n) { assert(way == 1 && n == 1); return 1; }
int audio_way_set_sample_rate(uint32_t way, uint32_t hz)
{
    assert(way == 1 && hz == 16000);
    return rate;
}
int audio_way_get_sample_rate(uint32_t way) { assert(way == 1); return rate; }
int audio_way_ioctrl(uint32_t way, uint32_t cmd, void *arg)
{
    assert(way == 1 && cmd == SNDCTL_IOCTL_POWER_ON && !arg);
    return 0;
}
int audio_way_start(uint32_t way) { assert(way == 1 && owned); playing = true; return 0; }
int audio_way_close(uint32_t way)
{
    assert(way == 1 && owned);
    if (fail == 7) return -1;
    owned = playing = false;
    return 0;
}
int audio_dac_read_reset(void) { ++resets; priming = true; return 0; }
int audio_dac_read(s16 offset, void *dst, int len, uint8_t channel)
{
    assert(!in_callback && playing && channel == 1 && len == (rate == 16000 ? 512 : 1536));
    if (priming) {
        assert(!offset);
        priming = false;
        service_us += prime_cost;
        return 0;
    }
    assert(offset == (rate == 16000 ? 4 : 12));
    for (int i = 0; i < len / 2; ++i) ((s16 *)dst)[i] = -i - 1;
    return short_read ? len - 2 : len;
}
int audio_way_output_write(s16 *src, int bytes)
{
    assert(playing && src != input && bytes == 640 - wrote);
    writing = true;
    while (stall) xiaotai_delay_ms(1);
    assert(src[0] == wrote / 2 + 1);
    if (chunk == 0) {
        chunk = bytes;
        return 0;
    }
    if (chunk > 640) return chunk;
    if (chunk < 0) return -1;
    int take = bytes < chunk ? bytes : chunk;
    wrote += take;
    return take;
}

static int start(unsigned mode, xiaotai_stream_t **out)
{
    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg), .mode = mode, .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = 16000, .channels = 1,
    };
    uint32_t align = 123;
    int rc = io->open(&cfg, out, &align);
    if (rc) assert(align == 123);
    else assert(align && !(align & (align - 1)));
    return rc;
}

static atomic_uint listening;
static atomic_bool synthetic;
static int64_t at;
static struct audio_adc_output_hdl stale;

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    return tick_us + (synthetic ? at + (in_callback ? 0 : service_us) : __real_xiaotai_time_us());
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *s, uint32_t ms)
{
    ++listening;
    return __real_xiaotai_signal_take(s, ms);
}

static void feed(void)
{
    unsigned before = listening;
    at += 16000;
    in_callback = true;
    irq->handler(irq->priv, input, 512);
    in_callback = false;
    for (int i = 0; i < 1000 && listening == before; ++i) xiaotai_delay_ms(1);
    assert(listening != before);
}

static void capture(void)
{
    const uint8_t *data = NULL;
    xiaotai_loan_t *a = NULL, *b = NULL;
    xiaotai_buffer_t info = {.struct_size = sizeof(info)};
    for (int i = 0; i < 1000 && !listening; ++i) xiaotai_delay_ms(1);
    assert(listening);
    unsigned before = wakes;
    if (stale.handler) stale.handler(stale.priv, input, 512);
    irq->handler(irq->priv, input, 510);
    assert(wakes == before);
    assert(io->acquire(mic, &a, &data, &info, 2) == XIAOTAI_ERR_TIMEOUT);
    at = 500000;
    synthetic = true;
    feed(); /* Prime the hardware read cursor. */
    short_read = true;
    feed();
    short_read = false;
    assert(io->acquire(ref, &a, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(!data && !a && !info.bytes);
    service_us = 4000;
    feed(); /* Too late to guarantee a complete DAC window. */
    assert(io->acquire(ref, &b, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    service_us = 250;
    feed(); /* Re-anchor after a short read. */
    assert(io->acquire(mic, &a, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    feed();
    assert(!io->acquire(mic, &a, &data, &info, 0));
    assert(info.bytes == 512 && info.capacity == 512 && ((const s16 *)data)[255] == 256);
    uint64_t first = info.timestamp_us;
    assert(first + 16000 == (uint64_t)at);
    input[255] = 0;
    for (int i = 0; i < 4; ++i) feed();
    assert(((const s16 *)data)[255] == 256);
    input[255] = 256;
    assert(!io->acquire(ref, &b, &data, &info, 0));
    assert(info.timestamp_us == first && info.bytes == 512);
    assert(((const s16 *)data)[255] == (rate == 16000 ? -256 : -766));
    assert(!io->release(a) && !io->release(b));
    assert(!io->acquire(mic, &a, &data, &info, 0) && !io->release(a));
    assert(!io->acquire(ref, &b, &data, &info, 0) && !io->release(b));
    /* Neither 3 ms of clock skew nor 1.25 ms of scheduling latency alone
     * exhausts the margin. Their sum overruns the retained DAC window. */
    at += 3000;
    service_us = 1250;
    feed();
    assert(io->acquire(ref, &b, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    service_us = 250;
    at -= 1000; /* The end of the next DAC window has not yet played. */
    feed();
    assert(io->acquire(mic, &a, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    at += 16000; /* One missing IRQ breaks the common window. */
    feed();
    assert(io->acquire(mic, &a, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    feed();
    assert(!io->acquire(ref, &b, &data, &info, 0));
    assert(io->close(ref, 0) == XIAOTAI_ERR_BUSY);
    assert(io->acquire(ref, &a, &data, &info, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->release(b));
    synthetic = false;
    stale = *irq;
}

static void playback(void)
{
    xiaotai_job_t *job = NULL;
    xiaotai_buffer_t info = {.struct_size = sizeof(info), .bytes = 642, .capacity = 642};
    assert(io->submit(dac, (uint8_t *)input, &info, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE);
    info.bytes = info.capacity = 640;
    chunk = 100;
    wrote = 0;
    stall = true;
    writing = false;
    assert(!io->submit(dac, (uint8_t *)input, &info, NULL, NULL, 0, &job));
    for (int i = 0; i < 1000 && !writing; ++i) xiaotai_delay_ms(1);
    assert(writing);
    assert(io->submit(dac, (uint8_t *)input, &info, NULL, NULL, 0, &job) == XIAOTAI_ERR_BUSY);
    int result = 42;
    uint32_t n = 123;
    assert(io->wait(job, 0, &result, &n) == XIAOTAI_ERR_TIMEOUT && result == 42 && n == 123);
    assert(io->cancel(job, 2) == XIAOTAI_ERR_TIMEOUT);
    stall = false;
    assert(!io->cancel(job, 1000));
    const int writes[] = {100, -1, 0, 3, 642};
    for (unsigned i = 0; i < sizeof(writes) / sizeof(*writes); ++i) {
        chunk = writes[i];
        wrote = 0;
        assert(!io->submit(dac, (uint8_t *)input, &info, NULL, NULL, 0, &job));
        assert(!io->wait(job, 1000, &result, &n) && !n);
        if (writes[i] == 100 || !writes[i]) assert(!result && wrote == 640);
        else assert(result == XIAOTAI_FAIL);
        assert(io->cancel(job, 0) == XIAOTAI_ERR_INVALID_STATE);
    }
}

static void ready(void)
{
    for (int i = 0; i < 1000 && !listening; ++i) xiaotai_delay_ms(1);
    assert(listening);
}

static void *delayed_irq(void *arg)
{
    struct audio_adc_output_hdl h = *(struct audio_adc_output_hdl *)arg;
    in_callback = true;
    h.handler(h.priv, input, 512);
    return NULL;
}

static void close_during_wake(void)
{
    pthread_t thread;
    assert(!start(MIC, &mic));
    struct audio_adc_output_hdl h = *irq;
    hold_wake = true;
    detached = false;
    assert(!pthread_create(&thread, NULL, delayed_irq, &h));
    for (int i = 0; i < 1000 && !waking; ++i) xiaotai_delay_ms(1);
    assert(waking && io->close(mic, 0) == XIAOTAI_ERR_TIMEOUT);
    for (int i = 0; i < 1000 && !detached; ++i) xiaotai_delay_ms(1);
    assert(detached && io->close(mic, 1) == XIAOTAI_ERR_TIMEOUT);
    hold_wake = false;
    assert(!pthread_join(thread, NULL));
    assert(!io->close(mic, 1000) && !waking && !owned);
    unsigned before = wakes;
    h.handler(h.priv, input, 512);
    assert(wakes == before);
}

static void pair_windows(void)
{
    xiaotai_buffer_t info = {.struct_size = sizeof(info)};
    const uint8_t *data;
    xiaotai_loan_t *loan;
    listening = 0;
    assert(!start(MIC, &mic) && !start(REF, &ref));
    ready();
    synthetic = true;
    at = 500000;
    prime_cost = 3750; /* 250 us lag + positioning reaches exactly 4 ms. */
    feed();
    service_us = 250;
    prime_cost = 0;
    feed();
    assert(io->acquire(mic, &loan, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(io->acquire(ref, &loan, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);

    xiaotai_stream_t *side[] = {mic, ref};
    for (int i = 0; i < 2; ++i) {
        feed();
        feed();
        for (int j = 0; j < 2; ++j) {
            assert(!io->acquire(side[i], &loan, &data, &info, 0));
            assert(!io->release(loan));
        }
        feed(); /* Only the other ring is full. Drop both. */
        assert(io->acquire(side[i], &loan, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
        for (int j = 0; j < 2; ++j) {
            assert(!io->acquire(side[1 - i], &loan, &data, &info, 0));
            assert(!io->release(loan));
        }
    }
    synthetic = false;
    assert(!io->close(ref, 0) && !io->close(mic, 1000));
}

static void finish_write(void)
{
    unsigned before = idle;
    stall = false;
    for (int i = 0; i < 1000 && before == idle; ++i) xiaotai_delay_ms(1);
    assert(before != idle);
}

static void finish_close(void)
{
    for (int i = 0; i < 1000 && !closing; ++i) xiaotai_delay_ms(1);
    assert(closing);
    unsigned before = fail ? idle : exits;
    block_close = false;
    for (int i = 0; i < 1000 && before == (fail ? idle : exits); ++i) xiaotai_delay_ms(1);
    assert(before != (fail ? idle : exits));
}

static void last_tick(void)
{
    xiaotai_buffer_t b = {.struct_size = sizeof(b)};
    const uint8_t *data;
    xiaotai_loan_t *loan;
    listening = 0;
    assert(!start(MIC, &mic));
    ready();
    unsigned before = resets;
    synthetic = true;
    on_tick = feed;
    assert(!io->acquire(mic, &loan, &data, &b, 1));
    assert(resets == before && b.bytes == 512 && !on_tick);
    assert(io->acquire(mic, &loan, &data, &b, 0) == XIAOTAI_ERR_BUSY);
    in_callback = true;
    assert(io->release(loan) == XIAOTAI_ERR_INVALID_STATE);
    in_callback = false;
    assert(!io->release(loan));
    assert(io->release(loan) == XIAOTAI_ERR_INVALID_STATE);
    assert(!start(DAC, &dac));
    b.bytes = b.capacity = 640;
    for (int cancel = 0; cancel <= 1; ++cancel) {
        xiaotai_job_t *job;
        int result = 42;
        uint32_t n = 42;
        stall = true;
        writing = false;
        wrote = 0;
        chunk = 100;
        assert(!io->submit(dac, (uint8_t *)input, &b, NULL, NULL, 0, &job));
        for (int i = 0; i < 1000 && !writing; ++i) xiaotai_delay_ms(1);
        assert(writing);
        on_tick = finish_write;
        if (cancel) assert(!io->cancel(job, 1) && wrote == 100);
        else assert(!io->wait(job, 1, &result, &n) && !result && !n && wrote == 640);
        assert(!on_tick);
    }
    assert(!io->close(dac, 0));
    fail = 4;
    closing = false;
    block_close = true;
    on_tick = finish_close;
    assert(io->close(mic, 1) == XIAOTAI_FAIL && !on_tick);
    fail = 0;
    closing = false;
    block_close = true;
    on_tick = finish_close;
    assert(!io->close(mic, 1) && !on_tick);
    assert(tick_us == 50000);
    synthetic = false;
    tick_us = 0;
}

static void invalid_calls(void)
{
    xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg), .mode = DAC, .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = 16000, .channels = 1,
    };
    uint32_t align = 42;
    xiaotai_stream_t *s = NULL;
    assert(io->open(NULL, &s, &align) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->open(&cfg, NULL, &align) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->open(&cfg, &s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    --cfg.struct_size;
    assert(io->open(&cfg, &s, &align) == XIAOTAI_ERR_INVALID_SIZE);
    ++cfg.struct_size;
    cfg.endpoint = 1;
    assert(io->open(&cfg, &s, &align) == XIAOTAI_ERR_NOT_FOUND);
    cfg.endpoint = 0;
    cfg.width = 1;
    assert(io->open(&cfg, &s, &align) == XIAOTAI_ERR_INVALID_ARG);
    cfg.width = 0;
    in_callback = true;
    assert(io->open(&cfg, &s, &align) == XIAOTAI_ERR_INVALID_STATE);
    in_callback = false;
    assert(!s && align == 42 && !owned);
    assert(!start(DAC, &s));
    xiaotai_job_t *j = NULL;
    xiaotai_buffer_t b = {.struct_size = sizeof(b), .capacity = 640};
    const uint8_t *p = (const uint8_t *)input;
    assert(io->submit(s, NULL, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->submit(s, p, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_SIZE);
    b.bytes = 639;
    assert(io->submit(s, p, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_SIZE);
    b.bytes = 640;
    --b.struct_size;
    assert(io->submit(s, p, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_SIZE);
    ++b.struct_size;
    assert(io->submit(s, p + 1, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_ARG);
    b.stride = 1;
    assert(io->submit(s, p, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_ARG);
    b.stride = 0;
    in_callback = true;
    assert(io->submit(s, p, &b, NULL, NULL, 0, &j) == XIAOTAI_ERR_INVALID_STATE);
    assert(io->close(s, 0) == XIAOTAI_ERR_INVALID_STATE);
    in_callback = false;
    assert(!j);
    fail = 7;
    assert(io->close(s, 1000) == XIAOTAI_FAIL && owned && !powered);
    fail = 0;
    assert(!io->close(s, 1000) && !owned);
}

/* Count actual terminal returns, independent of how often the suite
 * inspects the stream. Hold the native writer through wait(0)/cancel(0). */
static unsigned calls, delivered, mode;

static int ret_loan(xiaotai_loan_t *l)
{
    int rc = io->release(l);
    if (!rc) ++delivered;
    return rc;
}

static int ret_wait(xiaotai_job_t *j, uint32_t ms, int *r, uint32_t *b)
{
    int rc = io->wait(j, ms, r, b);
    if (!rc) ++delivered;
    return rc;
}

static int ret_cancel(xiaotai_job_t *j, uint32_t ms)
{
    int rc = io->cancel(j, ms);
    if (!rc) ++delivered;
    return rc;
}

static uint32_t returns(void *unused)
{
    (void)unused;
    if (!calls && mode != DAC) {
        ready();
        synthetic = true;
        at = 260000;
        feed();
        if (mode == REF) feed();
        synthetic = false;
    }
    if (mode == DAC && calls == 1) {
        for (int i = 0; i < 1000 && !writing; ++i) xiaotai_delay_ms(1);
        assert(writing);
    }
    ++calls;
    return delivered;
}

static void complete(void *unused)
{
    (void)unused;
    assert(writing);
    stall = false;
}

static void vectors(const xiaotai_chip_cap_t *pcm)
{
    xiaotai_chip_cap_t cap = *pcm;
    xiaotai_pcm_ops_t check = *io;
    check.wait = ret_wait;
    check.cancel = ret_cancel;
    check.release = ret_loan;
    cap.ops = &check;
    const unsigned modes[] = {MIC, REF, DAC, DAC};
    for (unsigned k = 0; k < 4; ++k) {
        mode = modes[k];
        listening = 0;
        wrote = 0;
        calls = delivered = 0;
        stall = true;
        writing = false;
        chunk = 640;
        chip_stream_fixture_t f = {
            .config = {.struct_size = sizeof(xiaotai_stream_config_t), .mode = mode,
                       .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 16000, .channels = 1},
            .info = {.struct_size = sizeof(xiaotai_buffer_t), .capacity = 640, .bytes = 640},
            .input = (const uint8_t *)input, .returns = returns, .complete = complete,
            .expected_result = XIAOTAI_OK,
        };
        assert(!chip_check_stream(&cap, XIAOTAI_CHIP_PCM, &f, k == 3));
        assert(delivered == 1 && !owned && !powered && !playing && !irq);
    }
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_PCM);
    assert(cap && cap == byle_pcm_cap());
    assert(!chip_check_cap(cap, XIAOTAI_CHIP_PCM, 0) && cap->limit == 640);
    io = cap->ops;
    for (int i = 0; i < 320; ++i) input[i] = i + 1;
    invalid_calls();
    close_during_wake();
    pair_windows();
    last_tick();
    mic = NULL;
    adc_hdl.state = LADC_STATE_START;
    assert(start(MIC, &mic) == XIAOTAI_ERR_BUSY && !powered);
    adc_hdl.state = LADC_STATE_INIT;
    owned = true;
    assert(start(MIC, &mic) == XIAOTAI_ERR_BUSY && owned);
    owned = false;
    for (fail = 1; fail <= 3; ++fail) {
        assert(start(MIC, &mic) != XIAOTAI_OK);
        assert(!mic && !owned && !powered && !playing && !irq);
    }
    for (fail = 5; fail <= 6; ++fail) {
        assert(start(MIC, &mic) == XIAOTAI_ERR_NO_MEM);
        assert(!mic && !owned && !powered && !playing && !irq);
    }
    fail = 0;
    rate = 44100;
    assert(start(MIC, &mic) == XIAOTAI_ERR_NOT_SUPPORTED && !owned);
    for (rate = 16000; rate <= 48000; rate += 32000) {
        vectors(cap);
        listening = 0;
        assert(!start(MIC, &mic) && !start(REF, &ref) && !start(DAC, &dac));
        assert(start(MIC, &mic) == XIAOTAI_ERR_BUSY);
        capture();
        playback();
        assert(!io->close(dac, 0) && !io->close(ref, 0));
        fail = 4;
        block_close = true;
        assert(io->close(mic, 0) == XIAOTAI_ERR_TIMEOUT);
        assert(start(MIC, &mic) == XIAOTAI_ERR_BUSY);
        block_close = false;
        assert(io->close(mic, 1000) == XIAOTAI_FAIL);
        fail = 0;
        assert(!io->close(mic, 1000));
        assert(!owned && !powered && !playing && !irq);
    }
    assert(capture_lock && wakes);
    return 0;
}
