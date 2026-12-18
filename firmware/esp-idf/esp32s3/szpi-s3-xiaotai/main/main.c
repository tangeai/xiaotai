// SPDX-License-Identifier: MIT
/* LCKFB ESP32-S3 board, 3.0 basic build: the shared ESP-IDF application
 * (firmware/esp-idf/common/xiaotai_esp_app: the framework with the desk
 * sample, its self-test, the display, audio and key checks, the network
 * engine on the chip's own Wi-Fi with its HTTP and business API checks, the
 * signalling, call and room media checks, the live status screen and the AT
 * field console) with this board's hooks: the DVP camera (a few frames with
 * their pixel statistics), its frames as JPEG (software encoder), and MJPEG
 * video through the call's video channel. Everything goes to the console. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/drivers/jpeg_encoder.h"
#include "xiaotai/esp_app.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/mjpeg.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/os.h"

#define CAMERA_FRAMES 3U
#define CAMERA_WAIT_MS 3000U
#define JPEG_QUALITY 60U

/* Camera 0 powered and open in its one YUV422 mode; false (and the camera
 * left closed and off) when it cannot be. */
static bool camera_start(const xiaotai_camera_t *camera)
{
    xiaotai_err_t err = camera->set_power(camera->self, true);
    const xiaotai_camera_mode_t mode = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                        .format = XIAOTAI_CAMERA_YUV422};
    const int64_t began = xiaotai_time_us();
    if (err == XIAOTAI_OK) err = camera->open(camera->self, &mode);
    printf("camera open 0x%x in %u ms: %ux%u yuv422\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)mode.width, (unsigned)mode.height);
    if (err == XIAOTAI_OK) return true;
    (void)camera->close(camera->self);
    (void)camera->set_power(camera->self, false);
    return false;
}

static unsigned camera_stop(const xiaotai_camera_t *camera)
{
    const xiaotai_err_t err = camera->close(camera->self);
    const xiaotai_err_t off = camera->set_power(camera->self, false);
    printf("camera close 0x%x, power off 0x%x\n", (unsigned)err, (unsigned)off);
    return err != XIAOTAI_OK || off != XIAOTAI_OK;
}

/* The next frame within CAMERA_WAIT_MS (borrow never waits). */
static xiaotai_err_t wait_frame(const xiaotai_camera_t *camera, xiaotai_camera_frame_t *frame)
{
    const int64_t began = xiaotai_time_us();
    xiaotai_err_t err;
    while ((err = camera->borrow(camera->self, frame)) == XIAOTAI_ERR_NOT_FOUND &&
           xiaotai_time_us() - began < (int64_t)CAMERA_WAIT_MS * 1000)
        xiaotai_delay_ms(10);
    return err;
}

static xiaotai_err_t camera_next(const xiaotai_camera_t *camera, xiaotai_camera_frame_t *frame, bool first)
{
    xiaotai_err_t err = wait_frame(camera, frame);
    /* The sensor can identify successfully after a reopen but never produce
     * a frame. Retry only the initial timeout, with no frame outstanding. */
    if (!first || err != XIAOTAI_ERR_NOT_FOUND) return err;
    printf("camera: first frame timed out; restarting once\n");
    if (camera_stop(camera)) return XIAOTAI_FAIL;
    xiaotai_delay_ms(100);
    if (!camera_start(camera)) return XIAOTAI_FAIL;
    return wait_frame(camera, frame);
}

/* CAMERA_FRAMES frames with their byte statistics (a live picture gives
 * varied, non-zero bytes), each also as JPEG: a whole JPEG (SOI, EOI) and
 * smaller than the raw frame. Returns the failed steps. */
