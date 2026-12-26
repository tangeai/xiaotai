// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include "mock_pcm.h"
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
static atomic_bool block_close;

int __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
int __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    assert(cfg->stack == XIAOTAI_MEM_INTERNAL);
    if ((fail == 5 && !strcmp(cfg->name, "pcm_in")) ||
        (fail == 6 && !strcmp(cfg->name, "pcm_out"))) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_task_create(cfg, task);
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
    irq = h;
}
void audio_adc_del_output_handler(struct audio_adc_hdl *a, struct audio_adc_output_hdl *h)
{
    assert(a == &adc_hdl && h == irq);
    irq = NULL;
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
    return synthetic ? at + (in_callback ? 0 : service_us) : __real_xiaotai_time_us();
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
    if (stale.handler) stale.handler(stale.priv, input, 512);
    irq->handler(irq->priv, input, 510);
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
    for (chunk = 100; chunk >= -1; chunk -= 101) {
        wrote = 0;
        assert(!io->submit(dac, (uint8_t *)input, &info, NULL, NULL, 0, &job));
        assert(!io->wait(job, 1000, &result, &n) && !n);
        assert(chunk > 0 ? !result && wrote == 640 : result == XIAOTAI_FAIL);
    }
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = byle_pcm_cap();
    assert(!chip_check_cap(cap, XIAOTAI_CHIP_PCM, 0) && cap->limit == 640);
    io = cap->ops;
    for (int i = 0; i < 320; ++i) input[i] = i + 1;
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
    return 0;
}
