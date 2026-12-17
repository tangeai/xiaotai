// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4 3.5" board (chip revision 3.x), 3.0 basic build: brings
 * up the board table through the hardware abstraction, checks it against the
 * product's needs, starts the framework with the desk sample and runs its
 * fixed self-test (the same script as the Windows sample and the ESP32-S31
 * build), and checks the display (a test picture, the backlight and one touch
 * poll), the audio (capture levels, silent playback), the camera (a few
 * frames with their pixel statistics) and the main key (idle level). The
 * network engine (net/) runs as a framework module: it brings the
 * coprocessor up, joins with the network earlier firmware stored (read only)
 * and reports through the framework's events, which the desk says on the
 * console; the check waits for its address, fetches the service list five
 * times in a row (read-only HTTP GETs through core/discovery and the port's
 * HTTP client), runs the business API's self-test against a local loopback
 * server with the addresses it found (nothing is sent to the service) and
 * leaves the network again. The signaling check then runs
 * the envelope classifier, creates a presence client without starting it and
 * runs an RTC session over a loopback backend (signaling_check.c): no broker,
 * no call. The optional TiRTC build (off by default) also asks the official
 * package for its version and initialises it once without starting it.
 * The identity engine (core/identity) runs first and only reads the device
 * credentials earlier firmware stored; the console shows their state, never
 * the credentials themselves.
 * Once the framework runs, the screen shows the live 3.0 status
 * (status_screen.c): the desk's snapshot of the parts, the link, key presses
 * and touches, redrawn as they change.
 * Everything goes to the console on UART0. */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/at_diag.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/discovery.h"
#include "xiaotai/drivers/h264_encoder.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"
#include "xiaotai/hal.h"
#include "xiaotai/identity.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/console.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/net.h"
#if XIAOTAI_P4_TIRTC
#include "xiaotai/rtc_tirtc.h"
#endif
#include "media_check.h"
#include "signaling_check.h"
#include "status_screen.h"
#include "xiaotai_product_config.h"

/* What the product needs comes from generated/xiaotai_product_config.h, which
 * tools/generate_3_0_config.py writes from the board and product manifests. */
#define PRODUCT_NEEDS XIAOTAI_PRODUCT_NEEDS
_Static_assert(PRODUCT_NEEDS == XIAOTAI_PRODUCT_NEEDS_MASK, "generated needs disagree with xiaotai/needs.h");

static void memory_mark(const char *stage);

#if XIAOTAI_P4_TIRTC
/* The optional TiRTC build (XIAOTAI_TIRTC_DIR, README.md): asks the linked
 * official package for its version and runs TiRtcInit(), the jitter-buffer
 * call and TiRtcUninit() through the backend. No device id, no server, no
 * connection. Returns the number of failed steps. */
static unsigned tirtc_check(void)
{
    static const char *const jitter[] = {"not tried", "on", "failed", "absent in this package"};
    xiaotai_rtc_tirtc_probe_t probe;
    const xiaotai_err_t err = xiaotai_rtc_tirtc_probe(&probe);
    printf("tirtc check: probe 0x%x, version %s, init %d, jitter buffer %s (%d); no start, no server, no call\n",
           (unsigned)err, probe.version ? probe.version : "?", probe.init_detail, jitter[probe.jitter],
           probe.jitter_detail);
    return err == XIAOTAI_OK ? 0U : 1U;
}
#endif

#define NET_POLL_MS 50U
#define NET_UP_WAIT_MS 30000U
#define NET_LEAVE_WAIT_MS 5000U

/* The network engine's storage on this device. Earlier firmware keeps its
 * network in "wifi_cfg" (record layout); the engine only reads it from there
 * (import_space) and writes what it keeps of its own (the history of networks
 * that worked, a provisioning request) to a namespace of its own, so the
 * earlier firmware's entries stay byte for byte. No public name server is
 * filled in. */
static const xiaotai_net_config_t NET_CONFIG = {
    .space = "xiaotai_net",
    .import_space = "wifi_cfg",
    .dns_fallback = XIAOTAI_NET_DNS_FALLBACK_NEVER,
};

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

static const char *state_name(xiaotai_net_state_t state)
{
    switch (state) {
    case XIAOTAI_NET_STOPPED: return "stopped";
    case XIAOTAI_NET_PREPARING: return "preparing";
    case XIAOTAI_NET_BLOCKED: return "blocked";
    case XIAOTAI_NET_UNCONFIGURED: return "unconfigured";
    case XIAOTAI_NET_CONNECTING: return "connecting";
    case XIAOTAI_NET_UP: return "up";
    case XIAOTAI_NET_WAITING: return "waiting";
    case XIAOTAI_NET_HELD: return "held";
    default: return "?";
    }
}

/* Polls the engine's status until done(status) or the time is up, printing
 * every state change. Returns the milliseconds it took, or -1. */
static int wait_status(xiaotai_net_status_t *status, bool (*done)(const xiaotai_net_status_t *),
                       uint32_t timeout_ms, int64_t since_us)
{
    xiaotai_net_state_t shown = (xiaotai_net_state_t)-1;
    for (uint32_t waited = 0;; waited += NET_POLL_MS) {
        xiaotai_net_status(status);
        if (status->state != shown) {
            shown = status->state;
            printf("net state %s at %u ms (prepare stage %u, %u%%; failures %u)\n", state_name(shown),
                   (unsigned)((xiaotai_time_us() - since_us) / 1000), (unsigned)status->prepare.stage,
                   (unsigned)status->prepare.percent, (unsigned)status->failures);
        }
        if (done(status)) return (int)((xiaotai_time_us() - since_us) / 1000);
        if (waited >= timeout_ms) return -1;
        xiaotai_delay_ms(NET_POLL_MS);
    }
}

static bool settled_up(const xiaotai_net_status_t *s)
{
    return s->state == XIAOTAI_NET_UP || s->state == XIAOTAI_NET_BLOCKED || s->state == XIAOTAI_NET_UNCONFIGURED ||
           s->state == XIAOTAI_NET_HELD;
}

static bool left(const xiaotai_net_status_t *s) { return s->state == XIAOTAI_NET_HELD && !s->control_pending; }

#define HTTP_CHECK_TIMEOUT_MS 10000U
/* GETs of the bench, and the pause between them: short, so the SDIO queues
 * (10 packets each way, sdkconfig.defaults) see back-to-back traffic. */
#define HTTP_BENCH_ROUNDS 5U
#define HTTP_BENCH_GAP_MS 100U

