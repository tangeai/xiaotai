// SPDX-License-Identifier: MIT
#include "xiaotai/format.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/net_driver.h"
#include "xiaotai/port/stream.h"
#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
#define CHECK(expr) static_assert((expr), #expr)
#define ZERO {}
#else
#define CHECK(expr) _Static_assert((expr), #expr)
#define ZERO {0}
#endif

CHECK(sizeof(xiaotai_ops_version_t) == 8);
CHECK(offsetof(xiaotai_ops_version_t, major) == 0);
CHECK(offsetof(xiaotai_ops_version_t, minor) == 2);
CHECK(offsetof(xiaotai_ops_version_t, struct_size) == 4);

/* Codec IDs are shared. Frame and RTC tags instead carry profile information. */
#define SAME(a, b) CHECK((int)(a) == (int)(b))
SAME(XIAOTAI_FORMAT_AUDIO_NONE, XIAOTAI_CODEC_NONE);
SAME(XIAOTAI_FORMAT_AUDIO_G711A, XIAOTAI_AUDIO_G711A);
SAME(XIAOTAI_FORMAT_AUDIO_G711U, XIAOTAI_CODEC_G711U);
SAME(XIAOTAI_FORMAT_AUDIO_OPUS, XIAOTAI_AUDIO_OPUS);
SAME(XIAOTAI_FORMAT_AUDIO_PCM16, XIAOTAI_AUDIO_PCM16);
SAME(XIAOTAI_FORMAT_VIDEO_NONE, XIAOTAI_RTC_VIDEO_NONE);
SAME(XIAOTAI_FORMAT_VIDEO_JPEG, XIAOTAI_CODEC_JPEG);
SAME(XIAOTAI_FORMAT_VIDEO_H264, XIAOTAI_CODEC_H264);

#define PROFILE(frame, rtc, tag, codec) \
    CHECK((frame) == (tag) && (rtc) == (tag)); \
    SAME(XIAOTAI_FORMAT_PROFILE_CODEC(tag), codec)
PROFILE(XIAOTAI_FRAME_PCMA, XIAOTAI_RTC_AUDIO_PCMA_8K, 0, XIAOTAI_FORMAT_AUDIO_G711A);
PROFILE(XIAOTAI_FRAME_H264, XIAOTAI_RTC_VIDEO_H264, 1, XIAOTAI_FORMAT_VIDEO_H264);
PROFILE(XIAOTAI_FRAME_MJPEG, XIAOTAI_RTC_VIDEO_MJPEG, 2, XIAOTAI_FORMAT_VIDEO_JPEG);
PROFILE(XIAOTAI_FRAME_ALAW_16K, XIAOTAI_RTC_AUDIO_ALAW_16K, 3, XIAOTAI_FORMAT_AUDIO_G711A);
PROFILE(XIAOTAI_FRAME_OPUS_16K, XIAOTAI_RTC_AUDIO_OPUS_16K, 4, XIAOTAI_FORMAT_AUDIO_OPUS);
SAME(XIAOTAI_FORMAT_PROFILE_CODEC(5), XIAOTAI_CODEC_NONE);

#define PIXEL(name) SAME(XIAOTAI_FORMAT_PIXEL_##name, XIAOTAI_PIXEL_##name)
PIXEL(RGB565);
PIXEL(MONO1);
PIXEL(RGB888);
PIXEL(MONO1_VLSB);
PIXEL(XRGB8888);

