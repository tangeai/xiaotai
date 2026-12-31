// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/media.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int mic_tag, speaker_tag;
static unsigned mic_opens, mic_closes, mic_close_calls;
static unsigned speaker_opens, speaker_closes, speaker_writes, speaker_close_calls;
static unsigned enable_true_calls, enable_false_calls;
static bool speaker_is_open, amp_is_on;
static xiaotai_err_t mic_open_err;
static xiaotai_err_t enable_true_err, enable_false_err, speaker_close_err, mic_close_err, volume_err;
static xiaotai_err_t arm_disable_err, arm_speaker_close_err, arm_mic_close_err;

typedef struct {
    uint64_t generation;
    uint64_t count;
    xiaotai_err_t err;
    char stage[XIAOTAI_ARG_TEXT_MAX];
} cleanup_record_t;

enum { MAX_CLEANUP_EVENTS = 128 };
static cleanup_record_t cleanup_events[MAX_CLEANUP_EVENTS];
static unsigned cleanup_event_count;
static unsigned fault_event_count;
static xiaotai_signal_t sync_done;

static void on_cleanup_error(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(event && event->data && event->size == 2 * sizeof(uint64_t));
    const uint64_t *payload = event->data;
    assert(cleanup_event_count < MAX_CLEANUP_EVENTS);
    cleanup_record_t *rec = &cleanup_events[cleanup_event_count++];
    rec->generation = payload[0];
    rec->count = payload[1];
    rec->err = (xiaotai_err_t)event->args.value;
    snprintf(rec->stage, sizeof rec->stage, "%s", event->args.text);
}

static void on_media_fault(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(event && event->data && event->size == sizeof(uint64_t));
    ++fault_event_count;
}

static xiaotai_err_t observer_init(void)
{
    xiaotai_err_t err = xiaotai_event_subscribe("media.cleanup_error", on_cleanup_error, NULL);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_event_subscribe("media.fault", on_media_fault, NULL);
}

static void sync_job(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&sync_done);
}

static void flush_events(void)
{
    assert(xiaotai_run(sync_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&sync_done, 3000));
}

static void reset_faults(void)
{
    enable_true_err = XIAOTAI_OK;
    enable_false_err = XIAOTAI_OK;
    speaker_close_err = XIAOTAI_OK;
    mic_close_err = XIAOTAI_OK;
    volume_err = XIAOTAI_OK;
    arm_disable_err = XIAOTAI_OK;
    arm_speaker_close_err = XIAOTAI_OK;
    arm_mic_close_err = XIAOTAI_OK;
}

static xiaotai_err_t part_open(void *p)
{
    if (p == &mic_tag) {
        if (mic_open_err) return mic_open_err;
        ++mic_opens;
        return XIAOTAI_OK;
    }
    if (speaker_is_open) return XIAOTAI_ERR_INVALID_STATE;
    ++speaker_opens;
    speaker_is_open = true;
    amp_is_on = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t part_close(void *p)
{
    if (p == &mic_tag) {
        ++mic_close_calls;
        if (mic_close_err != XIAOTAI_OK) return mic_close_err;
        ++mic_closes;
        return XIAOTAI_OK;
    }
    assert(speaker_is_open);
    ++speaker_close_calls;
    if (speaker_close_err == XIAOTAI_ERR_BUSY) return XIAOTAI_ERR_BUSY;
    ++speaker_closes;
    speaker_is_open = false;
    amp_is_on = false;
    return speaker_close_err;
}

static xiaotai_err_t part_read(void *p, void *data, size_t n, size_t *got)
{
    (void)p;
    int16_t *pcm = data;
    size_t samples = n / sizeof(int16_t);
    for (size_t i = 0; i < samples; ++i) pcm[i] = (i & 1U) ? 12000 : -12000;
    *got = n;
    xiaotai_delay_ms(1);
    return XIAOTAI_OK;
}

static xiaotai_err_t part_volume(void *p, uint8_t percent)
{
    (void)p;
    assert(speaker_is_open && percent <= 100);
    return volume_err;
}

static xiaotai_err_t part_set_enabled(void *p, bool enabled)
{
    (void)p;
    assert(speaker_is_open);
    if (enabled) {
        ++enable_true_calls;
        if (enable_true_err != XIAOTAI_OK) {
            if (arm_disable_err != XIAOTAI_OK) enable_false_err = arm_disable_err;
            if (arm_speaker_close_err != XIAOTAI_OK) speaker_close_err = arm_speaker_close_err;
            if (arm_mic_close_err != XIAOTAI_OK) mic_close_err = arm_mic_close_err;
            return enable_true_err;
        }
        amp_is_on = true;
        return XIAOTAI_OK;
    }
    ++enable_false_calls;
    amp_is_on = false;
    return enable_false_err;
}

static xiaotai_err_t part_write(void *p, void *data, size_t n)
{
    (void)p;
    (void)data;
    assert(speaker_is_open && amp_is_on && n > 0);
    ++speaker_writes;
    return XIAOTAI_OK;
}

static const xiaotai_audio_input_t *board_input(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_input_t mic = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100, .group = 1},
        .self = &mic_tag,
        .open = part_open,
        .close = part_close,
        .read = part_read,
    };
    return i ? NULL : &mic;
}