static void sort_ms(unsigned *v, unsigned n)
{
    for (unsigned i = 1; i < n; ++i) {
        const unsigned x = v[i];
        unsigned j = i;
        for (; j && v[j - 1] > x; --j) v[j] = v[j - 1];
        v[j] = x;
    }
}

/* HTTP_BENCH_ROUNDS read-only GETs of the service list
 * (CONFIG_XIAOTAI_P4_DISCOVERY_URL) through the platform core's discovery and
 * the port's HTTP client, HTTP_BENCH_GAP_MS apart: prints each status, body
 * size and time, then the statuses, the min/median/max time, the internal RAM
 * low over the bench and whether the link dropped, never an address. Returns
 * the number of failed steps (0 when the check is off). */
/* The business API's loopback self-test (core/cloud over net/api, through the
 * desk console) with request URLs built from the service addresses discovery
 * just read and the platform's fingerprint of this device: binding code,
 * grant, signed login, profile, contacts into a book and every fault refused,
 * all answered by a local server: nothing is sent to the service. Prints
 * which addresses were used (present or missing), never the addresses.
 * Returns the number of failed steps. */
static unsigned api_check(const xiaotai_discovery_t *document, const char *fingerprint)
{
    const char *device = xiaotai_discovery_find(document, "device");
    const char *call = xiaotai_discovery_find(document, "call");
    printf("api check: loopback with the discovered device %s and call %s addresses, fingerprint %s; nothing sent\n",
           device ? "present" : "missing", call ? "present" : "missing", fingerprint ? "from identity" : "missing");
    if (!device || !call || !fingerprint) return 1;
    xiaotai_desk_console_api_t api = {
        .device_base = device, .call_base = call, .fingerprint = fingerprint, .version = XIAOTAI_FIRMWARE_VERSION,
        .chip = CONFIG_IDF_TARGET, .board = XIAOTAI_BOARD_ID, .unix_s = (uint64_t)(xiaotai_time_us() / 1000000),
    };
    xiaotai_desk_console_api_config(&api);
    const int64_t began = xiaotai_time_us();
    const bool ok = xiaotai_desk_console_api_selftest();
    printf("api check: %s in %u ms\n", ok ? "pass" : "FAIL", (unsigned)((xiaotai_time_us() - began) / 1000));
    /* The document goes away after the check: the console keeps no address. */
    api.device_base = api.call_base = NULL;
    api.fingerprint = NULL;
    xiaotai_desk_console_api_config(&api);
    return ok ? 0U : 1U;
}

static unsigned http_check(const char *fingerprint)
{
    const char *builtin = CONFIG_XIAOTAI_P4_DISCOVERY_URL;
    if (!builtin[0]) {
        printf("http check: off\n");
        return 0;
    }
    char url[XIAOTAI_ENDPOINT_URL_MAX];
    if (xiaotai_discovery_url(NULL, builtin, url, sizeof url, NULL) != XIAOTAI_OK) {
        printf("http check: discovery URL not admissible\n");
        return 1;
    }
    /* The document and the body buffer live in PSRAM for the check only. */
    xiaotai_discovery_t *document = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *document);
    char *body = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, XIAOTAI_DISCOVERY_DOCUMENT_MAX);
    if (!document || !body) {
        xiaotai_mem_free(document);
        xiaotai_mem_free(body);
        printf("http check: no memory\n");
        return 1;
    }
    static const char *const required[] = {"device", "mqtt"};
    xiaotai_net_status_t before, after;
    xiaotai_net_status(&before);
    const size_t internal_low_before = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    size_t internal_low = SIZE_MAX;
    unsigned wall[HTTP_BENCH_ROUNDS], ok = 0, failures = 0;
    for (unsigned round = 0; round < HTTP_BENCH_ROUNDS; ++round) {
        if (round) xiaotai_delay_ms(HTTP_BENCH_GAP_MS);
        xiaotai_discovery_result_t result;
        const int64_t began = xiaotai_time_us();
        const xiaotai_err_t err = xiaotai_discovery_fetch(url, HTTP_CHECK_TIMEOUT_MS, required, 2, body,
                                                          XIAOTAI_DISCOVERY_DOCUMENT_MAX, document, &result);
        wall[round] = (unsigned)((xiaotai_time_us() - began) / 1000);
        const size_t free_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        if (free_now < internal_low) internal_low = free_now;
        printf("http check %u/%u: GET service list 0x%x, transport 0x%x, status %d, %u body bytes, %" PRIu32
               " ms (client), %u ms (wall)\n",
               round + 1, HTTP_BENCH_ROUNDS, (unsigned)err, (unsigned)result.transport, result.status,
               (unsigned)result.body_bytes, result.elapsed_ms, wall[round]);
        if (err == XIAOTAI_OK && result.status == 200) {
            ++ok;
            if (round == 0)
                printf("http check: %u services (%u refused), device %s, mqtt %s\n", (unsigned)document->count,
                       document->rejected, xiaotai_discovery_find(document, "device") ? "present" : "missing",
                       xiaotai_discovery_find(document, "mqtt") ? "present" : "missing");
        } else {
            ++failures;
        }
    }
    xiaotai_net_status(&after);
    const bool dropped = after.state != XIAOTAI_NET_UP || after.generation != before.generation ||
                         after.failures != before.failures;
    if (ok) failures += api_check(document, fingerprint);
    const size_t min_since_boot = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    sort_ms(wall, HTTP_BENCH_ROUNDS);
    printf("http bench: %u/%u status 200, wall min %u median %u max %u ms, internal free low %u (min since boot "
           "%u -> %u), link %s, failures %u\n",
           ok, HTTP_BENCH_ROUNDS, wall[0], wall[HTTP_BENCH_ROUNDS / 2], wall[HTTP_BENCH_ROUNDS - 1],
           (unsigned)internal_low, (unsigned)internal_low_before, (unsigned)min_since_boot,
           dropped ? "dropped" : "kept", failures);
    xiaotai_mem_free(document);
    xiaotai_mem_free(body);
    return failures + (dropped ? 1U : 0U);
}

/* The fingerprint the platform knows this device by (core/identity), from the
 * station MAC the network engine read: which form it is, never the text. The
 * 3.0 form comes from the MAC alone and survives a full erase; the legacy
 * compact form lasts only while storage keeps the client id. */
