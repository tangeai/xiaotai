// SPDX-License-Identifier: MIT
/* End-to-end Layer-1 app/companion_ui regression suite:
 *   1. All 7 companion page groups driven by real xiaotai_desk v3 snapshots
 *      and revision-gated on-demand subviews (cache hit + revision bump).
 *   2. Deterministic RGB888 pixel rendering across all target resolutions:
 *        - 320x240 RGB565 (lcd320, 18 px body font)
 *        - 800x480 and 1024x600 RGB565 (lcd480)
 *        - 360x360, 368x448 and 480x480 RGB565 (compact, 26/18 px AMOLED)
 *        - 128x64  MONO1_VLSB (test FRAME backend)
 *   3. Product rules: binding server exp countdown & BIND_REPLAY_CODE,
 *      active call mic button wording ("麦克风已开"/"麦克风已关"),
 *      Settings coexistence of BOTH "重新配网" and "重置设备",
 *      3.0 three-channel physical keys (independent PTT, CALL, VOL, MAIN),
 *      key-only non-touch boards never closing call/room,
 *      and full_ui_capable=false clean fallback to app/status_panel.
 *   4. Multi-thread concurrent stress: preview + inspect readers under active
 *      page switches, action posts, and display teardown/reset (ASan/UBSan/LSan). */
#include "xiaotai/companion_ui.h"
#include "xiaotai/framework.h"
#include "xiaotai/business_live.h"
#include "xiaotai/live_business.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#if defined(CONFIG_XIAOTAI_UI_LVGL) && CONFIG_XIAOTAI_UI_LVGL
#include "theme_routes.h"
#endif
#include "frame_theme.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/view.h"
#include "xiaotai_mem_host.h"
#include "xiaotai_os_host.h"

#include "live_internal.h"
#include "companion_ui_internal.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------- Offscreen RGB888 capture surface */

typedef struct {
    uint16_t width;
    uint16_t height;
    xiaotai_ui_surface_pixel_format_t pixel_format;
    xiaotai_mutex_t lock;
    uint8_t *rgb888;
    atomic_uint presents;
    atomic_uint out_of_bounds;
} capture_surface_t;

typedef struct {
    size_t lit_pixels;
    size_t distinct_buckets;
    uint32_t fnv1a;
} rgb_metrics_t;

static int surf_present(void *ctx, const xiaotai_ui_surface_rect_t *rect,
                        const xiaotai_ui_surface_buffer_t *src)
{
    capture_surface_t *s = (capture_surface_t *)ctx;
    if (!rect || !src || !src->pixels || !rect->width || !rect->height ||
        (uint32_t)rect->x + rect->width > s->width ||
        (uint32_t)rect->y + rect->height > s->height) {
        atomic_fetch_add(&s->out_of_bounds, 1U);
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    if (s->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565) {
        const uint8_t *rows = src->pixels;
        for (uint16_t y = 0U; y < rect->height; ++y) {
            const uint8_t *row = rows + (size_t)y * src->stride_bytes;
            uint8_t *dst = s->rgb888 + ((size_t)(rect->y + y) * s->width + rect->x) * 3U;
            for (uint16_t x = 0U; x < rect->width; ++x, row += 2, dst += 3) {
                const uint16_t px = (uint16_t)(row[0] | ((uint16_t)row[1] << 8));
                dst[0] = (uint8_t)(((px >> 11) & 0x1fU) * 255U / 31U);
                dst[1] = (uint8_t)(((px >> 5) & 0x3fU) * 255U / 63U);
                dst[2] = (uint8_t)((px & 0x1fU) * 255U / 31U);
            }
        }
    } else if (s->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB) {
        const uint8_t *mono = src->pixels;
        for (uint16_t y = 0U; y < s->height; ++y) {
            for (uint16_t x = 0U; x < s->width; ++x) {
                const bool ink = (mono[(y / 8U) * s->width + x] & (1U << (y & 7U))) != 0U;
                uint8_t *dst = s->rgb888 + ((size_t)y * s->width + x) * 3U;
                dst[0] = dst[1] = dst[2] = ink ? 0xFFU : 0x00U;
            }
        }
    }
    xiaotai_mutex_unlock(&s->lock);
    atomic_fetch_add(&s->presents, 1U);
    return XIAOTAI_UI_SURFACE_OK;
}

static capture_surface_t *panel;
static bool use_panel, no_video;
static atomic_uint polls, borrows, releases;

static xiaotai_err_t panel_poll(xiaotai_live_input_t *input)
{
    atomic_fetch_add(&polls, 1);
    *input = (xiaotai_live_input_t){0};
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *data)
{
    if (panel->width == 320) assert(h <= 6 && 2U * w * h <= 4096);
    assert(h && h <= 12 && data && atomic_load(&borrows) == atomic_load(&releases));
    const xiaotai_ui_surface_rect_t area = {x, y, w, h};
    const xiaotai_ui_surface_buffer_t src = {.pixels = (void *)data, .stride_bytes = 2U * w};
    assert(surf_present(panel, &area, &src) == XIAOTAI_UI_SURFACE_OK);
    return XIAOTAI_OK;
}

static bool panel_acquire(void *ctx, uint32_t last, xiaotai_live_video_frame_t *out)
{
    static uint8_t rgb[8];
    if (last) return false;
    assert(ctx == panel && atomic_load(&borrows) == atomic_load(&releases));
    /* Red top half, blue bottom half. Metadata conflicts deliberately with
     * the call snapshot, which alone controls the displayed orientation. */
    memcpy(rgb, (const uint8_t[]){0,248,0,248,31,0,31,0}, sizeof rgb);
    *out = (xiaotai_live_video_frame_t){.pixels = rgb, .size = sizeof rgb, .width = 2, .height = 2,
        .stride_bytes = 4, .rotation_deg = 180, .sequence = last + 1, .token = rgb};
    atomic_fetch_add(&borrows, 1);
    return true;
}

static void panel_release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    assert(ctx == panel && frame->token == frame->pixels);
    memset(frame->token, 0, frame->size);
    atomic_fetch_add(&releases, 1);
}

static void check_video_quadrant(bool blue)
{
    /* Wait through multiple empty polls and fence a redraw of the same scene. */
    xiaotai_delay_ms(120);
    xiaotai_ui_control_t controls[24];
    size_t count = 0;
    assert(xiaotai_ui_controls(0, controls, 24, &count, 5000) == XIAOTAI_OK);
    unsigned matching = 0;
    (void)xiaotai_mutex_lock(&panel->lock, XIAOTAI_WAIT_FOREVER);
    for (unsigned y = panel->height / 6; y < panel->height / 2U - 10U; ++y) {
        for (unsigned x = panel->width / 5; x < panel->width / 2U - 10U; ++x) {
            const uint8_t *p = panel->rgb888 + ((size_t)y * panel->width + x) * 3;
            if (p[blue ? 2 : 0] == 255 && !p[1] && !p[blue ? 0 : 2]) ++matching;
        }
    }
    xiaotai_mutex_unlock(&panel->lock);
    assert(matching > (panel->width == 320 ? 2500 : 10000));
}

static rgb_metrics_t analyze_rgb(const uint8_t *rgb, uint16_t width, uint16_t height)
{
    rgb_metrics_t m = {.fnv1a = UINT32_C(2166136261)};
    uint8_t seen[4096];
    memset(seen, 0, sizeof seen);
    const int bg_r = rgb[0], bg_g = rgb[1], bg_b = rgb[2];
    for (uint16_t y = 0U; y < height; ++y) {
        for (uint16_t x = 0U; x < width; ++x) {
            const uint8_t *p = rgb + ((size_t)y * width + x) * 3U;
            m.fnv1a = (m.fnv1a ^ p[0]) * UINT32_C(16777619);
            m.fnv1a = (m.fnv1a ^ p[1]) * UINT32_C(16777619);
            m.fnv1a = (m.fnv1a ^ p[2]) * UINT32_C(16777619);
            const unsigned b = (((unsigned)p[0] >> 4) << 8) | (((unsigned)p[1] >> 4) << 4) | ((unsigned)p[2] >> 4);
            if (!seen[b]) {
                seen[b] = 1U;
                ++m.distinct_buckets;
            }
            const int dr = (int)p[0] - bg_r;
            const int dg = (int)p[1] - bg_g;
            const int db = (int)p[2] - bg_b;
            if ((dr < 0 ? -dr : dr) + (dg < 0 ? -dg : dg) + (db < 0 ? -db : db) > 24) {
                ++m.lit_pixels;
            }
        }
    }
    return m;
}

/* ------------------------------------------- Fake L2 cloud / media hooks */

static struct {
    uint64_t last_rtc_gen;
    unsigned voip_by_ref_calls;
    uint8_t voip_dir;
    bool device_video;
    xiaotai_cloud_service_wechat_ref last_wx_ref;
    unsigned device_calls, answers, rejects;
    char device_peer[32];
    uint64_t answered_ref, rejected_ref;
    unsigned room_create_calls;
    unsigned room_join_calls;
    unsigned room_assign_calls;
    unsigned room_leave_calls;
    unsigned bind_replay_calls, bind_retry_calls;
    unsigned reprov_calls;
    unsigned factory_reset_calls;
    unsigned contacts_refresh_calls;
    unsigned mic_set_calls, mic_commands;
    bool speaking;
    bool last_mic_tx;
    char last_room_pw[8];
    char room_code[8];
    int64_t room_ver;
    bool room_assigned;
    uint64_t wx_attempt;
} s_mock;

static xiaotai_cloud_service_session *const s_fake_cs = (xiaotai_cloud_service_session *)(uintptr_t)0x1234U;

