// SPDX-License-Identifier: MIT
/* One board boot per process. The device boundary is the vendor SDK.
 * Exercise the real port, board queries, public part methods and AEC API. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#undef xiaotai_signal_take
#undef xiaotai_time_us
#include "mock_gpio.h"
#include "mock_pcm.h"
#include "byle_gpio.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_audio_aec.h"
#include "xiaotai/port/os.h"
#ifdef XIAOTAI_BYLE_PCM
/* Use the same clock for the board's reopen fence and the native ring. */
int64_t test_time_us(void);
#define xiaotai_time_us test_time_us
#endif
#include "byle_audio.h"
#undef xiaotai_time_us

static bool admitted;
static xiaotai_chip_query_t board_query = xiaotai_chip_query;
static xt_byle_audio_t audio_group;

static xiaotai_err_t init(void *ctx)
{
    xt_byle_audio_init(ctx, board_query, admitted);
    return XIAOTAI_OK;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {
        .init = init, .ctx = &audio_group,
        .audio_input = xt_byle_audio_input, .audio_output = xt_byle_audio_output,
    };
    return &board;
}

/* Discovery must not touch a pin. */
struct mock_port_b mock_b;
void spin_lock(unsigned *p) { (void)p; assert(0); }
void spin_unlock(unsigned *p) { (void)p; assert(0); }
int gpio_read(uint32_t pin) { (void)pin; assert(0); }
int gpio_set_die(uint32_t pin, int x) { (void)pin; (void)x; assert(0); }
int gpio_set_direction(uint32_t pin, uint32_t x) { (void)pin; (void)x; assert(0); }
int gpio_set_pull_down(uint32_t pin, int x) { (void)pin; (void)x; assert(0); }
int gpio_set_pull_up(uint32_t pin, int x) { (void)pin; (void)x; assert(0); }

static unsigned opens;
#ifdef XIAOTAI_BYLE_PCM
struct audio_adc_hdl adc_hdl = {.state = LADC_STATE_INIT};
static struct audio_adc_output_hdl *irq;
static bool playing, priming, broken;
static int16_t captured[256], played[320];
static int wrote;
static bool reference48;
static int dac_cursor;
static atomic_uint waits;
static atomic_bool stall, entered, expire;
static atomic_int_fast64_t stamp, bias;

bool test_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    ++waits;
    return xiaotai_signal_take(signal, ms);
}

int64_t test_time_us(void)
{
    int64_t now = stamp;
    return now ? now : xiaotai_time_us() + bias;
}

static void resume_clock(void)
{
    bias = stamp - xiaotai_time_us();
    stamp = 0;
}

