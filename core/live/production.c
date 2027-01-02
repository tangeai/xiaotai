// SPDX-License-Identifier: MIT
/* Only full builds link the cloud service and media pipeline. Keep these
 * bindings outside src/ so offline samples and bare probes omit them. */
#include "src/live_session_internal.h"

#if CORE_ANY_CALL || XIAOTAI_FEATURE_AI_TALK || XIAOTAI_FEATURE_ROOM
/* Capture the issuing login before entering a blocking service call.
 * The caller still receives the original result, including on renewal. */
static uint64_t issuing_login(xiaotai_cloud_service_session *s)
{
    live_lock_acquire();
    const uint64_t login = s == g_live.cloud_session ? g_live_variant.login : 0;
    live_lock_release();
    return login;
}

static xiaotai_err_t completed(uint64_t login, xiaotai_err_t result)
{
    if (result == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND) live_report_revocation(login);
    return result;
}
#endif
#if XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t live_ai_access(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access *out)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_ai_access(s, out));
}
#endif
#if XIAOTAI_FEATURE_ROOM
static xiaotai_err_t live_room_join(xiaotai_cloud_service_session *s, const char *code, const char *password)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_room_join(s, code, password));
}

static xiaotai_err_t live_room_assignment(xiaotai_cloud_service_session *s, xiaotai_cloud_service_room *out)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_room_assignment(s, out));
}

static xiaotai_err_t live_room_create(xiaotai_cloud_service_session *s, const char *password)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_room_create(s, password));
}

static xiaotai_err_t live_room_connect(xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_link *link, xiaotai_cloud_service_access *out)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_room_connect(s, link, out));
}

static xiaotai_err_t live_room_presence(xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_link *link, xiaotai_cloud_service_state state)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_room_presence(s, link, state));
}

static xiaotai_err_t live_room_leave(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_room *room)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_room_leave(s, room));
}
#endif
#if CORE_DEVICE_CALL
static xiaotai_err_t live_call_info(xiaotai_cloud_service_session *s,
    const char *peer, const char *room, xiaotai_cloud_service_access *out)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_call_info(s, peer, room, out));
}

static xiaotai_err_t live_call_request(xiaotai_cloud_service_session *s,
    const char *peer, bool video, char *room, size_t cap)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_call_request(s, peer, video, room, cap));
}

static xiaotai_err_t live_call_reject(xiaotai_cloud_service_session *s, const char *room)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_call_reject(s, room));
}

static xiaotai_err_t live_call_cancel(xiaotai_cloud_service_session *s, const char *room)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_call_cancel(s, room));
}

static xiaotai_err_t live_call_hangup(xiaotai_cloud_service_session *s, const char *room)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_call_hangup(s, room));
}
#endif
#if XIAOTAI_FEATURE_WECHAT
static xiaotai_err_t live_voip_call(xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_voip_contact *contact, uint8_t dir, uint64_t attempt)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_voip_call(s, contact, dir, attempt));
}

static xiaotai_err_t live_voip_call_by_ref(xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_wechat_ref ref, uint8_t dir, uint64_t attempt)
{
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_voip_call_by_ref(s, ref, dir, attempt));
}

static xiaotai_err_t live_reject_invitation(xiaotai_cloud_service_session *s,
                                            xiaotai_cloud_service_voip_ref ref, uint8_t reason)
{
    const xiaotai_cloud_service_reject_request request = {.invitation = ref, .reason = reason};
    const uint64_t login = issuing_login(s);
    return completed(login, xiaotai_cloud_service_reject_invitation(s, &request));
}
#endif

