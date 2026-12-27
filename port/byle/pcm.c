// SPDX-License-Identifier: MIT
/* One exclusive BR28 ADC/DAC group. Enable only after the native audio
 * subsystem is initialized and other users (including KWS) have yielded it. */
#ifdef XIAOTAI_BYLE_PCM_SDK_HEADER
#include XIAOTAI_BYLE_PCM_SDK_HEADER
#else
#include "asm/audio_adc.h"
#include "audio_def.h"
#include "audio_enc.h"
#include "audio_way.h"
#endif

#include "pcm_internal.h"
#include "xiaotai/port/os.h"
#include <string.h>

/* SDK symbols used by audio_enc/audio_enc.c and watch/aec/br28/audio_aec_demo.c.
 * The pinned SDK has no public header for these three declarations. */
extern struct audio_adc_hdl adc_hdl;
extern int audio_dac_read(s16 offset, void *data, int bytes, uint8_t channel);
extern int audio_dac_read_reset(void);

enum { MIC = XIAOTAI_PCM_CAPTURE, REF = XIAOTAI_PCM_REFERENCE, DAC = XIAOTAI_PCM_PLAYBACK };
enum { PCM_RATE = 16000, POINTS = 256, BLOCK = 2 * POINTS, LIMIT = 2 * PCM_RATE / 50, DEPTH = 2 };
enum { IDLE, WRITE, COMPLETE, STOP, STOP_FAILED, STOPPED };
#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_SEQ_CST)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_SEQ_CST)

struct xiaotai_stream { unsigned mode; bool closing; };
struct xiaotai_loan {
    struct {
        uint64_t time;
        s16 samples[POINTS];
    } slot[DEPTH];
    unsigned head, tail;
    bool held;
};
struct xiaotai_job {
    unsigned state, cancel;
    int bytes;
    xiaotai_err_t result;
    _Alignas(4) s16 samples[LIMIT / 2];
};

_Static_assert(sizeof(s16) == 2 && sizeof(unsigned) == 4, "BR28 PCM ABI");
_Static_assert(sizeof(xiaotai_loan_t) <= 1080 && _Alignof(xiaotai_loan_t) >= 4, "input pool");
_Static_assert(sizeof(xiaotai_job_t) <= 672 && _Alignof(xiaotai_job_t) >= 4, "output slot");

_Static_assert(sizeof(xiaotai_stream_t) == 8 && _Alignof(xiaotai_stream_t) >= 4, "stream ABI");

static xiaotai_stream_t mic = {.mode = MIC}, ref = {.mode = REF}, dac = {.mode = DAC};
static xiaotai_loan_t adc, echo;
static xiaotai_job_t job;
static xiaotai_task_t worker;
static unsigned admin, opened, retired, live, next_epoch;
/* Initialized under admin, survives every hw reset. Never nest a task
 * atomic (BR28 lockset), SDK call or wake inside this critical section. */
static xiaotai_critical_t capture_lock;
static bool lock_ready, in_irq;
static unsigned epoch;
static struct {
    struct adc_mic_ch channel;
    struct audio_adc_output_hdl output;
    bool powered, input, handler, output_owned;
    bool signal_ready, reader;
    unsigned ratio, sequence, number, pending, stop, exited;
    int64_t end;
    xiaotai_signal_t wake;
    _Alignas(4) s16 samples[POINTS];
    _Alignas(4) s16 dma[2 * POINTS], reference[3 * POINTS];
} hw;

/* Single capture task producer, one task consumer per ring. Only the consumer advances
 * tail, after the loan ends. A full ring drops new data, never borrowed data. */
static bool full(xiaotai_loan_t *q) { return LOAD(q->head) - LOAD(q->tail) == DEPTH; }

static void publish(xiaotai_loan_t *q, const s16 *data, uint64_t first)
{
    unsigned head = LOAD(q->head);
    q->slot[head % DEPTH].time = first;
    memcpy(q->slot[head % DEPTH].samples, data, BLOCK);
    STORE(q->head, head + 1);
}

/* The native ADC IRQ calls handlers under its own lock. Only copy the
 * borrowed samples here. audio_dac_read may print on initial positioning
 * and pointer errors, so it must run on a different task. */
