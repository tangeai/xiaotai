// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4 3.5" board (chip revision 3.x), 3.0 basic build: the
 * shared ESP-IDF application (firmware/esp-idf/common/xiaotai_esp_app: the
 * framework with the desk sample, its self-test, the display, audio and key
 * checks, the network engine on the Wi-Fi coprocessor with its HTTP and
 * business API checks, the signalling, call and room media checks, the live
 * status screen and the AT field console on UART0) with this board's hooks:
 * the camera (a few frames with their pixel statistics) and its hardware
 * H.264 encoder, the coprocessor's identity once the network is up, and the
 * call's video channel, where a key frame the peer asks for is encoded at
 * once as a forced IDR. Everything goes to the console on UART0. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/drivers/h264_encoder.h"
#include "xiaotai/esp_app.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/needs.h"
#include "xiaotai/net.h"
#include "xiaotai/port/os.h"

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

/* The peer asked for a key frame (the desk's key watcher, business task):
 * the next frame is encoded with force_key. Read on the main task after the
 * owner job that raised it signalled. */
static volatile bool s_video_force_key;

static void video_key_asked(void *ctx)
{
    (void)ctx;
    s_video_force_key = true;
}

/* Asks the peer for a key frame; the loopback's peer is this device, so the
 * request comes straight back as the peer asking us (video_key_asked). */
static void video_request_key(void *ctx)
{
    (void)ctx;
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    s_video_result = xiaotai_call_request_key();
    s_video_heap += (long)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (long)before;
    xiaotai_signal_give(&s_video_done);
}

#define VIDEO_FRAMES 8U
#define VIDEO_KEY_ASK_AT 4U /* frames sent (a key, then deltas) before the key frame is asked for */

/* Live camera frames through the hardware H.264 encoder into the call's
 * video channel (core/call over the desk's loopback RTC backend): a call is
 * answered, each frame is encoded and handed to xiaotai_call_send_video() on
 * the business task as it comes, and what comes back (the desk's video
 * watcher) is scanned for SPS/PPS/IDR and compared by hash. After some delta
 * frames a key frame is asked for (xiaotai_call_request_key, reflected by the
 * loopback as the peer asking): the very next frame must be a forced IDR with
 * SPS/PPS. The video path itself allocates nothing (heap read around each
 * send and the request). Returns the number of failed steps. */
static unsigned video_check(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera || !xiaotai_h264_available() || xiaotai_signal_init(&s_video_done) != XIAOTAI_OK) {
        printf("video check: no camera or encoder\n");
        return 1;
    }
    memset(&s_video_back, 0, sizeof s_video_back);
    s_video_heap = 0;
    s_video_force_key = false;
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
    unsigned deltas_before_ask = 0, asked_at = 0, forced_at = 0;
    bool asked = false, forced_ok = false;
    xiaotai_h264_nals_t forced_nals = {0};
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
        const bool forced = s_video_force_key;
        err = xiaotai_h264_encode(encoder, &frame, sent + refused == 0U || forced, &packet);
        if (err == XIAOTAI_OK && forced) {
            s_video_force_key = false;
            forced_at = sent + refused + 1U;
            xiaotai_h264_scan(packet.data, packet.size, &forced_nals);
            forced_ok = packet.key && forced_nals.valid && forced_nals.idr && forced_nals.sps && forced_nals.pps;
        } else if (err == XIAOTAI_OK && !packet.key && !asked) {
            ++deltas_before_ask;
        }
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
        if (!asked && sent == VIDEO_KEY_ASK_AT) {
            asked = true;
            asked_at = sent;
            if (!video_on_owner(video_request_key)) s_video_result = XIAOTAI_FAIL;
            printf("video key request after frame %u (%u delta frames): 0x%x, peer asked %s\n", asked_at,
                   deltas_before_ask, (unsigned)s_video_result, s_video_force_key ? "yes" : "no");
            if (s_video_result != XIAOTAI_OK || !s_video_force_key) ++failures;
        }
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
    const uint32_t asked_of_us = s_video_call.video_key_requests - call0.video_key_requests;
    const uint32_t asked_by_us = s_video_call.video_key_requests_sent - call0.video_key_requests_sent;
    printf("video force key: asked after frame %u (%u delta frames before), next frame %u %s, NAL sps %u pps %u "
           "idr %u slice %u %s; requests sent %" PRIu32 " received %" PRIu32 "\n",
           asked_at, deltas_before_ask, forced_at, forced_ok ? "key" : "NOT KEY", (unsigned)forced_nals.sps,
           (unsigned)forced_nals.pps, (unsigned)forced_nals.idr, (unsigned)forced_nals.slices,
           forced_nals.valid ? "well-formed" : "MALFORMED", asked_by_us, asked_of_us);
    if (!asked || !deltas_before_ask || forced_at != asked_at + 1U || !forced_ok || asked_by_us != 1U ||
        asked_of_us != 1U)
        ++failures;
    return failures;
}

/* The camera and its encoder, with the other parts. */
static unsigned camera_checks(void)
{
    const unsigned camera = xiaotai_esp_app_part_check("camera", XIAOTAI_NEED_CAMERA, camera_check);
    return camera + xiaotai_esp_app_part_check("h264", XIAOTAI_NEED_CAMERA, h264_check);
}

/* What the network engine read of the Wi-Fi coprocessor once it came up. */
static unsigned coprocessor_info(void)
{
    xiaotai_coprocessor_info_t info;
    const xiaotai_err_t err = xiaotai_net_coprocessor_info(false, &info);
    if (err == XIAOTAI_OK) {
        printf("coprocessor info (net engine): project %s, version %s, sdk %s, protocol %s, elf sha256 %.16s\n",
               info.project, info.version, info.platform, info.protocol, info.elf_sha256);
        return 0;
    }
    printf("coprocessor info (net engine) 0x%x\n", (unsigned)err);
    return 1;
}