void audio_mic_pwr_ctl(uint8_t state) { (void)state; }
int audio_adc_mic_open(struct adc_mic_ch *m, int ch, struct audio_adc_hdl *adc)
{
    assert(m && ch == AUDIO_ADC_MIC_CH && adc == &adc_hdl);
    return 0;
}
int audio_adc_mic_set_sample_rate(struct adc_mic_ch *m, int hz) { m->sample_rate = hz; return 0; }
int audio_adc_mic_set_gain(struct adc_mic_ch *m, int g) { assert(m && g == 10); return 0; }
int audio_adc_mic_set_buffs(struct adc_mic_ch *m, s16 *p, uint16_t bytes, uint8_t n)
{
    assert(m && p && bytes == sizeof(captured) && n == 2);
    return 0;
}
void audio_adc_add_output_handler(struct audio_adc_hdl *adc, struct audio_adc_output_hdl *h)
{
    assert(adc == &adc_hdl && !irq);
    irq = h;
}
void audio_adc_del_output_handler(struct audio_adc_hdl *adc, struct audio_adc_output_hdl *h)
{
    assert(adc == &adc_hdl && h == irq);
    irq = NULL;
}
int audio_adc_mic_start(struct adc_mic_ch *m) { assert(m && irq); return 0; }
int audio_adc_mic_close(struct adc_mic_ch *m) { assert(m && !irq); return 0; }
int audio_way_open(uint32_t way) { assert(way == 1 && !playing); ++opens; return 0; }
int audio_way_set_channel_num(uint32_t way, uint8_t n) { assert(way == 1); return n; }
int audio_way_set_sample_rate(uint32_t way, uint32_t hz) { assert(way == 1); return hz; }
int audio_way_get_sample_rate(uint32_t way)
{
    assert(way == 1);
    return reference48 ? 48000 : 16000;
}
int audio_way_ioctrl(uint32_t way, uint32_t cmd, void *arg)
{
    assert(way == 1 && cmd == SNDCTL_IOCTL_POWER_ON && !arg);
    return 0;
}
int audio_way_start(uint32_t way) { assert(way == 1); playing = true; return 0; }
int audio_way_close(uint32_t way) { assert(way == 1 && !irq); playing = false; return 0; }
int audio_way_output_write(s16 *src, int bytes)
{
    assert(playing && bytes > 0 && (size_t)bytes <= sizeof(played));
    if (stall) {
        entered = true;
        if (expire) stamp += 100000;
        while (stall) xiaotai_delay_ms(1);
    }
    if (broken) return -1;
    memcpy(played, src, bytes);
    wrote = bytes;
    return bytes;
}
int audio_dac_read_reset(void) { priming = true; return 0; }
int audio_dac_read(s16 offset, void *data, int n, uint8_t channel)
{
    assert(playing && !offset && n == (reference48 ? 1536 : 512) && channel == 1);
    if (priming) { priming = false; return 0; }
    if (reference48) {
        /* Independent of the ADC and the submitted playback payload. */
        for (int i = 0; i < 768; ++i) ((s16 *)data)[i] = dac_cursor++;
    } else {
        for (int i = 0; i < 256; ++i) ((s16 *)data)[i] = -captured[i] - 7;
    }
    return broken ? n - 2 : n;
}

/* A return to the worker's signal wait acknowledges the previous IRQ. */
static void feed(int first)
{
    for (unsigned i = 0; i < 256; ++i) captured[i] = first + i;
    unsigned before = waits;
    assert(before && irq);
    stamp += 16000;
    irq->handler(irq->priv, captured, sizeof(captured));
    while (waits == before) xiaotai_delay_ms(1);
}

/* Let a real MIC loan through and withhold its reference. Do not replace
 * either payload, timestamp, or the provider's release path. */
static const xiaotai_pcm_ops_t *native;
static xiaotai_err_t fault;
static unsigned pass;

static xiaotai_err_t acquire(xiaotai_stream_t *stream, xiaotai_loan_t **loan,
                             const uint8_t **data, xiaotai_buffer_t *info, uint32_t ms)
{
    if (fault && !pass) return fault;
    if (fault) --pass;
    return native->acquire(stream, loan, data, info, ms);
}

static const xiaotai_chip_cap_t *retry_query(uint32_t id)
{
    static xiaotai_chip_cap_t cap;
    static xiaotai_pcm_ops_t ops;
    const xiaotai_chip_cap_t *c = xiaotai_chip_query(id);
    if (!c || id != XIAOTAI_CHIP_PCM) return c;
    if (!native) {
        native = c->ops;
        ops = *native;
        ops.acquire = acquire;
        cap = *c;
        cap.ops = &ops;
    }
    return &cap;
}

static void expect_pair(const xiaotai_audio_input_t *m, int first, int frames)
{
    int16_t data[640];
    size_t bytes = (size_t)frames * 4, n = 0;
    assert(!m->read(m->self, data, bytes, &n) && n == bytes);
    for (int i = 0; i < frames; ++i) {
        assert(data[2 * i] == first + i);
        assert(data[2 * i + 1] == -(first + i) - 7);
    }
}

static void expect_error(const xiaotai_audio_input_t *m, xiaotai_err_t error)
{
    int16_t data[640];
    size_t n = sizeof(data);
    assert(m->read(m->self, data, sizeof(data), &n) == error && !n);
    memset(data, 0, sizeof(data)); /* caller owns this buffer again */
}