static xiaotai_err_t mock_call_request(xiaotai_cloud_service_session *cs, const char *peer,
                                       bool video, char *room, size_t cap)
{
    (void)cs;
    s_mock.device_video = video;
    ++s_mock.device_calls;
    snprintf(s_mock.device_peer, sizeof s_mock.device_peer, "%s", peer);
    snprintf(room, cap, "test-room");
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_voip_by_ref(xiaotai_cloud_service_session *cs,
                                      xiaotai_cloud_service_wechat_ref ref, uint8_t dir, uint64_t attempt)
{
    (void)cs;
    s_mock.voip_dir = dir;
    ++s_mock.voip_by_ref_calls;
    s_mock.last_wx_ref = ref;
    s_mock.wx_attempt = attempt;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_voip_cancel(xiaotai_cloud_service_session *cs, uint64_t attempt)
{
    (void)cs;
    (void)attempt;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_voip_access(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_voip_ref ref,
                                      xiaotai_cloud_service_access *out)
{
    (void)cs;
    ++s_mock.answers;
    s_mock.answered_ref = ref.opaque[1];
    out->ref.opaque[0] = 1U;
    out->ref.opaque[1] = 1U;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_voip_reject(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_voip_ref ref, uint8_t r)
{
    (void)cs;
    ++s_mock.rejects;
    s_mock.rejected_ref = ref.opaque[1];
    (void)r;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_room_create(xiaotai_cloud_service_session *cs, const char *pw)
{
    (void)cs;
    ++s_mock.room_create_calls;
    snprintf(s_mock.last_room_pw, sizeof s_mock.last_room_pw, "%s", pw ? pw : "");
    s_mock.room_assigned = true;
    snprintf(s_mock.room_code, sizeof s_mock.room_code, "884422");
    ++s_mock.room_ver;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_room_join(xiaotai_cloud_service_session *cs, const char *code, const char *pw)
{
    (void)cs;
    ++s_mock.room_join_calls;
    snprintf(s_mock.last_room_pw, sizeof s_mock.last_room_pw, "%s", pw ? pw : "");
    s_mock.room_assigned = true;
    snprintf(s_mock.room_code, sizeof s_mock.room_code, "%s", code ? code : "");
    ++s_mock.room_ver;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_room_assign(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_room *out)
{
    (void)cs;
    ++s_mock.room_assign_calls;
    memset(out, 0, sizeof(*out));
    out->assigned = s_mock.room_assigned;
    out->version = s_mock.room_ver;
    if (s_mock.room_assigned) {
        snprintf(out->id, sizeof out->id, "room-1");
        snprintf(out->code, sizeof out->code, "%s", s_mock.room_code);
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_room_connect(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_link *l,
                                       xiaotai_cloud_service_access *out)
{
    (void)cs;
    (void)l;
    out->ref.opaque[0] = 2U;
    out->ref.opaque[1] = 2U;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_room_presence(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_link *l,
                                        xiaotai_cloud_service_state st)
{
    (void)cs;
    (void)l;
    (void)st;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_room_leave(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_room *r)
{
    (void)cs;
    (void)r;
    ++s_mock.room_leave_calls;
    s_mock.room_assigned = false;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_rtc_start(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_rtc_mode mode,
                                    uint64_t gen)
{
    (void)cs;
    if (mode != XIAOTAI_CLOUD_SERVICE_RTC_IDLE) {
        s_mock.last_rtc_gen = gen;
        xiaotai_cloud_service_rtc_event ev = {.generation = gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
        (void)xiaotai_live_feed_rtc_event(&ev);
        if (mode != XIAOTAI_CLOUD_SERVICE_RTC_LISTEN) {
            ev.state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
            (void)xiaotai_live_feed_rtc_event(&ev);
        }
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_rtc_connect(xiaotai_cloud_service_session *cs, uint64_t gen,
                                      xiaotai_cloud_service_access_ref ref)
{
    (void)cs;
    (void)gen;
    (void)ref;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_rtc_sub_audio(xiaotai_cloud_service_session *cs, uint64_t gen, uint8_t s, bool on)
{
    (void)cs;
    (void)gen;
    (void)s;
    (void)on;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_rtc_sub_video(xiaotai_cloud_service_session *cs, uint64_t gen, uint8_t s, bool on)
{
    (void)cs;
    (void)gen;
    (void)s;
    (void)on;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_rtc_cmd(xiaotai_cloud_service_session *cs, uint64_t gen, uint32_t word,
                                  const uint8_t *data, size_t size)
{
    (void)cs;
    if (word == 0x2100U && data && size > 0U && size < 512U) {
        char buf[512];
        memcpy(buf, data, size);
        buf[size] = '\0';
        const char *id_key = strstr(buf, "\"id\":\"");
        if (id_key && strstr(buf, "start_session")) {
            char req_id[48] = {0};
            id_key += 6;
            size_t n = 0U;
            while (id_key[n] && id_key[n] != '"' && n + 1U < sizeof req_id) {
                req_id[n] = id_key[n];
                ++n;
            }
            xiaotai_cloud_service_rtc_command_event reply = {.generation = gen, .word = 0x2100U};
            const int rlen = snprintf((char *)reply.data, sizeof reply.data,
                "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s-auto\","
                "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
                "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}",
                req_id);
            if (rlen > 0 && (size_t)rlen < sizeof reply.data) {
                reply.size = (uint16_t)rlen;
                (void)xiaotai_live_feed_rtc_command(&reply);
            }
        }
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_rtc_send(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_rtc_request *q)
{
    (void)cs;
    assert(q && q->generation == s_mock.last_rtc_gen);
    if (q->action == XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC) {
        ++s_mock.mic_commands;
        s_mock.speaking = q->speaking;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_ai_access(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_access *out)
{
    (void)cs;
    out->ref.opaque[0] = 3U;
    out->ref.opaque[1] = 3U;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_bind_action(uint8_t action, uint64_t gen, bool ext, void *ctx)
{
    (void)gen;
    (void)ctx;
    if (ext) return XIAOTAI_ERR_NOT_ALLOWED;
    if (action == XIAOTAI_UI_BIND_RETRY) ++s_mock.bind_retry_calls;
    if (action == XIAOTAI_UI_BIND_REPLAY_CODE) ++s_mock.bind_replay_calls;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_reprov(void *ctx)
{
    (void)ctx;
    ++s_mock.reprov_calls;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_reset(void *ctx)
{
    (void)ctx;
    ++s_mock.factory_reset_calls;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_contacts_refresh(void *ctx)
{
    (void)ctx;
    ++s_mock.contacts_refresh_calls;
    return XIAOTAI_OK;
}
static xiaotai_media_status_t mock_prepare(uint64_t gen, const xiaotai_media_config_t *cfg,
                                           xiaotai_playback_policy_t p, xiaotai_h264_profile_t h)
{
    (void)gen;
    (void)cfg;
    (void)p;
    (void)h;
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_media_status_t mock_start(uint64_t gen)
{
    (void)gen;
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_media_status_t mock_stop(uint64_t gen, uint32_t d)
{
    (void)gen;
    (void)d;
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_media_status_t mock_set_cap(uint64_t gen, bool tx)
{
    (void)gen;
    ++s_mock.mic_set_calls;
    s_mock.last_mic_tx = tx;
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_media_status_t mock_call_inputs(uint64_t gen, bool silence, xiaotai_media_camera_gate_t gate)
{
    (void)gen;
    (void)silence;
    (void)gate;
    return XIAOTAI_MEDIA_OK;
}

static bool up_only, down_only, bridge_dial;
static xiaotai_media_status_t mock_video_caps(xiaotai_media_video_capabilities_t *out)
{
    *out = (xiaotai_media_video_capabilities_t){
        .up_mask = down_only ? 0 : 1U << XIAOTAI_VIDEO_H264,
        .down_mask = up_only ? 0 : 1U << XIAOTAI_VIDEO_H264,
        .duplex_mask = 1U << 0,
        .screen_width = 320U,
        .screen_height = 240U,
    };
    if (bridge_dial) {
        out->up_mask = up_only ? 1U << XIAOTAI_VIDEO_MJPEG : 0;
        out->down_mask = out->duplex_mask = 0;
    }
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_video_mode_t mock_pref_video(void) { return XIAOTAI_VIDEO_H264; }
static xiaotai_err_t mock_pump_start(uint64_t gen, uint8_t a, uint8_t v)
{
    (void)gen;
    (void)a;
    (void)v;
    return XIAOTAI_OK;
}
static xiaotai_err_t mock_pump_stop(uint64_t gen)
{
    (void)gen;
    return XIAOTAI_OK;
}
static xiaotai_live_network_t network;

static xiaotai_err_t mock_net_snap(struct xiaotai_live_network *out)
{
    if (out) *out = network;
    return XIAOTAI_OK;
}

static xiaotai_signal_t s_owner_done;

static void owner_nop(void *arg)
{
    (void)arg;
    xiaotai_signal_give(&s_owner_done);
}

static void owner_settle(void)
{
    for (unsigned r = 0U; r < 4U; ++r) {
        assert(xiaotai_run(owner_nop, NULL) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000U));
        assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    }
    assert(xiaotai_run(owner_nop, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
}

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

#if defined(TEST_BIND_TICK)
static atomic_uint bind_shows, bind_seconds, bind_action_ticket;
static atomic_bool bind_qr;

void __real_xiaotai_view_show(const xiaotai_view_t *view);
void __wrap_xiaotai_view_show(const xiaotai_view_t *view)
{
    __real_xiaotai_view_show(view);
    if (!view || !view->id || strcmp(view->id, "bind.code")) return;
    unsigned seconds = 0;
    if (!view->subtitle || sscanf(view->subtitle, "有效期剩余 %u 秒", &seconds) != 1) return;
    CHECK(view->action_count);
    bind_action_ticket = view->actions[0].value;
    bind_qr = (view->flags & XIAOTAI_VIEW_QR) != 0;
    ++bind_shows;
    bind_seconds = seconds;
}

static void check_bind_tick(capture_surface_t *surf, bool qr, unsigned seconds)
{
    const int64_t limit = xiaotai_time_us() + 800000;
    while (bind_seconds != seconds || bind_qr != qr) {
        CHECK(xiaotai_time_us() < limit);
        xiaotai_delay_ms(2);
    }
    const unsigned ticket = bind_action_ticket, shows = bind_shows, tick = polls;
    CHECK(ticket);
    while (polls < tick + 3) {
        CHECK(xiaotai_time_us() < limit);
        xiaotai_delay_ms(2);
    }
    CHECK(bind_shows == shows);
    const unsigned before = surf->presents;
    xiaotai_os_host_advance_us(1000000);
    const int64_t end = xiaotai_time_us() + 700000;
    while (bind_seconds != seconds - 1 || surf->presents == before) {
        CHECK(xiaotai_time_us() < end);
        xiaotai_delay_ms(2);
    }
    CHECK(bind_qr == qr && bind_shows == shows + 1 && bind_action_ticket == ticket);
}
#endif

static void ptt_edge(const char *edge)
{
    xiaotai_args_t args = {0};
    snprintf(args.text, sizeof args.text, "%s", edge);
    CHECK(!xiaotai_intent_post(COMP_INTENT_ROOM_PTT, &args));
    owner_settle();
}

static void check_room_tail(void)
{
    const unsigned gates = s_mock.mic_set_calls, commands = s_mock.mic_commands;
    ptt_edge(XIAOTAI_ARG_PRESS);
    CHECK(s_mock.last_mic_tx && s_mock.speaking);
    ptt_edge(XIAOTAI_ARG_RELEASE);
    CHECK(s_mock.last_mic_tx && s_mock.speaking);
    ptt_edge(XIAOTAI_ARG_PRESS);
    xiaotai_os_host_advance_us(410000);
    owner_settle();
    CHECK(s_mock.mic_set_calls == gates + 1 && s_mock.mic_commands == commands + 1);
    ptt_edge(XIAOTAI_ARG_RELEASE);
    xiaotai_os_host_advance_us(250000);
    owner_settle();
    CHECK(s_mock.last_mic_tx && s_mock.speaking);
    xiaotai_os_host_advance_us(150000);
    owner_settle();
    CHECK(!s_mock.last_mic_tx && !s_mock.speaking);
    CHECK(s_mock.mic_set_calls == gates + 2 && s_mock.mic_commands == commands + 2);
    /* Leave during another tail. No timer advance should be necessary. */
    ptt_edge(XIAOTAI_ARG_PRESS);
    ptt_edge(XIAOTAI_ARG_RELEASE);
    CHECK(s_mock.last_mic_tx && s_mock.speaking);
}

static void owner_nav_cb(void *arg)
{
    const xiaotai_companion_ui_page_t page = (xiaotai_companion_ui_page_t)(uintptr_t)arg;
    assert(xiaotai_companion_ui_navigate(page) == XIAOTAI_OK);
    xiaotai_signal_give(&s_owner_done);
}

static void owner_sync_cb(void *arg)
{
    (void)arg;
    (void)xiaotai_companion_ui_sync();
    xiaotai_signal_give(&s_owner_done);
}

typedef struct {
    uint32_t raw_keys;
    uint32_t now_ms;
    size_t actions;
} key_poll_arg_t;

static void owner_key_cb(void *arg)
{
    key_poll_arg_t *k = (key_poll_arg_t *)arg;
    (void)xiaotai_companion_ui_poll_keys(k->raw_keys, k->now_ms, &k->actions);
    xiaotai_signal_give(&s_owner_done);
}

static atomic_uint s_stress_reads;
static bool stress_running;

static void sync_and_fence(capture_surface_t *surf, bool lvgl_theme, const char *expected_page_id)
{
    /* A fast frame backend can finish a whole replay before the reader
     * gets scheduled. Require progress while each scene is still live. */
    if (stress_running) {
        const unsigned before = atomic_load(&s_stress_reads);
        for (unsigned i = 0; i < 1000 && atomic_load(&s_stress_reads) == before; ++i)
            xiaotai_delay_ms(1);
        assert(atomic_load(&s_stress_reads) != before);
    }
    assert(xiaotai_run(owner_sync_cb, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
    owner_settle();

    if (lvgl_theme) {
        xiaotai_ui_control_t ctls[24];
        size_t cnt = 0U;
        assert(xiaotai_ui_controls(0U, ctls, 24U, &cnt, 5000U) == XIAOTAI_OK);
        for (size_t i = 0U; i < cnt && i < 24U; ++i) {
            assert(ctls[i].width > 0U && ctls[i].height > 0U);
            assert(ctls[i].x >= 0 && ctls[i].y >= 0);
            assert((uint32_t)ctls[i].x + ctls[i].width <= surf->width);
            assert((uint32_t)ctls[i].y + ctls[i].height <= surf->height);
        }
    } else {
        xiaotai_ui_capture_t cap = {0};
        assert(xiaotai_ui_capture(0U, &cap, 5000U) == XIAOTAI_OK);
        xiaotai_ui_capture_free(&cap);
    }

    xiaotai_ui_info_t uinfo = {0};
    assert(xiaotai_ui_inspect(0U, &uinfo) == XIAOTAI_OK);
    if (expected_page_id) {
        if (strcmp(uinfo.page, expected_page_id) != 0) {
            fprintf(stderr, "sync_and_fence mismatch: got='%s' expected='%s'\n",
                    uinfo.page, expected_page_id);
        }
        assert(strcmp(uinfo.page, expected_page_id) == 0);
    }
    assert(atomic_load(&surf->presents) > 0U);
    assert(atomic_load(&surf->out_of_bounds) == 0U);
}

static xiaotai_err_t init_desk_mod(void)
{
    static const xiaotai_live_cloud_ops_t cops = {
        .ai_access = mock_ai_access,
        .room_join = mock_room_join,
        .room_assignment = mock_room_assign,
        .room_create = mock_room_create,
        .room_connect = mock_room_connect,
        .room_presence = mock_room_presence,
        .room_leave = mock_room_leave,
        .rtc_start = mock_rtc_start,
        .rtc_connect = mock_rtc_connect,
        .rtc_subscribe_audio = mock_rtc_sub_audio,
        .rtc_subscribe_video = mock_rtc_sub_video,
        .rtc_send_command = mock_rtc_cmd,
        .call_request = mock_call_request,
        .voip_call_by_ref = mock_voip_by_ref,
        .voip_access = mock_voip_access,
        .voip_reject = mock_voip_reject,
        .voip_cancel = mock_voip_cancel,
        .rtc_send = mock_rtc_send,
    };
    const xiaotai_live_media_ops_t mops = {
        .set_inputs = bridge_dial ? mock_call_inputs : NULL,
        .prepare_profile = mock_prepare,
        .start = mock_start,
        .set_capture = mock_set_cap,
        .stop = mock_stop,
        .get_video_capabilities = mock_video_caps,
        .get_preferred_video_mode = mock_pref_video,
    };
    static const xiaotai_live_bind_hooks_t bhooks = {.on_action = mock_bind_action};
    static const xiaotai_live_system_hooks_t shocks = {
        .reprovision = mock_reprov,
        .factory_reset = mock_reset,
        .contacts_refresh = mock_contacts_refresh,
    };
    xiaotai_live_set_cloud(s_fake_cs, &cops);
    xiaotai_live_set_media(&mops);
    xiaotai_live_set_bind_hooks(&bhooks);
    xiaotai_live_set_system_hooks(&shocks);

    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof(cfg),
        .ring_timeout_ms = 5000U,
        .answer_timeout_ms = 5000U,
    };
    return xiaotai_live_register(&cfg);
}

static xiaotai_err_t init_themes_mod(void)
{
#if defined(CONFIG_XIAOTAI_UI_LVGL) && CONFIG_XIAOTAI_UI_LVGL
    assert(xiaotai_engine_theme_lcd320_init() == XIAOTAI_OK);
    assert(xiaotai_engine_theme_lcd480_init() == XIAOTAI_OK);
    assert(xiaotai_engine_theme_compact_init() == XIAOTAI_OK);
#endif
    assert(frame_theme_init() == XIAOTAI_OK);
    return XIAOTAI_OK;
}

static void seed_bound_online_state(void)
{
    assert(xiaotai_live_set_device_id("xt-001") == XIAOTAI_OK);
    const xiaotai_ui_binding_t bound = {.generation = 1U, .state = XIAOTAI_UI_BOUND};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);

    const xiaotai_cloud_service_contact devs[1] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-living", .name = "客厅主机",
         .online_known = true, .online = true},
    };
    assert(xiaotai_live_set_contacts(devs, 1U) == XIAOTAI_OK);

    const xiaotai_cloud_service_wechat_entry wx[2] = {
        {.ref = {{1U, 1001U}}, .video_capable = true, .name = "妈妈",
         .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264}},
        {.ref = {{1U, 1002U}}, .video_capable = true, .name = "爸爸",
         .peer_video = {.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264}},
    };
    assert(xiaotai_live_set_wechat_entries(wx, 2U) == XIAOTAI_OK);

    const xiaotai_ui_network_view_t nv = {
        .rssi_dbm = -48, .connected = 1U, .has_ipv4 = 1U, .signal_bars = 3U, .cloud_connected = 1U,
        .time_synced = 1U, .channel = 11U, .ssid = "HomeWiFi", .ipv4 = "192.168.1.88",
        .mac = "AA:BB:CC:DD:EE:01", .service_host = "api.xiaotai.chat",
    };
    assert(xiaotai_live_set_network_info(&nv) == XIAOTAI_OK);

    const xiaotai_ui_diag_view_t dv = {
        .uptime_s = 3600U, .build_number = 99U, .internal_free_bytes = 98304U,
        .internal_min_free_bytes = 65536U, .bulk_free_bytes = 4194304U, .has_external_mem = 1U,
        .bound = 1U, .audio_ready = 1U, .camera_ready = 1U, .firmware_version = "3.0.0-dev",
        .device_id = "xt-001", .ai_role = "小钛助手",
    };
    assert(xiaotai_live_set_diag_info(&dv) == XIAOTAI_OK);
}

static void voip_sig_job(void *arg)
{
    live_voip_signal((const xiaotai_cloud_service_voip_signal *)arg);
    xiaotai_signal_give(&s_owner_done);
}

/* Capture exactly the intent/value pair that ui_input posts, before the
 * owner's next projection can reuse the item or action storage. */
static const char *target;
static xiaotai_args_t projected, previous;
static char projected_label[32];
static bool found;
static char last_view_id[40], last_title[80], last_payload[144], last_choice[64];

static size_t settings_fields;
static bool audio_choice, camera_open, rotate_action, video_area;
static void capture_target(const xiaotai_view_t *view, void *ctx)
{
    (void)ctx;
    if (!(view->flags & XIAOTAI_VIEW_DISMISS) && view->id) {
        if (bridge_dial && !strcmp(view->id, "contact.detail")) {
            audio_choice = view->item_count && !strcmp(view->items[0].label, "语音通话") &&
                           !strcmp(view->items[0].intent, COMP_INTENT_DETAIL_AUDIO);
        }
        if (bridge_dial && !strcmp(view->id, "call.active")) {
            camera_open = rotate_action = false;
            video_area = view->flags & XIAOTAI_VIEW_VIDEO;
            for (size_t i = 0; i < view->action_count; ++i) {
                const xiaotai_view_action_t *a = &view->actions[i];
                camera_open |= !strcmp(a->intent, COMP_INTENT_CALL_CAM_TOGGLE) && !strcmp(a->label, "摄像头已开");
                rotate_action |= !strcmp(a->intent, COMP_INTENT_CALL_ROTATE);
            }
        }
        if (!strcmp(view->id, "faces")) {
            assert(view->item_count == 21);
            for (size_t i = 0; i < 21; ++i) {
                assert(!strcmp(view->items[i].intent, "companion.face.preview"));
                assert(view->items[i].value == (int)i + 1);
            }
        }
        if (!strcmp(view->id, "face.preview")) {
            assert(!strcmp(view->title, "困惑"));
            assert(!strcmp(view->emotion, "confused"));
        }
        if (!strcmp(view->id, "guide.wechat")) {
            assert(view->kind == XIAOTAI_VIEW_CODE && (view->flags & XIAOTAI_VIEW_QR));
            assert(!view->image);
        }
        if (!strcmp(view->id, "settings")) {
            settings_fields = view->field_count;
            if (settings_fields == 1) assert(!strcmp(view->fields[0].label, "麦克风"));
        }
        snprintf(last_view_id, sizeof last_view_id, "%s", view->id);
        snprintf(last_title, sizeof last_title, "%s", view->title ? view->title : "");
        snprintf(last_payload, sizeof last_payload, "%s", view->text ? view->text : "");
        if (!strcmp(view->id, "contact.detail") && view->item_count == 2)
            snprintf(last_choice, sizeof last_choice, "%s", view->items[1].label);
    }
    for (size_t i = 0; i < view->item_count; ++i) {
        const xiaotai_view_item_t *item = &view->items[i];
        if (item->intent && !strcmp(item->intent, target)) {
            projected.value = item->value;
            snprintf(projected_label, sizeof projected_label, "%s", item->label);
            found = true;
            return;
        }
    }
    for (size_t i = 0; i < view->action_count; ++i) {
        const xiaotai_view_action_t *action = &view->actions[i];
        if (action->intent && !strcmp(action->intent, target)) {
            projected.value = action->value;
            found = true;
            return;
        }
    }
}

static xiaotai_err_t init_capture(void)
{
    xiaotai_view_set_sink(capture_target, NULL);
    return init_desk_mod();
}

static xiaotai_ui_snapshot_t snapshot(void)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    return snap;
}

static void wait_ai_start_settled(void)
{
    owner_settle();
    /* Worker idle does not fence the owner's queued start_session reply. */
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    while (snapshot().ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
           xiaotai_time_us() < deadline) {
        xiaotai_delay_ms(1U);
    }
    owner_settle();
}

static void replace_before_dispatch(void *arg)
{
    xiaotai_args_t *current = arg;
    const bool wx = !strcmp(target, "companion.call.wechat");
    const bool device = !strcmp(target, "companion.call.device");
    xiaotai_cloud_service_voip_signal sig = {
        .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, 41}},
    };
    const xiaotai_cloud_service_contact devices[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-a", .name = "A"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-b", .name = "B"},
    };
    if (device) assert(xiaotai_live_set_contacts(devices, 2) == XIAOTAI_OK);
    if (!wx && !device) live_voip_signal(&sig);
    found = false;
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_CONTACTS) == XIAOTAI_OK);
    assert(found);
    if (wx || device) assert(!strcmp(projected_label, wx ? "妈妈" : "A"));
    const xiaotai_ui_snapshot_t before = snapshot();
    previous = projected;
    assert(xiaotai_intent_post(target, &previous) == XIAOTAI_OK);
    /* No owner job can run between enqueue, replacement and sync. */
    if (wx) {
        const xiaotai_cloud_service_wechat_entry swapped[] = {
            {.ref = {{1, 1002}}, .video_capable = true, .name = "爸爸"},
            {.ref = {{1, 1001}}, .video_capable = true, .name = "妈妈"},
        };
        assert(xiaotai_live_set_wechat_entries(swapped, 2) == XIAOTAI_OK);
    } else if (device) {
        const xiaotai_cloud_service_contact swapped[] = {devices[1], devices[0]};
        assert(xiaotai_live_set_contacts(swapped, 2) == XIAOTAI_OK);
    } else {
        sig.kind = XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED;
        live_voip_signal(&sig);
        sig.kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING;
        sig.ref.opaque[1] = 42;
        live_voip_signal(&sig);
    }
    found = false;
    assert(xiaotai_companion_ui_sync() == XIAOTAI_OK);
    assert(found);
    *current = projected;
    const xiaotai_ui_snapshot_t after = snapshot();
    if (wx || device) {
        assert(!strcmp(projected_label, wx ? "爸爸" : "B"));
        assert(before.contacts_generation != after.contacts_generation);
    } else {
        assert(before.call.state == XIAOTAI_UI_CALL_RINGING && after.call.state == XIAOTAI_UI_CALL_RINGING);
        assert(before.call.generation != after.call.generation);
    }
    fprintf(stderr, "%s value=%d->%d generation=%llu->%llu\n", target, (int)previous.value, (int)current->value,
            (unsigned long long)(wx || device ? before.contacts_generation : before.call.generation),
            (unsigned long long)(wx || device ? after.contacts_generation : after.call.generation));
    xiaotai_signal_give(&s_owner_done);
}

static void start_capture(const char *intent)
{
    static const xiaotai_live_pump_t pump = {.start = mock_pump_start, .stop = mock_pump_stop};
    static const xiaotai_priority_t priorities[] = {{"call", 10}, {"ai", 5}, {NULL, 0}};
    static const xiaotai_module_t desk = {.name = "desk", .init = init_capture, .activities = priorities};
    static const xiaotai_module_t *mods[] = {&desk};
    static xiaotai_application_t app;
    static const xiaotai_application_t *apps[] = {&app};
    target = intent;
    memset(&s_mock, 0, sizeof s_mock);
    assert(xiaotai_live_business_install(mock_net_snap, &pump) == XIAOTAI_OK);
    assert(xiaotai_companion_ui_app(&app) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);
    seed_bound_online_state();
    owner_settle();
}

static void stop_capture(void)
{
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_companion_ui_reset();
}

static void show_home(void)
{
    target = "companion.call.quick";
    found = false;
    assert(xiaotai_run(owner_nav_cb, (void *)(uintptr_t)XIAOTAI_COMPANION_PAGE_HOME) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000));
    owner_settle();
    assert(found && projected.value > 0);
}

static void test_binding_controls(void)
{
    assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
        .full_ui_capable = true, .bind_url = "https://xiaotai.chat/bind/"}));
    start_capture("companion.bind.qr_toggle");
    const xiaotai_ui_binding_t waiting = {.generation = 10, .state = XIAOTAI_UI_BIND_WAITING, .code = "012345"};
    assert(xiaotai_live_set_binding(&waiting) == XIAOTAI_OK);
    assert(xiaotai_intent_post(target, NULL) == XIAOTAI_OK);
    owner_settle();
    assert(!strcmp(last_payload, "https://xiaotai.chat/bind/qr/open?code=012345"));
    const xiaotai_ui_binding_t cancelled = {.generation = 10, .state = XIAOTAI_UI_UNBOUND};
    assert(xiaotai_live_set_binding(&cancelled) == XIAOTAI_OK);
    target = "companion.bind.retry";
    found = false;
    assert(xiaotai_run(owner_sync_cb, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000));
    assert(found && !strcmp(last_view_id, "bind.cancelled"));
    assert(xiaotai_intent_post(target, &projected) == XIAOTAI_OK);
    owner_settle();
    assert(s_mock.bind_retry_calls == 1);
    stop_capture();
}

static void check_account_caches(void *arg)
{
    (void)arg;
    const companion_ui_state_t *st = companion_ui_state();
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_SETTINGS));
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_NETWORK));
    const uint64_t settings = st->settings_rev, network = st->network_rev;
    const uint32_t settings_reads = st->settings_fetches, network_reads = st->network_fetches;
    assert(settings && network && st->settings_cache.supported_mask && st->network_cache.ssid[0]);

    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_UNBOUND}));
    assert(!xiaotai_companion_ui_sync());
    assert(!st->settings_rev && !st->network_rev);
    assert(!st->settings_cache.supported_mask && !st->network_cache.ssid[0]);

    /* The new binding publishes the same revisions. Both views must be fetched again. */
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.generation = 2, .state = XIAOTAI_UI_BOUND}));
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_SETTINGS));
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_NETWORK));
    assert(st->settings_rev == settings && st->network_rev == network);
    assert(st->settings_fetches == settings_reads + 1 && st->network_fetches == network_reads + 1);
    xiaotai_signal_give(&s_owner_done);
}

static void test_settings_mask(void)
{
    start_capture("companion.sys.reset_ask");
    assert(!xiaotai_live_set_settings(&(xiaotai_ui_settings_view_t){
        .supported_mask = 1U << XIAOTAI_UI_SETTING_MIC_ENABLED}));
    assert(!xiaotai_run(owner_nav_cb, (void *)(uintptr_t)XIAOTAI_COMPANION_PAGE_SETTINGS));
    assert(xiaotai_signal_take(&s_owner_done, 5000));
    owner_settle();
    assert(settings_fields == 1);
    assert(!xiaotai_run(check_account_caches, NULL));
    assert(xiaotai_signal_take(&s_owner_done, 5000));
    stop_capture();
}

static void test_expression_preview(void)
{
    start_capture("companion.nav.faces");
    found = false;
    assert(!xiaotai_live_set_settings(&(xiaotai_ui_settings_view_t){
        .supported_mask = 1U << XIAOTAI_UI_SETTING_HOME_EMOTION}));
    assert(!xiaotai_intent_post("companion.nav.menu", NULL));
    owner_settle();
    assert(found);
    assert(!xiaotai_intent_post("companion.nav.faces", NULL));
    owner_settle();
    assert(!strcmp(last_view_id, "faces"));
    const uint8_t original = snapshot().home_emotion_index;
    assert(original != 20);
    assert(!xiaotai_intent_post("companion.face.preview", &(xiaotai_args_t){.value = 0}));
    assert(!xiaotai_intent_post("companion.face.preview", &(xiaotai_args_t){.value = 22}));
    owner_settle();
    assert(!strcmp(last_view_id, "faces") && snapshot().home_emotion_index == original);
    for (int apply = 0; apply < 2; ++apply) {
        assert(!xiaotai_intent_post("companion.face.preview", &(xiaotai_args_t){.value = 21}));
        owner_settle();
        assert(!strcmp(last_view_id, "face.preview") && snapshot().home_emotion_index == original);
        const uint64_t rev = snapshot().settings_revision;
        assert(!xiaotai_live_set_settings(&(xiaotai_ui_settings_view_t){
            .supported_mask = 1U << XIAOTAI_UI_SETTING_HOME_EMOTION, .volume_percent = 42 + apply}));
        owner_settle();
        assert(snapshot().settings_revision != rev);
        assert(!xiaotai_run(owner_sync_cb, NULL));
        assert(xiaotai_signal_take(&s_owner_done, 5000));
        assert(!strcmp(last_view_id, "face.preview"));
        assert(!xiaotai_intent_post(apply ? "companion.face.apply" : "companion.nav.back",
                                    &(xiaotai_args_t){.value = 21}));
        owner_settle();
        assert(snapshot().home_emotion_index == (apply ? 20 : original));
    }
    stop_capture();
}

static void test_ai_audio_shortcut(void)
{
    enum { WECHAT, DEVICE, EMPTY };
    for (unsigned book = WECHAT; book <= EMPTY; ++book) {
        start_capture("companion.ai.stop");
        if (book != WECHAT) assert(!xiaotai_live_set_wechat_entries(NULL, 0));
        if (book == EMPTY) assert(!xiaotai_live_set_contacts(NULL, 0));
        assert(!xiaotai_intent_post("companion.ai.start", NULL));
        wait_ai_start_settled();
        assert(!xiaotai_run(owner_sync_cb, NULL));
        assert(xiaotai_signal_take(&s_owner_done, 5000U));
        const xiaotai_ui_snapshot_t before = snapshot();
        assert(before.ai.state == XIAOTAI_UI_SESSION_ACTIVE && !strcmp(last_view_id, "ai.talk"));
        assert(before.ai_start_error == XIAOTAI_UI_AI_START_ERROR_NONE);
        /* A single dial on the second release. No stop before it or delayed single click. */
        const uint32_t edges[] = {XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED,
                                  XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, 0};
        for (unsigned i = 0; i < 5; ++i) {
            key_poll_arg_t key = {.raw_keys = edges[i], .now_ms = i == 4 ? 700U : 100U + 60U * i};
            assert(!xiaotai_run(owner_key_cb, &key));
            assert(xiaotai_signal_take(&s_owner_done, 5000U));
            assert(key.actions == (i == 3 && book != EMPTY));
        }
        owner_settle();
        const xiaotai_ui_snapshot_t after = snapshot();
        assert(after.ai_start_error == XIAOTAI_UI_AI_START_ERROR_NONE);
        assert(after.ai_start_error_seq == before.ai_start_error_seq);
        assert(s_mock.voip_by_ref_calls == (book == WECHAT) && s_mock.device_calls == (book == DEVICE));
        if (book == EMPTY) {
            assert(after.ai.state == XIAOTAI_UI_SESSION_ACTIVE && after.ai.generation == before.ai.generation);
            assert(after.call.state == XIAOTAI_UI_CALL_IDLE && !strcmp(last_view_id, "ai.talk"));
        } else {
            assert(after.ai.state == XIAOTAI_UI_SESSION_IDLE && after.call.state == XIAOTAI_UI_CALL_DIALING);
            assert(!after.call.video && !after.call_video_dir && after.call_is_wechat == (book == WECHAT));
            if (book == WECHAT)
                assert(s_mock.last_wx_ref.opaque[1] == 1001 && s_mock.voip_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
            else
                assert(!strcmp(s_mock.device_peer, "dev-living") && !s_mock.device_video);
        }
        stop_capture();
    }
}

static void test_bridge_contact(bool camera)
{
    bridge_dial = true;
    up_only = camera;
    start_capture("companion.call.quick");
    const xiaotai_cloud_service_wechat_entry entry = {
        .ref = {{1, 703}}, .video_capable = true, .name = "妈妈", .bridge_up = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG};
    CHECK(!xiaotai_live_set_contacts(NULL, 0));
    CHECK(!xiaotai_live_set_wechat_entries(&entry, 1));
    show_home();
    target = COMP_INTENT_DETAIL_VIDEO;
    found = audio_choice = false;
    CHECK(!xiaotai_intent_post("companion.call.quick", &projected));
    owner_settle();
    CHECK(!strcmp(last_view_id, "contact.detail") && audio_choice && found == camera);
    if (camera) {
        CHECK(!strcmp(last_choice, "单向视频（对方可见画面）"));
        CHECK(!xiaotai_intent_post(target, &projected));
        owner_settle();
        CHECK(s_mock.voip_by_ref_calls == 1 && s_mock.voip_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY);
        xiaotai_cloud_service_voip_signal answer = {
            .online_gen = 1, .attempt = s_mock.wx_attempt, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED,
            .ref = {{1, 78}}, .video = true, .video_dir = s_mock.voip_dir, .bridge_up = entry.bridge_up};
        CHECK(!xiaotai_run(voip_sig_job, &answer));
        CHECK(xiaotai_signal_take(&s_owner_done, 5000));
        owner_settle();
        const xiaotai_cloud_service_rtc_signal confirmed = {
            .generation = s_mock.last_rtc_gen, .kind = XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED};
        CHECK(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &confirmed, sizeof confirmed));
        owner_settle();
        CHECK(snapshot().call.state == XIAOTAI_UI_CALL_TALKING);
        CHECK(!xiaotai_run(owner_sync_cb, NULL));
        CHECK(xiaotai_signal_take(&s_owner_done, 5000));
        CHECK(!strcmp(last_view_id, "call.active") && !strcmp(last_title, "单向视频（对方可见画面）"));
        CHECK(camera_open && !rotate_action && !video_area);
    }
    stop_capture();
    bridge_dial = up_only = false;
}

static void test_home_phone(void)
{
    start_capture("companion.call.quick");
    const xiaotai_cloud_service_wechat_entry one = {
        .ref = {{1, 701}}, .video_capable = true, .name = "妈妈",
        .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264}};
    assert(xiaotai_live_set_wechat_entries(&one, 1) == XIAOTAI_OK);
    show_home();
    assert(snapshot().wechat_count == 1 && snapshot().device_count == 1);
    const unsigned refresh = s_mock.contacts_refresh_calls;
    assert(xiaotai_intent_post(target, &projected) == XIAOTAI_OK);
    owner_settle();
    assert(!strcmp(last_view_id, "contacts") && s_mock.contacts_refresh_calls == refresh + 1);
    assert(xiaotai_live_set_contacts(NULL, 0) == XIAOTAI_OK);
    assert(xiaotai_live_set_wechat_entries(NULL, 0) == XIAOTAI_OK);
    show_home();
    assert(xiaotai_intent_post(target, &projected) == XIAOTAI_OK);
    owner_settle();
    assert(!strcmp(last_view_id, "guide.wechat"));
    /* Decoded payload of product/assets/qr/wx_xiaotai.png. */
    assert(!strcmp(last_payload, "https://mp.weixin.qq.com/a/~qe5WPpw0XeKHTgYHErGQtw~~"));
    assert(xiaotai_live_set_wechat_entries(&one, 1) == XIAOTAI_OK);
    show_home();
    target = "companion.detail.audio";
    found = false;
    assert(xiaotai_intent_post("companion.call.quick", &projected) == XIAOTAI_OK);
    owner_settle();
    assert(found && !strcmp(last_view_id, "contact.detail") && !strcmp(last_title, "妈妈"));
    assert(!s_mock.voip_by_ref_calls && !s_mock.device_calls);
    const xiaotai_args_t stale = projected;
    const xiaotai_cloud_service_wechat_entry other = {
        .ref = {{1, 702}}, .video_capable = true, .name = "爸爸",
        .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264}};
    assert(xiaotai_live_set_wechat_entries(&other, 1) == XIAOTAI_OK);
    show_home();
    target = "companion.detail.video";
    found = false;
    assert(xiaotai_intent_post("companion.call.quick", &projected) == XIAOTAI_OK);
    owner_settle();
    xiaotai_ui_wechat_contact_t peer;
    assert(!xiaotai_ui_wechat_contact(snapshot().wechat_contacts_revision, 0, &peer));
    assert(found && peer.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] == XIAOTAI_UI_CALL_VIDEO_SENDRECV);
    assert(!strcmp(last_title, "爸爸") && projected.value != stale.value);
    assert(!strcmp(last_choice, "双向视频"));
    assert(xiaotai_intent_post("companion.detail.audio", &stale) == XIAOTAI_OK);
    assert(xiaotai_intent_post(target, NULL) == XIAOTAI_OK);
    owner_settle();
    assert(!s_mock.voip_by_ref_calls && !s_mock.device_calls);
    assert(xiaotai_intent_post(target, &projected) == XIAOTAI_OK);
    owner_settle();
    assert(s_mock.voip_by_ref_calls == 1 && s_mock.last_wx_ref.opaque[1] == 702);
    stop_capture();

    for (unsigned i = 0; i < 2; ++i) {
        up_only = i == 0;
        down_only = !up_only;
        start_capture("companion.call.quick");
        assert(xiaotai_live_set_contacts(NULL, 0) == XIAOTAI_OK);
        assert(xiaotai_live_set_wechat_entries(&one, 1) == XIAOTAI_OK);
        show_home();
        target = "companion.detail.video";
        found = false;
        assert(xiaotai_intent_post("companion.call.quick", &projected) == XIAOTAI_OK);
        owner_settle();
        assert(!xiaotai_ui_wechat_contact(snapshot().wechat_contacts_revision, 0, &peer));
        assert(found && peer.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] ==
               (up_only ? XIAOTAI_UI_CALL_VIDEO_SENDONLY : XIAOTAI_UI_CALL_VIDEO_RECVONLY));
        assert(!strcmp(last_choice, up_only ? "单向视频（对方可见画面）" : "单向视频（仅看对方画面）"));
        assert(!s_mock.voip_by_ref_calls);
        stop_capture();
    }
    up_only = down_only = false;

    start_capture("companion.call.quick");
    assert(xiaotai_live_set_wechat_entries(NULL, 0) == XIAOTAI_OK);
    show_home();
    assert(snapshot().device_count == 1 && !snapshot().wechat_count);
    target = "companion.detail.audio";
    found = false;
    assert(xiaotai_intent_post("companion.call.quick", &projected) == XIAOTAI_OK);
    owner_settle();
    assert(found && !strcmp(last_title, "客厅主机") && !s_mock.device_calls);
    assert(xiaotai_intent_post(target, &projected) == XIAOTAI_OK);
    owner_settle();
    assert(s_mock.device_calls == 1 && !strcmp(s_mock.device_peer, "dev-living"));
    stop_capture();
}

static void test_queued_call_inputs(void)
{
    static const char *const intents[] = {"companion.call.wechat", "companion.call.device",
                                          "companion.call.answer", "companion.call.reject"};
    unsigned stale = 0;
    for (size_t i = 0; i < sizeof intents / sizeof intents[0]; ++i) {
        start_capture(intents[i]);
        xiaotai_args_t current;
        assert(xiaotai_run(replace_before_dispatch, &current) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000));
        owner_settle();
        fprintf(stderr, "stale: wx=%llu device=%s answer=%llu reject=%llu\n",
                (unsigned long long)s_mock.last_wx_ref.opaque[1], s_mock.device_peer,
                (unsigned long long)s_mock.answered_ref, (unsigned long long)s_mock.rejected_ref);
        if (s_mock.voip_by_ref_calls || s_mock.device_calls || s_mock.answers || s_mock.rejects) {
            ++stale;
        } else {
            /* Delayed delivery from a still-visible old frame, missing args,
             * negative and overflowing indices must not select row zero. */
            assert(previous.value > 0 && current.value > 0 && previous.value != current.value);
            assert(xiaotai_intent_post(target, &previous) == XIAOTAI_OK);
            assert(xiaotai_intent_post(target, NULL) == XIAOTAI_OK);
            const uint32_t ticket = (uint32_t)current.value;
            assert(ticket <= (uint32_t)INT32_MAX - 65536U);
            const int32_t invalid[] = {INT32_MIN, -1, 0, 65536, INT32_MAX,
                                       (int32_t)(ticket + 2U), (int32_t)(ticket + 32U),
                                       (int32_t)(ticket + 65536U)};
            for (size_t j = 0; j < sizeof invalid / sizeof invalid[0]; ++j) {
                assert(xiaotai_intent_post(target, &(xiaotai_args_t){.value = invalid[j]}) == XIAOTAI_OK);
            }
            owner_settle();
            assert(!s_mock.voip_by_ref_calls && !s_mock.device_calls && !s_mock.answers && !s_mock.rejects);
            assert(snapshot().call.state == (i < 2 ? XIAOTAI_UI_CALL_IDLE : XIAOTAI_UI_CALL_RINGING));
            if (i < 2) { target = "companion.detail.audio"; found = false; }
            assert(xiaotai_intent_post(intents[i], &current) == XIAOTAI_OK);
            owner_settle();
            if (i < 2) {
                assert(found && !strcmp(last_view_id, "contact.detail"));
                assert(!s_mock.voip_by_ref_calls && !s_mock.device_calls);
                assert(xiaotai_intent_post(target, &projected) == XIAOTAI_OK);
            }
            owner_settle();
            if (i == 0) assert(s_mock.voip_by_ref_calls == 1 && s_mock.last_wx_ref.opaque[1] == 1002);
            if (i == 1) assert(s_mock.device_calls == 1 && !strcmp(s_mock.device_peer, "dev-b"));
            if (i == 2) assert(s_mock.answers == 1 && s_mock.answered_ref == 42);
            if (i == 3) assert(s_mock.rejects == 1 && s_mock.rejected_ref == 42);
            fprintf(stderr, "fresh: wx=%llu device=%s answer=%llu reject=%llu\n",
                    (unsigned long long)s_mock.last_wx_ref.opaque[1], s_mock.device_peer,
                    (unsigned long long)s_mock.answered_ref, (unsigned long long)s_mock.rejected_ref);
        }
        stop_capture();
    }
    assert(stale == 0);
}