static const xiaotai_audio_output_t *board_output(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 320, .group = 1, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .self = &speaker_tag,
        .open = part_open,
        .close = part_close,
        .write = part_write,
        .set_volume = part_volume,
        .set_enabled = part_set_enabled,
    };
    return i ? NULL : &speaker;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = board_input, .audio_output = board_output};
    return &board;
}

static xiaotai_frame_result_t sink_ok(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f && f->data && f->size == XIAOTAI_MEDIA_NET_FRAME);
    return XIAOTAI_FRAME_OK;
}

static void assert_idle_after_stop(uint64_t g)
{
    xiaotai_media_diagnostics_t d = {.generation = 777};
    uint8_t bytes[160];
    memset(bytes, 0x80, sizeof bytes);
    xiaotai_media_frame_t pkt = {.format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = sizeof bytes};

    assert(xiaotai_media_get_diagnostics(g, &d) == XIAOTAI_MEDIA_STATE && d.generation == 777);
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, sink_ok) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(g, &pkt) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_play_prompt(1) == XIAOTAI_MEDIA_UNSUPPORTED);
}

/* 1. set_enabled(true) fails with specific non-IO errors -> rollback confirms disable + close, preserves first error. */
static void test_enable_fail_clean_rollback(uint64_t *gen)
{
    const struct {
        xiaotai_err_t hal_err;
        xiaotai_media_status_t expected;
    } cases[] = {
        {XIAOTAI_ERR_BUSY, XIAOTAI_MEDIA_BUSY},
        {XIAOTAI_ERR_TIMEOUT, XIAOTAI_MEDIA_TIMEOUT},
        {XIAOTAI_ERR_NO_MEM, XIAOTAI_MEDIA_NO_MEMORY},
        {XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_MEDIA_UNSUPPORTED},
    };
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .decode_audio = true, .playback = true};
    uint8_t bytes[160];
    memset(bytes, 0x80, sizeof bytes);
    xiaotai_media_frame_t pkt = {.format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = sizeof bytes};

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const uint64_t g = ++(*gen);
        reset_faults();
        enable_true_err = cases[i].hal_err;

        const unsigned prev_true = enable_true_calls;
        const unsigned prev_false = enable_false_calls;
        const unsigned prev_events = cleanup_event_count;
        const unsigned prev_writes = speaker_writes;

        assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
        const xiaotai_media_status_t st = xiaotai_media_start(g);
        assert(st == cases[i].expected);

        /* Amplifier disable MUST be attempted on rollback, and both devices closed. */
        assert(enable_true_calls == prev_true + 1);
        assert(enable_false_calls == prev_false + 1);
        assert(speaker_opens == speaker_closes && !speaker_is_open && !amp_is_on);
        assert(mic_opens == mic_closes);
        assert(speaker_writes == prev_writes);

        /* Running state MUST NOT be committed. */
        xiaotai_media_diagnostics_t d = {.generation = 999};
        assert(xiaotai_media_get_diagnostics(g, &d) == XIAOTAI_MEDIA_STATE && d.generation == 999);
        assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, sink_ok) == XIAOTAI_FRAME_INACTIVE);
        assert(xiaotai_media_submit(g, &pkt) == XIAOTAI_FRAME_INACTIVE);

        flush_events();
        assert(cleanup_event_count == prev_events);

        /* Retry succeeds once hardware recovers. */
        reset_faults();
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);
        assert_idle_after_stop(g);
    }
}

