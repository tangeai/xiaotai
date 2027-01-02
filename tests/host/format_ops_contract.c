// SPDX-License-Identifier: MIT
#include "xiaotai/format.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/net_driver.h"
#include "xiaotai/port/audio_ready.h"
#include "xiaotai/port/ble_provision.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/coprocessor.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/hash.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/kws.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/ota.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/sleep.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/stream.h"
#include "xiaotai/port/tensor.h"
#include "xiaotai/port/touch.h"
#include "xiaotai/rtc_backend.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/ui_theme.h"

#ifdef __cplusplus
#include <type_traits>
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
FIELD(rtc_backend_v1_1, base, 0, 0);
FIELD(rtc_backend_v1_1, service_request, 68, 128);
CHECK(sizeof(xiaotai_rtc_backend_v1_1_t) == ABI(72, 136));
#ifdef __cplusplus
CHECK(std::is_standard_layout_v<xiaotai_rtc_backend_ops_t>);
CHECK(std::is_standard_layout_v<xiaotai_rtc_backend_v1_1_t>);
#endif

/* Discovery owns the version and byte count for each chip table, including
 * stream prefixes shared by camera, codec, display and PCM. */
FIELD(chip_cap, struct_size, 0, 0);
FIELD(chip_cap, id, 4, 4);
FIELD(chip_cap, major, 8, 8);
FIELD(chip_cap, minor, 12, 12);
FIELD(chip_cap, patch, 16, 16);
FIELD(chip_cap, ops_size, 28, 28);
FIELD(chip_cap, ops, 32, 32);
CHECK(sizeof(xiaotai_chip_cap_t) == ABI(36, 40));

