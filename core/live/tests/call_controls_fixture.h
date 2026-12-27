// SPDX-License-Identifier: MIT
#pragma once
/* Replays sharing the live business harness, its lease wrapper and media doubles. */
static void test_handoff_book_refresh(void)
{
    const xiaotai_cloud_service_contact devices[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "first", .name = "First"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "second", .name = "Second"},
    };
    ai313_setup(false);
    assert(!xiaotai_live_set_contacts(devices, 2));
    const uint64_t rtc = ai313_start_active_ai();
    atomic_store(&refresh_book_on_call_lease, true);
    ai161_say_call(rtc, "call_device", "Second");
    const xiaotai_ui_snapshot_t call = snap_now();
    assert(call.call.state == XIAOTAI_UI_CALL_DIALING && !call.device_count);
    assert(!strcmp(g_cloud.last_dial_peer, "second"));
    view_post(XIAOTAI_UI_HANGUP, call.call.generation);
    xiaotai_ui_recent_call_t recent;
    assert(!xiaotai_ui_recent_call(snap_now().recent_calls_revision, 0, &recent));
    assert(!strcmp(recent.peer, "Second"));
    assert(!recent.contact_index_valid && !recent.contact_index);
}

static unsigned gate_calls;
static xiaotai_media_camera_gate_t last_gate;
static xiaotai_media_status_t gate_result;

static xiaotai_media_status_t record_gate(uint64_t rtc, bool silence, xiaotai_media_camera_gate_t gate)
{
    assert(rtc == g_cloud.last_rtc_gen && !silence);
    last_gate = gate;
    ++gate_calls;
    return gate_result;
}

static void check_camera_gate(void)
{
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(!(s.actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)));
    xiaotai_ui_request_t req = make_req(XIAOTAI_UI_CALL_CAMERA_TOGGLE, s.call.generation);
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    media.set_inputs = record_gate;
    xiaotai_live_set_media(&media);
    gate_calls = 0;
    gate_result = XIAOTAI_MEDIA_OK;
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, s.call.generation);
    view_post(XIAOTAI_UI_CALL_CAMERA_TOGGLE, s.call.generation);
    assert(gate_calls == 1 && last_gate == XIAOTAI_MEDIA_CAMERA_OFF);
    assert(s.call.video_dir == s.call_video_dir && snap_now().call.video_dir == s.call.video_dir);
    assert(snap_now().call_camera_off && snap_now().call_mic_muted);
    assert(snap_now().call_video_dir == (s.call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV ?
           XIAOTAI_UI_CALL_VIDEO_RECVONLY : XIAOTAI_UI_CALL_VIDEO_NONE));
    xiaotai_ui_video_view_t video;
    assert(!xiaotai_ui_video_view(snap_now().revision, &video) && video.up_video == XIAOTAI_VIDEO_OFF);
    gate_result = XIAOTAI_MEDIA_UNSUPPORTED;
    view_post(XIAOTAI_UI_CALL_CAMERA_TOGGLE, s.call.generation);
    assert(gate_calls == 2 && snap_now().call_camera_off);
    gate_result = XIAOTAI_MEDIA_OK;
    view_post(XIAOTAI_UI_CALL_CAMERA_TOGGLE, s.call.generation);
    assert(gate_calls == 3 && last_gate == XIAOTAI_MEDIA_CAMERA_LIVE);
    assert(!xiaotai_ui_video_view(snap_now().revision, &video) && video.up_video != XIAOTAI_VIDEO_OFF);
    assert(snap_now().call.video_dir == s.call.video_dir);
    assert(!snap_now().call_camera_off && snap_now().call_mic_muted && snap_now().call_video_dir == s.call_video_dir);
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, s.call.generation);
}