/* 2. Enable failure + rollback disable/close errors -> first error preserved, cleanup errors independently recorded. */
static void test_enable_fail_with_cleanup_errors(uint64_t *gen, uint64_t *disable_err_total, uint64_t *close_err_total)
{
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .decode_audio = true, .playback = true};

    /* 2a. Enable returns BUSY, rollback disable returns TIMEOUT, close succeeds. */
    {
        const uint64_t g = ++(*gen);
        reset_faults();
        enable_true_err = XIAOTAI_ERR_BUSY;
        enable_false_err = XIAOTAI_ERR_TIMEOUT;

        const unsigned prev_false = enable_false_calls;
        const unsigned prev_events = cleanup_event_count;

        assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_BUSY);
        assert(enable_false_calls == prev_false + 1);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);

        flush_events();
        ++(*disable_err_total);
        assert(cleanup_event_count == prev_events + 1);
        assert(cleanup_events[prev_events].generation == g);
        assert(cleanup_events[prev_events].err == XIAOTAI_ERR_TIMEOUT);
        assert(cleanup_events[prev_events].count == *disable_err_total);
        assert(strcmp(cleanup_events[prev_events].stage, "output_disable") == 0);

        /* Retry after recovery still works and stops cleanly. */
        reset_faults();
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
        assert_idle_after_stop(g);
    }

    /* 2b. Enable returns TIMEOUT, rollback disable returns BUSY AND close returns FAIL. */
    {
        const uint64_t g = ++(*gen);
        reset_faults();
        enable_true_err = XIAOTAI_ERR_TIMEOUT;
        enable_false_err = XIAOTAI_ERR_BUSY;
        speaker_close_err = XIAOTAI_FAIL;

        const unsigned prev_false = enable_false_calls;
        const unsigned prev_closes = speaker_closes;
        const unsigned prev_events = cleanup_event_count;

        assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_TIMEOUT);
        assert(enable_false_calls == prev_false + 1);
        assert(speaker_closes == prev_closes + 1);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);

        flush_events();
        ++(*disable_err_total);
        ++(*close_err_total);
        assert(cleanup_event_count == prev_events + 2);
        assert(cleanup_events[prev_events].generation == g);
        assert(cleanup_events[prev_events].err == XIAOTAI_ERR_BUSY);
        assert(cleanup_events[prev_events].count == *disable_err_total);
        assert(strcmp(cleanup_events[prev_events].stage, "output_disable") == 0);
        assert(cleanup_events[prev_events + 1].generation == g);
        assert(cleanup_events[prev_events + 1].err == XIAOTAI_FAIL);
        assert(cleanup_events[prev_events + 1].count == *close_err_total);
        assert(strcmp(cleanup_events[prev_events + 1].stage, "output_close") == 0);

        /* Stopping the prepared session after failed start does not double-close and transitions to idle. */
        reset_faults();
        const unsigned closes_before_stop = speaker_closes;
        const unsigned mic_closes_before_stop = mic_closes;
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
        assert(speaker_closes == closes_before_stop);
        assert(mic_closes == mic_closes_before_stop);
        assert_idle_after_stop(g);
    }

    /* 2c. apply(set_volume) fails with BUSY before set_enabled(true) is attempted, while close fails with FAIL:
     * set_enabled(false) is NOT spuriously called, output_close error is recorded, and BUSY is preserved. */
    {
        const uint64_t g = ++(*gen);
        reset_faults();
        volume_err = XIAOTAI_ERR_BUSY;
        speaker_close_err = XIAOTAI_FAIL;

        const unsigned prev_true = enable_true_calls;
        const unsigned prev_false = enable_false_calls;
        const unsigned prev_events = cleanup_event_count;

        assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_BUSY);
        assert(enable_true_calls == prev_true);
        assert(enable_false_calls == prev_false);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);

        flush_events();
        ++(*close_err_total);
        assert(cleanup_event_count == prev_events + 1);
        assert(cleanup_events[prev_events].generation == g);
        assert(cleanup_events[prev_events].err == XIAOTAI_FAIL);
        assert(cleanup_events[prev_events].count == *close_err_total);
        assert(strcmp(cleanup_events[prev_events].stage, "output_close") == 0);

        reset_faults();
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
        assert_idle_after_stop(g);
    }
}