/* Seed only the private counters on the owner instead of rendering billions
 * of frames. Drive the limit transitions via manual refreshes and new calls. */
static void seed_dial_limit(void *arg)
{
    (void)arg;
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_CONTACTS) == XIAOTAI_OK);
    companion_ui_state()->dial_serial = COMP_DIAL_SERIAL_MAX - 1U;
    xiaotai_signal_give(&s_owner_done);
}

static void cycle_call(void *arg)
{
    const unsigned step = *(const unsigned *)arg;
    xiaotai_cloud_service_voip_signal sig = {
        .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, .ref = {{1, 60U + step}},
    };
    if (step == 0) companion_ui_state()->call_ticket = (uint32_t)INT32_MAX - 1U;
    else live_voip_signal(&sig);
    sig.kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING;
    ++sig.ref.opaque[1];
    live_voip_signal(&sig);
    found = false;
    assert(xiaotai_companion_ui_sync() == XIAOTAI_OK && found);
    assert(snapshot().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_signal_give(&s_owner_done);
}

static void test_ticket_limits(void)
{
    assert(companion_dial_value(COMP_DIAL_SERIAL_MAX, 31U) == INT32_MAX);
    assert(companion_dial_value(COMP_DIAL_SERIAL_MAX, 32U) == 0);
    assert(companion_dial_value(COMP_DIAL_SERIAL_MAX + 1U, 0U) == 0);
    assert(companion_dial_value(0U, 1U) == 0);
    assert(companion_ticket_value((uint32_t)INT32_MAX + 1U) == 0);

    start_capture("companion.call.wechat");
    assert(xiaotai_run(seed_dial_limit, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000));
    for (unsigned step = 0; step < 3; ++step) {
        assert(xiaotai_intent_post("companion.contacts.refresh", NULL) == XIAOTAI_OK);
        owner_settle();
        assert(projected.value == (step == 0 ? INT32_MAX - 31 : 0));
        if (step == 0) previous = projected;
        else {
            const xiaotai_args_t exhausted = projected;
            assert(xiaotai_intent_post(target, &previous) == XIAOTAI_OK);
            assert(xiaotai_intent_post(target, &exhausted) == XIAOTAI_OK);
            owner_settle();
            assert(!s_mock.voip_by_ref_calls && snapshot().call.state == XIAOTAI_UI_CALL_IDLE);
        }
    }
    stop_capture();

    start_capture("companion.call.answer");
    for (unsigned step = 0; step < 3; ++step) {
        assert(xiaotai_run(cycle_call, &step) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000));
        owner_settle();
        assert(projected.value == (step == 0 ? INT32_MAX : 0));
        if (step == 0) previous = projected;
        else {
            const xiaotai_args_t exhausted = projected;
            assert(xiaotai_intent_post(target, &previous) == XIAOTAI_OK);
            assert(xiaotai_intent_post(target, &exhausted) == XIAOTAI_OK);
            owner_settle();
            assert(!s_mock.answers && snapshot().call.state == XIAOTAI_UI_CALL_RINGING);
        }
    }
    stop_capture();
    fprintf(stderr, "dial and call: last ticket, exhaustion and permanent rejection verified\n");
}

