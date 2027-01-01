// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_audio_aec.h"
#include "xiaotai/media.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

/* Synthetic HAL filter. Verify alignment across reads and the encoded stream
 * independently. The device algorithm itself is not exercised here. */
struct xiaotai_hal_audio_aec { unsigned samples; };
static struct xiaotai_hal_audio_aec filter;
static bool bypass, live, fail_process, fail_close;
static xiaotai_err_t query_error, open_error;
static size_t block = 512;
static unsigned queries;
static bool speaker_open;
static int16_t playback[320];
static bool loop_reference, privacy;
static int16_t private_sample, delayed[512];
static bool history, onset, fail_rx, fail_reader, dual;
static bool ramp, mono, independent;
static uint32_t received_stamp;
static unsigned speaker_changes;
static uint8_t encoded[160];

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (fail_reader && !strcmp(cfg->name, "media_input")) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_task_create(cfg, task);
}
static _Thread_local bool release_read;
static int16_t expected_reference;
static xiaotai_signal_t filtered;
static xiaotai_signal_t played;
static unsigned opens, closes, offset;
static int base;
static xiaotai_signal_t waiting, permit;
static xiaotai_media_bridge_t expected;
static unsigned sent;

/* Model an input backlog independently of scheduling the test producer.
 * Only this fixture's first microphone task observes the synthetic clock. */
static _Thread_local int64_t mic_time;
static atomic_uint pauses;
static xiaotai_signal_t paused, resumed;
static atomic_bool probe_wait;
static bool probe_overrun;
static _Thread_local unsigned probe_reads;

static void input_stats(void *p, xiaotai_audio_stats_t *out)
{
    (void)p;
    out->overruns = probe_reads >= 5 ? 1U : 0U;
}

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    return mic_time ? mic_time : __real_xiaotai_time_us();
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (mic_time && ms == 2) {
        atomic_fetch_add(&pauses, 1);
        if (atomic_exchange(&probe_wait, false)) {
            /* Stretch the timeout so only a controller wake can succeed. */
            xiaotai_signal_give(&paused);
            CHECK(__real_xiaotai_signal_take(signal, 2000));
            xiaotai_signal_give(&resumed);
            return true;
        }
    }
    if (release_read && ms == XIAOTAI_WAIT_FOREVER) {
        release_read = false;
        xiaotai_signal_give(&permit);
    }
    return __real_xiaotai_signal_take(signal, ms);
}

