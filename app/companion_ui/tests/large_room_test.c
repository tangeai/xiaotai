// SPDX-License-Identifier: MIT
/* Exercise the real touch renderer and panel projection with a by-value room owner. */
#include "companion_ui.h"
#include "panel_private.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <errno.h>

#define ACTION(a) (UINT64_C(1) << XIAOTAI_UI_ROOM_##a)
static xiaotai_ui_snapshot_t snap = {
    .revision = 1, .online = 1, .binding.state = XIAOTAI_UI_BOUND,
    .room_code = "123456", .room = {.generation = 97, .state = XIAOTAI_UI_SESSION_ACTIVE},
    .actions = ACTION(DISCONNECT) | ACTION(TALK) | ACTION(LISTEN),
};
static xiaotai_live_input_t touch;
static unsigned posts;
static xiaotai_ui_request_t last;

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out) { *out = snap; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *req)
{
    last = *req;
    ++posts;
    return XIAOTAI_OK;
}

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    assert(area->width && area->height && src->pixels);
    return 0;
}
static xiaotai_err_t poll_input(xiaotai_live_input_t *out) { *out = touch; return XIAOTAI_OK; }
static void pump(unsigned ticks)
{
    while (ticks--) {
        xiaotai_delay_ms(20);
        app_ui_tick();
    }
}
static void tap(unsigned x, unsigned y)
{
    touch = (xiaotai_live_input_t){.x = x, .y = y, .down = 1};
    pump(5);
    touch.down = 0;
    pump(12);
}

int main(void)
{
    const xiaotai_live_display_t input = {.poll = poll_input};
    const xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(surface),
        .width = 720, .height = 720, .strip_rows = 40, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, .flags = XIAOTAI_UI_SURFACE_HAS_TOUCH,
        .ops.present = present,
    };
    assert(!app_ui_start(&surface, &input));
    pump(15);
    tap(650, 660); /* Menu */
    tap(180, 330); /* Room */
    assert(!posts);
    tap(60, 40); /* Back releases local media only. */
    assert(posts == 1 && last.action == XIAOTAI_UI_ROOM_DISCONNECT && last.generation == 97);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.actions = ACTION(JOIN) | ACTION(SYNC);
    ++snap.revision;
    pump(15);
    tap(180, 330);
    assert(posts == 2 && last.action == XIAOTAI_UI_ROOM_SYNC);
    tap(360, 670);
    assert(posts == 2); /* The owner has not enabled reconnection yet. */
    snap.actions |= ACTION(JOIN_ASSIGNED);
    ++snap.revision;
    pump(15);
    tap(360, 670);
    assert(posts == 3 && last.action == XIAOTAI_UI_ROOM_JOIN_ASSIGNED && !last.generation);
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.room.generation = 98;
    snap.actions = ACTION(DISCONNECT) | ACTION(TALK) | ACTION(LISTEN);
    ++snap.revision;
    pump(15);
    tap(360, 670);
    assert(posts == 5 && last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 98);
    app_ui_stop();
    return 0;
}

/* Unrelated device services are absent in this replay. */
int panel_network(const xiaotai_ui_snapshot_t *s, AppNetworkSnapshot *n)
{ (void)s; *n = (AppNetworkSnapshot){.has_ip=1}; return 0; }
int panel_video(const xiaotai_ui_snapshot_t *s, AppUiVideo *v) { (void)s; (void)v; return -EAGAIN; }
int panel_sensors(const xiaotai_ui_snapshot_t *s, const AppUiRead *r)
{
    (void)s;
    if (r->wake) *r->wake = (AppWakewordSnapshot){.error=-ENOTSUP};
    if (r->alarm) *r->alarm = (AppVisionAlarmSnapshot){0};
    if (r->vision) *r->vision = (VisionMonitorSnapshot){0};
    if (r->recognition) *r->recognition = (AppRecognitionSnapshot){0};
    return 0;
}
int panel_network_known(const char *s, AppWifiSecurity w) { (void)s; (void)w; return 0; }
int panel_monitor(AppMonitorControl c, int v) { (void)c; (void)v; return 0; }
int panel_recognition_result(uint64_t r, unsigned i, AppRecognitionResult *out)
{ (void)r; (void)i; (void)out; return -ENOENT; }
int panel_replay_result(uint64_t r, uint16_t i) { (void)r; (void)i; return -ENOENT; }
int panel_arm_alarm(int i, uint64_t e, uint64_t g) { (void)i; (void)e; (void)g; return -ENOTSUP; }
int panel_provision(AppWifiOperation op, const char *s, AppWifiSecurity w, bool b, const char *k, uint64_t g)
{ (void)op; (void)s; (void)w; (void)b; (void)k; (void)g; return -ENOTSUP; }
xiaotai_err_t xiaotai_ui_ringing_call(uint64_t r, uint16_t i, xiaotai_ui_call_t *out, uint8_t *w)
{ (void)r; (void)i; (void)out; (void)w; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_settings_view(uint64_t r, xiaotai_ui_settings_view_t *out)
{ (void)r; (void)out; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_contact(uint64_t r, uint16_t i, xiaotai_ui_contact_t *out)
{ (void)r; (void)i; (void)out; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t r, uint16_t i, xiaotai_ui_wechat_contact_t *out)
{ (void)r; (void)i; (void)out; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_room_member(uint64_t r, uint16_t i, xiaotai_ui_room_member_t *out)
{ (void)r; (void)i; (void)out; return XIAOTAI_ERR_NOT_FOUND; }