static void retry_read(const xiaotai_audio_input_t *m, const xiaotai_audio_output_t *p,
                       const char *mode)
{
    assert(!m->open(m->self) && !p->open(p->self));
    while (!waits) xiaotai_delay_ms(1);
    stamp = test_time_us();
    feed(900); /* DAC cursor */
    feed(0);
    feed(256);
    bool small = !strcmp(mode, "small");
    expect_pair(m, 0, small ? 193 : 320);
    if (!strcmp(mode, "gap") || !strcmp(mode, "reopen")) {
        resume_clock();
        expect_error(m, XIAOTAI_ERR_TIMEOUT); /* empty ring after 192 frames */
        bool reopen = !strcmp(mode, "reopen");
        if (reopen) {
            assert(!m->close(m->self) && playing);
            assert(!m->open(m->self) && opens == 1);
        }
        stamp = test_time_us() + 100000;
        feed(900);
        feed(1000);
        feed(1256);
        resume_clock();
        if (!reopen) expect_error(m, XIAOTAI_ERR_INVALID_RESPONSE);
        expect_pair(m, 1000, 320);
    } else {
        feed(512);
        feed(768);
        resume_clock();
        pass = 1;
        fault = !strcmp(mode, "error") ? XIAOTAI_FAIL : XIAOTAI_ERR_TIMEOUT;
        expect_error(m, fault);
        assert(!pass);
        fault = XIAOTAI_OK;
        if (small) {
            /* 63 + 256 pending, then an odd-sized read before crossing. */
            expect_pair(m, 193, 62);
            expect_pair(m, 255, 320);
        } else {
            expect_pair(m, 320, 320);
        }
    }
    assert(!m->close(m->self) && !p->close(p->self) && !playing && !irq);
}