xiaotai_err_t xiaotai_hal_audio_aec_query(const xiaotai_hal_audio_aec_config_t *cfg,
                                         xiaotai_hal_audio_aec_caps_t *caps)
{
    assert(!bypass);
    assert(cfg->rate_hz == 16000 && cfg->sample_bits == 16);
    ++queries;
    if (query_error) return query_error;
    *caps = (xiaotai_hal_audio_aec_caps_t){16000, block, 1, true};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_audio_aec_open(const xiaotai_hal_audio_aec_config_t *cfg,
                                        xiaotai_hal_audio_aec_t **out)
{
    assert(!bypass && !query_error);
    assert(!live && cfg->rate_hz == 16000 && cfg->sample_bits == 16);
    *out = NULL;
    if (open_error) return open_error;
    live = true;
    memset(delayed, 0, sizeof delayed);
    filter.samples = 0;
    *out = &filter;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_audio_aec_process(xiaotai_hal_audio_aec_t *handle, const int16_t *mic,
                                           const int16_t *ref, int16_t *clean, size_t count)
{
    if (privacy) {
        assert(live && handle == &filter && count == block);
        for (size_t i = 0; i < count; ++i) {
            if (!history && !onset) assert(!mic[i] && !ref[i]);
            clean[i] = history ? delayed[i] : mic[i];
            delayed[i] = mic[i];
        }
        return XIAOTAI_OK;
    }
    if (loop_reference) {
        assert(live && handle == &filter && count == 320);
        for (size_t i = 0; i < count; i++) {
            assert(ref[i] == expected_reference && mic[i] == ref[i] + 500);
            clean[i] = mic[i] - ref[i];
        }
        xiaotai_signal_give(&filtered);
        return XIAOTAI_OK;
    }
    assert(live && handle == &filter && count == 512 && ref && mic != ref && mic != clean && clean != ref);
    for (size_t i = 0; i < count; ++i) {
        int n = filter.samples++;
        assert(ref[i] == n % 997 && mic[i] == base + n % 997 + n % 601);
        clean[i] = fail_process ? INT16_MAX : mic[i] - ref[i];
    }
    return fail_process ? XIAOTAI_FAIL : XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_audio_aec_close(xiaotai_hal_audio_aec_t *handle)
{
    assert(live && handle == &filter);
    live = false;
    return fail_close ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t start(void *p)
{
    (void)p;
    if (fail_rx) return XIAOTAI_FAIL;
    ++opens;
    offset = 0;
    base = opens * 2000;
    sent = 0;
    xiaotai_media_bridge_close(&expected);
    assert(!xiaotai_media_bridge_open(&expected));
    return XIAOTAI_OK;
}

static xiaotai_err_t finish(void *p)
{
    (void)p;
    ++closes;
    return XIAOTAI_OK;
}

static xiaotai_err_t read_pcm(void *p, void *data, size_t bytes, size_t *got)
{
    (void)p;
    assert(bytes == 320 * (onset ? (mono ? 1 : dual ? 2 : 4) : 3) * sizeof(int16_t));
    xiaotai_signal_give(&waiting);
    if (!xiaotai_signal_take(&permit, 100)) return XIAOTAI_ERR_TIMEOUT;
    if (!onset && opens <= 2 && !loop_reference && !bypass && !query_error) {
        if (probe_overrun) {
            /* Repeat 20/11/1 ms. Only the second 11 ms read reports an overrun. */
            if (!mic_time) mic_time = __real_xiaotai_time_us();
            const unsigned phase = probe_reads++ % 3U;
            mic_time += phase == 0 ? 20000 : phase == 1 ? 11000 : 1000;
        } else if (!mic_time) mic_time = __real_xiaotai_time_us() + 20000;
        /* Copying a queued frame can cost milliseconds without blocking. */
        else mic_time += opens == 2 || offset == 8U * 320U ? 20000 : offset % 640U ? 2100 : 100;
    }
    int16_t *pcm = data;
    for (unsigned i = 0; i < 320; ++i) {
        if (onset) {
            *pcm++ = private_sample + (ramp ? (int)i : 0);
            if (mono) continue;
            *pcm++ = 0;
            if (!dual) {
                *pcm++ = -30000; /* Other mic and unused slot are not selected. */
                *pcm++ = 30000;
            }
            continue;
        }
        if (privacy) {
            *pcm++ = 0;
            *pcm++ = -1;
            *pcm++ = private_sample;
            continue;
        }
        if (loop_reference) {
            *pcm++ = playback[i];
            *pcm++ = -1;
            *pcm++ = playback[i] + 500;
            continue;
        }
        int n = offset++;
        *pcm++ = n % 997;
        *pcm++ = -1;
        *pcm++ = base + n % 997 + n % 601;
    }
    *got = bytes;
    return XIAOTAI_OK;
}

static const xiaotai_audio_input_t *input(void *p, size_t i)
{
    (void)p;
    static xiaotai_audio_input_t m = {
        .desc = {.rate_hz = 16000, .channels = 3, .encoding = XIAOTAI_AUDIO_PCM16,
                 .roles = {XIAOTAI_CHANNEL_REFERENCE, XIAOTAI_CHANNEL_MONITOR, XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100}, .open = start, .close = finish, .read = read_pcm};
    m.stats = probe_overrun ? input_stats : NULL;
    if (onset) {
        m.info.settle_ms = independent ? 20 : mono ? 0 : 100;
        m.info.group = independent ? 0 : 1;
        m.desc.channels = mono ? 1 : dual ? 2 : 4;
        m.desc.roles[0] = XIAOTAI_CHANNEL_MIC;
        m.desc.roles[1] = XIAOTAI_CHANNEL_REFERENCE;
        m.desc.roles[2] = dual || mono ? XIAOTAI_CHANNEL_UNUSED : XIAOTAI_CHANNEL_MIC;
    }
    if (bypass) m.desc.roles[onset ? 1 : 0] = XIAOTAI_CHANNEL_UNUSED;
    return i ? NULL : &m;
}

static xiaotai_err_t speaker_toggle(void *p)
{
    (void)p;
    ++speaker_changes;
    speaker_open = !speaker_open;
    return XIAOTAI_OK;
}

static xiaotai_err_t volume(void *p, uint8_t level)
{
    (void)p;
    assert(speaker_open && level <= 100);
    return XIAOTAI_OK;
}

static xiaotai_err_t write_pcm(void *p, void *data, size_t bytes)
{
    (void)p;
    assert(speaker_open && bytes == sizeof playback);
    memcpy(playback, data, bytes);
    xiaotai_signal_give(&played);
    if (loop_reference) xiaotai_delay_ms(10);
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *output(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.group = 1, .max_write_frames = 320, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = speaker_toggle, .close = speaker_toggle, .write = write_pcm, .set_volume = volume};
    return i ? NULL : &speaker;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = input, .audio_output = output};
    return &board;
}

static xiaotai_frame_result_t check(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    int16_t pcm[320];
    for (unsigned i = 0; i < 320; ++i) {
        pcm[i] = base + sent % 601 + ((bypass || query_error) ? sent % 997 : 0);
        ++sent;
    }
    uint8_t data[160];
    size_t size;
    assert(!xiaotai_media_bridge_uplink(&expected, pcm, 320, data, sizeof data, &size));
    assert(f->format == XIAOTAI_FRAME_PCMA && f->size == 160 && !memcmp(data, f->data, size));
    return XIAOTAI_FRAME_OK;
}

static void stream(uint64_t g, unsigned blocks)
{
    assert(xiaotai_signal_take(&waiting, 3000));
    for (unsigned i = 0; i < blocks; ++i) {
        xiaotai_signal_give(&permit);
        assert(xiaotai_signal_take(&waiting, 3000));
        assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, check) ==
               (fail_process || (!bypass && !query_error && i < 2) ? XIAOTAI_FRAME_AGAIN : XIAOTAI_FRAME_OK));
    }
}

static void interrupt_backlog(xiaotai_media_config_t cfg, const char *mode)
{
    const bool park = !strcmp(mode, "park"), stop = !strcmp(mode, "stop");
    probe_overrun = !park;
    CHECK(!xiaotai_signal_init(&paused) && !xiaotai_signal_init(&resumed));
    CHECK(!xiaotai_media_prepare(1, &cfg));
    privacy = park;
    if (park) CHECK(!xiaotai_media_set_inputs(1, true, XIAOTAI_MEDIA_CAMERA_OFF));
    atomic_store(&probe_wait, true);
    CHECK(!xiaotai_media_start(1));
    for (unsigned i = 0; i < (probe_overrun ? 6U : 3U); ++i) {
        CHECK(xiaotai_signal_take(&waiting, 1000));
        CHECK(atomic_load(&pauses) == 0);
        xiaotai_signal_give(&permit);
    }
    CHECK(xiaotai_signal_take(&paused, 1000));
    CHECK(atomic_load(&pauses) == 1);
    xiaotai_media_diagnostics_t diag;
    CHECK(!xiaotai_media_get_diagnostics(1, &diag));
    CHECK(diag.capture_overruns == (probe_overrun ? 1U : 0U));
    if (stop) CHECK(!xiaotai_media_stop(1, 0));
    else if (park) CHECK(!xiaotai_media_set_inputs(1, false, XIAOTAI_MEDIA_CAMERA_OFF));
    else CHECK(!xiaotai_media_set_capture(1, false));
    CHECK(xiaotai_signal_take(&resumed, 1000));
    if (!stop) CHECK(!xiaotai_media_stop(1, 0));
    CHECK(!live && opens == closes && opens == (park ? 2 : 1));
    xiaotai_signal_deinit(&paused);
    xiaotai_signal_deinit(&resumed);
}

static void exercise_filter(xiaotai_media_config_t cfg)
{
    assert(!xiaotai_media_prepare(1, &cfg));
    open_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_media_start(1) == XIAOTAI_MEDIA_NO_MEMORY);
    open_error = XIAOTAI_OK;
    assert(!xiaotai_media_start(1));
    stream(1, 19);
    /* Two paced reads, with runs of seven and ten immediate reads (yield every 2). */
    assert(atomic_load(&pauses) == 8);
    assert(!xiaotai_media_set_capture(1, false));
    assert(xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, check) == XIAOTAI_FRAME_INACTIVE);
    open_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_media_set_capture(1, true) == XIAOTAI_MEDIA_NO_MEMORY);
    open_error = XIAOTAI_OK;
    assert(!xiaotai_media_set_capture(1, true));
    const unsigned before = atomic_load(&pauses);
    stream(1, 9); /* Paced input must never add a yield. */
    assert(atomic_load(&pauses) == before);
    assert(!xiaotai_media_stop(1, 0));
    assert(!live && opens == closes);
    fail_process = true;
    FILE *err_log = tmpfile();
    int saved_err = dup(STDERR_FILENO);
    assert(err_log && saved_err >= 0 && dup2(fileno(err_log), STDERR_FILENO) >= 0);
    assert(!xiaotai_media_prepare(2, &cfg) && !xiaotai_media_start(2));
    stream(2, 4);
    assert(!fflush(stderr) && dup2(saved_err, STDERR_FILENO) >= 0);
    close(saved_err);
    rewind(err_log);
    char err_line[256];
    unsigned aec_errors = 0;
    while (fgets(err_line, sizeof err_line, err_log)) {
        if (strstr(err_line, "E (media)") && strstr(err_line, "aec process failed")) ++aec_errors;
    }
    fclose(err_log);
    assert(aec_errors == 1u);
    xiaotai_media_diagnostics_t d;
    assert(!xiaotai_media_get_diagnostics(2, &d));
    assert(d.audio_drops == 4 && !d.input_samples && !d.audio_read_errors);
    assert(xiaotai_media_stop(2, 0) == XIAOTAI_MEDIA_IO);
    fail_process = false;
    fail_close = true;
    assert(!xiaotai_media_prepare(3, &cfg) && !xiaotai_media_start(3));
    stream(3, 5);
    assert(xiaotai_media_stop(3, 0) == XIAOTAI_MEDIA_IO);
    assert(!live && opens == closes);
    query_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_media_prepare(4, &cfg) == XIAOTAI_MEDIA_NO_MEMORY);
    query_error = XIAOTAI_OK;
    block = 0;
    assert(xiaotai_media_prepare(5, &cfg) == XIAOTAI_MEDIA_UNSUPPORTED);
    block = 512;
    open_error = XIAOTAI_ERR_NOT_SUPPORTED;
    assert(!xiaotai_media_prepare(6, &cfg));
    assert(xiaotai_media_start(6) == XIAOTAI_MEDIA_UNSUPPORTED);
    assert(!xiaotai_media_stop(6, 0) && !live && opens == closes);
}