static void capture(void *token, s16 *samples, int bytes)
{
    if (!token) return;
    xiaotai_critical_enter(&capture_lock);
    if ((uintptr_t)token != epoch) {
        xiaotai_critical_exit(&capture_lock);
        return;
    }
    ++hw.sequence;
    if (in_irq || hw.pending || !samples || bytes != BLOCK) {
        xiaotai_critical_exit(&capture_lock);
        return;
    }
    in_irq = true;
    hw.number = hw.sequence;
    xiaotai_critical_exit(&capture_lock);

    /* One writer until pending publishes the entire block. Keep the
     * lifetime pin through the wake, even if the reader finishes first. */
    hw.end = xiaotai_time_us();
    memcpy(hw.samples, samples, BLOCK);
    xiaotai_critical_enter(&capture_lock);
    hw.pending = 1;
    xiaotai_critical_exit(&capture_lock);
    xiaotai_signal_give_from_isr(&hw.wake);
    xiaotai_critical_enter(&capture_lock);
    in_irq = false;
    xiaotai_critical_exit(&capture_lock);
}

/* Pinned audio_dac_dma: reset invalidates the read position, the next
 * read anchors it to the DAC hardware cursor without returning samples.
 * Subsequent reads advance that cursor by one requested block. The read
 * lock is 320 samples at 16 kHz; 64 samples remain beyond the 256 we need.
 * Reject delayed service instead of pairing different sample windows. */
enum { PERIOD_US = POINTS * 1000000 / PCM_RATE, MARGIN_US = 20000 - PERIOD_US };

static void input_task(void *unused)
{
    (void)unused;
    unsigned previous = 0;
    int64_t next = 0;
    s16 offset = 0;
    for (;;) {
        xiaotai_signal_take(&hw.wake, XIAOTAI_WAIT_FOREVER);
        if (LOAD(hw.stop)) break;
        /* pending reserves end, number and samples for this reader
         * through consumed, including the potentially slow DAC read. */
        xiaotai_critical_enter(&capture_lock);
        bool pending = hw.pending;
        xiaotai_critical_exit(&capture_lock);
        if (!pending) continue;
        unsigned mask = LOAD(live);
        int64_t first = hw.end - PERIOD_US;
        if (first < 0) goto consumed;
        if (mask & REF) {
            int need = BLOCK * hw.ratio;
            int64_t now = xiaotai_time_us();
            int64_t lag = now - hw.end;
            if (lag < 0 || lag >= MARGIN_US) {
                next = 0;
                goto consumed;
            }
            /* Bound the actual interval too: IRQ drift and service latency
             * can add up even if each individually fits the margin. */
            if (!next || hw.number != previous + 1 || now - next < PERIOD_US ||
                now - next >= PERIOD_US + MARGIN_US) {
                next = 0;
                if (audio_dac_read_reset() < 0) goto consumed;
                lag = xiaotai_time_us() - hw.end;
                if (lag < 0 || lag >= MARGIN_US) goto consumed;
                offset = (s16)(lag * hw.ratio * PCM_RATE / 1000000);
                if (audio_dac_read(0, hw.reference, need, 1)) goto consumed;
                lag = xiaotai_time_us() - hw.end;
                if (lag >= 0 && lag < MARGIN_US) next = hw.end;
                goto consumed;
            }
            if (audio_dac_read(offset, hw.reference, need, 1) != need ||
                xiaotai_time_us() - next >= PERIOD_US + MARGIN_US) {
                next = 0;
                goto consumed;
            }
            first = next;
            next += PERIOD_US;
            if (hw.ratio == 3) {
                for (unsigned i = 1; i < POINTS; ++i) hw.reference[i] = hw.reference[3 * i];
            }
            /* The sole producer advances both rings or neither. */
            if (full(&echo) || ((mask & MIC) && full(&adc))) goto consumed;
            publish(&echo, hw.reference, first);
        }
        if ((mask & MIC) && !full(&adc)) publish(&adc, hw.samples, first);
consumed:
        previous = hw.number;
        xiaotai_critical_enter(&capture_lock);
        hw.pending = 0;
        xiaotai_critical_exit(&capture_lock);
    }
    STORE(hw.exited, 1);
}

/* Called only by the final closer's worker, or during open rollback before
 * ownership has been published. Leave a failed step intact for retry. */
