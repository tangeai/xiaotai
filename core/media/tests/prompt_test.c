// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#undef NDEBUG
#include <assert.h>

#define CHECK(expr) do { if (!(expr)) abort(); } while (0)
static atomic_bool stall;
static xiaotai_signal_t submitted, resume_output;
static atomic_uint writes, frames, audible, faults, volume, last_gain;
static atomic_int last_sample, close_error;
static xiaotai_err_t open_error;
static unsigned open_attempts;
static atomic_bool fail, disable_error, reenter, in_flight;
static const xiaotai_media_config_t playback = {.decode_audio = true, .playback = true};
static uint8_t wav[48] = {'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',
                          16,0,0,0,1,0,1,0,0x80,0x3e,0,0,0,0x7d,0,0,
                          2,0,16,0,'d','a','t','a',4,0,0,0,0,32,0,32};

xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *a, const void *p, size_t n)
{
    (void)a; (void)p; (void)n;
    if (!strcmp(name, "media.fault")) faults++;
    return XIAOTAI_OK;
}
static xiaotai_err_t open_part(void *p)
{
    (void)p;
    ++open_attempts;
    return open_error;
}
static xiaotai_err_t close_part(void *p)
{
    (void)p;
    return atomic_exchange(&close_error, 0);
}
static xiaotai_err_t enable(void *p, bool on)
{
    (void)p;
    return !on && atomic_exchange(&disable_error, false) ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static xiaotai_err_t gain(void *p, uint8_t pct)
{
    (void)p;
    volume = pct;
    return XIAOTAI_OK;
}
static xiaotai_err_t submit(void *p, void *data, size_t n)
{
    (void)p;
    assert(n && n <= 640);
    int16_t *pcm = data;
    for (size_t i = 0; i < n / 2; i++) if (pcm[i]) audible++;
    frames += n / 2;
    last_sample = pcm[n / 2 - 1];
    last_gain = volume;
    writes++;
    if (atomic_exchange(&stall, false)) {
        xiaotai_signal_give(&submitted);
        (void)xiaotai_signal_take(&resume_output, 1500);
    }
    if (atomic_exchange(&reenter, false)) {
        assert(xiaotai_media_prompt_cancel(8) == XIAOTAI_MEDIA_BUSY);
        assert(xiaotai_media_prompt_start(8, 9, NULL) == XIAOTAI_MEDIA_BUSY);
        in_flight = true;
        xiaotai_delay_ms(15);
        in_flight = false;
    }
    return fail ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static const xiaotai_audio_output_t *output(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 320}, .open = open_part, .close = close_part,
        .set_enabled = enable, .write = submit, .set_volume = gain};
    return i ? NULL : &speaker;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_output = output};
    return &board;
}
static void wait_writes(unsigned n)
{
    int64_t end = xiaotai_time_us() + 2000000;
    while (writes < n) {
        assert(xiaotai_time_us() < end);
        xiaotai_delay_ms(1);
    }
}
static void retired(uint64_t g)
{
    int64_t end = xiaotai_time_us() + 3000000;
    while (xiaotai_media_load_prompt(0, NULL, 0) == XIAOTAI_MEDIA_BUSY) {
        assert(xiaotai_time_us() < end);
        xiaotai_delay_ms(1);
    }
    assert(!xiaotai_media_prompt_cancel(g));
    assert(xiaotai_media_prompt_start(g, 9, NULL) == XIAOTAI_MEDIA_STATE);
}
static void idle(void)
{
    const uint32_t ring = XIAOTAI_MEDIA_PROMPT_RINGTONE;
    assert(!xiaotai_media_load_prompt(9, wav, sizeof wav));
    for (uint32_t id = XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN; id; ++id)
        assert(xiaotai_media_load_prompt(id, wav, sizeof wav) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prompt_cancel(1) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prompt_start(0, 9, NULL) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prompt_start(1, 0, NULL) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prompt_start(1, 8, NULL) == XIAOTAI_MEDIA_UNSUPPORTED);
    xiaotai_media_prompt_options_t opts = {.min_volume_pct = 101};
    assert(xiaotai_media_prompt_start(1, 9, &opts) == XIAOTAI_MEDIA_INVALID);
    opts = (xiaotai_media_prompt_options_t){.repeat_count = 3, .gap_ms = 700};
    int64_t begin = xiaotai_time_us();
    assert(!xiaotai_media_prompt_start(1, 9, &opts));
    assert(xiaotai_time_us() - begin < 100000);
    assert(!xiaotai_media_prompt_start(1, 9, &opts));
    opts.repeat_count = 1;
    assert(xiaotai_media_prompt_start(1, 9, &opts) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prompt_start(2, ring, NULL) == XIAOTAI_MEDIA_BUSY);
    assert(xiaotai_media_prepare(1, &playback) == XIAOTAI_MEDIA_BUSY);
    assert(xiaotai_media_play_prompt(ring) == XIAOTAI_MEDIA_BUSY);
    retired(1);
    assert(audible == 6 && frames == 22406);
    assert(xiaotai_time_us() - begin >= 1400000 && xiaotai_time_us() - begin < 2050000);
    for (uint64_t g = 2; g <= 3; ++g) {
        assert(!xiaotai_media_set_output(g == 2 ? 80 : 0, g == 2));
        unsigned before = writes;
        assert(!xiaotai_media_prompt_start(g, g == 2 ? ring : XIAOTAI_MEDIA_PROMPT_RINGBACK, NULL));
        assert(!xiaotai_media_prompt_cancel(1));
        wait_writes(before + 2);
        assert(audible == 6);
        begin = xiaotai_time_us();
        assert(!xiaotai_media_prompt_cancel(g));
        assert(xiaotai_time_us() - begin < 80000);
        before = writes;
        assert(!xiaotai_media_prepare(g, &playback));
        assert(xiaotai_media_prompt_start(g + 1, ring, NULL) == XIAOTAI_MEDIA_STATE);
        assert(!xiaotai_media_stop(g, 0));
        assert(writes == before);
    }
    wav[24] = 0x40; wav[25] = 0x1f; wav[28] = 0x80; wav[29] = 0x3e;
    assert(!xiaotai_media_load_prompt(9, wav, sizeof wav));
    assert(!xiaotai_media_set_output(80, true));
    opts.min_volume_pct = 35;
    frames = 0;
    assert(!xiaotai_media_prompt_start(4, 9, &opts));
    retired(4);
    unsigned pct; bool mute;
    assert(last_gain == 35 && frames == 4 && audible == 10);
    assert(!xiaotai_media_get_output(&pct, &mute) && mute && pct == 80);
    fail = true;
    unsigned before = writes;
    assert(!xiaotai_media_prompt_start(5, ring, NULL));
    retired(5);
    assert(!faults && writes == before + 1);
    fail = false;
    for (unsigned g = 6; g <= 7; ++g) {
        assert(!xiaotai_media_prompt_start(g, ring, NULL));
        close_error = XIAOTAI_ERR_BUSY;
        disable_error = g == 7;
        assert(xiaotai_media_prompt_cancel(g) == (g == 7 ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_BUSY));
        assert(!xiaotai_media_load_prompt(0, NULL, 0));
    }
}
static void put_size(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (8 * i));
}