static unsigned fingerprint_check(const xiaotai_net_status_t *status, char used[XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1U])
{
    used[0] = '\0';
    if (!status->mac_valid) {
        printf("fingerprint: station MAC not known yet\n");
        return 1;
    }
    char stable[XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1U];
    const xiaotai_err_t a = xiaotai_identity_fingerprint(status->mac, used, XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1U);
    const xiaotai_err_t b = xiaotai_identity_mac_fingerprint(status->mac, stable, sizeof stable);
    const bool same = a == XIAOTAI_OK && b == XIAOTAI_OK && !strcmp(used, stable);
    const bool legacy = a == XIAOTAI_OK && strlen(used) == 12U;
    printf("fingerprint: %s, %u characters%s\n",
           same     ? "3.0 form from the station MAC alone"
           : legacy ? "legacy compact form"
                    : "unexpected",
           (unsigned)strlen(used),
           same ? ", stable across a full erase" : legacy ? ", kept only while storage keeps the client id" : "");
    return same || legacy ? 0U : 1U;
}

/* The network engine (net/) brought the coprocessor up and joined on its own
 * after the framework started: waits for its address, reads the
 * coprocessor's identity it recorded, then leaves the network. Nothing is
 * called beyond the link. Returns the number of failed steps. */
static unsigned network_check(int64_t started_us)
{
    xiaotai_net_status_t status;
    const int up_ms = wait_status(&status, settled_up, NET_UP_WAIT_MS, started_us);
    if (status.state != XIAOTAI_NET_UP || !status.ipv4) {
        printf("net: no address (state %s, prepare stage %u fault %u error 0x%x)\n", state_name(status.state),
               (unsigned)status.prepare.stage, (unsigned)status.prepare.fault, (unsigned)status.prepare.error);
        return 1;
    }
    /* Neither the network name nor the addresses are printed. */
    printf("net up %d ms after framework start: generation %u, IPv4 by DHCP, kind %u, failures before %u\n", up_ms,
           (unsigned)status.generation, (unsigned)status.kind, (unsigned)status.failures);
    memory_mark("net up");
    unsigned failures = 0;
    xiaotai_coprocessor_info_t info;
    xiaotai_err_t err = xiaotai_net_coprocessor_info(false, &info);
    if (err == XIAOTAI_OK) {
        printf("coprocessor info (net engine): project %s, version %s, sdk %s, protocol %s, elf sha256 %.16s\n",
               info.project, info.version, info.platform, info.protocol, info.elf_sha256);
    } else {
        printf("coprocessor info (net engine) 0x%x\n", (unsigned)err);
        ++failures;
    }
    char fingerprint[XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1U];
    failures += fingerprint_check(&status, fingerprint);
    failures += http_check(fingerprint[0] ? fingerprint : NULL);
    memory_mark("http check");
    const int64_t leaving = xiaotai_time_us();
    err = xiaotai_net_disconnect();
    const int left_ms = err == XIAOTAI_OK ? wait_status(&status, left, NET_LEAVE_WAIT_MS, leaving) : -1;
    printf("net disconnect 0x%x: state %s in %d ms, user disconnected %u, control error 0x%x\n", (unsigned)err,
           state_name(status.state), left_ms, (unsigned)status.user_disconnected, (unsigned)status.control_error);
    if (left_ms < 0 || status.control_error != XIAOTAI_OK) ++failures;
    /* The desk says the loss on the owner task; let it reach the console. */
    xiaotai_delay_ms(200);
    return failures;
}

/* Lowest internal free RAM over the stages measured so far (0: none yet). */
static size_t s_stage_low;

/* Internal RAM after one stage of the boot check: free now, ESP-IDF's minimum
 * since boot, and the low point within this stage alone (ESP-IDF's local
 * minimum, restarted at every mark), so the stage that sets the low point
 * shows itself. ESP-IDF's minimum since boot counts the internal pool that
 * PSRAM support reserves after startup (CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL)
 * as never free, so it reads that much lower than the RAM ever was; a local
 * minimum restarts the pool from its real free bytes. The first mark only
 * starts the local minimum. */
static void memory_mark(const char *stage)
{
    static bool monitoring;
    const size_t stage_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    if (monitoring) {
        (void)heap_caps_monitor_local_minimum_free_size_stop();
        if (!s_stage_low || stage_min < s_stage_low) s_stage_low = stage_min;
        (void)xiaotai_at_diag_mem_stage(stage, stage_min); /* for AT+MEM */
    }
    xiaotai_mem_stats_t internal;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    printf("memory after %s: internal free %u, low in this stage %u, lowest stage %u (ESP-IDF min %u)\n", stage,
           (unsigned)internal.free, monitoring ? (unsigned)stage_min : 0U, (unsigned)s_stage_low,
           (unsigned)internal.minimum_free);
    monitoring = heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
}

static void print_memory(void)
{
    xiaotai_mem_stats_t internal, bulk;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &bulk);
    xiaotai_mem_failure_t failure;
    xiaotai_mem_failure(&failure);
    printf("memory internal free %u lowest stage %u largest %u; bulk%s free %u min %u; alloc failures %u%s\n",
           (unsigned)internal.free, (unsigned)s_stage_low, (unsigned)internal.largest_block,
           xiaotai_mem_has_external() ? " (PSRAM)" : "", (unsigned)bulk.free, (unsigned)bulk.minimum_free,
           (unsigned)failure.failures, failure.installed ? "" : " (hook not installed)");
}

static const char *identity_state_name(xiaotai_identity_state_t state)
{
    switch (state) {
    case XIAOTAI_IDENTITY_ABSENT: return "absent";
    case XIAOTAI_IDENTITY_INCOMPLETE: return "incomplete";
    case XIAOTAI_IDENTITY_UNREADABLE: return "unreadable";
    case XIAOTAI_IDENTITY_VALID: return "valid";
    }
    return "?";
}

/* Which checks run follows the product's needs from the manifests: a part
 * the product does not need is neither checked nor shown as present. */
static bool product_needs(uint32_t need) { return (XIAOTAI_PRODUCT_NEEDS_MASK & need) == need; }

static unsigned part_check(const char *name, uint32_t need, unsigned (*check)(void))
{
    if (!product_needs(need)) {
        printf("%s check: skipped, not in the product's needs\n", name);
        return 0;
    }
    const unsigned failures = check();
    printf("%s check: %u failures\n", name, failures);
    char stage[24];
    snprintf(stage, sizeof stage, "%s check", name);
    memory_mark(stage);
    return failures;
}

