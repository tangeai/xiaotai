// SPDX-License-Identifier: MIT
#include "panel_private.h"
#include "ui_expression.h"
#include <assert.h>
#include <errno.h>
#include <string.h>

static xiaotai_ui_snapshot_t snap;
static unsigned posts;
static xiaotai_err_t snapshot_result;
static xiaotai_ui_request_t last;

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out) { *out = snap; return snapshot_result; }
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *req)
{
    ++posts;
    last = *req;
    return XIAOTAI_OK;
}

/* Other panel projections are not used by navigation. */
unsigned ui_expression_count(void) { return 0; }
const char *ui_expression_key_at(unsigned index) { (void)index; return NULL; }
int panel_network(const xiaotai_ui_snapshot_t *s, AppNetworkSnapshot *n) { (void)s; (void)n; return 0; }
int panel_video(const xiaotai_ui_snapshot_t *s, AppUiVideo *v) { (void)s; (void)v; return 0; }
int panel_sensors(const xiaotai_ui_snapshot_t *s, const AppUiRead *r) { (void)s; (void)r; return 0; }

xiaotai_err_t xiaotai_ui_ringing_call(uint64_t revision, uint16_t index, xiaotai_ui_call_t *out, uint8_t *wechat)
{
    (void)revision; (void)index; (void)out; (void)wechat;
    return XIAOTAI_ERR_NOT_FOUND;
}

static void verify_room_projection(void)
{
    AppUiSnapshot view;
    const AppUiRead read = {.state = &view};
    snap = (xiaotai_ui_snapshot_t){.room_code = "001234", .room_error = XIAOTAI_UI_ROOM_ERR_FULL};
    assert(!panel_companion_read(&read));
    assert(view.room.assigned && view.room.known && !strcmp(view.room.code, "001234"));
    assert(view.room.phase == APP_UI_ROOM_ERROR && !strcmp(view.room.error, "房间已满"));

    snap.room_error = UINT8_MAX;
    snap.room.state = XIAOTAI_UI_SESSION_ENDING;
    assert(!panel_companion_read(&read));
    assert(view.room.pending && !view.room.connected && view.room.phase == APP_UI_ROOM_CONNECTING);
    assert(!strcmp(view.room.error, "房间操作失败"));

    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    assert(!panel_companion_read(&read));
    assert(!view.room.pending && view.room.connected && view.room.phase == APP_UI_ROOM_CONNECTED);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room_error = XIAOTAI_UI_ROOM_ERR_NONE;
    assert(!panel_companion_read(&read));
    assert(view.room.phase == APP_UI_ROOM_ASSIGNED && !view.room.error[0] && !posts);
    snap = (xiaotai_ui_snapshot_t){0};
}

int main(void)
{
    verify_room_projection();
    snapshot_result = XIAOTAI_ERR_BUSY;
    assert(panel_room_page(true) == -EAGAIN && !posts);
    assert(panel_room_page(false) == -EAGAIN && !posts);
    snapshot_result = XIAOTAI_OK;
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.ptt = 1;
    assert(panel_room_page(false) == 0 && !posts);
    snap.ptt = 0;
    assert(panel_room_page(true) == 0 && !posts);
    snap.online = 1;
    assert(panel_room_page(true) == 0 && posts == 1 && last.action == XIAOTAI_UI_ROOM_SYNC);
    snap.room_code[0] = '1';
    assert(panel_room_page(true) == 0 && posts == 2 && last.action == XIAOTAI_UI_ROOM_SYNC);
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.room.generation = 42;
    assert(panel_room_page(true) == 0 && posts == 2);
    assert(panel_room_page(false) == 0 && posts == 2);
    snap.ptt = 1;
    assert(panel_room_page(false) == 0 && posts == 3);
    assert(last.action == XIAOTAI_UI_ROOM_LISTEN && last.generation == 42);
    return 0;
}