static void bounds_and_cancel(void)
{
    /* The limit applies to the input WAV, not its expanded 16 kHz PCM. */
    size_t n = XIAOTAI_MEDIA_PROMPT_MAX_BYTES;
    uint8_t *big = calloc(1, n);
    assert(big);
    memcpy(big, wav, 44);
    put_size(big + 4, n - 8);
    put_size(big + 40, n - 44);
    assert(!xiaotai_media_load_prompt(9, big, n));
    free(big);
    assert(!xiaotai_media_set_output(70, false));
    reenter = true;
    unsigned before = writes;
    assert(!xiaotai_media_prompt_start(8, 9, NULL));
    int64_t end = xiaotai_time_us() + 1000000;
    while (!in_flight) {
        assert(xiaotai_time_us() < end);
        xiaotai_delay_ms(1);
    }
    assert(!xiaotai_media_prompt_cancel(8));
    assert(!in_flight && writes == before + 1);
    assert(!xiaotai_media_load_prompt(9, wav, sizeof wav));
    xiaotai_media_prompt_options_t opts = {.gap_ms = UINT32_MAX, .min_volume_pct = 30};
    assert(!xiaotai_media_prompt_start(9, 9, &opts));
    wait_writes(before + 3);
    assert(last_gain == 70 && !last_sample);
    assert(xiaotai_media_prompt_cancel(10) == XIAOTAI_MEDIA_INVALID);
    end = xiaotai_time_us() + 80000;
    assert(!xiaotai_media_prompt_cancel(9));
    assert(xiaotai_time_us() < end);
    assert(!xiaotai_media_load_prompt(0, NULL, 0));
}
static void mix(void)
{
    uint8_t bytes[160];
    memset(bytes, 0x80, sizeof bytes);
    xiaotai_media_frame_t packet = {.format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = sizeof bytes};
    assert(!xiaotai_media_load_prompt(9, wav, sizeof wav));
    assert(!xiaotai_media_set_output(100, false));
    assert(!xiaotai_media_prepare(8, &playback) && !xiaotai_media_start(8));
    unsigned before = writes;
    assert(!xiaotai_media_submit(8, &packet));
    wait_writes(before + 1);
    int down = last_sample;
    assert(down > 0);
    assert(!xiaotai_media_mix_start(8, 1, 9, 0));
    assert(!xiaotai_media_submit(8, &packet));
    wait_writes(before + 2);
    assert(last_sample == (down + 8192) / 2);
    wait_writes(before + 3);
    assert(last_sample == 4096);
    assert(!xiaotai_media_set_output(0, false));
    wait_writes(before + 5);
    assert(!last_sample);
    assert(!xiaotai_media_mix_cancel(8, 1));
    assert(!xiaotai_media_set_output(100, false));
    before = writes;
    assert(!xiaotai_media_submit(8, &packet));
    wait_writes(before + 1);
    assert(last_sample == down);
    assert(!xiaotai_media_mix_start(8, 2, XIAOTAI_MEDIA_PROMPT_RINGBACK, UINT32_MAX));
    assert(!xiaotai_media_mix_cancel(8, 1));
    assert(xiaotai_media_load_prompt(0, NULL, 0) == XIAOTAI_MEDIA_BUSY);
    assert(!xiaotai_media_stop(8, 0));
    assert(!xiaotai_media_load_prompt(0, NULL, 0));
}
static void stalled_binding_prompt(void)
{
    CHECK(!xiaotai_signal_init(&submitted) && !xiaotai_signal_init(&resume_output));
    CHECK(!xiaotai_media_load_prompt(778, wav, sizeof wav));
    stall = true;
    const unsigned before = writes;
    CHECK(!xiaotai_media_prompt_start(10, 778, NULL));
    CHECK(xiaotai_signal_take(&submitted, 1000));
    int64_t start = xiaotai_time_us();
    CHECK(xiaotai_media_prompt_cancel(10) == XIAOTAI_MEDIA_BUSY);
    CHECK(xiaotai_time_us() - start < 600000);
    CHECK(!xiaotai_media_load_prompt(0, NULL, 0));
    CHECK(!xiaotai_media_prompt_cancel(10));
    CHECK(xiaotai_media_prepare(9, &playback) == XIAOTAI_MEDIA_BUSY);
    CHECK(xiaotai_media_prompt_start(11, 778, NULL) == XIAOTAI_MEDIA_BUSY);
    xiaotai_signal_give(&resume_output);
    start = xiaotai_time_us();
    while (xiaotai_media_prompt_start(11, 778, NULL) == XIAOTAI_MEDIA_BUSY) {
        CHECK(xiaotai_time_us() - start < 1000000);
        xiaotai_delay_ms(1);
    }
    CHECK(writes == before + 1);
    CHECK(xiaotai_media_prompt_start(11, 778, NULL) == XIAOTAI_MEDIA_UNSUPPORTED);
    xiaotai_signal_deinit(&submitted);
    xiaotai_signal_deinit(&resume_output);
}