static xiaotai_desk_part_state_t part_state(uint32_t need, unsigned failures)
{
    if (!product_needs(need)) return XIAOTAI_DESK_PART_ABSENT;
    return failures ? XIAOTAI_DESK_PART_FAILED : XIAOTAI_DESK_PART_READY;
}

#define SCREEN_SETTLE_MS 300U

/* The live status screen after the network check: the link came up and went
 * down again, so the Wi-Fi line must have been redrawn twice. Then one key
 * press and one touch are injected as desk events (what the screen task
 * reports for a real press) and must reach the screen. Returns the number of
 * failed steps. */
static unsigned screen_check(void)
{
    status_screen_stats_t before, after;
    status_screen_stats(&before);
    unsigned failures = 0;
    if (xiaotai_desk_report_key("check") != XIAOTAI_OK) ++failures;
    if (xiaotai_desk_report_touch(240, 160) != XIAOTAI_OK) ++failures;
    xiaotai_delay_ms(SCREEN_SETTLE_MS);
    status_screen_stats(&after);
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    const bool shown = after.drawn_revision == status.revision && after.draws > before.draws;
    printf("status screen check: %" PRIu32 " draws, %" PRIu32 " bands, slowest %" PRIu32 " ms, %" PRIu32
           " over %u ms, %" PRIu32 " draw errors, %" PRIu32 " Wi-Fi redraws\n",
           after.draws, after.bands, after.max_draw_ms, after.slow_draws, STATUS_SCREEN_SLOW_MS, after.draw_errors,
           after.network_redraws);
    printf("status screen inputs: key %" PRIu32 " polls %" PRIu32 " presses, touch %" PRIu32 " polls %" PRIu32
           " errors %" PRIu32 " touches, %" PRIu32 " report errors; injected key and touch %s (presses %" PRIu32
           ", touches %" PRIu32 ")\n",
           after.key_polls, after.key_presses, after.touch_polls, after.touch_errors, after.touches,
           after.report_errors, shown ? "on screen" : "NOT on screen", status.key_presses, status.touches);
    if (!shown) ++failures;
    if (after.draw_errors || after.slow_draws || after.touch_errors || after.report_errors) ++failures;
    if (after.network_redraws < 2 || !after.key_polls || !after.touch_polls) ++failures;
    return failures;
}

/* The signalling chain in process (core/bridge, core/contacts): the console's
 * signalling script hands frames to the bridge as the presence connection
 * would and prints what the bridge sends; the calls and the AI's caption it
 * drives must reach the status screen. Returns the number of failed steps. */
static unsigned bridge_check(void)
{
    status_screen_stats_t before, after;
    status_screen_stats(&before);
    xiaotai_desk_status_t start, status;
    xiaotai_desk_status_get(&start);
    const unsigned passed = xiaotai_desk_console_signal_selftest();
    xiaotai_delay_ms(SCREEN_SETTLE_MS);
    status_screen_stats(&after);
    xiaotai_desk_status_get(&status);
    xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES];
    xiaotai_desk_status_lines(&status, lines);
    xiaotai_bridge_stats_t bridge;
    xiaotai_bridge_stats(&bridge);
    const bool shown = after.drawn_revision == status.revision && after.draws > before.draws;
    printf("bridge check: signalling script %u/%u, status revision %" PRIu32 " -> %" PRIu32 ", screen draws %" PRIu32
           " -> %" PRIu32 " (%s), lines \"%s\" / \"%s\"; bridge in %" PRIu32 " refused %" PRIu32 " out %" PRIu32
           " profiles %" PRIu32 " send failures %" PRIu32 "\n",
           passed, (unsigned)XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS, start.revision, status.revision, before.draws,
           after.draws, shown ? "on screen" : "NOT on screen", lines[6].text, lines[8].text, bridge.frames_in,
           bridge.frames_refused, bridge.frames_out, bridge.profiles, bridge.send_failures);
    unsigned failures = XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS - passed;
    if (status.revision <= start.revision || !shown) ++failures;
    if (strcmp(lines[8].text, "SAYS NICE TO MEET YOU.") || bridge.send_failures || bridge.profiles != 1) ++failures;
    return failures;
}

/* The intercom room (core/intercom) on the one audio lease it shares with the
 * call and the AI chat: the console's room script joins once the AI lets go,
 * talks, collides, is refused, takes a call as a notice, rejects it, answers
 * the next one (the room pauses), comes back hearing bob and leaves; the room
 * line must reach the status screen. Returns the number of failed steps. */
static unsigned room_check(void)
{
    status_screen_stats_t before, after;
    status_screen_stats(&before);
    const unsigned passed = xiaotai_desk_console_room_selftest();
    xiaotai_delay_ms(SCREEN_SETTLE_MS);
    status_screen_stats(&after);
    xiaotai_intercom_status_t room;
    xiaotai_intercom_status(&room);
    printf("room check: room script %u/%u, state %s, joins %" PRIu32 " ended %" PRIu32 " notices lost %" PRIu32
           ", screen draws %" PRIu32 " -> %" PRIu32 "\n",
           passed, (unsigned)XIAOTAI_DESK_CONSOLE_ROOM_STEPS, xiaotai_intercom_state_name(room.state), room.joins,
           room.ended, room.notices_lost, before.draws, after.draws);
    unsigned failures = XIAOTAI_DESK_CONSOLE_ROOM_STEPS - passed;
    if (room.state != XIAOTAI_INTERCOM_IDLE || room.notices_lost || !room.ended) ++failures;
    if (after.draws <= before.draws || after.draw_errors) ++failures;
    return failures;
}

#define H264_FRAMES 5U
#define H264_BITRATE_BPS 2000000U
#define H264_KEY_INTERVAL 30U