static unsigned camera_check(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera || !camera_start(camera)) {
        printf("camera: %s\n", camera ? "does not start" : "none");
        return 1;
    }
    xiaotai_jpeg_encoder_t *jpeg = NULL;
    const xiaotai_jpeg_config_t config = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                          .quality = JPEG_QUALITY};
    xiaotai_err_t err = xiaotai_jpeg_open(&config, &jpeg);
    unsigned failures = err != XIAOTAI_OK, frames = 0;
    if (err != XIAOTAI_OK) printf("jpeg open 0x%x\n", (unsigned)err);
    while (jpeg && frames < CAMERA_FRAMES) {
        xiaotai_camera_frame_t frame;
        err = camera_next(camera, &frame, frames == 0);
        if (err != XIAOTAI_OK) {
            printf("camera borrow 0x%x\n", (unsigned)err);
            ++failures;
            break;
        }
        uint8_t lo = 255, hi = 0;
        uint64_t sum = 0;
        for (size_t i = 0; i < frame.size; ++i) {
            lo = frame.data[i] < lo ? frame.data[i] : lo;
            hi = frame.data[i] > hi ? frame.data[i] : hi;
            sum += frame.data[i];
        }
        xiaotai_jpeg_packet_t packet;
        err = xiaotai_jpeg_encode(jpeg, &frame, &packet);
        const xiaotai_mjpeg_fault_t fault = err == XIAOTAI_OK ? xiaotai_mjpeg_check(packet.data, packet.size)
                                                              : XIAOTAI_MJPEG_EMPTY;
        ++frames;
        printf("camera frame %u: %ux%u, %u bytes, bytes min %u max %u mean %u; jpeg 0x%x %u bytes (%s), "
               "encode %u ms\n", frames, (unsigned)frame.width, (unsigned)frame.height, (unsigned)frame.size,
               (unsigned)lo, (unsigned)hi, (unsigned)(frame.size ? sum / frame.size : 0), (unsigned)err,
               (unsigned)packet.size, xiaotai_mjpeg_fault_name(fault), (unsigned)(packet.encode_us / 1000U));
        if (!frame.size || hi == lo || fault != XIAOTAI_MJPEG_OK || packet.size >= frame.size) ++failures;
        if (camera->release(camera->self, &frame) != XIAOTAI_OK) ++failures;
    }
    xiaotai_jpeg_close(jpeg);
    printf("camera: %u/%u frames as JPEG\n", frames, CAMERA_FRAMES);
    if (frames < CAMERA_FRAMES) ++failures;
    return failures + camera_stop(camera);
}

/* ------------------------------------------------------- call video */

static uint32_t fnv1a(const uint8_t *data, size_t size)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 16777619u;
    return h;
}

/* Seen on the business task as each video frame of the call comes back. */
static struct {
    unsigned frames, whole;
    uint64_t bytes;
    uint32_t hash; /* of the last frame */
} s_back;

static void video_back(void *ctx, const xiaotai_call_video_t *frame)
{
    (void)ctx;
    ++s_back.frames;
    s_back.whole += frame->codec == XIAOTAI_RTC_VIDEO_MJPEG &&
                    xiaotai_mjpeg_check(frame->data, frame->size) == XIAOTAI_MJPEG_OK;
    s_back.bytes += frame->size;
    s_back.hash = fnv1a(frame->data, frame->size);
}

static xiaotai_signal_t s_done;
static xiaotai_call_video_t s_frame;
static xiaotai_err_t s_result;
static long s_heap; /* free heap after minus before, summed over the sends (business task) */
static xiaotai_call_status_t s_call;

static void video_send(void *ctx)
{
    (void)ctx;
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    s_result = xiaotai_call_send_video(&s_frame);
    s_heap += (long)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (long)before;
    xiaotai_signal_give(&s_done);
}

static void video_status(void *ctx)
{
    (void)ctx;
    xiaotai_call_status(&s_call);
    xiaotai_signal_give(&s_done);
}

static bool on_owner(void (*job)(void *))
{
    return xiaotai_run(job, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_done, 2000);
}

#define VIDEO_FRAMES 5U

/* Live camera frames as JPEG into the call's video channel (core/call over
 * the desk's loopback RTC backend): a call is answered, each frame is encoded
 * and handed to xiaotai_call_send_video() as MJPEG on the business task, and
 * what comes back (the desk's video watcher) must be a whole JPEG with the
 * same bytes. A frame cut short is refused and counted (video_rejected). The
 * video path itself allocates nothing. Returns the failed steps. */
