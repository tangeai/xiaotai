// SPDX-License-Identifier: MIT
/* Share the live replay's fake cloud, media, book and owner-thread barriers.
 * The production library selects its own generated policy at compile time. */
#include "xiaotai/product_policy.h"
#include "xiaotai_selected_policy.h"
#define main live_suite_main
#include "live_business_test.c"
#undef main

static void ringing_without_camera(void)
{
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    assert(!g_cloud.last_rtc_gen && !g_media.prepare_calls && !g_asm.pump_starts);
}

static void answer_manually(void)
{
    ringing_without_camera();
    xiaotai_ui_request_t answer = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(!xiaotai_ui_post(&answer));
    settle();
}

static void check_video(bool manual, bool delayed, bool untrusted)
{
    /* Manual answering can mask a wrong camera permit. Pin it independently
     * of the caller filter before exercising the media path. */
    const xiaotai_call_policy_t *p = &g_xiaotai_product_policy.call_policy;
    assert(p->camera_permit == (manual ? XIAOTAI_CAMERA_PERMIT_MANUAL_CONFIRM :
                                delayed ? XIAOTAI_CAMERA_PERMIT_WHITELIST_AUTO : XIAOTAI_CAMERA_PERMIT_AUTO));
    assert(p->auto_answer_delay_s == (delayed ? 3U : 0U));
    ai313_setup(true);
    const int64_t start = xiaotai_time_us();
    policy_ring(untrusted || (!manual && !delayed) ? "visitor" : "dev-living", true);
    if (untrusted) {
        xiaotai_delay_ms(3200);
        settle();
        ringing_without_camera();
        return;
    }
    if (manual) {
        answer_manually();
    } else if (delayed) {
        ringing_without_camera();
        xiaotai_delay_ms(2600);
        ringing_without_camera();
        assert(wait_until(call_talking, 1800));
        assert(xiaotai_time_us() - start >= 3000000);
        settle();
    }
    assert(call_talking() && snap_now().call.video);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV);
    assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_asm.last_pump_video);
}

static void check_mismatch(bool reject, bool delayed)
{
    ai313_setup(false);
    const uint64_t before = last_tone;
    policy_ring("dev-living", true);
    if (!reject && delayed) answer_manually();
    if (reject) {
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_IDLE && !s.call.ringing && last_tone == before);
        assert(!(s.actions & (UINT64_C(1) << XIAOTAI_UI_ANSWER)));
        assert(g_cloud.call_reject_calls == 1 && !strcmp(g_cloud.last_rejected_room, "policy"));
        assert(!g_cloud.last_rtc_gen && !g_media.prepare_calls && !g_media.start_calls && !g_asm.pump_starts);
        assert(xiaotai_lease_idle());
    } else {
        assert(call_talking() && !snap_now().call.video && !snap_now().call_video_dir);
        assert(g_media.start_calls && g_media.prepared == XIAOTAI_VIDEO_OFF && !g_asm.last_pump_video);
    }
}

static void check_hangup(bool automatic, bool allowed)
{
    ai313_setup(false);
    policy_ring("visitor", false);
    if (!automatic) answer_manually();
    assert(call_talking());
    feed_ai(g_cloud.last_rtc_gen, "{\"jsonrpc\":\"2.0\",\"id\":\"end\",\"method\":\"device_action\","
                                 "\"params\":{\"name\":\"call_hangup\",\"arguments\":{}}}");
    settle();
    assert(allowed ? call_idle() : call_talking());
    assert(g_cloud.call_hangup_calls == (unsigned)allowed);
}

static void check_skill(bool disabled, bool passthrough)
{
    ai313_setup(false);
    const uint64_t rtc = ai313_start_active_ai();
    feed_ai(rtc, "{\"jsonrpc\":\"2.0\",\"id\":\"skill\",\"method\":\"device_action\","
                 "\"params\":{\"name\":\"read_message\",\"arguments\":{}}}");
    settle();
    assert(skills == (unsigned)passthrough);
    assert(strstr(g_cloud.last_cmd_payload, disabled ? "forbidden" : passthrough ? "queued" : "unsupported"));
    if (disabled) {
        feed_ai(rtc, "{\"jsonrpc\":\"2.0\",\"id\":\"dial\",\"method\":\"device_action\","
                     "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
        settle();
        assert(strstr(g_cloud.last_cmd_payload, "dial") && strstr(g_cloud.last_cmd_payload, "forbidden"));
        assert(ai_active() && call_idle());
    }
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    const bool manual = !strcmp(argv[1], "companion");
    const bool immediate = !strcmp(argv[1], "doorbell");
    const bool delayed = !strcmp(argv[1], "elderly-care");
    assert(manual || immediate || delayed);
    assert(!xiaotai_cloud_ai_submit(&ai_submit) && !xiaotai_cloud_ai_end(&ai_end));
    assert(!xiaotai_signal_init(&s_settled));
    if (!strcmp(argv[2], "answer")) check_video(manual, delayed, false);
    else if (!strcmp(argv[2], "untrusted")) check_video(manual, delayed, true);
    else if (!strcmp(argv[2], "mismatch")) check_mismatch(manual, delayed);
    else if (!strcmp(argv[2], "voice")) check_hangup(immediate, delayed);
    else if (!strcmp(argv[2], "skill")) check_skill(immediate, delayed);
    else assert(0);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_settled);
    return 0;
}