/* Free heap bytes: all byte-addressable memory, and internal RAM alone. */
static void heap_free(size_t *all, size_t *internal)
{
    *all = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    *internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/* The encoder's own memory, apart from the camera's: with one frame on loan
 * (the camera then neither takes nor returns memory), open, encode that frame
 * as a key frame, close; free heap must come back to the byte. */
static unsigned h264_leak_cycle(const xiaotai_camera_t *camera, const xiaotai_h264_config_t *config)
{
    xiaotai_camera_frame_t frame;
    xiaotai_err_t err = XIAOTAI_ERR_NOT_FOUND;
    const int64_t began = xiaotai_time_us();
    while (err == XIAOTAI_ERR_NOT_FOUND && xiaotai_time_us() - began < (int64_t)CAMERA_WAIT_MS * 1000) {
        err = camera->borrow(camera->self, &frame);
        if (err == XIAOTAI_ERR_NOT_FOUND) xiaotai_delay_ms(10);
    }
    if (err != XIAOTAI_OK) {
        printf("h264 leak cycle: camera borrow 0x%x\n", (unsigned)err);
        return 1;
    }
    size_t all_before, internal_before, all_after, internal_after;
    heap_free(&all_before, &internal_before);
    xiaotai_h264_encoder_t *encoder = NULL;
    err = xiaotai_h264_open(config, &encoder);
    xiaotai_h264_packet_t packet = {0};
    if (err == XIAOTAI_OK) err = xiaotai_h264_encode(encoder, &frame, true, &packet);
    const size_t size = packet.size;
    const bool key = packet.key;
    xiaotai_h264_close(encoder);
    heap_free(&all_after, &internal_after);
    const xiaotai_err_t released = camera->release(camera->self, &frame);
    printf("h264 leak cycle: open, key frame %u bytes (%s), close: 0x%x, heap %+d bytes (internal %+d)\n",
           (unsigned)size, key ? "key" : "NOT key", (unsigned)err, (int)((long)all_after - (long)all_before),
           (int)((long)internal_after - (long)internal_before));
    return (err != XIAOTAI_OK || !key || released != XIAOTAI_OK) + (all_after != all_before) +
           (internal_after != internal_before);
}

/* The hardware H.264 encoder on live camera frames: powers camera 0, opens
 * its one mode, encodes H264_FRAMES frames (the first a forced key frame) and
 * prints each access unit's start code, NAL units (SPS 7, PPS 8, IDR 5, slice
 * 1), size, compression against the raw frame and encode time, then checks
 * the encoder gives back every byte it took (h264_leak_cycle). Returns the
 * number of failed steps. */
static unsigned h264_check(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera || !xiaotai_h264_available()) {
        printf("h264: %s\n", camera ? "no hardware encoder" : "no camera");
        return 1;
    }
    unsigned failures = 0;
    xiaotai_err_t err = camera->set_power(camera->self, true);
    const xiaotai_camera_mode_t mode = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                        .format = XIAOTAI_CAMERA_YUV420_PAIRED};
    if (err == XIAOTAI_OK) err = camera->open(camera->self, &mode);
    if (err != XIAOTAI_OK) {
        printf("h264: camera 0x%x\n", (unsigned)err);
        (void)camera->close(camera->self);
        (void)camera->set_power(camera->self, false);
        return 1;
    }
    const uint16_t align = camera->desc.row_align > 1U ? camera->desc.row_align : 16U;
    const xiaotai_h264_config_t config = {
        .width = mode.width, .height = mode.height,
        .rows = (uint16_t)((mode.height + align - 1U) / align * align),
        .fps = camera->desc.max_fps ? camera->desc.max_fps : 30U, .key_interval = H264_KEY_INTERVAL,
        .bitrate_bps = H264_BITRATE_BPS, .min_qp = 20, .max_qp = 40,
        .full_range = (camera->desc.flags & XIAOTAI_CAMERA_FULL_RANGE) != 0U,
    };
    size_t all_before, internal_before, all_after, internal_after;
    heap_free(&all_before, &internal_before);
    xiaotai_h264_encoder_t *encoder = NULL;
    int64_t began = xiaotai_time_us();
    err = xiaotai_h264_open(&config, &encoder);
    printf("h264 open 0x%x in %u ms: %ux%u (rows %u) %u fps, gop %u, %u kbit/s, qp %u..%u\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)config.width, (unsigned)config.height,
           (unsigned)config.rows, (unsigned)config.fps, (unsigned)config.key_interval,
           (unsigned)(config.bitrate_bps / 1000U), (unsigned)config.min_qp, (unsigned)config.max_qp);
    if (err != XIAOTAI_OK) ++failures;
    unsigned frames = 0, keys = 0, sps = 0, pps = 0, idr = 0, slices = 0;
    began = xiaotai_time_us();
    while (encoder && frames < H264_FRAMES && xiaotai_time_us() - began < (int64_t)CAMERA_WAIT_MS * 1000) {
        xiaotai_camera_frame_t frame;
        err = camera->borrow(camera->self, &frame);
        if (err == XIAOTAI_ERR_NOT_FOUND) {
            xiaotai_delay_ms(10);
            continue;
        }
        if (err != XIAOTAI_OK) {
            printf("h264: camera borrow 0x%x\n", (unsigned)err);
            ++failures;
            break;
        }
        xiaotai_h264_packet_t packet;
        err = xiaotai_h264_encode(encoder, &frame, frames == 0U, &packet);
        const size_t raw = (size_t)config.width * config.rows * 3U / 2U;
        if (err == XIAOTAI_OK) {
            ++frames;
            keys += packet.key;
            sps += packet.nals.sps;
            pps += packet.nals.pps;
            idr += packet.nals.idr;
            slices += packet.nals.slices;
            printf("h264 frame %u: %u bytes, head %02x %02x %02x %02x, %s, NAL sps %u pps %u idr %u slice %u "
                   "other %u (start codes %u, 4-byte %u), ratio %u:1, encode %u.%03u ms\n",
                   frames, (unsigned)packet.size, packet.data[0], packet.data[1], packet.data[2], packet.data[3],
                   packet.key ? "key" : "delta", (unsigned)packet.nals.sps, (unsigned)packet.nals.pps,
                   (unsigned)packet.nals.idr, (unsigned)packet.nals.slices, (unsigned)packet.nals.other,
                   (unsigned)packet.nals.start_codes, (unsigned)packet.nals.long_start_codes,
                   (unsigned)(raw / packet.size), (unsigned)(packet.encode_us / 1000U),
                   (unsigned)(packet.encode_us % 1000U));
            if (packet.data[0] || packet.data[1] || packet.data[2] || packet.data[3] != 1U) ++failures;
        } else {
            printf("h264 encode 0x%x\n", (unsigned)err);
            ++failures;
        }
        if (camera->release(camera->self, &frame) != XIAOTAI_OK) ++failures;
        if (err != XIAOTAI_OK) break;
    }
    xiaotai_h264_stats_t stats;
    xiaotai_h264_stats(encoder, &stats);
    xiaotai_h264_close(encoder);
    heap_free(&all_after, &internal_after);
    printf("h264: %u/%u frames, %u key, sps %u pps %u idr %u slices %u, %" PRIu64 " -> %" PRIu64
           " bytes (ratio %u:1), encode avg %u us, errors %" PRIu32 "; heap over the run %+d bytes (internal %+d, "
           "the camera's stream included)\n",
           frames, H264_FRAMES, keys, sps, pps, idr, slices, stats.raw_bytes, stats.coded_bytes,
           (unsigned)(stats.coded_bytes ? stats.raw_bytes / stats.coded_bytes : 0U),
           (unsigned)(stats.frames ? stats.encode_us / stats.frames : 0U), stats.errors,
           (int)((long)all_after - (long)all_before), (int)((long)internal_after - (long)internal_before));
    if (frames < H264_FRAMES || !keys || !sps || !pps || !idr || stats.errors) ++failures;
    if (stats.raw_bytes < stats.coded_bytes * 4U) ++failures; /* less than 4:1 is no compression */
    if (all_after < all_before || internal_after < internal_before) ++failures;
    failures += h264_leak_cycle(camera, &config);
    err = camera->close(camera->self);
    if (camera->set_power(camera->self, false) != XIAOTAI_OK || err != XIAOTAI_OK) ++failures;
    return failures;
}