/* ------------------------------------------- Multi-resolution 7-page-group E2E */

static void wait_for_input(uint32_t posted)
{
    for (unsigned i = 0; i < 1000; ++i) {
        xiaotai_ui_info_t info;
        assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
        if (info.posted != posted) {
            owner_settle();
            return;
        }
        xiaotai_delay_ms(2);
    }
    assert(0 && "UI did not post the selected control");
}

static void fire_role(const char *nav)
{
    xiaotai_ui_info_t info;
    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(xiaotai_intent_post(nav, NULL) == XIAOTAI_OK);
    wait_for_input(info.posted);
}

/* A QR finder has a dark outer square, a white ring and a dark centre. */
static bool has_qr_finder(const capture_surface_t *surf)
{
    const unsigned w = surf->width, h = surf->height;
    for (unsigned k = 1; k <= h / 21; ++k) {
        for (unsigned y = 0; y + 7 * k <= h; ++y) {
            for (unsigned x = 0; x + 7 * k <= w / 2; ++x) {
                unsigned i = 0;
                for (; i < 49; ++i) {
                    const unsigned row = i / 7, col = i % 7;
                    const bool white = row && row < 6 && col && col < 6 &&
                                       (row == 1 || row == 5 || col == 1 || col == 5);
                    const uint8_t pixel = surf->rgb888[3 * ((y + row * k) * w + x + col * k)];
                    if (white ? pixel < 240 : pixel > 15) break;
                }
                if (i == 49) return true;
            }
        }
    }
    return false;
}