/* The host log port writes warnings to stderr. Capture only the prepare call. */
static void prepare_passthrough(xiaotai_media_config_t *cfg)
{
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    xiaotai_media_status_t status = xiaotai_media_prepare(1, cfg);
    assert(!fflush(stderr) && dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    assert(status == XIAOTAI_MEDIA_OK);

    rewind(log);
    char line[256];
    unsigned warnings = 0;
    while (fgets(line, sizeof line, log)) {
        if (strstr(line, "W (media)") && strstr(line, "AEC backend unavailable")) ++warnings;
    }
    fclose(log);
    assert(warnings == (bypass ? 0u : 1u));
}

static void without_backend(xiaotai_media_config_t cfg, bool duplex)
{
    query_error = XIAOTAI_ERR_NOT_SUPPORTED;
    cfg.playback = cfg.decode_audio = duplex;
    assert(!xiaotai_signal_init(&played));
    prepare_passthrough(&cfg);
    assert(queries == 1 && !xiaotai_media_start(1));
    stream(1, 6);
    if (duplex) {
        uint8_t data[160];
        for (unsigned i = 0; i < sizeof data; ++i) data[i] = (uint8_t)(i + 17);
        xiaotai_media_frame_t frame = {.format = XIAOTAI_FRAME_PCMA, .data = data, .size = sizeof data};
        assert(xiaotai_media_submit(1, &frame) == XIAOTAI_FRAME_OK);
        assert(xiaotai_signal_take(&played, 3000));
        int16_t decoded[320];
        size_t n;
        assert(!xiaotai_media_bridge_downlink(&expected, data, sizeof data, decoded, 320, &n));
        assert(n == 320 && !memcmp(decoded, playback, sizeof decoded));
    }
    assert(!xiaotai_media_stop(1, 0));
    assert(!live && opens == 1 && closes == 1 && !speaker_open);
    xiaotai_signal_deinit(&played);
}

/* Model a board with a physical speaker tap in the reference slot.
 * Freeze the DAC block at cancellation before letting the reader sample it. */
static void mixed_reference(xiaotai_media_config_t cfg)
{
    uint8_t wav[46] = {'R','I','F','F',38,0,0,0,'W','A','V','E','f','m','t',' ',
                       16,0,0,0,1,0,1,0,0x80,0x3e,0,0,0,0x7d,0,0,
                       2,0,16,0,'d','a','t','a',2,0,0,0,0,32};
    loop_reference = true;
    fail_close = false;
    block = 320;
    open_error = XIAOTAI_OK;
    cfg.decode_audio = cfg.playback = true;
    assert(!xiaotai_signal_init(&played) && !xiaotai_signal_init(&filtered));
    assert(!xiaotai_media_load_prompt(9, wav, sizeof wav));
    assert(!xiaotai_media_prepare(7, &cfg) && !xiaotai_media_start(7));
    for (unsigned g = 1; g <= 3; ++g) {
        assert(!xiaotai_media_set_output(g == 3 ? 0 : 100, g == 2));
        expected_reference = g == 1 ? 4096 : 0;
        assert(!xiaotai_media_mix_start(7, g, 9, 0));
        assert(xiaotai_signal_take(&played, 3000));
        assert(!xiaotai_media_mix_cancel(7, g));
        (void)xiaotai_signal_take(&played, 0);
        xiaotai_signal_give(&permit);
        assert(xiaotai_signal_take(&filtered, 3000));
    }
    assert(!xiaotai_media_stop(7, 0));
    assert(!xiaotai_media_load_prompt(0, NULL, 0));
    xiaotai_signal_deinit(&played);
    xiaotai_signal_deinit(&filtered);
}

static xiaotai_frame_result_t quiet(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == (history ? 9u : 8u) && f->size == 160);
    for (unsigned i = 0; i < 160; ++i) assert(f->data[i] == 0xd5);
    return XIAOTAI_FRAME_OK;
}