/* 3. Shared-group set_capture(true) reopen: output enable failure + rollback errors preserve first error. */
static void test_reopen_enable_fail_rollback(uint64_t *gen, uint64_t *disable_err_total, uint64_t *close_err_total)
{
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = false, .decode_audio = true, .playback = true};
    const uint64_t g = ++(*gen);
    reset_faults();

    assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);

    /* During set_capture(true) reopen: initial close succeeds, then reopen set_enabled(true) fails with BUSY
     * and arms rollback disable/close/mic_close errors. First error BUSY must win and all three cleanup
     * errors must be recorded independently. */
    const unsigned prev_false = enable_false_calls;
    const unsigned prev_events = cleanup_event_count;
    enable_true_err = XIAOTAI_ERR_BUSY;
    arm_disable_err = XIAOTAI_ERR_TIMEOUT;
    arm_speaker_close_err = XIAOTAI_FAIL;
    arm_mic_close_err = XIAOTAI_ERR_TIMEOUT;

    assert(xiaotai_media_set_capture(g, true) == XIAOTAI_MEDIA_BUSY);
    /* Two false calls: closing old output before reopen, plus rollback of failed enable attempt. */
    assert(enable_false_calls == prev_false + 2);
    assert(speaker_opens == speaker_closes && !speaker_is_open && !amp_is_on);

    flush_events();
    ++(*disable_err_total);
    ++(*close_err_total);
    assert(cleanup_event_count == prev_events + 3);
    assert(cleanup_events[prev_events].generation == g);
    assert(cleanup_events[prev_events].err == XIAOTAI_ERR_TIMEOUT);
    assert(cleanup_events[prev_events].count == *disable_err_total);
    assert(strcmp(cleanup_events[prev_events].stage, "output_disable") == 0);
    assert(cleanup_events[prev_events + 1].generation == g);
    assert(cleanup_events[prev_events + 1].err == XIAOTAI_FAIL);
    assert(cleanup_events[prev_events + 1].count == *close_err_total);
    assert(strcmp(cleanup_events[prev_events + 1].stage, "output_close") == 0);
    assert(cleanup_events[prev_events + 2].generation == g);
    assert(cleanup_events[prev_events + 2].err == XIAOTAI_ERR_TIMEOUT);
    assert(cleanup_events[prev_events + 2].count == 1);
    assert(strcmp(cleanup_events[prev_events + 2].stage, "input_close") == 0);

    /* Stop cleans up the remaining mic handle and reaches idle (media_fault was recorded on reopen output failure). */
    reset_faults();
    const unsigned prev_mic_calls = mic_close_calls;
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
    assert(mic_close_calls == prev_mic_calls + 1);
    assert(speaker_opens == speaker_closes && mic_opens == mic_closes);
    assert_idle_after_stop(g);
}