xiaotai_live_cloud_ops_t xiaotai_live_cloud_ops_production(void)
{
#if CORE_RTC
    /* These operations use the process-wide RTC bridge, never a session
     * pointer. Keep their binding across reset and provider table copies. */
    live_lock_acquire();
    g_live_audio_gate = (live_audio_gate_t){
        .hold = xiaotai_cloud_service_rtc_hold_audio,
        .resume = xiaotai_cloud_service_rtc_resume_audio,
    };
    live_lock_release();
#endif
    return (xiaotai_live_cloud_ops_t){
#if XIAOTAI_FEATURE_AI_TALK
        .ai_access = live_ai_access,
        .ai_role_id = xiaotai_cloud_service_ai_role_id,
#endif
#if XIAOTAI_FEATURE_ROOM
        .room_join = live_room_join,
        .room_assignment = live_room_assignment,
        .room_create = live_room_create,
        .room_connect = live_room_connect,
        .room_presence = live_room_presence,
        .room_leave = live_room_leave,
#endif
#if CORE_DEVICE_CALL
        .call_info = live_call_info,
        .call_request = live_call_request,
        .call_reject = live_call_reject,
        .call_cancel = live_call_cancel,
        .call_hangup = live_call_hangup,
#endif
#if CORE_RTC
        .rtc_start = xiaotai_cloud_service_rtc_start,
        .rtc_connect = xiaotai_cloud_service_rtc_connect,
        .rtc_subscribe_audio = xiaotai_cloud_service_rtc_subscribe_audio,
#endif
#if XIAOTAI_FEATURE_AI_TALK
        .rtc_send_command = xiaotai_cloud_service_rtc_send_command,
#endif
#if XIAOTAI_FEATURE_WECHAT
        .voip_call = live_voip_call,
        .wechat_contact_get = xiaotai_cloud_service_wechat_contact_get,
        .voip_call_by_ref = live_voip_call_by_ref,
        .voip_access = xiaotai_cloud_service_voip_access,
        .voip_reject = live_reject_invitation,
        .voip_cancel = xiaotai_cloud_service_voip_cancel,
        .match_peer = xiaotai_cloud_service_match_peer,
#endif
#if CORE_VIDEO
        .rtc_subscribe_video = xiaotai_cloud_service_rtc_subscribe_video,
#endif
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
        .rtc_send = xiaotai_cloud_service_rtc_send,
#endif
#if XIAOTAI_FEATURE_ROOM
        .room_member_read = xiaotai_cloud_service_room_member_read,
#endif
        .online_generation = xiaotai_cloud_service_online_generation,
    };
}

#if CORE_RTC
/* The media gate drains loans, but cannot invalidate copies owned by
 * transport. Hold admission across the change. A failed transition keeps
 * the gate closed until teardown, including a failed camera transition. */
