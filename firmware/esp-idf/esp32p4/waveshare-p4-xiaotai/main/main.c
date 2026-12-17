// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4 3.5" board (chip revision 3.x), 3.0 basic build: brings
 * up the board table through the hardware abstraction, checks it against the
 * product's needs, starts the framework with the desk sample and runs its
 * fixed self-test (the same script as the Windows sample and the ESP32-S31
 * build), and checks the display (a test picture, the backlight and one touch
 * poll), the audio (capture levels, silent playback), the camera (a few
 * frames with their pixel statistics), the main key (idle level) and the
 * network: the
 * coprocessor's bring-up and identity through the network part, then the
 * Wi-Fi station (wifi_check.c). Everything goes to the console on UART0. */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "wifi_check.h"

/* products/waveshare-p4-basic: ai_talk on a touch screen with voice, online. */
#define PRODUCT_NEEDS (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH | \
                       XIAOTAI_NEED_KEY | XIAOTAI_NEED_CAMERA | XIAOTAI_NEED_NETWORK)

static void line(const char *text, void *ctx)
{
    (void)ctx;
    printf("%s\n", text);
}

static void report_line(void *ctx, const char *text) { line(text, ctx); }

static uint16_t rgb565_wire(uint8_t r, uint8_t g, uint8_t b)
{
    const uint16_t v = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
    return (uint16_t)((v >> 8) | (v << 8)); /* XIAOTAI_DISPLAY_SWAP_BYTES: high byte first */
}

/* Bring-up picture: eight colour bars, a white 40-pixel grid and a frame. */
static uint16_t test_pixel(unsigned x, unsigned y, unsigned width, unsigned height)
{
    static const uint8_t bars[8][3] = {{255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
                                       {255, 0, 255}, {255, 0, 0}, {0, 0, 255}, {0, 0, 0}};
    if (x < 2 || y < 2 || x >= width - 2 || y >= height - 2) return rgb565_wire(255, 128, 0);
    if (x % 40 == 0 || y % 40 == 0) return rgb565_wire(255, 255, 255);
    const uint8_t *c = bars[x * 8 / width];
    return rgb565_wire(c[0], c[1], c[2]);
}

/* Opens display 0, draws the picture strip by strip, turns the backlight on
 * and polls the touch once. Returns the number of failed steps. */
static unsigned display_check(void)
{
    const xiaotai_display_t *display = xiaotai_hal_display(0);
    if (!display) {
        printf("display: none\n");
        return 1;
    }
    unsigned failures = 0;
    const xiaotai_display_desc_t *desc = &display->desc;
    int64_t began = xiaotai_time_us();
    xiaotai_err_t err = display->open(display->self, NULL);
    printf("display open 0x%x in %u ms: %ux%u rgb565, touch %s\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)desc->width, (unsigned)desc->height,
           desc->touch ? "yes" : "no");
    if (err != XIAOTAI_OK) return 1;
    const unsigned rows = desc->transfer_pixels / desc->width;
    uint16_t *strip = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, desc->buffer_align ? desc->buffer_align : 4,
                                          (size_t)rows * desc->width * sizeof(uint16_t));
    if (!strip) {
        printf("display strip: no memory\n");
        return 1;
    }
    unsigned strips = 0;
    began = xiaotai_time_us();
    for (unsigned y = 0; y < desc->height; y += rows) {
        const unsigned n = desc->height - y < rows ? desc->height - y : rows;
        for (unsigned r = 0; r < n; ++r)
            for (unsigned x = 0; x < desc->width; ++x)
                strip[r * desc->width + x] = test_pixel(x, y + r, desc->width, desc->height);
        const xiaotai_rect_t area = {0, (uint16_t)y, desc->width, (uint16_t)n};
        err = display->present(display->self, &area, strip);
        if (err != XIAOTAI_OK) {
            printf("display present at row %u: 0x%x\n", y, (unsigned)err);
            ++failures;
            break;
        }
        ++strips;
    }
    printf("display frame: %u strips of %u rows in %u ms\n", strips, rows,
           (unsigned)((xiaotai_time_us() - began) / 1000));
    xiaotai_mem_free(strip);
    err = display->set_backlight ? display->set_backlight(display->self, 100) : XIAOTAI_OK;
    printf("display backlight 100%%: 0x%x\n", (unsigned)err);
    if (err != XIAOTAI_OK) ++failures;
    if (display->read_touch) {
        xiaotai_touch_point_t point = {0};
        size_t count = 0;
        err = display->read_touch(display->self, &point, 1, &count);
        printf("touch poll: 0x%x, %u point(s)\n", (unsigned)err, (unsigned)count);
        if (err != XIAOTAI_OK) ++failures;
    }
    return failures;
}