/* 4. Stop/exit cleanup path: RMS/drops/errors + disable/close cleanup error tracing + closed/stopped/idle semantics. */
static void test_stop_cleanup_and_stats(uint64_t *gen, uint64_t *disable_err_total, uint64_t *close_err_total)
{
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .decode_audio = true, .playback = true};
    uint8_t bytes[160];
    memset(bytes, 0x80, sizeof bytes);
    xiaotai_media_frame_t pkt = {.format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = sizeof bytes};

    /* 4a. Healthy run: verify RMS, zero drops/errors, clean stop -> idle. */
    {
        const uint64_t g = ++(*gen);
        reset_faults();
        assert(xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE) ==
               XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);

        int64_t deadline = xiaotai_time_us() + 3000000;
        xiaotai_frame_result_t r;
        do {
            assert(xiaotai_time_us() < deadline);
            r = xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, sink_ok);
        } while (r == XIAOTAI_FRAME_AGAIN);
        assert(r == XIAOTAI_FRAME_OK);

        assert(xiaotai_media_submit(g, &pkt) == XIAOTAI_FRAME_OK);
        xiaotai_media_diagnostics_t d = {0};
        deadline = xiaotai_time_us() + 3000000;
        do {
            assert(xiaotai_time_us() < deadline);
            assert(xiaotai_media_get_diagnostics(g, &d) == XIAOTAI_MEDIA_OK);
            if (!d.decoded_samples) xiaotai_delay_ms(1);
        } while (!d.decoded_samples);

        assert(d.generation == g);
        assert(d.input_samples >= XIAOTAI_MEDIA_BOARD_FRAME && d.input_rms > 0);
        assert(d.decoded_samples >= XIAOTAI_MEDIA_BOARD_FRAME && d.decoded_rms > 0);
        assert(d.audio_read_errors == 0 && d.playback_write_errors == 0);

        const unsigned prev_false = enable_false_calls;
        assert(xiaotai_media_stop(g, 1000) == XIAOTAI_MEDIA_OK);
        assert(enable_false_calls == prev_false + 1);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);
        assert_idle_after_stop(g);
    }

    /* 4b. Stop cleanup injects BOTH output_disable and output_close errors: neither swallowed, teardown finishes. */
    {
        const uint64_t g = ++(*gen);
        reset_faults();
        assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_submit(g, &pkt) == XIAOTAI_FRAME_OK);

        xiaotai_media_diagnostics_t d = {0};
        int64_t deadline = xiaotai_time_us() + 3000000;
        do {
            assert(xiaotai_time_us() < deadline);
            assert(xiaotai_media_get_diagnostics(g, &d) == XIAOTAI_MEDIA_OK);
            if (!d.decoded_samples) xiaotai_delay_ms(1);
        } while (!d.decoded_samples);
        assert(d.decoded_rms > 0 && d.playback_write_errors == 0);

        const unsigned prev_false = enable_false_calls;
        const unsigned prev_closes = speaker_closes;
        const unsigned prev_mic_closes = mic_closes;
        const unsigned prev_events = cleanup_event_count;

        enable_false_err = XIAOTAI_ERR_TIMEOUT;
        speaker_close_err = XIAOTAI_FAIL;

        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
        assert(enable_false_calls == prev_false + 1);
        assert(speaker_closes == prev_closes + 1);
        assert(mic_closes == prev_mic_closes + 1);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);
        assert(!speaker_is_open && !amp_is_on);

        flush_events();
        ++(*disable_err_total);
        ++(*close_err_total);
        assert(cleanup_event_count == prev_events + 2);
        assert(cleanup_events[prev_events].generation == g);
        assert(cleanup_events[prev_events].err == XIAOTAI_ERR_TIMEOUT);
        assert(cleanup_events[prev_events].count == *disable_err_total);
        assert(strcmp(cleanup_events[prev_events].stage, "output_disable") == 0);
        assert(cleanup_events[prev_events + 1].generation == g);
        assert(cleanup_events[prev_events + 1].err == XIAOTAI_FAIL);
        assert(cleanup_events[prev_events + 1].count == *close_err_total);
        assert(strcmp(cleanup_events[prev_events + 1].stage, "output_close") == 0);

        assert_idle_after_stop(g);

        /* Next generation recovers cleanly. */
        const uint64_t next = ++(*gen);
        reset_faults();
        assert(xiaotai_media_prepare(next, &cfg) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(next) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_stop(next, 0) == XIAOTAI_MEDIA_OK);
        assert_idle_after_stop(next);
    }
}

/* 5. Multi-round stress cycle for sanitizer / leak verification. */
static void test_stress_rounds(uint64_t *gen, uint64_t *disable_err_total, uint64_t *close_err_total)
{
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .decode_audio = true, .playback = true};
    for (unsigned round = 0; round < 16; ++round) {
        const uint64_t g = ++(*gen);
        reset_faults();
        cleanup_event_count = 0;
        assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);

        enable_true_err = (round & 1U) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_BUSY;
        enable_false_err = XIAOTAI_FAIL;
        speaker_close_err = XIAOTAI_ERR_TIMEOUT;

        const xiaotai_media_status_t expected = (round & 1U) ? XIAOTAI_MEDIA_TIMEOUT : XIAOTAI_MEDIA_BUSY;
        assert(xiaotai_media_start(g) == expected);

        flush_events();
        ++(*disable_err_total);
        ++(*close_err_total);
        assert(cleanup_event_count == 2);
        assert(cleanup_events[0].count == *disable_err_total);
        assert(cleanup_events[1].count == *close_err_total);

        reset_faults();
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
        assert(speaker_opens == speaker_closes && mic_opens == mic_closes);
    }
}