/* Stream IDs and camera bit positions are separate namespaces. */
#define MAP(source, id, target, value) CHECK((source) == (id) && (target) == (value))
/* S16LE corresponds to native PCM16 on little-endian hosts only. */
MAP(XIAOTAI_FORMAT_S16LE, 1, XIAOTAI_FORMAT_AUDIO_PCM16, 5);
MAP(XIAOTAI_FORMAT_RGB565LE, 2, XIAOTAI_FORMAT_PIXEL_RGB565, 0);
MAP(XIAOTAI_FORMAT_YUYV, 3, XIAOTAI_FORMAT_PIXEL_YUYV, 5);
MAP(XIAOTAI_FORMAT_JPEG, 4, XIAOTAI_FORMAT_VIDEO_JPEG, 3);
MAP(XIAOTAI_FORMAT_H264, 5, XIAOTAI_FORMAT_VIDEO_H264, 4);
MAP(XIAOTAI_FORMAT_NV12, 6, XIAOTAI_FORMAT_PIXEL_NV12, 6);
MAP(XIAOTAI_FORMAT_XRGB8888, 7, XIAOTAI_FORMAT_PIXEL_XRGB8888, 4);
MAP(XIAOTAI_CAMERA_YUV422, 1u << 0, XIAOTAI_FORMAT_PIXEL_YUYV, 5);
MAP(XIAOTAI_CAMERA_JPEG, 1u << 1, XIAOTAI_FORMAT_VIDEO_JPEG, 3);
MAP(XIAOTAI_CAMERA_RGB565, 1u << 2, XIAOTAI_FORMAT_PIXEL_RGB565, 0);
MAP(XIAOTAI_CAMERA_YUV420_PAIRED, 1u << 3, XIAOTAI_FORMAT_PIXEL_YUV420_PAIRED, 7);
MAP(XIAOTAI_CAMERA_H264, 1u << 4, XIAOTAI_FORMAT_VIDEO_H264, 4);
MAP(XIAOTAI_CAMERA_NV12, 1u << 5, XIAOTAI_FORMAT_PIXEL_NV12, 6);