#define AUDIO_CAPTURE_MS 400U
#define AUDIO_PLAYBACK_MS 200U

/* Opens microphone 0, drops the start transient, reads AUDIO_CAPTURE_MS and
 * prints RMS and peak-to-peak per channel (overruns counted over that window); then opens speaker 0 with the
 * amplifier off and writes AUDIO_PLAYBACK_MS of silence. The playback counts
 * underruns from the first write on: before it the shared clock already runs
 * the output with nothing queued, which the counter records too. Returns the
 * number of failed steps (a microphone channel that reads all zero is one). */
static unsigned audio_check(void)
{
    const xiaotai_audio_input_t *mic = xiaotai_hal_audio_input(0);
    const xiaotai_audio_output_t *speaker = xiaotai_hal_audio_output(0);
    if (!mic || !speaker) {
        printf("audio: microphone %s, speaker %s\n", mic ? "yes" : "none", speaker ? "yes" : "none");
        return 1;
    }
    unsigned failures = 0;
    const unsigned channels = mic->desc.channels;
    const unsigned block = mic->info.block_frames ? mic->info.block_frames : 240;
    const size_t block_bytes = (size_t)block * channels * sizeof(int16_t);
    int16_t *pcm = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 4, block_bytes);
    if (!pcm || channels == 0 || channels > XIAOTAI_AUDIO_CHANNELS_MAX) {
        printf("audio buffer: no memory\n");
        xiaotai_mem_free(pcm);
        return 1;
    }
    int64_t began = xiaotai_time_us();
    xiaotai_err_t err = mic->open(mic->self);
    printf("audio input open 0x%x in %u ms: %u Hz x%u\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)mic->desc.rate_hz, channels);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(pcm);
        return 1;
    }
    const unsigned settle_blocks = (mic->info.settle_ms * mic->desc.rate_hz / 1000U + block - 1) / block;
    const unsigned capture_blocks = (AUDIO_CAPTURE_MS * mic->desc.rate_hz / 1000U + block - 1) / block;
    double sum[XIAOTAI_AUDIO_CHANNELS_MAX] = {0};
    int min[XIAOTAI_AUDIO_CHANNELS_MAX], max[XIAOTAI_AUDIO_CHANNELS_MAX];
    for (unsigned c = 0; c < channels; ++c) {
        min[c] = INT16_MAX;
        max[c] = INT16_MIN;
    }
    unsigned read_errors = 0, frames = 0;
    xiaotai_audio_stats_t in_first = {0}, in_last = {0};
    for (unsigned b = 0; b < settle_blocks + capture_blocks; ++b) {
        if (b == settle_blocks) mic->stats(mic->self, &in_first);
        size_t size = 0;
        err = mic->read(mic->self, pcm, block_bytes, &size);
        if (err != XIAOTAI_OK || size != block_bytes) {
            ++read_errors;
            continue;
        }
        if (b < settle_blocks) continue;
        for (unsigned f = 0; f < block; ++f)
            for (unsigned c = 0; c < channels; ++c) {
                const int v = pcm[f * channels + c];
                sum[c] += (double)v * v;
                if (v < min[c]) min[c] = v;
                if (v > max[c]) max[c] = v;
            }
        frames += block;
    }
    mic->stats(mic->self, &in_last);
    const unsigned overruns = (unsigned)(in_last.overruns - in_first.overruns);
    printf("audio capture: %u ms after %u ms settle, %u frames, %u read errors, %u overruns while reading\n",
           (unsigned)(frames * 1000U / mic->desc.rate_hz), (unsigned)mic->info.settle_ms, frames, read_errors,
           overruns);
    if (read_errors || overruns || frames == 0) ++failures;
    for (unsigned c = 0; c < channels && frames; ++c) {
        const xiaotai_channel_role_t role = mic->desc.roles[c];
        const unsigned rms = (unsigned)sqrt(sum[c] / frames);
        const unsigned p2p = (unsigned)(max[c] - min[c]);
        printf("audio channel %u (%s): rms %u, peak-to-peak %u (min %d max %d)\n", c,
               role == XIAOTAI_CHANNEL_MIC ? "mic" : role == XIAOTAI_CHANNEL_REFERENCE ? "reference" : "other",
               rms, p2p, min[c], max[c]);
        if (role == XIAOTAI_CHANNEL_MIC && (rms == 0 || p2p == 0)) ++failures;
    }

    began = xiaotai_time_us();
    err = speaker->open(speaker->self);
    printf("audio output open 0x%x in %u ms: %u Hz x%u\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)speaker->desc.rate_hz,
           (unsigned)speaker->desc.channels);
    if (err != XIAOTAI_OK) {
        ++failures;
    } else {
        const unsigned out_frames = speaker->info.max_write_frames ? speaker->info.max_write_frames : block;
        const size_t out_bytes = (size_t)out_frames * speaker->desc.channels * sizeof(int16_t);
        int16_t *silence = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 4, out_bytes);
        unsigned writes = 0, write_errors = 0;
        xiaotai_audio_stats_t first = {0}, last = {0};
        if (!silence) {
            ++failures;
        } else {
            const unsigned total = (AUDIO_PLAYBACK_MS * speaker->desc.rate_hz / 1000U + out_frames - 1) / out_frames;
            began = xiaotai_time_us();
            for (unsigned w = 0; w < total; ++w) {
                memset(silence, 0, out_bytes);
                if (speaker->write(speaker->self, silence, out_bytes) == XIAOTAI_OK)
                    ++writes;
                else
                    ++write_errors;
                if (w == 0) speaker->stats(speaker->self, &first);
            }
            speaker->stats(speaker->self, &last);
            const unsigned underruns = (unsigned)(last.overruns - first.overruns);
            printf("audio playback: %u silent blocks of %u frames in %u ms, %u write errors, "
                   "%u underruns while writing (amplifier off)\n",
                   writes, out_frames, (unsigned)((xiaotai_time_us() - began) / 1000), write_errors, underruns);
            if (write_errors || underruns) ++failures;
            xiaotai_mem_free(silence);
        }
    }
    xiaotai_audio_stats_t in_stats = {0}, out_stats = {0};
    mic->stats(mic->self, &in_stats);
    speaker->stats(speaker->self, &out_stats);
    printf("audio stats since boot: capture overruns %u errors %u; playback underruns %u errors %u\n",
           (unsigned)in_stats.overruns, (unsigned)in_stats.errors, (unsigned)out_stats.overruns,
           (unsigned)out_stats.errors);
    if (in_stats.errors || out_stats.errors) ++failures;
    if (speaker->close(speaker->self) != XIAOTAI_OK) ++failures;
    if (mic->close(mic->self) != XIAOTAI_OK) ++failures;
    xiaotai_mem_free(pcm);
    return failures;
}