static xiaotai_err_t shutdown_audio(void)
{
    xiaotai_critical_enter(&capture_lock);
    epoch = 0;
    xiaotai_critical_exit(&capture_lock);
    if (hw.handler) {
        audio_adc_del_output_handler(&adc_hdl, &hw.output);
        hw.handler = false;
    }
    for (;;) {
        xiaotai_critical_enter(&capture_lock);
        bool active = in_irq;
        xiaotai_critical_exit(&capture_lock);
        if (!active) break;
        xiaotai_delay_ms(1);
    }
    if (hw.reader) {
        STORE(hw.stop, 1);
        xiaotai_signal_give(&hw.wake);
        while (!LOAD(hw.exited)) xiaotai_delay_ms(1);
        hw.reader = false;
    }
    if (hw.signal_ready) {
        xiaotai_signal_deinit(&hw.wake);
        hw.signal_ready = false;
    }
    if (hw.input) {
        if (audio_adc_mic_close(&hw.channel)) return XIAOTAI_FAIL;
        hw.input = false;
    }
    if (hw.powered) {
        audio_mic_pwr_ctl(MIC_PWR_OFF);
        hw.powered = false;
    }
    if (hw.output_owned) {
        /* The pinned audio_way_close stops the route before freeing it. */
        if (audio_way_close(AUDIO_WAY_TYPE_DAC)) return XIAOTAI_FAIL;
        hw.output_owned = false;
    }
    return XIAOTAI_OK;
}

/* audio_way prepares WRITE_MODE_BLOCK. Never put this call in submit,
 * an IRQ, or a caller's zero-time wait. Cancellation cannot undo a write. */
static xiaotai_err_t write_block(void)
{
    int sent = 0;
    while (sent < job.bytes) {
        if (LOAD(job.cancel)) return XIAOTAI_FAIL;
        int n = audio_way_output_write(job.samples + sent / 2, job.bytes - sent);
        if (n < 0 || n > job.bytes - sent || n % 2) return XIAOTAI_FAIL;
        if (!n) xiaotai_delay_ms(1);
        sent += n;
    }
    return XIAOTAI_OK;
}

/* On STOPPED no worker can access our hardware or storage. The task
 * reaper returns the actual stacks later, outside the PCM contract. */
static void output_task(void *unused)
{
    (void)unused;
    for (;;) {
        xiaotai_task_wait_notify(XIAOTAI_WAIT_FOREVER);
        unsigned command = LOAD(job.state);
        if (command == WRITE) {
            job.result = write_block();
            STORE(job.state, COMPLETE);
        } else if (command == STOP) {
            if (shutdown_audio()) STORE(job.state, STOP_FAILED);
            else {
                STORE(job.state, STOPPED);
                return;
            }
        }
    }
}

static xiaotai_err_t start_audio(void)
{
    if (adc_hdl.state != LADC_STATE_INIT && adc_hdl.state != LADC_STATE_STOP)
        return XIAOTAI_ERR_BUSY;
    memset(&hw, 0, sizeof(hw));
    int rc = audio_way_open(AUDIO_WAY_TYPE_DAC);
    if (rc == AUDIO_WAY_ERR_ALREADY_OPEN) return XIAOTAI_ERR_BUSY;
    if (rc) return XIAOTAI_FAIL;
    hw.output_owned = true;
    audio_mic_pwr_ctl(MIC_PWR_ON);
    hw.powered = true;
    if (audio_adc_mic_open(&hw.channel, AUDIO_ADC_MIC_CH, &adc_hdl)) return XIAOTAI_FAIL;
    hw.input = true;
    if (audio_adc_mic_set_sample_rate(&hw.channel, PCM_RATE) || hw.channel.sample_rate != PCM_RATE ||
        audio_adc_mic_set_gain(&hw.channel, 10) ||
        audio_adc_mic_set_buffs(&hw.channel, hw.dma, BLOCK, 2) ||
        audio_way_set_channel_num(AUDIO_WAY_TYPE_DAC, 1) != 1 ||
        audio_way_set_sample_rate(AUDIO_WAY_TYPE_DAC, PCM_RATE) < 0 ||
        audio_way_ioctrl(AUDIO_WAY_TYPE_DAC, SNDCTL_IOCTL_POWER_ON, NULL) < 0 ||
        audio_way_start(AUDIO_WAY_TYPE_DAC) < 0) return XIAOTAI_FAIL;
    int rate = audio_way_get_sample_rate(AUDIO_WAY_TYPE_DAC);
    if (rate != PCM_RATE && rate != 3 * PCM_RATE) return XIAOTAI_ERR_NOT_SUPPORTED;
    hw.ratio = rate / PCM_RATE;
    if (audio_dac_read_reset() < 0) return XIAOTAI_FAIL;
    if (!++next_epoch) ++next_epoch;
    hw.output.priv = (void *)(uintptr_t)next_epoch;
    hw.output.handler = capture;
    audio_adc_add_output_handler(&adc_hdl, &hw.output);
    hw.handler = true;
    if (audio_adc_mic_start(&hw.channel)) return XIAOTAI_FAIL;

    rc = xiaotai_signal_init(&hw.wake);
    if (rc) return rc;
    hw.signal_ready = true;
    xiaotai_task_config_t config = {
        .name = "pcm_in", .entry = input_task, .priority = 13,
        .stack = XIAOTAI_MEM_INTERNAL, .stack_bytes = 4096, .core = XIAOTAI_CORE_ANY,
    };
    xiaotai_task_t input;
    rc = xiaotai_task_create(&config, &input);
    if (rc) return rc;
    hw.reader = true;
    config.name = "pcm_out";
    config.entry = output_task;
    config.priority = 12;
    STORE(job.state, IDLE);
    return xiaotai_task_create(&config, &worker);
}