static void privacy_filter(xiaotai_media_config_t cfg)
{
    /* Five 320-sample reads leave 64 input samples and a pending output
     * queue in the 512-sample AEC. Reopen with both queues empty. */
    loop_reference = false;
    const uint64_t g = history ? 9 : 8;
    privacy = true;
    private_sample = 24000;
    block = 512;
    (void)xiaotai_signal_take(&waiting, 0);
    assert(!xiaotai_media_prepare(g, &cfg));
    if (!history) assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_start(g) && xiaotai_signal_take(&waiting, 3000));
    for (unsigned i = 0; i < 10; ++i) {
        if (i == 5) {
            if (history) assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
            release_read = true;
            assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
            if (!release_read) {
                assert(xiaotai_signal_take(&waiting, 3000));
                assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, quiet));
                continue;
            }
            release_read = false;
        }
        if (i == 6) private_sample = 0;
        xiaotai_signal_give(&permit);
        assert(xiaotai_signal_take(&waiting, 3000));
        if (history && i < 5) continue;
        assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, quiet) ==
               (i < 2 || i == 5 ? XIAOTAI_FRAME_AGAIN : XIAOTAI_FRAME_OK));
    }
    assert(!xiaotai_media_stop(g, 0));
}

static xiaotai_frame_result_t save_packet(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert((g == 1 || g == 2) && f->size == sizeof encoded);
    received_stamp = f->timestamp_ms;
    memcpy(encoded, f->data, sizeof encoded);
    return XIAOTAI_FRAME_OK;
}

