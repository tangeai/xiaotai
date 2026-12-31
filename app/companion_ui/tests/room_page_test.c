// SPDX-License-Identifier: MIT
#include "panel_private.h"
#include "companion_faces.h"
#include "companion_room_input.h"
#undef NDEBUG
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

/* The local sensor services are independent of room and network snapshots. */
int panel_sensors(const xiaotai_ui_snapshot_t *s, const AppUiRead *r) { (void)s; (void)r; return 0; }

static xiaotai_err_t wifi_result;
xiaotai_err_t xiaotai_ui_network_view(uint64_t revision, xiaotai_ui_network_view_t *net)
{
    assert(revision == 7);
    *net = (xiaotai_ui_network_view_t){.has_ipv4 = 1, .ipv4 = "192.0.2.1"};
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_wifi_view(uint64_t revision, xiaotai_ui_wifi_view_t *wifi)
{
    assert(revision == 7);
    if (!wifi_result) *wifi = (xiaotai_ui_wifi_view_t){.connecting = 1, .count = 2, .list_revision = 8};
    return wifi_result;
}

static void verify_console_network(void)
{
    AppNetworkSnapshot net = {.has_ip = 1};
    const AppUiRead read = {.network = &net};
    assert(!panel_companion_read(&read) && !net.has_ip && !net.connecting);
    snap.network_revision = 7;
    assert(!panel_companion_read(&read) && net.has_ip && net.connecting);
    assert(!strcmp(net.ipv4, "192.0.2.1"));
    wifi_result = XIAOTAI_ERR_BUSY;
    assert(panel_companion_read(&read) == -EAGAIN && net.connecting);
    wifi_result = XIAOTAI_ERR_NOT_SUPPORTED;
    assert(!panel_companion_read(&read) && net.has_ip && !net.connecting);
    assert(!posts);
    snap.network_revision = 0;
}

xiaotai_err_t xiaotai_ui_ringing_call(uint64_t revision, uint16_t index, xiaotai_ui_call_t *out, uint8_t *wechat)
{
    (void)revision; (void)index; (void)out; (void)wechat;
    return XIAOTAI_ERR_NOT_FOUND;
}

static void verify_room_input(void)
{
    static const char *const labels[] = {"1","2","3","4","5","6","7","8","9","删除","0","确定"};
    assert(ROOM_KEY_COUNT == sizeof labels / sizeof labels[0]);
    assert(ROOM_KEY_DELETE == 10 && ROOM_KEY_SUBMIT == 12);
    for (int key = 1; key <= ROOM_KEY_COUNT; ++key) {
        assert(!strcmp(companion_room_keys[key - 1], labels[key - 1]));
        const char expected = key <= 9 ? '0' + key : key == 11 ? '0' : 0;
        assert(companion_room_digit(key) == expected);
    }
    assert(!companion_room_digit(-1) && !companion_room_digit(0));
    assert(!companion_room_digit(13) && !companion_room_digit(15));

    /* The landscape keypad encodes the current field in the high bits. */
    assert(ROOM_NUMBER == 0 && ROOM_SECRET == 1 && ROOM_NEW_SECRET == 2);
    for (size_t n = 0; n <= 7; ++n) {
        assert(companion_room_length_ok(ROOM_NUMBER, n) == (n == 6));
        assert(companion_room_length_ok(ROOM_SECRET, n) == (n == 0 || n == 4));
        assert(companion_room_length_ok(ROOM_NEW_SECRET, n) == (n == 4));
    }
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
    assert(!panel_expression_key(COMPANION_FACE_COUNT << 1));
    assert(!panel_expression_key(UINT32_MAX));
    assert(!strcmp(panel_expression_key(1), companion_faces[0].key));
    verify_console_network();
    verify_room_input();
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
