// SPDX-License-Identifier: MIT
/* Exercise the owner, message queue and snapshot without a cloud or device. */
#include "live_session_internal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef TEST_PRODUCT_POLICY
#include "xiaotai_selected_policy.h"
static const xiaotai_product_policy_t reject = {0};
static const xiaotai_product_policy_t fallback = {
    .call_policy.video_mismatch = XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO};
const xiaotai_product_policy_t *test_product = &reject;
#endif

static struct {
    xiaotai_timer_fn_t handler;
    void *ctx;
    bool active;
} timers[32];
static unsigned ntimers;
static unsigned rejected_devices, rejected_wechat, answers;
static uint64_t selected, last_wechat;
static uint32_t selected_resources;
static uint8_t last_reason;
static char last_room[64];
static void (*job)(void *);
static void *arg;
static uint64_t playing, canceled;

static xiaotai_media_status_t start_ring(uint64_t gen, uint32_t asset, const xiaotai_media_prompt_options_t *opts)
{
    assert(!playing && gen > canceled && asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    assert(opts && !opts->repeat_count && !opts->min_volume_pct);
    playing = gen;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t stop_ring(uint64_t gen)
{
    assert(playing && gen == playing);
    canceled = gen;
    playing = 0;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay_ms, xiaotai_timer_fn_t fn, void *p, uint32_t *id)
{
    assert(delay_ms && fn && id && ntimers + 1 < sizeof timers / sizeof timers[0]);
    *id = ++ntimers;
    timers[*id].handler = fn;
    timers[*id].ctx = p;
    timers[*id].active = true;
    return XIAOTAI_OK;
}

void __wrap_xiaotai_timer_cancel(uint32_t id)
{
    assert(id <= ntimers);
    timers[id].active = false;
}

bool __wrap_live_ota_held_locked(void) { return false; }

xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *p)
{
    if (job) return XIAOTAI_ERR_BUSY;
    job = fn;
    arg = p;
    return XIAOTAI_OK;
}

static void pump(void)
{
    for (unsigned i = 0; job; ++i) {
        assert(i < 16);
        void (*fn)(void *) = job;
        job = NULL;
        fn(arg);
    }
}

static xiaotai_err_t wechat_reject(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_voip_ref ref,
                                    uint8_t reason)
{
    assert(cs == g_live.cloud_session && ref.opaque[0] == 7 && reason);
    ++rejected_wechat;
    last_wechat = ref.opaque[1];
    last_reason = reason;
    return XIAOTAI_OK;
}

void __wrap_live_sess_add_call_notice(live_call_notice_lane_t lane, xiaotai_cloud_service_session *cs,
                                      xiaotai_err_t (*tell)(xiaotai_cloud_service_session *, const char *),
                                      const char *room)
{
    (void)tell;
    assert(cs == g_live.cloud_session && lane == LIVE_NOTICE_REJECT);
    if (room && *room) {
        ++rejected_devices;
        live_copy_utf8(last_room, sizeof last_room, room);
    }
}

void __wrap_live_sess_start_call_notices(void) {}

xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *request, xiaotai_lease_key_t *key)
{
    (void)key;
    assert(!strcmp(request->name, "call"));
    assert(!playing && canceled);
    ++answers;
    selected = request->generation;
    selected_resources = request->resources;
    /* Stop at the resource boundary. No microphone, camera, network or RTC. */
    return XIAOTAI_ERR_TIMEOUT;
}

static void device(const char *room, bool cancel)
{
    xiaotai_cloud_service_call_signal sig = {.online_generation = 7, .caller_id = "dev", .video = true,
        .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY,
        .peer_video.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    sig.kind = cancel ? XIAOTAI_CLOUD_SERVICE_CALL_CANCEL : XIAOTAI_CLOUD_SERVICE_CALL_INCOMING;
    live_copy_utf8(sig.room_id, sizeof sig.room_id, room);
    live_session_on_call_signal(&sig);
    pump();
}

static void wechat(uint64_t id, bool cancel)
{
    xiaotai_cloud_service_voip_signal sig = {
        .online_gen = 7, .ref = {.opaque = {7, id}}, .name = "contact",
        .kind = cancel ? XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED : XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING,
    };
    live_voip_signal(&sig);
    pump();
}

static xiaotai_err_t decide(uint64_t generation, uint8_t action)
{
    const xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req, .generation = generation, .action = action,
    };
    return xiaotai_ui_post(&req);
}