#define CHIP_OPS(type, first, last, slots) \
    CHECK(offsetof(xiaotai_##type##_ops_t, first) == 0); \
    CHECK(offsetof(xiaotai_##type##_ops_t, last) == ((slots) - 1) * sizeof(void *)); \
    CHECK(sizeof(xiaotai_##type##_ops_t) == (slots) * sizeof(void *))
CHIP_OPS(audio_ready, snapshot, unwatch, 3);
CHIP_OPS(ble_provision, open, close, 4);
CHIP_OPS(camera_control, stream, is_keyframe, 9);
CHIP_OPS(camera_csi, base, csi_info, 13);
CHIP_OPS(camera_dvp, base, open_dvp, 14);
CHIP_OPS(codec_aec, base, open_aec, 9);
CHIP_OPS(codec_h264, base, submit_h264, 11);
CHIP_OPS(codec_jpeg, stream, open_jpeg, 8);
CHIP_OPS(coprocessor, wait_ready, identify, 2);
CHIP_OPS(display_control, stream, set_backlight, 8);
CHIP_OPS(dsi, open, close, 3);
CHIP_OPS(gpio, open, unbind, 8);
CHIP_OPS(hash, begin, abort, 4);
CHIP_OPS(i2c, open, close, 3);
CHIP_OPS(i2c_shared, base, recover, 8);
CHIP_OPS(kv_ro, get_str, get_str, 1);
CHIP_OPS(kws, start, stop, 2);
CHIP_OPS(cache, clean, invalidate, 2);
CHIP_OPS(ota_observe, slot, observe, 10);
CHIP_OPS(ota, begin, rollback, 8);
CHIP_OPS(ota_slot, ota, slot_bytes, 9);
CHIP_OPS(pcm_control, stream, observe, 10);
CHIP_OPS(pcm_duplex, base, set_amp, 17);
CHIP_OPS(pwm_config, base, close_at, 5);
CHIP_OPS(pwm, open, close, 3);
CHIP_OPS(sleep, query, configure, 2);
CHIP_OPS(spi, open, close, 3);
CHIP_OPS(spi_panel, base, close_panel, 11);
CHIP_OPS(stream, open, close, 7);
CHIP_OPS(tensor, open, close, 3);
CHIP_OPS(touch, poll, poll, 1);

FIELD(ui_pointer_ops, read, 0, 0);
FIELD(ui_pointer_ops, ctx, 4, 8);
TAIL(ui_pointer_ops, 8, 16);

FIELD(ui_surface_ops, present, 0, 0);
FIELD(ui_surface_ops, flush, 4, 8);
FIELD(ui_surface_ops, wait_vsync, 8, 16);
FIELD(ui_surface_ops, acquire_buffer, 12, 24);
FIELD(ui_surface_ops, set_backlight, 16, 32);
FIELD(ui_surface_ops, struct_size, 20, 40);
CHECK(sizeof(xiaotai_ui_surface_ops_t) == ABI(24, 48));
FIELD(ui_surface, ops, 68, 80);
FIELD(ui_surface, accel, 92, 128);
FIELD(ui_surface, ctx, 100, 144);
CHECK(sizeof(xiaotai_ui_surface_t) == ABI(104, 152));

/* Optional direct video must not extend any table read from legacy callers. */
CHECK(sizeof(xiaotai_live_display_t) == ABI(24, 32));
CHECK(sizeof(xiaotai_hal_live_accel_t) == ABI(12, 24));
CHECK(sizeof(xiaotai_theme_t) == ABI(56, 112));
CHECK(sizeof(xiaotai_ui_video_source_t) == ABI(16, 32));

/* Assembly passes the present operation through without a cast or adapter. */
typedef xiaotai_err_t (*present_fn)(void *, const xiaotai_live_video_frame_t *,
                                    const xiaotai_ui_surface_rect_t *, uint16_t);
typedef bool (*exclusive_fn)(void *, xiaotai_ui_surface_rect_t *);
#ifdef __cplusplus
/* Type checks alone do not enforce C linkage. */
extern "C" xiaotai_err_t xiaotai_live_ui_companion_video_presenter_install(
    xiaotai_live_video_present_fn_t, void *);
#define SIGNATURE(expr, type) CHECK((std::is_same_v<decltype(expr), type>))
#else
#define SIGNATURE(expr, type) CHECK(_Generic((expr), type: 1, default: 0))
#endif
SIGNATURE(&xiaotai_hal_live_video_presenter, xiaotai_hal_live_video_presenter_t (*)(void));
SIGNATURE(((xiaotai_hal_live_video_presenter_t *)0)->present_video_rect, present_fn);
SIGNATURE(((xiaotai_hal_live_video_presenter_t *)0)->present_video_rect, xiaotai_live_video_present_fn_t);
SIGNATURE(&xiaotai_live_ui_companion_video_presenter_install, xiaotai_err_t (*)(present_fn, void *));
SIGNATURE(&xiaotai_ui_video_presenter_register, xiaotai_err_t (*)(uint8_t, present_fn, void *));
SIGNATURE(&xiaotai_ui_host_exclusive_video_rect, xiaotai_err_t (*)(const xiaotai_ui_host_t *, exclusive_fn));
SIGNATURE(&xiaotai_ui_video_try_present, xiaotai_err_t (*)(uint8_t, const xiaotai_live_video_frame_t *, uint16_t));

FIELD(live_cloud_ops, ai_access, 0, 0);
FIELD(live_cloud_ops, ai_role_id, 4, 8);
FIELD(live_cloud_ops, room_join, 8, 16);
FIELD(live_cloud_ops, room_assignment, 12, 24);
FIELD(live_cloud_ops, room_create, 16, 32);
FIELD(live_cloud_ops, room_connect, 20, 40);
FIELD(live_cloud_ops, room_presence, 24, 48);
FIELD(live_cloud_ops, room_leave, 28, 56);
FIELD(live_cloud_ops, call_info, 32, 64);
FIELD(live_cloud_ops, call_request, 36, 72);
FIELD(live_cloud_ops, call_reject, 40, 80);
FIELD(live_cloud_ops, call_cancel, 44, 88);
FIELD(live_cloud_ops, call_hangup, 48, 96);
FIELD(live_cloud_ops, rtc_start, 52, 104);
FIELD(live_cloud_ops, rtc_connect, 56, 112);
FIELD(live_cloud_ops, rtc_subscribe_audio, 60, 120);
FIELD(live_cloud_ops, rtc_send_command, 64, 128);
FIELD(live_cloud_ops, voip_call, 68, 136);
FIELD(live_cloud_ops, wechat_contact_get, 72, 144);
FIELD(live_cloud_ops, voip_call_by_ref, 76, 152);
FIELD(live_cloud_ops, voip_access, 80, 160);
FIELD(live_cloud_ops, voip_reject, 84, 168);
FIELD(live_cloud_ops, voip_cancel, 88, 176);
FIELD(live_cloud_ops, rtc_subscribe_video, 92, 184);
FIELD(live_cloud_ops, match_peer, 96, 192);
FIELD(live_cloud_ops, rtc_send, 100, 200);
FIELD(live_cloud_ops, room_member_read, 104, 208);
FIELD(live_cloud_ops, online_generation, 108, 216);
FIELD(live_cloud_ops, try_commit_voip_camera, 112, 224);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
typedef xiaotai_err_t (*query_audio_fn)(xiaotai_cloud_service_session *, uint64_t, xiaotai_media_audio_pair_t *);
SIGNATURE(&xiaotai_cloud_media_bridge_query_audio_profile, query_audio_fn);
SIGNATURE(((xiaotai_live_cloud_ops_t *)0)->rtc_query_audio_profile, query_audio_fn);
FIELD(live_cloud_ops, rtc_query_audio_profile, 116, 232);
TAIL(live_cloud_ops, 120, 240);
#else
TAIL(live_cloud_ops, 116, 232);
#endif

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
FIELD(live_media_ops, prepare_audio, 0, 0);
FIELD(live_media_ops, progress, 4, 8);
#define MEDIA_PREFIX 2
#else
#define MEDIA_PREFIX 0
#endif
#define MEDIA_FIELD(member, slot) \
    CHECK(offsetof(xiaotai_live_media_ops_t, member) == (MEDIA_PREFIX + (slot)) * sizeof(void *))
MEDIA_FIELD(prepare_profile, 0);
MEDIA_FIELD(start, 1);
MEDIA_FIELD(set_inputs, 2);
MEDIA_FIELD(set_capture, 3);
MEDIA_FIELD(flush_playback, 4);
MEDIA_FIELD(request_key, 5);
MEDIA_FIELD(set_output, 6);
MEDIA_FIELD(get_output, 7);
MEDIA_FIELD(stop, 8);
MEDIA_FIELD(prompt_start, 9);
MEDIA_FIELD(prompt_cancel, 10);
MEDIA_FIELD(mix_start, 11);
MEDIA_FIELD(mix_cancel, 12);
MEDIA_FIELD(get_video_capabilities, 13);
MEDIA_FIELD(get_preferred_video_mode, 14);
MEDIA_FIELD(bind_camera_permit, 15);
MEDIA_FIELD(camera_stop_confirmed, 16);
TAIL(live_media_ops, 68 + MEDIA_PREFIX * 4, 136 + MEDIA_PREFIX * 8);

int main(void)
{
    const xiaotai_hal_live_video_presenter_t presenter = ZERO;
    if (presenter.present_video_rect || presenter.ctx) return 1;
    const xiaotai_board_ops_t legacy = ZERO;
    const xiaotai_ops_version_t current = {1, 0, sizeof(xiaotai_board_ops_t)};
#ifndef __cplusplus
    /* Existing designated initializers leave the new suffix zeroed. */
    const xiaotai_ui_pointer_ops_t pointer = {.read = NULL, .ctx = NULL};
    const xiaotai_ui_surface_ops_t surface = {.present = NULL};
    const xiaotai_live_cloud_ops_t cloud = {.ai_access = NULL};
    const xiaotai_live_media_ops_t media = {.prepare_profile = NULL};
    if (pointer.ops_version.struct_size || surface.struct_size ||
        cloud.ops_version.struct_size || media.ops_version.struct_size)
        return 1;
#else
    const xiaotai_live_cloud_ops_t cloud = ZERO;
    if (cloud.ops_version.struct_size) return 1;
#endif
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    if (cloud.rtc_query_audio_profile) return 1;
#endif
    return (legacy.ops_version.major | legacy.ops_version.minor | legacy.ops_version.struct_size) != 0 ||
           current.struct_size != sizeof(legacy);
}