static void reference_input(const xiaotai_audio_input_t *m, const xiaotai_audio_output_t *p)
{
    assert(m->info.block_frames == 256 && m->desc.rate_hz == 16000 && m->desc.channels == 2);
    assert(m->desc.roles[0] == XIAOTAI_CHANNEL_MIC && m->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(!m->open(m->self) && !p->open(p->self));
    while (!waits) xiaotai_delay_ms(1);
    int16_t output[320] = {29000}, data[2 * 512];
    assert(!p->set_volume(p->self, 100) && !p->write(p->self, output, sizeof(output)));
    assert(wrote == (int)sizeof(output) && played[0] == 29000);

    /* A short DAC read invalidates the entire pair. Even a full MIC
     * block must not escape with a padded, stale or looped-back reference. */
    size_t n = sizeof(data);
    stamp = test_time_us();
    feed(100);
    broken = true;
    feed(500);
    broken = false;
    resume_clock();
    assert(m->read(m->self, data, 256 * 4, &n) == XIAOTAI_ERR_TIMEOUT && !n);

    stamp = test_time_us();
    feed(900); /* reposition, no samples */
    feed(3000);
    feed(3256);
    resume_clock();
    /* Two 16 ms pairs. The 20 ms read must cross the native boundary
     * without skipping a sample or shifting the DAC decimation phase. */
    assert(!m->read(m->self, data, 320 * 4, &n) && n == 320 * 4);
    assert(!m->read(m->self, data + 2 * 320, 192 * 4, &n) && n == 192 * 4);
    for (int i = 0; i < 512; ++i) {
        assert(data[2 * i] == 3000 + i);
        assert(data[2 * i + 1] == 768 + 3 * i);
    }
    const xiaotai_hal_audio_aec_config_t fmt = {.rate_hz = 16000, .sample_bits = 16};
    xiaotai_hal_audio_aec_caps_t caps;
    xiaotai_hal_audio_aec_t *aec = (void *)&caps;
    assert(xiaotai_hal_audio_aec_query(&fmt, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_audio_aec_open(&fmt, &aec) == XIAOTAI_ERR_NOT_SUPPORTED && !aec);
    assert(!m->close(m->self) && !p->close(p->self) && !playing && !irq);
}

static void *concurrent_write(void *arg)
{
    const xiaotai_audio_output_t *p = arg;
    int16_t sound[320] = {100, -200};
    assert(!p->write(p->self, sound, sizeof(sound)));
    return NULL;
}

static void exercise(const xiaotai_audio_input_t *m, const xiaotai_audio_output_t *p)
{
    assert(m->desc.encoding == XIAOTAI_AUDIO_PCM16 && m->desc.rate_hz == 16000);
    assert(m->desc.channels == 2 && m->desc.roles[0] == XIAOTAI_CHANNEL_MIC &&
           m->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE && m->info.read_timeout_ms);
    assert(p->desc.encoding == XIAOTAI_AUDIO_PCM16 && p->desc.rate_hz == 16000);
    assert(p->desc.channels == 1 && p->desc.roles[0] == XIAOTAI_CHANNEL_MONO);
    assert(m->info.group && m->info.group == p->info.group && p->info.max_write_frames == 320);
    assert(!p->set_enabled && !m->set_gain_db && !p->flush_frames);
    int16_t data[640], out[321] = {100, -200};
    size_t n = 99;
    assert(m->read(m->self, data, sizeof(data), &n) == XIAOTAI_ERR_INVALID_STATE);
    assert(p->write(p->self, out, 640) == XIAOTAI_ERR_INVALID_STATE);
    adc_hdl.state = LADC_STATE_START;
    assert(m->open(m->self) == XIAOTAI_ERR_BUSY && !opens);
    adc_hdl.state = LADC_STATE_INIT;
    assert(!m->open(m->self) && !p->open(p->self) && opens == 1);
    assert(m->read(m->self, data, 2, &n) == XIAOTAI_ERR_INVALID_SIZE);
    assert(m->read(m->self, data, sizeof(data) + 4, &n) == XIAOTAI_ERR_INVALID_SIZE);
    while (!waits) xiaotai_delay_ms(1);
    stamp = test_time_us();
    feed(900); /* DAC cursor */
    broken = true;
    feed(1000);
    broken = false;
    resume_clock();
    assert(m->read(m->self, data, sizeof(data), &n) == XIAOTAI_ERR_TIMEOUT && !n);
    stamp = test_time_us();
    feed(990); /* reposition */
    feed(0);
    feed(256);
    resume_clock();
    assert(!m->read(m->self, data, sizeof(data), &n) && n == sizeof(data));
    for (int i = 0; i < 320; ++i) assert(data[2 * i] == i && data[2 * i + 1] == -i - 7);
    assert(!m->read(m->self, data, 192 * 4, &n) && n == 192 * 4);
    assert(data[0] == 320 && data[383] == -518);
    assert(p->write(p->self, out, sizeof(out)) == XIAOTAI_ERR_INVALID_SIZE);
    assert(p->set_volume(p->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    assert(!p->set_volume(p->self, 100) && !p->set_muted(p->self, false));
    assert(!p->write(p->self, out, 640) && wrote == 640 && !memcmp(played, out, 640));
    /* Hold the native writer while the reader obtains a complete pair. */
    assert(!p->set_volume(p->self, 50));
    stamp = test_time_us() + 100000;
    feed(900);
    feed(1000);
    feed(1010);
    stall = true;
    pthread_t writer;
    assert(!pthread_create(&writer, NULL, concurrent_write, (void *)p));
    while (!entered) xiaotai_delay_ms(1);
    assert(!m->read(m->self, data, 256 * 4, &n) && n == 256 * 4);
    stall = false;
    assert(!pthread_join(writer, NULL) && played[0] == 50 && played[1] == -100);
    resume_clock();
    assert(!p->set_muted(p->self, true));
    assert(!p->write(p->self, out, 640) && !played[0] && !played[1] && out[0] == 100);
    broken = true;
    assert(p->write(p->self, out, 640) == XIAOTAI_FAIL);
    broken = false;
    /* Cross a discontinuity: reject the mixed frame, retain the new pair. */
    stamp = test_time_us() + 100000;
    feed(1100);
    feed(1200);
    resume_clock();
    assert(m->read(m->self, data, sizeof(data), &n) == XIAOTAI_ERR_INVALID_RESPONSE && !n);
    assert(!m->read(m->self, data, 4, &n) && data[0] == 1200);
    assert(!m->close(m->self) && playing);
    stamp = test_time_us() + 100000;
    feed(1300);
    feed(1400);
    assert(!m->open(m->self) && opens == 1);
    feed(1500);
    resume_clock();
    assert(!m->read(m->self, data, 4, &n) && data[0] == 1500 && data[1] == -1507);
    /* A timed-out write retains its loan. Do not resubmit or close the
     * clock group underneath a worker still inside the native write. */
    stamp = test_time_us();
    expire = stall = true;
    entered = false;
    assert(p->write(p->self, out, 640) == XIAOTAI_ERR_TIMEOUT && entered);
    assert(p->write(p->self, out, 640) == XIAOTAI_ERR_TIMEOUT);
    stall = false;
    resume_clock();
    assert(!p->close(p->self) && playing);
    assert(!m->close(m->self) && !playing && !irq);
    assert(!p->open(p->self) && !m->open(m->self) && opens == 2);
    assert(!p->write(p->self, out, 640) && !played[0] && !played[1]);
    assert(!m->close(m->self) && playing);
    assert(!p->close(p->self) && !playing && !irq);
}
#endif

int main(int argc, char **argv)
{
    admitted = argc == 1 || strcmp(argv[1], "denied") != 0;
#ifdef XIAOTAI_BYLE_PCM
    reference48 = argc > 1 && !strcmp(argv[1], "reference48");
    if (argc > 1 && admitted && !reference48) board_query = retry_query;
#endif
    const uint32_t audio = XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_AUDIO_OUT;
    const xiaotai_hal_audio_aec_config_t fmt = {.rate_hz = 16000, .sample_bits = 16};
    xiaotai_hal_audio_aec_caps_t caps;
    assert(!xiaotai_hal_audio_input(0) && !xiaotai_hal_audio_output(0));
    assert(xiaotai_hal_audio_aec_query(&fmt, &caps) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_hal_init() && !xiaotai_hal_init() && !opens);
    assert(!xiaotai_hal_audio_input(1) && !xiaotai_hal_audio_output(1));
    assert(!xiaotai_hal_camera(0) && !xiaotai_hal_display(0));
    xiaotai_hal_audio_aec_t *aec = (void *)&caps;
    assert(xiaotai_hal_audio_aec_query(&fmt, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_audio_aec_open(&fmt, &aec) == XIAOTAI_ERR_NOT_SUPPORTED && !aec);
    const xiaotai_audio_input_t *m = xiaotai_hal_audio_input(0);
    const xiaotai_audio_output_t *p = xiaotai_hal_audio_output(0);
    uint32_t missing = 0;
#ifdef XIAOTAI_BYLE_PCM
    assert(xiaotai_chip_query(XIAOTAI_CHIP_PCM));
    if (admitted) {
        assert(m && p && !opens);
        assert(!xiaotai_hal_require(audio, &missing) && !missing);
        if (argc == 1) exercise(m, p);
        else if (reference48) reference_input(m, p);
        else retry_read(m, p, argv[1]);
        assert(xiaotai_hal_audio_aec_query(&fmt, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(m == xiaotai_hal_audio_input(0) && p == xiaotai_hal_audio_output(0));
        return 0;
    }
#else
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_PCM));
#endif
    assert(!m && !p && !opens);
    assert(xiaotai_hal_require(audio, &missing) == XIAOTAI_ERR_NOT_SUPPORTED && missing == audio);
    return 0;
}