static void verify_7_page_groups_on_resolution(uint16_t width, uint16_t height,
                                               xiaotai_ui_surface_pixel_format_t fmt,
                                               const char *expected_theme, bool lvgl_theme,
                                               bool has_touch)
{
    memset(&s_mock, 0, sizeof s_mock);
    const size_t rgb_bytes = (size_t)width * height * 3U;
    capture_surface_t surf = {.width = width, .height = height, .pixel_format = fmt};
    assert(xiaotai_mutex_init(&surf.lock) == XIAOTAI_OK);
    surf.rgb888 = (uint8_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)width * height, 3U);
    assert(surf.rgb888 != NULL);
    uint8_t *preview = lvgl_theme ? (uint8_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)width * height, 3U) : NULL;

    xiaotai_companion_ui_reset();
    xiaotai_ui_reset();
    xiaotai_live_reset();
    xiaotai_framework_reset();
    static const xiaotai_live_pump_t pump = {.start = mock_pump_start, .stop = mock_pump_stop};
    assert(xiaotai_live_business_install(mock_net_snap, &pump) == XIAOTAI_OK);

    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(desc),
        .width = width,
        .height = height,
        .pixel_format = fmt,
        .mode = lvgl_theme ? XIAOTAI_UI_SURFACE_PARTIAL : XIAOTAI_UI_SURFACE_FULL,
        .strip_rows = lvgl_theme ? 32U : 0U,
        .ops = {.present = surf_present},
        .ctx = &surf,
    };
    if (!use_panel) assert(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);

    const xiaotai_companion_ui_config_t ucfg = {
        .bind_url = "https://xiaotai.chat",
        .display = 0U,
        .full_ui_capable = true,
        .has_touch = has_touch,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |
                         XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL,
    };
    assert(xiaotai_companion_ui_configure(&ucfg) == XIAOTAI_OK);
    if (use_panel) {
        panel = &surf;
        atomic_store(&polls, 0);
        atomic_store(&borrows, 0);
        atomic_store(&releases, 0);
        const xiaotai_live_display_t display = {.width = width, .height = height, .strip_rows = width == 320 ? 10 : 12,
            .present = panel_present, .poll = panel_poll, .declared_keys = ucfg.declared_keys};
        const xiaotai_live_video_source_t video = {.ctx = panel, .acquire = panel_acquire, .release = panel_release};
        assert(xiaotai_companion_ui_install(&display, no_video ? NULL : &video) == XIAOTAI_OK);
    }
    xiaotai_application_t comp_app = {0};
    assert(xiaotai_companion_ui_app(&comp_app) == XIAOTAI_OK);
    assert(strcmp(comp_app.name, "companion_ui") == 0);

    static const xiaotai_priority_t k_prios[] = {{"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0}};
    static const xiaotai_module_t m_ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_module_t m_themes = {.name = "themes", .init = init_themes_mod};
    static const xiaotai_module_t m_desk = {.name = "desk", .init = init_desk_mod, .activities = k_prios};
    const xiaotai_module_t *mods[] = {&m_ui, &m_themes, &m_desk};
    const xiaotai_application_t *apps[] = {&comp_app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 3U, .applications = apps, .application_count = 1U
    }) == XIAOTAI_OK);

    xiaotai_ui_info_t uinfo = {0};
    assert(xiaotai_ui_inspect(0U, &uinfo) == XIAOTAI_OK);
    assert(uinfo.ready && uinfo.width == width && uinfo.height == height);
    assert(strcmp(uinfo.theme, expected_theme) == 0);