/* Pre-version layouts, in bytes, for ILP32 and LP64 hosts. */
CHECK(sizeof(void *) == 4 || sizeof(void *) == 8);
#define ABI(bytes32, bytes64) (sizeof(void *) == 4 ? (bytes32) : (bytes64))
#define FIELD(type, member, b32, b64) CHECK(offsetof(xiaotai_##type##_t, member) == ABI(b32, b64))
#define TAIL(type, b32, b64) \
    FIELD(type, ops_version, b32, b64); \
    CHECK(sizeof(xiaotai_##type##_t) == ABI(b32, b64) + sizeof(xiaotai_ops_version_t))
FIELD(audio_input, desc, 0, 0);
FIELD(audio_input, info, 48, 48);
FIELD(audio_input, open, 60, 64);
FIELD(audio_input, read, 64, 72);
FIELD(audio_input, close, 68, 80);
FIELD(audio_input, set_gain_db, 72, 88);
FIELD(audio_input, stats, 76, 96);
FIELD(audio_input, self, 80, 104);
TAIL(audio_input, 84, 112);

FIELD(audio_output, desc, 0, 0);
FIELD(audio_output, info, 48, 48);
FIELD(audio_output, open, 60, 64);
FIELD(audio_output, write, 64, 72);
FIELD(audio_output, set_volume, 68, 80);
FIELD(audio_output, set_muted, 72, 88);
FIELD(audio_output, set_enabled, 76, 96);
FIELD(audio_output, flush_frames, 80, 104);
FIELD(audio_output, close, 84, 112);
FIELD(audio_output, stats, 88, 120);
FIELD(audio_output, self, 92, 128);
TAIL(audio_output, 96, 136);

FIELD(display, desc, 0, 0);
FIELD(display, open, 28, 32);
FIELD(display, set_backlight, 32, 40);
FIELD(display, present, 36, 48);
FIELD(display, read_touch, 40, 56);
FIELD(display, self, 44, 64);
FIELD(display, open_bound, 48, 72);
TAIL(display, 52, 80);

FIELD(touch, desc, 0, 0);
FIELD(touch, open, 8, 8);
FIELD(touch, read, 12, 16);
FIELD(touch, close, 16, 24);
FIELD(touch, self, 20, 32);
TAIL(touch, 24, 40);

FIELD(input, desc, 0, 0);
FIELD(input, open, 20, 32);
FIELD(input, poll, 24, 40);
FIELD(input, read, 28, 48);
FIELD(input, read_level, 32, 56);
FIELD(input, self, 36, 64);
TAIL(input, 40, 72);

FIELD(output, desc, 0, 0);
FIELD(output, set, 12, 24);
FIELD(output, write, 16, 32);
FIELD(output, self, 20, 40);
TAIL(output, 24, 48);

FIELD(camera, desc, 0, 0);
FIELD(camera, prepare, 16, 16);
FIELD(camera, set_power, 20, 24);
FIELD(camera, open, 24, 32);
FIELD(camera, close, 28, 40);
FIELD(camera, borrow, 32, 48);
FIELD(camera, release, 36, 56);
FIELD(camera, self, 40, 64);
FIELD(camera, request_keyframe, 44, 72);
TAIL(camera, 48, 80);

FIELD(network, desc, 0, 0);
FIELD(network, driver_config, 8, 8);
FIELD(network, prepare, 12, 16);
FIELD(network, coprocessor_info, 16, 24);
FIELD(network, coprocessor_update, 20, 32);
FIELD(network, coprocessor_command, 24, 40);
FIELD(network, self, 28, 48);
FIELD(network, prepare_with_identity, 32, 56);
FIELD(network, launcher_network, 36, 64);
TAIL(network, 40, 72);

FIELD(measurement, desc, 0, 0);
FIELD(measurement, read, 12, 24);
FIELD(measurement, self, 16, 32);
TAIL(measurement, 20, 40);

FIELD(board_ops, identity, 0, 0);
FIELD(board_ops, init, 16, 32);
FIELD(board_ops, audio_input, 20, 40);
FIELD(board_ops, audio_output, 24, 48);
FIELD(board_ops, display, 28, 56);
FIELD(board_ops, input, 32, 64);
FIELD(board_ops, output, 36, 72);
FIELD(board_ops, camera, 40, 80);
FIELD(board_ops, network, 44, 88);
FIELD(board_ops, measurement, 48, 96);
FIELD(board_ops, report, 52, 104);
FIELD(board_ops, ctx, 56, 112);
FIELD(board_ops, touch, 60, 120);
TAIL(board_ops, 64, 128);

FIELD(net_driver, kind, 0, 0);
FIELD(net_driver, name, 4, 8);
FIELD(net_driver, capabilities, 8, 16);
FIELD(net_driver, start, 12, 24);
FIELD(net_driver, join, 16, 32);
FIELD(net_driver, join_radio_unavailable, 20, 40);
FIELD(net_driver, leave, 24, 48);
FIELD(net_driver, scan, 28, 56);
FIELD(net_driver, scan_cancel, 32, 64);
FIELD(net_driver, scan_read, 36, 72);
FIELD(net_driver, ap_start, 40, 80);
FIELD(net_driver, ap_stop, 44, 88);
FIELD(net_driver, signal, 48, 96);
FIELD(net_driver, mac, 52, 104);
FIELD(net_driver, report, 56, 112);
FIELD(net_driver, self, 60, 120);
TAIL(net_driver, 64, 128);

FIELD(rtc_backend_ops, caps, 0, 0);
FIELD(rtc_backend_ops, start, 4, 8);
FIELD(rtc_backend_ops, stop, 8, 16);
FIELD(rtc_backend_ops, uninit, 12, 24);
FIELD(rtc_backend_ops, connect, 16, 32);
FIELD(rtc_backend_ops, cancel, 20, 40);
FIELD(rtc_backend_ops, disconnect, 24, 48);
FIELD(rtc_backend_ops, send, 28, 56);
FIELD(rtc_backend_ops, poll, 32, 64);
FIELD(rtc_backend_ops, request_key, 36, 72);
FIELD(rtc_backend_ops, connect_service, 40, 80);
FIELD(rtc_backend_ops, command, 44, 88);
FIELD(rtc_backend_ops, subscribe_audio, 48, 96);
FIELD(rtc_backend_ops, subscribe_video, 52, 104);
FIELD(rtc_backend_ops, reject_service, 56, 112);
TAIL(rtc_backend_ops, 60, 120);

int main(void)
{
    const xiaotai_board_ops_t legacy = ZERO;
    const xiaotai_ops_version_t current = {1, 0, sizeof(xiaotai_board_ops_t)};
    return (legacy.ops_version.major | legacy.ops_version.minor | legacy.ops_version.struct_size) != 0 ||
           current.struct_size != sizeof(legacy);
}