static xiaotai_err_t open_stream(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                 uint32_t *align)
{
    if (!cfg || !out || !align) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    if (cfg->endpoint) return XIAOTAI_ERR_NOT_FOUND;
    if (cfg->width || cfg->height) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->format != XIAOTAI_FORMAT_S16LE || cfg->rate_hz != PCM_RATE || cfg->channels != 1 ||
        (cfg->mode != MIC && cfg->mode != REF && cfg->mode != DAC)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (__atomic_exchange_n(&admin, 1, __ATOMIC_SEQ_CST)) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t rc = XIAOTAI_ERR_BUSY;
    if ((opened & cfg->mode) || retired) goto done;
    bool first = !opened;
    if (first) {
        if (!lock_ready) {
            xiaotai_critical_init(&capture_lock);
            lock_ready = true;
        }
        /* A failed rollback retains static hardware ownership, not a handle. */
        rc = shutdown_audio();
        if (rc) goto done;
        rc = start_audio();
        if (rc) {
            if (shutdown_audio()) rc = XIAOTAI_FAIL;
            goto done;
        }
        memset(&adc, 0, sizeof(adc));
        memset(&echo, 0, sizeof(echo));
    }
    xiaotai_stream_t *s = cfg->mode == MIC ? &mic : cfg->mode == REF ? &ref : &dac;
    s->closing = false;
    opened |= s->mode;
    STORE(live, opened);
    if (first) {
        xiaotai_critical_enter(&capture_lock);
        epoch = next_epoch;
        xiaotai_critical_exit(&capture_lock);
    }
    *out = s;
    *align = sizeof(s16);
    rc = XIAOTAI_OK;
done:
    STORE(admin, 0);
    return rc;
}

static bool expired(int64_t start, uint32_t ms)
{
    return ms != XIAOTAI_WAIT_FOREVER && xiaotai_time_us() - start >= (int64_t)ms * 1000;
}