/* ------------------------------------------------------- call video */

#ifndef XIAOTAI_P4_H264_DUMP
#define XIAOTAI_P4_H264_DUMP 0 /* 1: print the first key frame as hex (a local check with ffprobe) */
#endif

/* FNV-1a over a frame: what was sent and what came back must agree. */
static uint32_t fnv1a(const uint8_t *data, size_t size)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 16777619u;
    return h;
}

/* Seen on the business task as each video frame of the call comes back. */
static struct {
    unsigned frames, keys, valid;
    xiaotai_h264_nals_t nals; /* summed over the frames */
    uint64_t bytes;
    uint32_t hash;            /* of the last frame */
} s_video_back;

static void video_back(void *ctx, const xiaotai_call_video_t *frame)
{
    (void)ctx;
    xiaotai_h264_nals_t nals;
    xiaotai_h264_scan(frame->data, frame->size, &nals);
    ++s_video_back.frames;
    s_video_back.keys += frame->key;
    s_video_back.valid += nals.valid && frame->codec == XIAOTAI_RTC_VIDEO_H264;
    s_video_back.nals.sps += nals.sps;
    s_video_back.nals.pps += nals.pps;
    s_video_back.nals.idr += nals.idr;
    s_video_back.nals.slices += nals.slices;
    s_video_back.bytes += frame->size;
    s_video_back.hash = fnv1a(frame->data, frame->size);
}

static xiaotai_signal_t s_video_done;
static xiaotai_call_video_t s_video_frame;
static xiaotai_err_t s_video_result;
static long s_video_heap; /* free heap after minus before, summed over the sends (business task) */
static xiaotai_call_status_t s_video_call;

static void video_send(void *ctx)
{
    (void)ctx;
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    s_video_result = xiaotai_call_send_video(&s_video_frame);
    s_video_heap += (long)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (long)before;
    xiaotai_signal_give(&s_video_done);
}

static void video_status(void *ctx)
{
    (void)ctx;
    xiaotai_call_status(&s_video_call);
    xiaotai_signal_give(&s_video_done);
}

static bool video_on_owner(void (*job)(void *))
{
    return xiaotai_run(job, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_video_done, 2000);
}

#define VIDEO_FRAMES 5U

/* Live camera frames through the hardware H.264 encoder into the call's
 * video channel (core/call over the desk's loopback RTC backend): a call is
 * answered, each frame is encoded and handed to xiaotai_call_send_video() on
 * the business task as it comes, and what comes back (the desk's video
 * watcher) is scanned for SPS/PPS/IDR and compared by hash. The video path
 * itself allocates nothing (heap read around each send). Returns the number
 * of failed steps. */