#ifdef TEST_PRODUCT_POLICY
static void check_waiting_mismatch(bool wx, bool audio)
{
    device("primary", false);
    const uint64_t primary = live_snap_locked()->call.generation;
    const uint64_t original = playing;
    const unsigned armed = ntimers, accepted = answers;
    const unsigned devices = rejected_devices, invites = rejected_wechat;
    /* The primary has a downlink. The waiting offer has no compatible direction. */
    if (wx) {
        const xiaotai_cloud_service_voip_signal offer = {
            .online_gen = 7, .ref = {{7, 42}}, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING,
            .video = true, .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY,
            .bridge_up = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
        live_voip_signal(&offer);
    } else {
        const xiaotai_cloud_service_call_signal offer = {
            .online_generation = 7, .room_id = "waiting", .caller_id = "peer",
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .video = true,
            .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY, .peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
        live_session_on_call_signal(&offer);
    }
    pump();
    assert(!xiaotai_live_wait_workers_idle(2000U));
    const xiaotai_ui_snapshot_t *s = live_snap_locked();
    assert(original && playing == original && s->call.generation == primary && s->call.video);
    assert(s->call.video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY && answers == accepted);
    xiaotai_ui_call_t row;
    uint8_t kind;
    const xiaotai_err_t err = xiaotai_ui_ringing_call(s->revision, 1, &row, &kind);
    if (!audio) {
        assert(err == XIAOTAI_ERR_NOT_FOUND && !g_sess.waiting_count && ntimers == armed);
        if (wx) {
            assert(rejected_wechat == invites + 1 && last_wechat == 42);
            assert(last_reason == XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED);
        } else {
            assert(rejected_devices == devices + 1 && !strcmp(last_room, "waiting"));
        }
        device("primary", true);
    } else {
        assert(!err && kind == wx && row.state == XIAOTAI_UI_CALL_RINGING && row.generation != primary);
        assert(!row.video && row.video_dir == XIAOTAI_UI_CALL_VIDEO_NONE);
        assert(rejected_devices == devices && rejected_wechat == invites);
        assert(!decide(row.generation, XIAOTAI_UI_ANSWER));
        pump();
        assert(!xiaotai_live_wait_workers_idle(2000U));
        assert(answers == accepted + 1 && selected == row.generation);
        assert(selected_resources == (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK));
        assert(rejected_devices == devices + 1 && !strcmp(last_room, "primary"));
    }
    assert(!playing && !g_sess.waiting_count && live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE);
}
#endif

int main(int argc, char **argv)
{
#ifdef TEST_PRODUCT_POLICY
    if (argc == 2) {
        assert(!strcmp(argv[1], "reject") || !strcmp(argv[1], "fallback_audio"));
        if (!strcmp(argv[1], "fallback_audio")) test_product = &fallback;
    }
#else
    (void)argc;
    (void)argv;
#endif
    g_live.registered = g_live.net_connected = g_live.cloud_online = true;
    g_live.online_gen = 7;
    g_live.config.ring_timeout_ms = g_live.config.answer_timeout_ms = 30000;
    g_live.cloud_session = (xiaotai_cloud_service_session *)(void *)&timers;
    g_live.has_cloud_ops = true;
    g_live.cloud_ops.voip_reject = wechat_reject;
    const xiaotai_live_media_ops_t media = {.prompt_start = start_ring, .prompt_cancel = stop_ring};
    xiaotai_live_set_media(&media);
    g_live.caps = (xiaotai_media_video_capabilities_t){
        .down_mask = 1U << XIAOTAI_VIDEO_H264, .screen_width = 320, .screen_height = 240};
#ifdef TEST_PRODUCT_POLICY
    if (argc == 2) {
        check_waiting_mismatch(false, test_product == &fallback);
        check_waiting_mismatch(true, test_product == &fallback);
        return 0;
    }
#endif
    device("first", false);
    const uint64_t original = playing;
    assert(original);
    const uint64_t first = live_snap_locked()->call.generation;
    assert(first && live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING);
    wechat(15, false);
    assert(playing == original && !canceled);
    assert(rejected_wechat == 0 && live_snap_locked()->call.generation == first);
    assert(decide(first, XIAOTAI_UI_REJECT) == XIAOTAI_OK);
    pump();
    assert(canceled == original && playing > original);
    assert(rejected_devices == 1 && !strcmp(last_room, "first"));
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING && live_snap_locked()->call_is_wechat);
    assert(decide(first, XIAOTAI_UI_ANSWER) == XIAOTAI_ERR_INVALID_STATE);
    wechat(15, true);
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE && !answers);

    /* A replacement may never inherit the previous row's tap. */
    device("one", false);
    const uint64_t one = live_snap_locked()->call.generation;
    const uint64_t before = live_snap_locked()->revision;
    wechat(16, false);
    const unsigned wx_timer = ntimers;
    device("two", false);
    device("three", false);
    const uint64_t full = live_snap_locked()->revision;
    assert(full != before);
    wechat(16, false);
    device("two", false);
    assert(full == live_snap_locked()->revision);
    xiaotai_ui_call_t calls[4] = {0};
    uint8_t kind = 0;
    for (unsigned i = 0; i < 4; ++i) {
        assert(xiaotai_ui_ringing_call(full, i, &calls[i], &kind) == XIAOTAI_OK);
        assert(calls[i].state == XIAOTAI_UI_CALL_RINGING && kind == (i == 1));
        assert(calls[i].video == !kind);
        assert(calls[i].video_dir == (kind ? XIAOTAI_UI_CALL_VIDEO_NONE : XIAOTAI_UI_CALL_VIDEO_RECVONLY));
        assert(!i || calls[i].generation != calls[i - 1].generation);
    }
    assert(calls[0].generation == one);
    xiaotai_ui_call_t unchanged = {.generation = 321};
    kind = 12;
    assert(xiaotai_ui_ringing_call(0, 0, &unchanged, &kind) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_ringing_call(full, 0, NULL, &kind) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_ringing_call(full, 4, &unchanged, &kind) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_ui_ringing_call(before, 0, &unchanged, &kind) == XIAOTAI_ERR_INVALID_STATE);
    assert(unchanged.generation == 321 && kind == 12);

    device("overflow", false);
    assert(rejected_devices == 2 && !strcmp(last_room, "overflow"));
    assert(decide(calls[2].generation, XIAOTAI_UI_ANSWER) == XIAOTAI_OK);
    device("two", true);
    assert(!answers && live_snap_locked()->call.generation == one);
    assert(decide(calls[2].generation, XIAOTAI_UI_REJECT) == XIAOTAI_ERR_INVALID_STATE);
    assert(timers[wx_timer].active);
    timers[wx_timer].active = false;
    timers[wx_timer].handler(timers[wx_timer].ctx);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    assert(rejected_wechat == 1 && last_wechat == 16);
    assert(xiaotai_ui_ringing_call(live_snap_locked()->revision, 1, &unchanged, &kind) == XIAOTAI_OK);
    assert(unchanged.generation == calls[3].generation && !kind);
    assert(decide(unchanged.generation, XIAOTAI_UI_REJECT) == XIAOTAI_OK);
    pump();
    assert(rejected_devices == 3 && !strcmp(last_room, "three") && live_snap_locked()->call.generation == one);

    /* Select a later invitation. All other offers must be rejected before
     * exactly one resource request, even if that request ultimately fails. */
    wechat(17, false);
    device("four", false);
    assert(xiaotai_ui_ringing_call(live_snap_locked()->revision, 1, &unchanged, &kind) == XIAOTAI_OK && kind);
    const uint64_t before_answer = playing;
    assert(before_answer);
    assert(decide(unchanged.generation, XIAOTAI_UI_ANSWER) == XIAOTAI_OK);
    pump();
    assert(!playing && canceled == before_answer);
    assert(answers == 1 && selected == unchanged.generation);
    assert(rejected_devices == 5 && !strcmp(last_room, "four"));
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE);
    assert(decide(one, XIAOTAI_UI_ANSWER) == XIAOTAI_ERR_INVALID_STATE);

    wechat(18, false);
    wechat(19, false);
    device("last", false);
    wechat(19, true);
    wechat(18, true);
    assert(!live_snap_locked()->call_is_wechat && !strcmp(g_live.call_room, "last"));
    assert(xiaotai_ui_ringing_call(live_snap_locked()->revision, 1, &unchanged, &kind) == XIAOTAI_ERR_NOT_FOUND);
    wechat(20, false);
    const unsigned last = ntimers;
    live_lock_acquire();
    live_session_reset_timers_locked();
    live_lock_release();
    assert(!timers[last].active && !g_sess.waiting_count);

    device("last", true);
    assert(!playing);
    puts("ringing: independent device and WeChat invitations passed");
    return 0;
}