static unsigned marker(unsigned i) { return 1024U * (i + 1U); }

static void read_marker(int16_t value)
{
    private_sample = value;
    xiaotai_signal_give(&permit);
    assert(xiaotai_signal_take(&waiting, 3000));
}

/* Physical reads are paced here, not by a virtual clock. The 512-sample
 * mock copies its input so that any extra onset delay belongs to the FIFO. */
static void capture_toggle(void)
{
    /* Non-packet calls use set_capture, which restarts both shared devices.
     * Five settling reads plus three 320-sample reads prime a 512-point AEC. */
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .playback = true, .decode_audio = true};
    assert(!xiaotai_media_prepare(1, &cfg));
    assert(!xiaotai_media_start(1) && xiaotai_signal_take(&waiting, 3000));
    for (unsigned i = 0; i < 9; ++i) read_marker(-24000);
    assert(!xiaotai_media_set_capture(1, false));
    assert(xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet) == XIAOTAI_FRAME_INACTIVE);
    release_read = true;
    assert(!xiaotai_media_set_capture(1, true));
    assert(!release_read && xiaotai_signal_take(&waiting, 3000));
    assert(opens == 2 && closes == 1 && speaker_changes == 3 && speaker_open);
    for (unsigned i = 1; i <= 10; ++i) {
        read_marker(marker(i));
        int r = xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet);
        if (i < 8) {
            assert(r == XIAOTAI_FRAME_AGAIN);
            continue;
        }
        assert(!r);
        int16_t pcm[320];
        uint8_t reference[160];
        size_t n = 0;
        for (unsigned j = 0; j < 320; ++j) pcm[j] = marker(i - 2);
        assert(!xiaotai_media_bridge_uplink(&expected, pcm, 320, reference, sizeof reference, &n));
        assert(n == sizeof encoded && !memcmp(reference, encoded, n));
    }
    assert(!xiaotai_media_stop(1, 0) && !speaker_open && opens == closes && !live);
}