static void test_busy_close(uint64_t *gen)
{
    const xiaotai_media_config_t cfg = {.capture = true, .decode_audio = true, .playback = true};
    uint64_t g = ++(*gen);
    reset_faults();
    assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);

    /* Stop gives up ownership. A still-busy retry must block the next open. */
    unsigned calls = speaker_close_calls;
    speaker_close_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
    assert(speaker_is_open && !amp_is_on && speaker_close_calls == calls + 1);
    g = ++(*gen);
    assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_BUSY);
    assert(speaker_is_open && speaker_close_calls == calls + 2);
    reset_faults();
    g = ++(*gen);
    assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
    assert(!speaker_is_open && speaker_close_calls == calls + 3);

    /* Start rollback can retry in PREPARED without another prepare. */
    enable_true_err = XIAOTAI_ERR_TIMEOUT;
    speaker_close_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_TIMEOUT);
    enable_true_err = XIAOTAI_OK;
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_BUSY);
    assert(speaker_is_open && speaker_close_calls == calls + 5);
    reset_faults();
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
    assert(speaker_close_calls == calls + 6 && amp_is_on);

    /* A shared restart retains the old handle. Only this session may retry
     * its close, and no stale pending close may survive the next stop. */
    calls = speaker_close_calls;
    speaker_close_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_media_set_capture(g, true) == XIAOTAI_MEDIA_IO);
    assert(speaker_is_open && !amp_is_on && speaker_close_calls == calls + 1);
    reset_faults();
    assert(xiaotai_media_set_capture(g, true) == XIAOTAI_MEDIA_OK);
    assert(speaker_close_calls == calls + 2 && amp_is_on);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
    g = ++(*gen);
    assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
    assert(speaker_close_calls == calls + 3);

    /* Conversely, a failed enable on the replacement gives up ownership.
     * Stopping the session must not consume or forget that pending close. */
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
    calls = speaker_close_calls;
    enable_true_err = XIAOTAI_ERR_TIMEOUT;
    arm_speaker_close_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_media_set_capture(g, true) == XIAOTAI_MEDIA_TIMEOUT);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
    assert(speaker_is_open && speaker_close_calls == calls + 2);
    reset_faults();
    g = ++(*gen);
    assert(xiaotai_media_prepare(g, &cfg) == XIAOTAI_MEDIA_OK);
    assert(!speaker_is_open && speaker_close_calls == calls + 3);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_OK);
    assert(speaker_opens == speaker_closes && mic_opens == mic_closes);
    flush_events();
}

static void test_ptt_rx_retry(uint64_t g)
{
    const xiaotai_media_config_t cfg = {.capture = true, .decode_audio = true, .playback = true};
    assert(!xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(g));
    const unsigned opens = speaker_opens, closes = speaker_close_calls;
    const unsigned enables = enable_true_calls, disables = enable_false_calls;
    mic_open_err = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_media_set_capture(g, true) == XIAOTAI_MEDIA_TIMEOUT);
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, sink_ok) == XIAOTAI_FRAME_INACTIVE);
    assert(mic_opens == mic_closes && speaker_is_open && amp_is_on);
    assert(speaker_opens == opens && speaker_close_calls == closes);
    mic_open_err = XIAOTAI_OK;
    assert(!xiaotai_media_set_capture(g, true));
    assert(mic_opens == mic_closes + 1 && speaker_is_open && amp_is_on);
    assert(enable_true_calls == enables && enable_false_calls == disables);
    assert(!xiaotai_media_stop(g, 0));
    assert(!speaker_is_open && !amp_is_on && mic_opens == mic_closes);
    assert(speaker_opens == opens && speaker_close_calls == closes + 1);
    assert_idle_after_stop(g);
}

int main(void)
{
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    assert(xiaotai_signal_init(&sync_done) == XIAOTAI_OK);

    static const xiaotai_module_t observer = {.name = "media_rollback_test", .init = observer_init};
    static const xiaotai_module_t *const modules[] = {&observer};
    const xiaotai_framework_config_t fw = {
        .modules = modules,
        .module_count = 1,
        .queue_depth = 64,
    };
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);

    uint64_t gen = 0;
    uint64_t disable_err_total = 0;
    uint64_t close_err_total = 0;

    test_enable_fail_clean_rollback(&gen);
    test_enable_fail_with_cleanup_errors(&gen, &disable_err_total, &close_err_total);
    test_reopen_enable_fail_rollback(&gen, &disable_err_total, &close_err_total);
    test_stop_cleanup_and_stats(&gen, &disable_err_total, &close_err_total);
    test_stress_rounds(&gen, &disable_err_total, &close_err_total);
    test_busy_close(&gen);
    test_ptt_rx_retry(++gen);

    xiaotai_framework_reset();
    xiaotai_signal_deinit(&sync_done);
    printf("core_media_playback_rollback: passed (gen=%lu, disable_errs=%lu, close_errs=%lu, faults=%u)\n",
           (unsigned long)gen, (unsigned long)disable_err_total, (unsigned long)close_err_total, fault_event_count);
    return 0;
}