static xiaotai_err_t acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                             xiaotai_buffer_t *info, uint32_t ms)
{
    if ((s != &mic && s != &ref) || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (xiaotai_in_isr() || !(LOAD(live) & s->mode)) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_loan_t *q = s == &mic ? &adc : &echo;
    if (q->held) return XIAOTAI_ERR_BUSY;
    int64_t start = xiaotai_time_us();
    unsigned pos = LOAD(q->tail);
    while (pos == LOAD(q->head)) {
        if (!ms || expired(start, ms)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    pos %= DEPTH;
    *info = (xiaotai_buffer_t){.struct_size = info->struct_size, .capacity = BLOCK, .bytes = BLOCK,
                              .timestamp_us = q->slot[pos].time};
    q->held = true;
    *loan = q;
    *data = (const uint8_t *)q->slot[pos].samples;
    return XIAOTAI_OK;
}

static xiaotai_err_t release(xiaotai_loan_t *q)
{
    if (q != &adc && q != &echo) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr() || !q->held) return XIAOTAI_ERR_INVALID_STATE;
    q->held = false;
    STORE(q->tail, LOAD(q->tail) + 1);
    return XIAOTAI_OK;
}

static xiaotai_err_t submit(xiaotai_stream_t *s, const uint8_t *data, const xiaotai_buffer_t *b,
                            const uint8_t *reference, uint8_t *out, uint32_t capacity,
                            xiaotai_job_t **ticket)
{
    if (s != &dac || !data || !b || !ticket || reference || out || capacity ||
        (uintptr_t)data % sizeof(s16)) return XIAOTAI_ERR_INVALID_ARG;
    if (b->struct_size < sizeof(*b) || !b->bytes || b->bytes % 2 || b->bytes > b->capacity ||
        b->capacity > LIMIT) return XIAOTAI_ERR_INVALID_SIZE;
    if (b->x || b->y || b->width || b->height || b->stride) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr() || !(LOAD(live) & DAC)) return XIAOTAI_ERR_INVALID_STATE;
    if (LOAD(job.state) != IDLE) return XIAOTAI_ERR_BUSY;
    memcpy(job.samples, data, b->bytes);
    job.bytes = (int)b->bytes;
    STORE(job.cancel, 0);
    *ticket = &job;
    STORE(job.state, WRITE);
    xiaotai_task_notify(&worker);
    return XIAOTAI_OK;
}

static xiaotai_err_t finish(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *result, uint32_t *n)
{
    if (j != &job) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    int64_t start = xiaotai_time_us();
    for (;;) {
        unsigned state = LOAD(job.state);
        if (state == COMPLETE) break;
        if (state != WRITE) return XIAOTAI_ERR_INVALID_STATE;
        if (!result) STORE(job.cancel, 1);
        if (!ms || expired(start, ms)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    if (result) {
        *result = job.result;
        *n = 0;
    }
    STORE(job.state, IDLE);
    return XIAOTAI_OK;
}

static xiaotai_err_t wait_job(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *result, uint32_t *n)
{
    if (!result || !n) return XIAOTAI_ERR_INVALID_ARG;
    return finish(j, ms, result, n);
}

static xiaotai_err_t cancel(xiaotai_job_t *j, uint32_t ms) { return finish(j, ms, NULL, NULL); }

static xiaotai_err_t close_stream(xiaotai_stream_t *s, uint32_t ms)
{
    if (s != &mic && s != &ref && s != &dac) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    if (__atomic_exchange_n(&admin, 1, __ATOMIC_SEQ_CST)) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (!(opened & s->mode)) goto done;
    int64_t start = xiaotai_time_us();
    retired |= s->mode;
    STORE(live, opened & ~retired);
    if ((s == &mic && adc.held) || (s == &ref && echo.held) ||
        (s == &dac && (LOAD(job.state) == WRITE || LOAD(job.state) == COMPLETE))) {
        rc = XIAOTAI_ERR_BUSY;
        goto done;
    }
    if (opened == s->mode) {
        if (!s->closing) {
            s->closing = true;
            STORE(job.state, STOP);
            xiaotai_task_notify(&worker);
        }
        for (;;) {
            unsigned state = LOAD(job.state);
            if (state == STOPPED) break;
            if (state == STOP_FAILED) {
                s->closing = false;
                rc = XIAOTAI_FAIL;
                goto done;
            }
            if (!ms || expired(start, ms)) {
                rc = XIAOTAI_ERR_TIMEOUT;
                goto done;
            }
            xiaotai_delay_ms(1);
        }
        retired = 0;
    }
    opened &= ~s->mode;
    rc = XIAOTAI_OK;
done:
    STORE(admin, 0);
    return rc;
}

const xiaotai_chip_cap_t *byle_pcm_cap(void)
{
    static const xiaotai_pcm_ops_t io = {
        .open = open_stream, .acquire = acquire, .release = release, .submit = submit,
        .wait = wait_job, .cancel = cancel, .close = close_stream,
    };
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_PCM, .major = XIAOTAI_PCM_API_VERSION_MAJOR,
        .features = MIC | REF | DAC, .limit = LIMIT, .ops_size = sizeof(io), .ops = &io,
    };
    return &cap;
}