static unsigned video_check(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera || !xiaotai_h264_available() || xiaotai_signal_init(&s_video_done) != XIAOTAI_OK) {
        printf("video check: no camera or encoder\n");
        return 1;
    }
    memset(&s_video_back, 0, sizeof s_video_back);
    s_video_heap = 0;
    unsigned failures = 0;
    if (!video_on_owner(video_status)) return 1;
    const xiaotai_call_status_t call0 = s_video_call;
    if (!xiaotai_desk_console_run("ring") || !xiaotai_desk_console_run("answer") || !video_on_owner(video_status) ||
        s_video_call.state != XIAOTAI_CALL_TALKING) {
        printf("video check: no talking call\n");
        (void)xiaotai_desk_console_run("hangup");
        return 1;
    }
    xiaotai_err_t err = camera->set_power(camera->self, true);
    const xiaotai_camera_mode_t mode = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                        .format = XIAOTAI_CAMERA_YUV420_PAIRED};
    if (err == XIAOTAI_OK) err = camera->open(camera->self, &mode);
    const uint16_t align = camera->desc.row_align > 1U ? camera->desc.row_align : 16U;
    const xiaotai_h264_config_t config = {
        .width = mode.width, .height = mode.height,
        .rows = (uint16_t)((mode.height + align - 1U) / align * align),
        .fps = camera->desc.max_fps ? camera->desc.max_fps : 30U, .key_interval = H264_KEY_INTERVAL,
        .bitrate_bps = H264_BITRATE_BPS, .min_qp = 20, .max_qp = 40,
    };
    xiaotai_h264_encoder_t *encoder = NULL;
    if (err == XIAOTAI_OK) err = xiaotai_h264_open(&config, &encoder);
    if (err != XIAOTAI_OK) {
        printf("video check: camera or encoder 0x%x\n", (unsigned)err);
        ++failures;
    }
    unsigned sent = 0, refused = 0, mismatched = 0;
    const int64_t began = xiaotai_time_us();
    while (encoder && sent + refused < VIDEO_FRAMES && xiaotai_time_us() - began < (int64_t)CAMERA_WAIT_MS * 1000) {
        xiaotai_camera_frame_t frame;
        err = camera->borrow(camera->self, &frame);
        if (err == XIAOTAI_ERR_NOT_FOUND) {
            xiaotai_delay_ms(10);
            continue;
        }
        if (err != XIAOTAI_OK) {
            ++failures;
            break;
        }
        xiaotai_h264_packet_t packet;
        err = xiaotai_h264_encode(encoder, &frame, sent + refused == 0U, &packet);
        if (err == XIAOTAI_OK) {
            s_video_frame = (xiaotai_call_video_t){
                .codec = XIAOTAI_RTC_VIDEO_H264, .key = packet.key,
                .timestamp_ms = (uint32_t)(frame.captured_us / 1000), .data = packet.data, .size = packet.size};
            const uint32_t hash = fnv1a(packet.data, packet.size);
            const unsigned back_before = s_video_back.frames;
            if (!video_on_owner(video_send)) s_video_result = XIAOTAI_FAIL;
            const bool back = s_video_back.frames == back_before + 1U && s_video_back.hash == hash;
            if (s_video_result == XIAOTAI_OK) ++sent;
            else ++refused;
            mismatched += !back;
            printf("video frame %u: %u bytes %s, sent 0x%x, back %s\n", sent + refused, (unsigned)packet.size,
                   packet.key ? "key" : "delta", (unsigned)s_video_result, back ? "same bytes" : "MISSING");
#if XIAOTAI_P4_H264_DUMP
            if (packet.key && sent == 1U)
                for (size_t at = 0; at < packet.size; at += 64U) {
                    printf("h264 dump %06x:", (unsigned)at);
                    for (size_t i = at; i < packet.size && i < at + 64U; ++i) printf("%02x", packet.data[i]);
                    printf("\n");
                }
#endif
        } else {
            ++failures;
        }
        if (camera->release(camera->self, &frame) != XIAOTAI_OK) ++failures;
        if (err != XIAOTAI_OK) break;
    }
    xiaotai_h264_close(encoder);
    err = camera->close(camera->self);
    if (camera->set_power(camera->self, false) != XIAOTAI_OK || err != XIAOTAI_OK) ++failures;
    (void)xiaotai_desk_console_run("hangup");
    if (!video_on_owner(video_status)) ++failures;
    const uint32_t out = s_video_call.video_sent - call0.video_sent;
    const uint32_t back = s_video_call.video_received - call0.video_received;
    const uint32_t dropped = s_video_call.video_dropped - call0.video_dropped;
    printf("video check: %u/%u camera frames -> H.264 -> call video sent %" PRIu32 " back %" PRIu32 " (keys %u, "
           "well-formed %u, sps %u pps %u idr %u slices %u, %" PRIu64 " bytes), refused %u, dropped %" PRIu32
           ", mismatched %u, waiting for key %" PRIu32 "; call %s after hangup; heap over the sends %+ld bytes\n",
           sent, VIDEO_FRAMES, out, back, s_video_back.keys, s_video_back.valid, (unsigned)s_video_back.nals.sps,
           (unsigned)s_video_back.nals.pps, (unsigned)s_video_back.nals.idr, (unsigned)s_video_back.nals.slices,
           s_video_back.bytes, refused, dropped, mismatched, s_video_call.video_waiting_key - call0.video_waiting_key,
           xiaotai_call_state_name(s_video_call.state), s_video_heap);
    if (sent != VIDEO_FRAMES || refused || out != VIDEO_FRAMES || back != VIDEO_FRAMES || dropped || mismatched)
        ++failures;
    if (s_video_back.valid != VIDEO_FRAMES || !s_video_back.keys || !s_video_back.nals.sps ||
        !s_video_back.nals.pps || !s_video_back.nals.idr)
        ++failures;
    if (s_video_heap || s_video_call.state != XIAOTAI_CALL_IDLE) ++failures;
    return failures;
}

/* One line of the field diagnostics console, as one record on UART0. */
static void console_line(void *ctx, const char *text, size_t length)
{
    (void)ctx;
    char record[XIAOTAI_AT_DIAG_OUT_MAX + 2];
    if (length > XIAOTAI_AT_DIAG_OUT_MAX) return;
    memcpy(record, text, length);
    record[length] = '\n';
    (void)xiaotai_console_write(record, length + 1U);
}

/* After the boot checks the main task stays on UART0 as the read-only field
 * diagnostics console (common/at, xiaotai/at_diag.h): AT+VERSION, AT+STATUS,
 * AT+MEM (the stages marked above) and AT+HAL, from the desk's live status.
 * It never returns; nothing it answers changes the device. */
static void field_console(const char *revision)
{
    const xiaotai_desk_console_diag_t diag = {
        .version = XIAOTAI_FIRMWARE_VERSION, .build = XIAOTAI_FIRMWARE_BUILD, .board = XIAOTAI_BOARD_ID,
        .hw_rev = revision, .needs = XIAOTAI_PRODUCT_NEEDS_MASK, .present = xiaotai_hal_needs(),
        .write = console_line,
    };
    const xiaotai_err_t configured = xiaotai_desk_console_diag(&diag);
    /* The console takes the UART over; what stdout still holds goes out first
     * (the port waits for the wire to fall idle before it reconfigures). */
    fflush(stdout);
    const xiaotai_err_t opened = configured == XIAOTAI_OK ? xiaotai_console_open(NULL) : configured;
    printf("field console 0x%x: AT | AT+HELP | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL\n", (unsigned)opened);
    if (opened != XIAOTAI_OK) return;
    char data[64];
    for (;;) {
        const size_t n = xiaotai_console_read(data, sizeof data, 1000U);
        if (n) xiaotai_at_diag_feed(data, n);
    }
}