#define CAMERA_FRAMES 3U
#define CAMERA_WAIT_MS 3000U

/* Powers camera 0, opens its one mode, takes CAMERA_FRAMES frames and prints
 * their size and byte statistics (a live image path gives non-zero, varied
 * bytes), then closes and powers it down. Returns the number of failed steps. */
static unsigned camera_check(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera) {
        printf("camera: none\n");
        return 1;
    }
    unsigned failures = 0;
    int64_t began = xiaotai_time_us();
    xiaotai_err_t err = camera->set_power(camera->self, true);
    printf("camera power on 0x%x in %u ms\n", (unsigned)err, (unsigned)((xiaotai_time_us() - began) / 1000));
    if (err != XIAOTAI_OK) return 1;
    const xiaotai_camera_mode_t mode = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                        .format = XIAOTAI_CAMERA_YUV420_PAIRED};
    began = xiaotai_time_us();
    err = camera->open(camera->self, &mode);
    printf("camera open 0x%x in %u ms: %ux%u yuv420\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)mode.width, (unsigned)mode.height);
    if (err != XIAOTAI_OK) {
        (void)camera->close(camera->self);
        (void)camera->set_power(camera->self, false);
        return 1;
    }
    unsigned frames = 0;
    began = xiaotai_time_us();
    while (frames < CAMERA_FRAMES && xiaotai_time_us() - began < (int64_t)CAMERA_WAIT_MS * 1000) {
        xiaotai_camera_frame_t frame;
        err = camera->borrow(camera->self, &frame);
        if (err == XIAOTAI_ERR_NOT_FOUND) {
            xiaotai_delay_ms(10);
            continue;
        }
        if (err != XIAOTAI_OK) {
            printf("camera borrow 0x%x\n", (unsigned)err);
            ++failures;
            break;
        }
        uint8_t lo = 255, hi = 0;
        uint64_t sum = 0;
        size_t nonzero = 0;
        for (size_t i = 0; i < frame.size; ++i) {
            const uint8_t v = frame.data[i];
            if (v < lo) lo = v;
            if (v > hi) hi = v;
            sum += v;
            nonzero += v != 0;
        }
        ++frames;
        printf("camera frame %u: %ux%u, %u bytes, sequence %u, skipped %u, bytes min %u max %u mean %u, "
               "non-zero %u%%\n", frames, (unsigned)frame.width, (unsigned)frame.height, (unsigned)frame.size,
               (unsigned)frame.sequence, (unsigned)frame.skipped, (unsigned)lo, (unsigned)hi,
               (unsigned)(frame.size ? sum / frame.size : 0), (unsigned)(frame.size ? nonzero * 100 / frame.size : 0));
        if (!frame.size || hi == lo) ++failures;
        err = camera->release(camera->self, &frame);
        if (err != XIAOTAI_OK) {
            printf("camera release 0x%x\n", (unsigned)err);
            ++failures;
            break;
        }
    }
    printf("camera: %u/%u frames in %u ms\n", frames, CAMERA_FRAMES, (unsigned)((xiaotai_time_us() - began) / 1000));
    if (frames < CAMERA_FRAMES) ++failures;
    err = camera->close(camera->self);
    const xiaotai_err_t off = camera->set_power(camera->self, false);
    printf("camera close 0x%x, power off 0x%x\n", (unsigned)err, (unsigned)off);
    if (err != XIAOTAI_OK || off != XIAOTAI_OK) ++failures;
    return failures;
}