static void video_checks(void)
{
    if (!xiaotai_esp_app_needs(XIAOTAI_NEED_CAMERA)) return;
    printf("video check: %u failures\n", video_check());
    xiaotai_esp_app_memory_mark("video check");
}

/* ---- the camera's H.264 for a live device video call (the shared
 * application's video hooks): the same camera mode and encoder settings as
 * the video check, one frame borrowed at a time. ---- */

#define LIVE_VIDEO_WAIT_MS 200U
/* A call's link carries less than the check's loopback: 2 Mbit/s filled
 * TiRTC's send buffer (most frames refused as busy) on the bench. */
#define LIVE_VIDEO_BITRATE_BPS 800000U

static struct {
    const xiaotai_camera_t *camera;
    xiaotai_h264_encoder_t *encoder;
    bool powered, open;
} s_live_video;

static void live_video_stop(void)
{
    const xiaotai_camera_t *camera = s_live_video.camera;
    if (camera && s_live_video.open) (void)camera->close(camera->self);
    if (camera && s_live_video.powered) (void)camera->set_power(camera->self, false);
    s_live_video.open = s_live_video.powered = false;
    xiaotai_h264_close(s_live_video.encoder);
    s_live_video.encoder = NULL;
}

static xiaotai_err_t live_video_start(void)
{
    const xiaotai_camera_t *camera = xiaotai_hal_camera(0);
    if (!camera || !xiaotai_h264_available()) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_live_video.camera = camera;
    const xiaotai_camera_mode_t mode = {.width = camera->desc.max_width, .height = camera->desc.max_height,
                                        .format = XIAOTAI_CAMERA_YUV420_PAIRED};
    const uint16_t align = camera->desc.row_align > 1U ? camera->desc.row_align : 16U;
    const xiaotai_h264_config_t config = {
        .width = mode.width, .height = mode.height,
        .rows = (uint16_t)((mode.height + align - 1U) / align * align),
        .fps = camera->desc.max_fps ? camera->desc.max_fps : 30U, .key_interval = H264_KEY_INTERVAL,
        .bitrate_bps = LIVE_VIDEO_BITRATE_BPS, .min_qp = 20, .max_qp = 40,
    };
    /* The encoder first: its reference rows want one large internal block
     * (about 92 KB at 1280 wide), which the camera's own allocations would
     * otherwise split for good after the first session. */
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    xiaotai_err_t err = xiaotai_h264_open(&config, &s_live_video.encoder);
    const xiaotai_err_t encoder_err = err;
    if (err == XIAOTAI_OK) err = camera->set_power(camera->self, true);
    s_live_video.powered = encoder_err == XIAOTAI_OK && err == XIAOTAI_OK;
    if (err == XIAOTAI_OK) err = camera->open(camera->self, &mode);
    s_live_video.open = s_live_video.powered && err == XIAOTAI_OK;
    printf("live video: encoder 0x%x, camera 0x%x (%ux%u, internal largest before %u, internal free %u, largest %u)\n",
           (unsigned)encoder_err, (unsigned)(encoder_err == XIAOTAI_OK ? err : XIAOTAI_OK), (unsigned)mode.width,
           (unsigned)mode.height, (unsigned)largest, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (err != XIAOTAI_OK) live_video_stop();
    return err;
}

static xiaotai_err_t live_video_next(bool force_key, xiaotai_esp_app_video_frame_t *out)
{
    const xiaotai_camera_t *camera = s_live_video.camera;
    xiaotai_camera_frame_t frame;
    xiaotai_err_t err = XIAOTAI_ERR_NOT_FOUND;
    const int64_t began = xiaotai_time_us();
    while (err == XIAOTAI_ERR_NOT_FOUND && xiaotai_time_us() - began < (int64_t)LIVE_VIDEO_WAIT_MS * 1000) {
        err = camera->borrow(camera->self, &frame);
        if (err == XIAOTAI_ERR_NOT_FOUND) xiaotai_delay_ms(5);
    }
    if (err != XIAOTAI_OK) return err;
    xiaotai_h264_packet_t packet;
    err = xiaotai_h264_encode(s_live_video.encoder, &frame, force_key, &packet);
    /* The packet lives in the encoder until the next frame: the camera frame
     * goes back now. */
    (void)camera->release(camera->self, &frame);
    if (err != XIAOTAI_OK) return err;
    *out = (xiaotai_esp_app_video_frame_t){.data = packet.data, .size = packet.size, .key = packet.key,
                                           .timestamp_ms = (uint32_t)(frame.captured_us / 1000)};
    return XIAOTAI_OK;
}

static void live_video_done(void) {}

void app_main(void)
{
    /* The call's video comes back to the video check, and a key frame the
     * peer asks for is forced on the next encode. */
    xiaotai_desk_video_watch(video_back, NULL);
    xiaotai_desk_video_key_watch(video_key_asked, NULL);
    static const xiaotai_esp_app_board_t board = {
        .discovery_url = CONFIG_XIAOTAI_P4_DISCOVERY_URL,
        .camera_checks = camera_checks,
        .video_start = live_video_start,
        .video_next = live_video_next,
        .video_done = live_video_done,
        .video_stop = live_video_stop,
        .net_up = coprocessor_info,
        .business_checks = video_checks,
    };
    xiaotai_esp_app_run(&board);
}