void app_main(void)
{
    printf("xiaotai 3.0 basic: %s\n", XIAOTAI_BOARD_TITLE);
    printf("manifest: product %s on board %s, tier %s, needs 0x%08X\n", XIAOTAI_PRODUCT_ID, XIAOTAI_BOARD_ID,
           XIAOTAI_PRODUCT_TIER_NAME, (unsigned)XIAOTAI_PRODUCT_NEEDS_MASK);
    /* The AI chat's interaction, chosen from the generated needs. */
    const xiaotai_ai_chat_interaction_t chat = xiaotai_ai_chat_interaction(XIAOTAI_PRODUCT_NEEDS_MASK);
    printf("ai chat: %s (profile %s, product %s), %s\n", chat.name, chat.profile, XIAOTAI_PRODUCT_INTERACTION,
           chat.start);
    memory_mark("boot");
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

    memory_mark("hal init");
    const unsigned display_failures = part_check("display", XIAOTAI_NEED_DISPLAY, display_check);
    const unsigned audio_failures =
        part_check("audio", XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT, audio_check);
    const unsigned camera_failures = part_check("camera", XIAOTAI_NEED_CAMERA, camera_check);
    const unsigned h264_failures = part_check("h264", XIAOTAI_NEED_CAMERA, h264_check);
    const unsigned key_failures = part_check("key", XIAOTAI_NEED_KEY, key_check);

    /* The identity engine, the network engine and the desk as the framework's
     * modules. Identity comes first: its init installs the setting store and
     * reads the stored credentials (default layout: earlier firmware's strings
     * in their namespace), writing nothing. The network engine brings the
     * coprocessor up once every module has started. */
    static const xiaotai_module_t IDENTITY_MODULE = {.name = "identity", .init = xiaotai_engine_identity_init};
    static const xiaotai_module_t NET_MODULE = {.name = "net", .needs = XIAOTAI_NEED_NETWORK,
                                                .init = xiaotai_engine_net_init, .start = xiaotai_engine_net_start};
    /* The call module answers the desk's calls over the loopback RTC
     * backend (no network, no RTC package); its ends use the framework's
     * reserved terminal slot. */
    const xiaotai_module_t *modules[] = {&IDENTITY_MODULE,         &NET_MODULE,
                                         xiaotai_call_module(),    xiaotai_ai_chat_module(), xiaotai_intercom_module(),
                                         xiaotai_desk_module(xiaotai_desk_console_say, NULL),
                                         xiaotai_bridge_module()};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 7,
                                               .available_needs = xiaotai_hal_needs(),
                                               .reserve_owner_terminal = true};
    /* The signalling bridge in process: the device profile carries this
     * build's version (PROJECT_VER), the chip, the board and its revision;
     * what the bridge sends is printed. The sample contacts name the callers. */
    xiaotai_firmware_t firmware;
    xiaotai_firmware(&firmware);
    const xiaotai_bridge_config_t bridge = {
        .send = xiaotai_desk_console_publish, .version = firmware.version, .chip = firmware.chip,
        .board = XIAOTAI_BOARD_ID, .hw_rev = identity.revision, .family = "xiaotai",
    };
    const xiaotai_err_t bridged = xiaotai_bridge_configure(&bridge);
    const xiaotai_err_t contacts = xiaotai_desk_console_contacts();
    printf("bridge configure 0x%x (firmware %s, build version %s), contacts 0x%x\n", (unsigned)bridged,
           firmware.version ? firmware.version : "?", XIAOTAI_FIRMWARE_VERSION, (unsigned)contacts);
    if (bridged != XIAOTAI_OK || contacts != XIAOTAI_OK) return;
    const xiaotai_err_t configured = xiaotai_net_configure(&NET_CONFIG);
    xiaotai_desk_video_watch(video_back, NULL);
    if (configured != XIAOTAI_OK || xiaotai_desk_use_loopback() != XIAOTAI_OK || xiaotai_desk_console_init(line, NULL) != XIAOTAI_OK ||
        status_screen_prepare() != XIAOTAI_OK) {
        printf("net configure 0x%x\n", (unsigned)configured);
        return;
    }
    const int64_t started = xiaotai_time_us();
    if (xiaotai_framework_start(&config) != XIAOTAI_OK) {
        printf("framework start failed\n");
        return;
    }
    printf("identity: %s, generation %" PRIu32 "\n", identity_state_name(xiaotai_identity_state()),
           xiaotai_identity_generation());
    memory_mark("framework start");
    (void)xiaotai_desk_report_board(XIAOTAI_BOARD_TITLE);
    (void)xiaotai_desk_report_part(XIAOTAI_DESK_DISPLAY, part_state(XIAOTAI_NEED_DISPLAY, display_failures));
    (void)xiaotai_desk_report_part(XIAOTAI_DESK_AUDIO,
                                   part_state(XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT, audio_failures));
    (void)xiaotai_desk_report_part(XIAOTAI_DESK_CAMERA, part_state(XIAOTAI_NEED_CAMERA, camera_failures + h264_failures));
    (void)xiaotai_desk_report_part(XIAOTAI_DESK_KEY, part_state(XIAOTAI_NEED_KEY, key_failures));
    const xiaotai_display_t *display = xiaotai_hal_display(0);
    (void)xiaotai_desk_report_part(XIAOTAI_DESK_TOUCH, display && display->read_touch
                                                           ? part_state(XIAOTAI_NEED_TOUCH, display_failures)
                                                           : XIAOTAI_DESK_PART_ABSENT);
    const xiaotai_err_t screen = status_screen_start();
    printf("status screen start 0x%x\n", (unsigned)screen);
    memory_mark("status screen start");
    const unsigned passed = xiaotai_desk_console_selftest();
    printf("xiaotai 3.0 basic self-test: %u/%u\n", passed, (unsigned)XIAOTAI_DESK_CONSOLE_STEPS);
    const unsigned call_failures = call_check();
    printf("call check: %u failures\n", call_failures);
    memory_mark("call check");
    printf("ai chat check: %u failures\n", ai_chat_check());
    printf("protocol check: %u failures\n",
           protocol_check(XIAOTAI_BOARD_ID, identity.revision, XIAOTAI_FIRMWARE_VERSION));
    printf("media check: %u failures\n", media_check());
    memory_mark("media check");
    printf("bridge check: %u failures\n", bridge_check());
    memory_mark("bridge check");
    printf("room check: %u failures\n", room_check());
    memory_mark("room check");
    printf("room media check: %u failures\n", room_media_check());
    memory_mark("room media check");
    if (product_needs(XIAOTAI_NEED_CAMERA)) {
        printf("video check: %u failures\n", video_check());
        memory_mark("video check");
    }
#if XIAOTAI_P4_TIRTC
    printf("tirtc check: %u failures\n", tirtc_check());
    memory_mark("tirtc check");
#endif
    const bool networked = product_needs(XIAOTAI_NEED_NETWORK);
    const unsigned network_failures = networked ? network_check(started) : 0U;
    printf(networked ? "network check: %u failures\n" : "network check: skipped (%u), not in the product's needs\n",
           network_failures);
    memory_mark("network check");
    const unsigned signaling_failures = networked ? signaling_check() : 0U;
    printf(networked ? "signaling check: %u failures\n"
                     : "signaling check: skipped (%u), not in the product's needs\n",
           signaling_failures);
    memory_mark("signaling check");
    const unsigned screen_failures = screen == XIAOTAI_OK ? screen_check() : 1U;
    printf("status screen: %u failures\n", screen_failures);
    memory_mark("status screen check");
    xiaotai_hal_report(report_line, NULL);
    print_memory();
    field_console(identity.revision);
}