#if CONFIG_XIAOTAI_UI_LVGL
    check_theme_routes();
#else
    const xiaotai_ui_surface_t portrait = {.width = 368, .height = 448,
                                           .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    assert(!xiaotai_ui_theme_select(&portrait));
#endif

    const size_t total_px = (size_t)width * height;
    const size_t min_lit = total_px >= 200000U ? 1200U : total_px / 120U;
    uint32_t hashes[8] = {0};
    unsigned h_idx = 0U;

    network.net_fault = XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED;
    assert(!xiaotai_live_refresh_net_snapshot());
    sync_and_fence(&surf, lvgl_theme, "net.fault");
    network.net_fault = XIAOTAI_LIVE_NET_FAULT_NO_LINK;
    assert(!xiaotai_live_refresh_net_snapshot());
    sync_and_fence(&surf, lvgl_theme, "net.fault");
    network.net_fault = XIAOTAI_LIVE_NET_FAULT_NONE;
    assert(!xiaotai_live_refresh_net_snapshot());
    sync_and_fence(&surf, lvgl_theme, "startup");

    network = (xiaotai_live_network_t){.provisioning = XIAOTAI_UI_SETUP_WAITING,
        .setup_name = "XiaoTai-A1B2", .setup_address = "http://192.168.6.1"};
    CHECK(!xiaotai_live_refresh_net_snapshot());
    sync_and_fence(&surf, lvgl_theme, "setup.ap");
    if (lvgl_theme) {
        CHECK(xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER));
        CHECK(!has_qr_finder(&surf));
        xiaotai_mutex_unlock(&surf.lock);
    }
    network = (xiaotai_live_network_t){0};
    CHECK(!xiaotai_live_refresh_net_snapshot());

    /* Group 1: Binding with server exp countdown + BIND_REPLAY_CODE + Home Idle. */
    const xiaotai_ui_binding_t bwait = {.generation = 10U, .state = XIAOTAI_UI_BIND_WAITING, .code = "369258"};
#ifdef TEST_BIND_TICK
    const bool tick_test = use_panel && (width == 320 || width == 800) && !stress_running;
    bind_seconds = 0;
#endif
    assert(xiaotai_live_set_binding(&bwait) == XIAOTAI_OK);
    const xiaotai_cloud_service_expiry bexp = {.known = true, .remaining_ms = 180000U, .remaining_s = 180U};
    assert(xiaotai_live_set_binding_expiry(&bexp, XIAOTAI_UI_BIND_REASON_NONE) == XIAOTAI_OK);
#ifdef TEST_BIND_TICK
    if (tick_test) check_bind_tick(&surf, false, 180);
    else
#endif
        sync_and_fence(&surf, lvgl_theme, "bind.code");
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    rgb_metrics_t m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit && m.distinct_buckets >= 2U);
    hashes[h_idx++] = m.fnv1a;

    assert(xiaotai_intent_post("companion.bind.qr_toggle", NULL) == XIAOTAI_OK);
    owner_settle();
#ifdef TEST_BIND_TICK
    if (tick_test) check_bind_tick(&surf, true, 179);
    else
