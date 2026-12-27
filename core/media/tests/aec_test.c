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
#include <string.h>
#include <unistd.h>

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
static bool loop_reference;
static int16_t expected_reference;
static xiaotai_signal_t filtered;
static xiaotai_signal_t played;
static unsigned opens, closes, offset;
static int base;
static xiaotai_signal_t waiting, permit;
static xiaotai_media_bridge_t expected;
static unsigned sent;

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
    filter.samples = 0;
    *out = &filter;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_audio_aec_process(xiaotai_hal_audio_aec_t *handle, const int16_t *mic,
                                           const int16_t *ref, int16_t *clean, size_t count)
{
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
    assert(bytes == 320 * 3 * sizeof(int16_t));
    xiaotai_signal_give(&waiting);
    if (!xiaotai_signal_take(&permit, 100)) return XIAOTAI_ERR_TIMEOUT;
    int16_t *pcm = data;
    for (unsigned i = 0; i < 320; ++i) {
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
    if (bypass) m.desc.roles[0] = XIAOTAI_CHANNEL_UNUSED;
    return i ? NULL : &m;
}

static xiaotai_err_t speaker_toggle(void *p)
{
    (void)p;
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
        .info = {.max_write_frames = 320, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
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

static void exercise_filter(xiaotai_media_config_t cfg)
{
    assert(!xiaotai_media_prepare(1, &cfg));
    open_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_media_start(1) == XIAOTAI_MEDIA_NO_MEMORY);
    open_error = XIAOTAI_OK;
    assert(!xiaotai_media_start(1));
    stream(1, 19);
    assert(!xiaotai_media_set_capture(1, false));
    assert(xiaotai_media_take(1, XIAOTAI_FRAME_AUDIO, check) == XIAOTAI_FRAME_INACTIVE);
    open_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_media_set_capture(1, true) == XIAOTAI_MEDIA_NO_MEMORY);
    open_error = XIAOTAI_OK;
    assert(!xiaotai_media_set_capture(1, true));
    stream(1, 9);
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

int main(int argc, char **argv)
{
    bypass = argc > 1 && !strcmp(argv[1], "bypass");
    assert(!xiaotai_signal_init(&waiting) && !xiaotai_signal_init(&permit));
    assert(!xiaotai_hal_init());
    xiaotai_media_config_t cfg = {.capture = true, .transmit = true};
    if (bypass) {
        prepare_passthrough(&cfg);
        assert(!xiaotai_media_start(1));
        stream(1, 6);
        assert(!xiaotai_media_stop(1, 0) && opens == closes);
    } else if (argc > 1) {
        without_backend(cfg, !strcmp(argv[1], "duplex"));
    } else {
        exercise_filter(cfg);
        mixed_reference(cfg);
    }
    xiaotai_signal_deinit(&waiting);
    xiaotai_signal_deinit(&permit);
    return 0;
}