static void ptt_toggle(void)
{
    const xiaotai_media_config_t cfg = {.capture = true, .playback = true, .decode_audio = true};
    assert(!xiaotai_media_prepare_profile(2, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(2) && xiaotai_signal_take(&waiting, 3000));
    const unsigned changes = speaker_changes;
    read_marker(-24000);
    for (unsigned press = 0; press < 2; ++press) {
        /* The first press crosses the second cold read. The next is warm.
         * Leave a partial filter block and a queued packet across release. */
        release_read = true;
        assert(!xiaotai_media_set_capture(2, true));
        assert(!release_read && xiaotai_signal_take(&waiting, 3000));
        const unsigned settle = press ? 0 : 3;
        for (unsigned i = 0; i < settle + 4; ++i) {
            read_marker(i < settle ? -24000 : (int16_t)marker(press + 1));
            if (i == settle + 3) break;
            int result = xiaotai_media_take(2, XIAOTAI_FRAME_AUDIO, save_packet);
            if (i < settle + 2) assert(result == XIAOTAI_FRAME_AGAIN);
            else {
                assert(!result);
                for (unsigned j = 0; j < sizeof encoded; ++j)
                    assert(encoded[j] == xiaotai_media_alaw_encode_sample(marker(press + 1)));
            }
        }
        assert(speaker_open && speaker_changes == changes);
        assert(!xiaotai_media_set_capture(2, false));
        read_marker(-24000);
        assert(xiaotai_media_take(2, XIAOTAI_FRAME_AUDIO, save_packet) == XIAOTAI_FRAME_INACTIVE);
    }
    release_read = fail_reader = true;
    assert(xiaotai_media_set_capture(2, true) == XIAOTAI_MEDIA_NO_MEMORY);
    assert(!live && opens == closes && speaker_open && speaker_changes == changes);
    fail_reader = false;
    assert(!xiaotai_media_stop(2, 0) && !speaker_open);
}

static void resume_case(const char *mode)
{
    const bool cold = !strcmp(mode, "cold");
    const bool short_press = !strcmp(mode, "short");
    const bool early = !strcmp(mode, "early");
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .playback = !cold, .decode_audio = !cold};
    assert(!xiaotai_media_prepare(1, &cfg));
    assert(!xiaotai_media_set_inputs(1, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_start(1) && xiaotai_signal_take(&waiting, 3000));
    for (unsigned i = 0; i < (early ? 1U : 9U); ++i) {
        read_marker(-24000 + 512 * (int)i);
        int r = xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet);
        if (i < (bypass ? 5U : 7U)) assert(r == XIAOTAI_FRAME_AGAIN);
        else {
            assert(!r);
            for (unsigned j = 0; j < sizeof encoded; ++j) assert(encoded[j] == 0xd5);
        }
    }
    fail_rx = !strcmp(mode, "rx");
    fail_reader = !strcmp(mode, "reader");
    if (!strcmp(mode, "filter")) open_error = XIAOTAI_ERR_NO_MEM;
    release_read = true;
    int64_t request = __real_xiaotai_time_us();
    int result = xiaotai_media_set_inputs(1, false, XIAOTAI_MEDIA_CAMERA_OFF);
    int64_t returned = __real_xiaotai_time_us();
    assert(!release_read && speaker_changes == (unsigned)!cold);
    if (fail_rx || fail_reader || open_error) {
        assert(result == XIAOTAI_MEDIA_IO && !live && opens == closes);
        assert(xiaotai_media_set_inputs(1, false, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_IO);
        int r = xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet);
        assert(r == XIAOTAI_FRAME_AGAIN || r == XIAOTAI_FRAME_OK);
        if (!r) for (unsigned j = 0; j < sizeof encoded; ++j) assert(encoded[j] == 0xd5);
        assert(xiaotai_media_stop(1, 0) == XIAOTAI_MEDIA_IO && !speaker_open);
        return;
    }
    assert(!result && xiaotai_signal_take(&waiting, 3000));
    assert(!xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet));
    for (unsigned j = 0; j < sizeof encoded; ++j) assert(encoded[j] == 0xd5);
    xiaotai_media_diagnostics_t before, after;
    assert(!xiaotai_media_get_diagnostics(1, &before));
    /* Early reopen has one completed read plus the read crossing the
     * switch. Three of five cold blocks still need to be retired. */
    const unsigned settle = cold ? 5U : early ? 3U : 0U;
    const unsigned lag = bypass ? 0U : 448U;
    const unsigned delay = settle + lag / 320;
    unsigned first = 0, stale = 0, fills = 0;
    const unsigned length = short_press ? 3U : 10U;
    for (unsigned i = 1; i <= length; ++i) {
        xiaotai_delay_ms(20);
        read_marker(marker(i));
        assert(!xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet));
        assert(!xiaotai_media_get_diagnostics(1, &after));
        bool silence = true;
        for (size_t j = 0; j < sizeof encoded; ++j) silence &= encoded[j] == 0xd5;
        if (silence) ++fills;
        else {
            if (!first) first = i;
            int16_t pcm[320];
            uint8_t reference[160];
            size_t size = 0;
            for (unsigned j = 0; j < 320; ++j) {
                unsigned pos = (i - 1) * 320 + j;
                pcm[j] = pos < settle * 320 + lag ? 0 : marker(1 + (pos - lag) / 320);
            }
            assert(!xiaotai_media_bridge_uplink(&expected, pcm, 320, reference, sizeof reference, &size));
            if (i <= delay || size != sizeof encoded || memcmp(encoded, reference, sizeof encoded)) ++stale;
        }
        fprintf(stderr, "%s block=%u byte=%u fill=%u samples=%llu wall_us=%lld open_us=%lld\n", mode, i,
                encoded[100], silence, (unsigned long long)(after.input_samples - before.input_samples),
                (long long)(__real_xiaotai_time_us() - request), (long long)(returned - request));
    }
    if (short_press) assert(!xiaotai_media_set_inputs(1, true, XIAOTAI_MEDIA_CAMERA_OFF));
    fprintf(stderr, "%s first=%u fills=%u wrong=%u\n", mode, first, fills, stale);
    assert(first == delay + 1 && fills == delay && !stale);
    assert(!before.input_samples);
    assert(after.input_samples - before.input_samples == (length - settle) * 320U - lag && !after.audio_drops);
    assert(!xiaotai_media_stop(1, 0) && !speaker_open && !live && opens == closes);
}