/* Opens input 0 (the main key) and polls it for 200 ms untouched: no event
 * is expected. Returns the number of failed steps. */
static unsigned key_check(void)
{
    const xiaotai_input_t *key = xiaotai_hal_input(0);
    if (!key) {
        printf("key: none\n");
        return 1;
    }
    const xiaotai_err_t err = key->open(key->self);
    uint32_t events = 0;
    for (unsigned i = 0; i < 20; ++i) {
        events |= key->poll(key->self);
        xiaotai_delay_ms(XIAOTAI_INPUT_POLL_MS);
    }
    printf("key %s open 0x%x, 200 ms of polls untouched: events 0x%x\n", key->desc.role, (unsigned)err,
           (unsigned)events);
    return err != XIAOTAI_OK || events ? 1 : 0;
}

static const char *stage_name(xiaotai_network_stage_t stage)
{
    switch (stage) {
    case XIAOTAI_NETWORK_CHECKING: return "checking";
    case XIAOTAI_NETWORK_READY: return "ready";
    case XIAOTAI_NETWORK_NO_LINK: return "no link";
    case XIAOTAI_NETWORK_UNSUPPORTED: return "unsupported firmware";
    default: return "other";
    }
}

static void network_progress(xiaotai_network_stage_t stage, uint8_t percent, void *ctx)
{
    (void)ctx;
    printf("network part: %s (%u%%)\n", stage_name(stage), (unsigned)percent);
}