#endif
        sync_and_fence(&surf, lvgl_theme, "bind.code");
    if (lvgl_theme) {
        (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
        assert(has_qr_finder(&surf));
        xiaotai_mutex_unlock(&surf.lock);
    }
    if (lvgl_theme && width == 320) {
        xiaotai_ui_control_t controls[24];
        size_t n;
        assert(xiaotai_ui_controls(0, controls, 24, &n, 5000) == XIAOTAI_OK);
        unsigned footer = 0;
        for (size_t i = 0; i < n && i < 24; ++i) {
            assert(strcmp(controls[i].intent, "companion.bind.replay"));
            if (controls[i].y >= 160) ++footer;
        }
        assert(footer && footer <= 2);
    }

    /* Trigger BIND_REPLAY_CODE through companion intent. */
    assert(xiaotai_intent_post("companion.bind.replay", NULL) == XIAOTAI_OK);
    owner_settle();
    assert(s_mock.bind_replay_calls == 1U);

    /* Unbound physical CALL key MUST NOT pop WeChat authorization guide overlay! */
    {
        key_poll_arg_t kcall = {.raw_keys = XIAOTAI_LIVE_KEY_CALL_PRESSED, .now_ms = 10U};
        assert(xiaotai_run(owner_key_cb, &kcall) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000U));
        kcall.raw_keys = XIAOTAI_LIVE_KEY_CALL_RELEASED;
        kcall.now_ms = 60U;
        assert(xiaotai_run(owner_key_cb, &kcall) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000U));
        assert(kcall.actions == 0U);
        xiaotai_ui_info_t bi = {0};
        assert(xiaotai_ui_inspect(0U, &bi) == XIAOTAI_OK);
        assert(bi.overlay[0] == '\0');
    }

    /* Transition to BOUND + Online -> Home Idle. */
    seed_bound_online_state();
    sync_and_fence(&surf, lvgl_theme, "home");
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;

    if (lvgl_theme && width == 320) {
        xiaotai_ui_control_t controls[24];
        size_t n;
        bool phone = false;
        assert(xiaotai_ui_controls(0, controls, 24, &n, 5000) == XIAOTAI_OK);
        for (size_t i = 0; i < n && i < 24; ++i) {
            if (strcmp(controls[i].intent, "companion.call.quick")) continue;
            assert(controls[i].x > 200 && controls[i].y > 120 && controls[i].width == controls[i].height);
            phone = true;
        }
        assert(phone);
    }

    assert(xiaotai_intent_post("companion.call.wx_guide", NULL) == XIAOTAI_OK);
    sync_and_fence(&surf, lvgl_theme, "home");
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    assert(has_qr_finder(&surf));
    xiaotai_mutex_unlock(&surf.lock);
    assert(xiaotai_intent_post("companion.overlay.dismiss", NULL) == XIAOTAI_OK);
    owner_settle();

    /* Group 2: AI Chat (streaming caption, phase, level, emotion). */
    assert(xiaotai_intent_post("companion.ai.start", NULL) == XIAOTAI_OK);
    wait_ai_start_settled();
    assert(xiaotai_live_set_ai_caption("今天天气晴朗，微风习习。", "happy") == XIAOTAI_OK);
    assert(xiaotai_live_set_ai_state(XIAOTAI_UI_AI_SPEAKING, XIAOTAI_UI_SPEAKER_ASSISTANT, 2U, 2400U, true) == XIAOTAI_OK);
    sync_and_fence(&surf, lvgl_theme, "ai.talk");
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;
    assert(xiaotai_intent_post("companion.ai.stop", NULL) == XIAOTAI_OK);
    owner_settle();

    /* Group 3: Contacts (multi-WeChat opaque index dialing + active call controls). */
    assert(xiaotai_run(owner_nav_cb, (void *)(uintptr_t)XIAOTAI_COMPANION_PAGE_CONTACTS) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
    sync_and_fence(&surf, lvgl_theme, "contacts");
    xiaotai_companion_ui_info_t cinfo = {0};
    assert(xiaotai_companion_ui_inspect(&cinfo) == XIAOTAI_OK);
    assert(cinfo.wechat_contacts_fetches == 1U);
    /* Second sync with unchanged revision MUST hit cache (0 extra fetch)! */
    sync_and_fence(&surf, lvgl_theme, "contacts");
    assert(xiaotai_companion_ui_inspect(&cinfo) == XIAOTAI_OK);
    assert(cinfo.wechat_contacts_fetches == 1U);

    /* Dial 2nd WeChat contact (index=1 -> "爸爸", opaque ref {1, 1002}). */
    assert(xiaotai_intent_post(XIAOTAI_INTENT_UI_NEXT, NULL) == XIAOTAI_OK);
    fire_role(XIAOTAI_INTENT_UI_CONFIRM);
    sync_and_fence(&surf, lvgl_theme, "contacts");
    assert(!s_mock.voip_by_ref_calls);
    if (lvgl_theme) {
        xiaotai_ui_control_t buttons[24];
        size_t count;
        assert(!xiaotai_ui_controls(0, buttons, 24, &count, 5000));
        unsigned modes = 0;
        for (size_t i = 0; i < count && i < 24; ++i) {
            if (!strcmp(buttons[i].intent, "companion.detail.video")) {
                assert(!strcmp(buttons[i].text, "单向视频（仅看对方画面）"));
                ++modes;
            }
            if (!strcmp(buttons[i].intent, "companion.detail.audio")) ++modes;
        }
        assert(modes == 2);
    }
    assert(xiaotai_intent_post(XIAOTAI_INTENT_UI_NEXT, NULL) == XIAOTAI_OK);
    fire_role(XIAOTAI_INTENT_UI_CONFIRM);
    assert(s_mock.voip_by_ref_calls == 1U && s_mock.last_wx_ref.opaque[1] == 1002U);
    const xiaotai_cloud_service_voip_signal ans_sig = {
        .online_gen = 1U, .attempt = s_mock.wx_attempt,
        .kind = XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, .ref = {{1U, 77U}}, .video = true,
        .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY,
        .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264},
    };
    assert(xiaotai_run(voip_sig_job, (void *)&ans_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
    owner_settle();
    const xiaotai_cloud_service_rtc_signal confirmed = {
        .generation = s_mock.last_rtc_gen, .kind = XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED
    };
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &confirmed, sizeof confirmed) == XIAOTAI_OK);
    for (unsigned wait_i = 0U; wait_i < 200U; ++wait_i) {
        xiaotai_ui_snapshot_t cs = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(cs)};
        assert(xiaotai_ui_snapshot(&cs) == XIAOTAI_OK);
        if (cs.call.state == XIAOTAI_UI_CALL_TALKING) break;
        xiaotai_delay_ms(10U);
        owner_settle();
    }
    {
        xiaotai_ui_snapshot_t cs = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(cs)};
        assert(xiaotai_ui_snapshot(&cs) == XIAOTAI_OK);
        assert(cs.call.state == XIAOTAI_UI_CALL_TALKING);
        assert(cs.call.video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
        assert(cs.call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    }
    sync_and_fence(&surf, lvgl_theme, "call.active");

    if (use_panel && !no_video) {
        for (unsigned i = 0; i < 100 && !atomic_load(&releases); ++i) xiaotai_delay_ms(10);
        assert(atomic_load(&releases) == 1);
        xiaotai_companion_ui_uninstall(); /* active framework retains ownership */
        check_video_quadrant(false);
        assert(snapshot().call_is_wechat && snapshot().call_video_rotation == 0);
        for (unsigned turn = 1; turn <= 4; ++turn) {
            xiaotai_ui_control_t controls[24];
            size_t count = 0;
            assert(xiaotai_ui_controls(0, controls, 24, &count, 5000) == XIAOTAI_OK);
            size_t i = 0;
            while (i < count && i < 24 && strcmp(controls[i].intent, "companion.call.rotate")) ++i;
            assert(i < count && i < 24 && !strcmp(controls[i].text, "旋转画面"));
            const xiaotai_ui_control_t *c = &controls[i];
            assert(xiaotai_ui_tap(0, c->x + c->width / 2, c->y + c->height / 2) == XIAOTAI_OK);
            for (unsigned n = 0; n < 100 && snapshot().call_video_rotation != (turn & 3U); ++n)
                xiaotai_delay_ms(10);
            assert(snapshot().call_video_rotation == (turn & 3U));
            sync_and_fence(&surf, lvgl_theme, "call.active");
            for (unsigned n = 0; n < 100 && atomic_load(&releases) < turn + 1; ++n) xiaotai_delay_ms(10);
            assert(atomic_load(&releases) == turn + 1);
            check_video_quadrant(turn == 1 || turn == 2);
        }
    }
    /* Verify mic button wording "麦克风已开" -> toggle -> "麦克风已关" on LVGL themes. */
    if (lvgl_theme) {
        xiaotai_ui_control_t ctls[24];
        size_t cnt = 0U;
        assert(xiaotai_ui_controls(0U, ctls, 24U, &cnt, 5000U) == XIAOTAI_OK);
        bool found_open = false, found_rotate = false;
        int16_t mic_x = -1, mic_y = -1;
        for (size_t i = 0U; i < cnt && i < 24U; ++i) {
            assert(strcmp(ctls[i].intent, "companion.call.cam_toggle"));
            if (!strcmp(ctls[i].intent, "companion.call.rotate")) found_rotate = true;
            if (strcmp(ctls[i].intent, "companion.call.mic_toggle") == 0) {
                assert(strcmp(ctls[i].text, "麦克风已开") == 0);
                found_open = true;
                mic_x = ctls[i].x + ctls[i].width / 2;
                mic_y = ctls[i].y + ctls[i].height / 2;
            }
        }
        assert(found_open && found_rotate == (!use_panel || !no_video));
        if (use_panel && width == 320) {
            assert(xiaotai_ui_tap(0, mic_x, mic_y) == XIAOTAI_OK);
            xiaotai_delay_ms(240);
        }
    }
    if (!use_panel || width != 320) fire_role(XIAOTAI_INTENT_UI_NEXT);
    owner_settle();
    sync_and_fence(&surf, lvgl_theme, "call.active");
    if (lvgl_theme) {
        xiaotai_ui_control_t ctls[24];
        size_t cnt = 0U;
        assert(xiaotai_ui_controls(0U, ctls, 24U, &cnt, 5000U) == XIAOTAI_OK);
        bool found_closed = false;
        for (size_t i = 0U; i < cnt && i < 24U; ++i) {
            if (strcmp(ctls[i].intent, "companion.call.mic_toggle") == 0) {
                assert(strcmp(ctls[i].text, "麦克风已关") == 0);
                found_closed = true;
            }
        }
        assert(found_closed);
    }
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;

    fire_role(XIAOTAI_INTENT_UI_BACK);

    /* Group 4: Group Intercom Room (entering ROOM_MENU triggers ROOM_SYNC; open room + disconnect). */
    const unsigned assign_before = s_mock.room_assign_calls;
    assert(xiaotai_run(owner_nav_cb, (void *)(uintptr_t)XIAOTAI_COMPANION_PAGE_ROOM_MENU) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
    owner_settle();
    assert(s_mock.room_assign_calls > assign_before);
    sync_and_fence(&surf, lvgl_theme, "room.menu");
    if (lvgl_theme) {
        assert(!xiaotai_intent_post("companion.room.create_prot", NULL));
        owner_settle();
        sync_and_fence(&surf, true, "room.create");
        assert(!s_mock.room_create_calls);
        if (width > height) {
            xiaotai_ui_control_t keys[24];
            size_t count;
            assert(!xiaotai_ui_controls(0, keys, 24, &count, 5000));
            unsigned digits = 0;
            for (size_t i = 0; i < count && i < 24; ++i)
                if (!strcmp(keys[i].intent, "companion.room.key")) ++digits;
            assert(digits >= 11);
        }
        assert(!xiaotai_intent_post("companion.nav.back", NULL));
        owner_settle();
        sync_and_fence(&surf, true, "room.menu");
    }
    assert(xiaotai_intent_post("companion.room.create_open", NULL) == XIAOTAI_OK);
    owner_settle();
    assert(s_mock.room_create_calls == 1U && s_mock.last_room_pw[0] == '\0');
    const xiaotai_cloud_service_rtc_signal joined = {
        .generation = s_mock.last_rtc_gen, .kind = XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT, .request_id = 1};
    CHECK(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &joined, sizeof joined));
    owner_settle();
    sync_and_fence(&surf, lvgl_theme, "room.active");
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;
    check_room_tail();
    CHECK(!xiaotai_intent_post("companion.room.disconnect", NULL));
    owner_settle();
    CHECK(!s_mock.last_mic_tx);
    assert(s_mock.room_leave_calls == 0U);

    /* Group 5: Live View + Talkback Stop (local privacy cut-off returning view to idle). */
    assert(xiaotai_ui_post(&(xiaotai_ui_request_t){
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(xiaotai_ui_request_t),
        .action = XIAOTAI_UI_VIEW_OPEN,
    }) == XIAOTAI_OK);
    owner_settle();
    {
        xiaotai_cloud_service_rtc_event vev = {
            .generation = s_mock.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED
        };
        assert(xiaotai_live_feed_rtc_event(&vev) == XIAOTAI_OK);
    }
    owner_settle();
    sync_and_fence(&surf, lvgl_theme, "live.view");
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;
    assert(xiaotai_intent_post("companion.view.tb_stop", NULL) == XIAOTAI_OK);
    owner_settle();
    {
        xiaotai_ui_snapshot_t vs = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(vs)};
        assert(xiaotai_ui_snapshot(&vs) == XIAOTAI_OK);
        assert(vs.view.state == XIAOTAI_UI_SESSION_IDLE && vs.view_talkback == 0U);
    }

    /* Group 6: Settings (BOTH "重新配网" AND "重置设备" MUST coexist!). */
    assert(xiaotai_run(owner_nav_cb, (void *)(uintptr_t)XIAOTAI_COMPANION_PAGE_SETTINGS) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
    sync_and_fence(&surf, lvgl_theme, "settings");
    if (lvgl_theme) {
        xiaotai_ui_control_t ctls[24];
        size_t cnt = 0U;
        assert(xiaotai_ui_controls(0U, ctls, 24U, &cnt, 5000U) == XIAOTAI_OK);
        bool has_reprov = false, has_reset = false;
        for (size_t i = 0U; i < cnt && i < 24U; ++i) {
            if (strcmp(ctls[i].intent, "companion.sys.reprov_ask") == 0) has_reprov = true;
            if (strcmp(ctls[i].intent, "companion.sys.reset_ask") == 0) has_reset = true;
        }
        assert(has_reprov && has_reset);
    }
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;

    /* Group 7: Network & Diagnostics (revision-cached on-demand subviews). */
    assert(xiaotai_intent_post("companion.nav.network", NULL) == XIAOTAI_OK);
    owner_settle();
    sync_and_fence(&surf, lvgl_theme, "network");
    assert(xiaotai_companion_ui_inspect(&cinfo) == XIAOTAI_OK);
    assert(cinfo.network_fetches == 1U);
    sync_and_fence(&surf, lvgl_theme, "network");
    assert(xiaotai_companion_ui_inspect(&cinfo) == XIAOTAI_OK);
    assert(cinfo.network_fetches == 1U); /* cache hit */
    assert(xiaotai_intent_post("companion.nav.back", NULL) == XIAOTAI_OK);
    owner_settle();
    sync_and_fence(&surf, lvgl_theme, "settings");

    assert(xiaotai_run(owner_nav_cb, (void *)(uintptr_t)XIAOTAI_COMPANION_PAGE_DIAG) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_owner_done, 5000U));
    sync_and_fence(&surf, lvgl_theme, "diag");
    assert(xiaotai_companion_ui_inspect(&cinfo) == XIAOTAI_OK);
    assert(cinfo.diag_fetches == 1U);
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    m = analyze_rgb(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(m.lit_pixels >= min_lit);
    hashes[h_idx++] = m.fnv1a;

    if (lvgl_theme) {
        uint16_t pw = 0U, ph = 0U;
        assert(xiaotai_ui_host_preview(0U, &pw, &ph, preview, rgb_bytes));
        assert(pw == width && ph == height);
        const rgb_metrics_t pm = analyze_rgb(preview, width, height);
        assert(pm.lit_pixels >= min_lit);
    }

    /* Verify visual variety across the 7 page groups. */
    unsigned distinct_hashes = 0U;
    for (unsigned i = 0U; i < h_idx; ++i) {
        bool dup = false;
        for (unsigned j = 0U; j < i; ++j) {
            if (hashes[i] == hashes[j]) {
                dup = true;
                break;
            }
        }
        if (!dup) ++distinct_hashes;
    }
    assert(distinct_hashes >= 5U);

    /* A dedicated PTT must not enter or refresh a room from standby. */
    if (!use_panel) {
        const unsigned before = s_mock.room_assign_calls;
        key_poll_arg_t k = {.raw_keys = XIAOTAI_LIVE_KEY_PTT_PRESSED, .now_ms = 100U};
        assert(xiaotai_run(owner_key_cb, &k) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000U));
        k.raw_keys = XIAOTAI_LIVE_KEY_PTT_RELEASED;
        k.now_ms = 150U;
        assert(xiaotai_run(owner_key_cb, &k) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&s_owner_done, 5000U));
        owner_settle();
        assert(k.actions == 0U && s_mock.room_assign_calls == before);
    }

    xiaotai_framework_reset();
    if (use_panel) {
        xiaotai_companion_ui_uninstall();
        assert(atomic_load(&polls) && atomic_load(&borrows) == atomic_load(&releases));
        panel = NULL;
    }
    xiaotai_ui_reset();
    xiaotai_live_reset();
    xiaotai_companion_ui_reset();
    xiaotai_mutex_deinit(&surf.lock);
    xiaotai_mem_free(surf.rgb888);
    if (preview) xiaotai_mem_free(preview);

    printf("  [pass] companion_ui 7-group E2E %ux%u (%s, touch=%u, distinct_frames=%u)\n",
           (unsigned)width, (unsigned)height, expected_theme, has_touch ? 1U : 0U, distinct_hashes);
}