/* Capture the production bridge input before decimation and A-law quantization. */
static int16_t observed[320];
static bool bridged;
xiaotai_err_t __real_xiaotai_media_bridge_uplink(xiaotai_media_bridge_t *, const int16_t *, size_t,
                                                 uint8_t *, size_t, size_t *);
xiaotai_err_t __wrap_xiaotai_media_bridge_uplink(xiaotai_media_bridge_t *b, const int16_t *pcm, size_t count,
                                                 uint8_t *data, size_t cap, size_t *n)
{
    if (onset && b != &expected) {
        assert(count == 320);
        memcpy(observed, pcm, sizeof observed);
        bridged = true;
    }
    return __real_xiaotai_media_bridge_uplink(b, pcm, count, data, cap, n);
}

/* Consecutive presses on one session. Each read spans 320 distinct samples.
 * The last packet is either taken before mute or invalidated while queued. */
static void sweep(void)
{
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .playback = true, .decode_audio = true};
    assert(!xiaotai_media_prepare(1, &cfg));
    assert(!xiaotai_media_set_inputs(1, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_start(1) && xiaotai_signal_take(&waiting, 3000));
    for (unsigned i = 0; i < 9; ++i) {
        read_marker(-24000);
        if (!xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet))
            for (unsigned k = 0; k < 160; ++k) assert(encoded[k] == 0xd5);
    }
    const int lag = bypass || independent ? 0 : 448;
    const int settle = independent ? 320 : 0;
    const int delay = history ? 512 : 0;
    for (int trial = 0; trial < 16; ++trial) {
        int length = 1 + trial / 2, drop_last = trial % 2;
        int origin = 1000 + trial * 1600;
        private_sample = -20000;
        release_read = true;
        int64_t start_us = __real_xiaotai_time_us();
        assert(!xiaotai_media_set_inputs(1, false, XIAOTAI_MEDIA_CAMERA_OFF));
        assert(!release_read && xiaotai_signal_take(&waiting, 3000));
        assert(!xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet));
        for (unsigned k = 0; k < 160; ++k) assert(encoded[k] == 0xd5);
        for (int i = 0; i < length; ++i) {
            bridged = false;
            xiaotai_delay_ms(20);
            read_marker(origin + i * 320);
            int16_t pcm[320] = {0};
            int offset = i * 320 - lag - delay;
            for (int k = 0; k < 320; ++k)
                if (offset + k >= settle) pcm[k] = origin + offset + k;
            assert(bridged == ((i + 1) * 320 > lag + settle));
            if (bridged) assert(!memcmp(observed, pcm, sizeof pcm));
            if (drop_last && i + 1 == length) break;
            uint8_t reference[160];
            size_t size = sizeof reference;
            /* Synthetic ticks bypass the decimator, including its first-sample initialization. */
            if (bridged) assert(!xiaotai_media_bridge_uplink(&expected, pcm, 320, reference, sizeof reference, &size));
            else memset(reference, 0xd5, size);
            assert(!xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet));
            assert(size == 160 && !memcmp(encoded, reference, size));
            fprintf(stderr, "length=%d drop_last=%d tick=%d first=%d last=%d stamp=%u recv_us=%lld\n",
                    length, drop_last, i + 1, pcm[offset < 0 && offset > -320 ? -offset : 0], pcm[319],
                    received_stamp, (long long)(__real_xiaotai_time_us() - start_us));
        }
        assert(!xiaotai_media_set_inputs(1, true, XIAOTAI_MEDIA_CAMERA_OFF));
        assert(xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet) == XIAOTAI_FRAME_AGAIN);
        read_marker(-18000);
        assert(!xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, save_packet));
        for (unsigned k = 0; k < 160; ++k) assert(encoded[k] == 0xd5);
    }
    xiaotai_media_diagnostics_t diag;
    assert(!xiaotai_media_get_diagnostics(1, &diag) && !diag.audio_drops);
    assert(!xiaotai_media_stop(1, 0) && opens == closes && !live && !speaker_open);
}