/* Runs the network part's prepare() (coprocessor link and identity) and reads
 * the identity back. Returns the number of failed steps. */
static unsigned network_check(void)
{
    const xiaotai_network_t *network = xiaotai_hal_network(0);
    if (!network || !network->prepare || !network->coprocessor_info) {
        printf("network: none\n");
        return 1;
    }
    const int64_t began = xiaotai_time_us();
    xiaotai_err_t err = network->prepare(network->self, false, network_progress, NULL);
    printf("network prepare 0x%x in %u ms (kind %u)\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)network->desc.kind);
    if (err != XIAOTAI_OK) return 1;
    xiaotai_coprocessor_info_t info;
    err = network->coprocessor_info(network->self, true, &info);
    if (err != XIAOTAI_OK) {
        printf("coprocessor info 0x%x\n", (unsigned)err);
        return 1;
    }
    printf("coprocessor info: project %s, version %s, sdk %s, protocol %s, elf sha256 %.16s\n", info.project,
           info.version, info.platform, info.protocol, info.elf_sha256);
    return 0;
}

static void print_memory(void)
{
    xiaotai_mem_stats_t internal, bulk;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &bulk);
    xiaotai_mem_failure_t failure;
    xiaotai_mem_failure(&failure);
    printf("memory internal free %u min %u largest %u; bulk%s free %u min %u; alloc failures %u%s\n",
           (unsigned)internal.free, (unsigned)internal.minimum_free, (unsigned)internal.largest_block,
           xiaotai_mem_has_external() ? " (PSRAM)" : "", (unsigned)bulk.free, (unsigned)bulk.minimum_free,
           (unsigned)failure.failures, failure.installed ? "" : " (hook not installed)");
}

void app_main(void)
{
    printf("xiaotai 3.0 basic: Waveshare ESP32-P4\n");
    const xiaotai_err_t hal = xiaotai_hal_init();
    xiaotai_board_identity_t identity;
    xiaotai_hal_identity(&identity);
    printf("hal init 0x%x: %s rev %s (%s, %s)\n", (unsigned)hal, identity.model, identity.revision,
           identity.profile_model, identity.profile_chip);
    xiaotai_hal_report(report_line, NULL);
    uint32_t missing = 0;
    const xiaotai_err_t need = xiaotai_hal_require(PRODUCT_NEEDS, &missing);
    printf("product needs 0x%" PRIx32 ": %s, missing 0x%" PRIx32 "\n", (uint32_t)PRODUCT_NEEDS,
           need == XIAOTAI_OK ? "met" : "not met", missing);

    const unsigned display_failures = display_check();
    printf("display check: %u failures\n", display_failures);
    const unsigned audio_failures = audio_check();
    printf("audio check: %u failures\n", audio_failures);
    const unsigned camera_failures = camera_check();
    printf("camera check: %u failures\n", camera_failures);
    const unsigned key_failures = key_check();
    printf("key check: %u failures\n", key_failures);
    const unsigned network_failures = network_check();
    printf("network check: %u failures\n", network_failures);
    xiaotai_hal_report(report_line, NULL);

    const xiaotai_module_t *modules[] = {xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    if (xiaotai_framework_start(&config) != XIAOTAI_OK || xiaotai_desk_console_init(line, NULL) != XIAOTAI_OK) {
        printf("framework start failed\n");
        return;
    }
    const unsigned passed = xiaotai_desk_console_selftest();
    printf("xiaotai 3.0 basic self-test: %u/%u\n", passed, (unsigned)XIAOTAI_DESK_CONSOLE_STEPS);
    /* After the framework: the credentials are read through its key-value store. */
    const unsigned wifi_failures = network_failures ? 1 : wifi_check();
    printf("wifi check: %u failures\n", wifi_failures);
    print_memory();
}