static void setup_failures(void)
{
    const uint32_t id = XIAOTAI_MEDIA_PROMPT_RINGBACK;
    open_error = XIAOTAI_FAIL;
    CHECK(xiaotai_media_prompt_start(11, id, NULL) == XIAOTAI_MEDIA_IO);
    CHECK(xiaotai_media_prompt_cancel(11) == XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_load_prompt(0, NULL, 0));
    open_error = XIAOTAI_OK;
    CHECK(!xiaotai_media_prompt_start(11, id, NULL));
    CHECK(!xiaotai_media_prompt_cancel(11));

    /* A failed hardware rollback is final for every output path until reboot. */
    open_error = XIAOTAI_ERR_INVALID_STATE;
    CHECK(xiaotai_media_prompt_start(12, id, NULL) == XIAOTAI_MEDIA_IO);
    CHECK(xiaotai_media_prompt_cancel(12) == XIAOTAI_MEDIA_INVALID);
    unsigned attempts = open_attempts;
    open_error = XIAOTAI_OK;
    CHECK(xiaotai_media_prompt_start(12, id, NULL) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_play_prompt(id) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_prepare(9, &playback) == XIAOTAI_MEDIA_IO);
    assert(open_attempts == attempts);
}

int main(void)
{
    assert(!xiaotai_hal_init());
    idle();
    bounds_and_cancel();
    mix();
    stalled_binding_prompt();
    setup_failures();
    return 0;
}