int main(int argc, char **argv)
{
    onset = privacy = argc == 3;
    dual = onset && !strcmp(argv[2], "dual");
    bypass = (onset && !strcmp(argv[2], "raw")) || (argc > 1 && !strcmp(argv[1], "bypass"));
    CHECK(!xiaotai_signal_init(&waiting) && !xiaotai_signal_init(&permit));
    CHECK(!xiaotai_hal_init());
    xiaotai_media_config_t cfg = {.capture = true, .transmit = true};
    if (onset && !strcmp(argv[1], "sweep")) {
        ramp = true;
        mono = bypass = !strcmp(argv[2], "mono");
        independent = !strcmp(argv[2], "independent");
        if (independent) block = 320;
        dual = independent || strstr(argv[2], "dual") != NULL;
        history = strstr(argv[2], "delay") != NULL;
        sweep();
    } else if (onset && !strcmp(argv[1], "capture")) {
        capture_toggle();
        ptt_toggle();
    } else if (onset) {
        resume_case(argv[1]);
    } else if (argc == 2 && (!strcmp(argv[1], "park") || !strcmp(argv[1], "stop") || !strcmp(argv[1], "epoch"))) {
        interrupt_backlog(cfg, argv[1]);
    } else if (bypass) {
        prepare_passthrough(&cfg);
        assert(!xiaotai_media_start(1));
        stream(1, 6);
        assert(!xiaotai_media_stop(1, 0) && opens == closes);
    } else if (argc > 1) {
        without_backend(cfg, !strcmp(argv[1], "duplex"));
    } else {
        exercise_filter(cfg);
        mixed_reference(cfg);
        privacy_filter(cfg);
        history = true;
        privacy_filter(cfg);
    }
    xiaotai_signal_deinit(&waiting);
    xiaotai_signal_deinit(&permit);
    return 0;
}