static xiaotai_media_status_t close_audio(uint64_t g, bool inputs, xiaotai_media_camera_gate_t camera)
{
    uint64_t ticket;
    xiaotai_err_t e = xiaotai_cloud_service_rtc_hold_audio(g, &ticket);
    if (e == XIAOTAI_ERR_BUSY) return XIAOTAI_MEDIA_BUSY;
    xiaotai_media_status_t status = inputs ? xiaotai_media_set_inputs(g, true, camera)
                                           : xiaotai_media_set_capture(g, false);
    if (status || e) return status; /* Local-only or already retired. */
    /* Unbind may have encountered our outstanding hold. Serialize
     * the final ticket check with publication of the revoked account. */
    live_lock_acquire();
    const bool closed = g_live_variant.account == ACCOUNT_REVOKED ||
                        xiaotai_cloud_service_rtc_resume_audio(g, ticket) != XIAOTAI_OK;
    live_lock_release();
    return closed ? XIAOTAI_MEDIA_STATE : XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t control_capture(uint64_t g, bool transmit)
{
    return transmit ? xiaotai_media_set_capture(g, true) : close_audio(g, false, XIAOTAI_MEDIA_CAMERA_OFF);
}

static xiaotai_media_status_t control_inputs(uint64_t g, bool silence, xiaotai_media_camera_gate_t camera)
{
    return silence ? close_audio(g, true, camera) : xiaotai_media_set_inputs(g, false, camera);
}
#endif

xiaotai_live_media_ops_t xiaotai_live_media_ops_production(void)
{
    return (xiaotai_live_media_ops_t){
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        .prepare_audio = xiaotai_media_prepare_audio_profile,
        .progress = xiaotai_media_playback_progress,
#endif
        .prepare_profile = xiaotai_media_prepare_profile,
        .start = xiaotai_media_start,
#if CORE_RTC
        .set_capture = control_capture,
        .set_inputs = control_inputs,
#else
        .set_capture = xiaotai_media_set_capture,
        .set_inputs = xiaotai_media_set_inputs,
#endif
        .flush_playback = xiaotai_media_flush_playback,
        .request_key = xiaotai_media_request_key,
        .set_output = xiaotai_media_set_output,
        .get_output = xiaotai_media_get_output,
        .stop = xiaotai_media_stop,
        .get_video_capabilities = xiaotai_media_get_video_capabilities,
        .get_preferred_video_mode = xiaotai_media_get_preferred_video_mode,
    };
}

static xiaotai_cloud_service_video_layout call_layout(xiaotai_media_video_capabilities_t caps, bool up, bool down)
{
    return (xiaotai_cloud_service_video_layout){
        .up_width = up ? caps.up_width : 0U,
        .up_height = up ? caps.up_height : 0U,
        .camera_rotation_deg = up ? caps.up_rotation_deg : 0U,
        .has_video_layout = up,
        .has_mirror = up || down,
        .has_down_video_rotation = down,
        .video_res_mode = down ? XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN
                               : XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE,
    };
}

void live_profile_scenes(xiaotai_cloud_service_profile_fields *out,
                         xiaotai_media_video_capabilities_t caps)
{
    const uint8_t stream_up = XIAOTAI_FEATURE_LIVE_VIEW ? live_preferred_codec(caps.up_mask) : 0;
    uint8_t voip_up = 0, voip_down = 0, call_up = 0, call_down = 0;
#if XIAOTAI_FEATURE_VIDEO_CALL
    live_call_profile(caps, &voip_up, &voip_down);
    live_call_profile_masks(caps, &call_up, &call_down);
#endif

    out->stream = (xiaotai_cloud_service_profile_scene){
        .op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
        .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .up_video = live_profile_video(stream_up),
        .down_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE,
    };
    out->voip = (xiaotai_cloud_service_profile_scene){
        .op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
        .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .up_video = live_profile_video(voip_up),
        .down_video = live_profile_video(voip_down),
    };
    out->call = (xiaotai_cloud_service_profile_scene){
        .op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
        .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .up_video = live_profile_video_mask(call_up),
        .down_video = live_profile_video_mask(call_down),
    };
    /* Report real display dimensions (capped at 640x480) only when downlink
     * video is enabled; otherwise report 1x1 placeholder dimensions so
     * uplink-only and headless VoIP profiles stay compatible without
     * advertising a downlink video target. */
    out->screen_width = voip_down ? (caps.screen_width > 640U ? 640U : caps.screen_width) : 1U;
    out->screen_height = voip_down ? (caps.screen_height > 480U ? 480U : caps.screen_height) : 1U;

    const xiaotai_cloud_service_video_layout absent = {0};
    const bool stream_has_up = out->stream.up_video > XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    /* Only uplink LIVE crops the paired 4:3 capture. Calls retain the full
     * sensor aspect. Rotation is applied once by the profile serializer. */
    const bool wide_stream = stream_up == XIAOTAI_VIDEO_H264 && caps.up_width == 1280 && caps.up_height == 960;
    out->stream_layout = stream_has_up
                             ? (xiaotai_cloud_service_video_layout){
                                   .up_width = caps.up_width,
                                   .up_height = wide_stream ? 720U : caps.up_height,
                                   .camera_rotation_deg = caps.up_rotation_deg,
                                   .has_video_layout = true,
                                   .has_mirror = true,
                                   .hor_mirror = false,
                                   .vert_mirror = false,
                               }
                             : absent;

    out->voip_layout = call_layout(caps, voip_up, voip_down);
    out->call_layout = call_layout(caps, call_up, call_down);
}