/* ------------------------------------------- Fallback & concurrent stress */

static void test_status_panel_fallback(void)
{
    xiaotai_companion_ui_reset();
    const xiaotai_companion_ui_config_t cfg = {
        .display = 0U,
        .full_ui_capable = false,
        .has_touch = false,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_PTT,
    };
    assert(xiaotai_companion_ui_should_use_status_panel(&cfg));
    assert(xiaotai_companion_ui_configure(&cfg) == XIAOTAI_OK);

    xiaotai_application_t app = {0};
    assert(xiaotai_companion_ui_app(&app) == XIAOTAI_OK);
    assert(app.name != NULL && strcmp(app.name, "companion_ui") != 0);

    xiaotai_companion_ui_info_t info = {0};
    assert(xiaotai_companion_ui_inspect(&info) == XIAOTAI_OK);
    assert(info.using_status_panel);

    xiaotai_companion_ui_reset();
    puts("  [pass] companion_ui full_ui_capable=false status_panel fallback");
}

static atomic_bool s_stress_stop;
static xiaotai_signal_t s_stress_done;

static void stress_reader_task(void *arg)
{
    (void)arg;
    uint8_t *buf = (uint8_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 320U * 240U, 3U);
    assert(buf != NULL);
    while (!atomic_load(&s_stress_stop)) {
        uint16_t w = 0U, h = 0U;
        if (xiaotai_ui_host_preview(0U, &w, &h, buf, 320U * 240U * 3U)) {
            assert(w == 320U && h == 240U);
        }
        xiaotai_companion_ui_info_t info = {0};
        assert(xiaotai_companion_ui_inspect(&info) == XIAOTAI_OK);
        atomic_fetch_add(&s_stress_reads, 1U);
        xiaotai_delay_ms(1U);
    }
    xiaotai_mem_free(buf);
    xiaotai_signal_give(&s_stress_done);
    xiaotai_task_exit();
}

static void test_concurrent_render_stress(void)
{
    assert(xiaotai_signal_init(&s_stress_done) == XIAOTAI_OK);
    atomic_store(&s_stress_stop, false);
    atomic_store(&s_stress_reads, 0U);
    xiaotai_task_t reader;
    assert(xiaotai_task_create(&(xiaotai_task_config_t){
        .name = "comp_stress", .entry = stress_reader_task, .stack_bytes = 8192U, .priority = 3U
    }, &reader) == XIAOTAI_OK);

    stress_running = true;
    for (unsigned round = 0U; round < 3U; ++round) {
#if defined(CONFIG_XIAOTAI_UI_LVGL) && CONFIG_XIAOTAI_UI_LVGL
        verify_7_page_groups_on_resolution(320U, 240U, XIAOTAI_UI_SURFACE_PIXEL_RGB565,
                                           "lcd320", true, true);
#else
        verify_7_page_groups_on_resolution(128U, 64U, XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB,
                                           "test_frame", false, false);
#endif
    }
    stress_running = false;
    atomic_store(&s_stress_stop, true);
    assert(xiaotai_signal_take(&s_stress_done, 5000U));
    xiaotai_delay_ms(20U);
    xiaotai_signal_deinit(&s_stress_done);
    assert(atomic_load(&s_stress_reads) > 20U);
    printf("  [pass] companion_ui concurrent preview/inspect/teardown stress (reads=%u)\n",
           atomic_load(&s_stress_reads));
}

int main(void)
{
    assert(xiaotai_signal_init(&s_owner_done) == XIAOTAI_OK);
    const int64_t mem_before = xiaotai_mem_host_outstanding();

    test_status_panel_fallback();
    test_queued_call_inputs();
    test_ticket_limits();
    test_binding_controls();
    test_settings_mask();
    test_ai_audio_shortcut();
    test_bridge_contact(false);
    test_bridge_contact(true);
    test_home_phone();
    test_expression_preview();
#if defined(CONFIG_XIAOTAI_UI_LVGL) && CONFIG_XIAOTAI_UI_LVGL
    verify_7_page_groups_on_resolution(320U, 240U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd320", true, true);
    verify_7_page_groups_on_resolution(800U, 480U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd480", true, true);
    verify_7_page_groups_on_resolution(1024U, 600U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd480", true, true);
    use_panel = true;
    no_video = true;
    verify_7_page_groups_on_resolution(480U, 480U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd480-square", true, true);
    verify_7_page_groups_on_resolution(320U, 240U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd320", true, true);
    no_video = false;
    verify_7_page_groups_on_resolution(320U, 240U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd320", true, true);
    for (unsigned i = 0; i < 2; ++i)
        verify_7_page_groups_on_resolution(800U, 480U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd480", true, true);
    verify_7_page_groups_on_resolution(1024U, 600U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd480", true, true);
    use_panel = false;
    verify_7_page_groups_on_resolution(368U, 448U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "compact", true, false);
    verify_7_page_groups_on_resolution(360U, 360U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "compact", true, false);
    verify_7_page_groups_on_resolution(480U, 480U, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "compact", true, true);
#endif
    verify_7_page_groups_on_resolution(128U, 64U, XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB, "test_frame", false, false);
    const int64_t mem_after_4res = xiaotai_mem_host_outstanding();
    test_concurrent_render_stress();

    xiaotai_signal_deinit(&s_owner_done);
    const int64_t mem_after = xiaotai_mem_host_outstanding();
    /* One-time LVGL/framework globals remain constant; repeated stress rounds must add 0 allocations. */
    assert(mem_after == mem_after_4res);
    (void)mem_before;
    puts("companion_ui_e2e: OK");
    return 0;
}