static unsigned video_check(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera || !xiaotai_jpeg_available() || xiaotai_signal_init(&s_done) != XIAOTAI_OK) {
        printf("video check: no camera or encoder\n");
        return 1;
    }
    memset(&s_back, 0, sizeof s_back);
    s_heap = 0;
    if (!on_owner(video_status)) return 1;
    const xiaotai_call_status_t call0 = s_call;
    if (!xiaotai_desk_console_run("ring") || !xiaotai_desk_console_run("answer") || !on_owner(video_status) ||
        s_call.state != XIAOTAI_CALL_TALKING) {
        printf("video check: no talking call\n");
        (void)xiaotai_desk_console_run("hangup");
        return 1;
    }
    unsigned failures = 0, sent = 0, refused = 0, mismatched = 0;
    xiaotai_jpeg_encoder_t *jpeg = NULL;
    if (camera_start(camera)) {
        const xiaotai_jpeg_config_t config = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                              .quality = JPEG_QUALITY};
        if (xiaotai_jpeg_open(&config, &jpeg) != XIAOTAI_OK) ++failures;
    } else {
        ++failures;
    }
    while (jpeg && sent + refused < VIDEO_FRAMES) {
        xiaotai_camera_frame_t frame;
        const xiaotai_err_t capture = camera_next(camera, &frame, !sent && !refused);
        if (capture != XIAOTAI_OK) {
            printf("video check: camera borrow 0x%x\n", (unsigned)capture);
            ++failures;
            break;
        }
        xiaotai_jpeg_packet_t packet;
        const xiaotai_err_t err = xiaotai_jpeg_encode(jpeg, &frame, &packet);
        if (err == XIAOTAI_OK) {
            s_frame = (xiaotai_call_video_t){.codec = XIAOTAI_RTC_VIDEO_MJPEG, .key = true,
                                             .timestamp_ms = (uint32_t)(frame.captured_us / 1000),
                                             .data = packet.data, .size = packet.size};
            const uint32_t hash = fnv1a(packet.data, packet.size);
            const unsigned back_before = s_back.frames;
            if (!on_owner(video_send)) s_result = XIAOTAI_FAIL;
            const bool back = s_back.frames == back_before + 1U && s_back.hash == hash;
            if (s_result == XIAOTAI_OK) ++sent;
            else ++refused;
            mismatched += !back;
            printf("video frame %u: %u bytes jpeg, sent 0x%x, back %s\n", sent + refused, (unsigned)packet.size,
                   (unsigned)s_result, back ? "same bytes" : "MISSING");
        } else {
            printf("jpeg encode 0x%x\n", (unsigned)err);
            ++failures;
        }
        const bool last = sent + refused == VIDEO_FRAMES;
        if (last && err == XIAOTAI_OK && packet.size > 4U) {
            /* The same picture cut short (no EOI) must be refused. */
            s_frame.size = packet.size - 2U;
            if (!on_owner(video_send)) s_result = XIAOTAI_FAIL;
            printf("video cut frame: %u bytes, sent 0x%x (refused as it should be: %s)\n", (unsigned)s_frame.size,
                   (unsigned)s_result, s_result == XIAOTAI_ERR_INVALID_ARG ? "yes" : "NO");
            if (s_result != XIAOTAI_ERR_INVALID_ARG) ++failures;
        }
        if (camera->release(camera->self, &frame) != XIAOTAI_OK) ++failures;
        if (err != XIAOTAI_OK) break;
    }
    xiaotai_jpeg_close(jpeg);
    failures += camera_stop(camera);
    (void)xiaotai_desk_console_run("hangup");
    if (!on_owner(video_status)) ++failures;
    const uint32_t out = s_call.video_sent - call0.video_sent;
    const uint32_t back = s_call.video_received - call0.video_received;
    const uint32_t rejected = s_call.video_rejected - call0.video_rejected;
    printf("video check: %u/%u camera frames -> JPEG -> call video MJPEG sent %" PRIu32 " back %" PRIu32
           " (whole JPEG %u, %" PRIu64 " bytes), refused %u, mismatched %u, cut frames rejected %" PRIu32
           "; call %s after hangup; heap over the sends %+ld bytes\n",
           sent, VIDEO_FRAMES, out, back, s_back.whole, s_back.bytes, refused, mismatched, rejected,
           xiaotai_call_state_name(s_call.state), s_heap);
    if (sent != VIDEO_FRAMES || refused || out != VIDEO_FRAMES || back != VIDEO_FRAMES || mismatched ||
        s_back.whole != VIDEO_FRAMES || rejected != 1U)
        ++failures;
    if (s_heap < 0 || s_call.state != XIAOTAI_CALL_IDLE) ++failures;
    return failures;
}

static unsigned camera_checks(void)
{
    return xiaotai_esp_app_part_check("camera", XIAOTAI_NEED_CAMERA, camera_check);
}

static void video_checks(void)
{
    if (!xiaotai_esp_app_needs(XIAOTAI_NEED_CAMERA)) return;
    printf("video check: %u failures\n", video_check());
    xiaotai_esp_app_memory_mark("video check");
}

void app_main(void)
{
    xiaotai_desk_video_watch(video_back, NULL);
    static const xiaotai_esp_app_board_t board = {
        .discovery_url = CONFIG_XIAOTAI_S3_DISCOVERY_URL,
        .camera_checks = camera_checks,
        .business_checks = video_checks,
    };
    xiaotai_esp_app_run(&board);
}
