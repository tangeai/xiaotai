// SPDX-License-Identifier: MIT
#undef NDEBUG
/* Actual pruned cloud service and Lua VM. Only the peer and display are simulated. */
#include "lua_hw_control.h"
#include "kit.h"
#include "xiaotai/ui_switch.h"
#include "xiaotai/cloud_hw_ctrl.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai_http_host.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

_Static_assert(!XIAOTAI_FEATURE_AI_TALK && !XIAOTAI_FEATURE_LIVE_VIEW && !XIAOTAI_FEATURE_VIDEO_CALL,
               "control-only listener");
static lua_hw_control_t bridge;
static xiaotai_cloud_service_session *session;
static xiaotai_rtc_upcalls_t peer;
static atomic_uint inject, sent, ready, closed, installed;
static const char *const slots[] = {"dpad_up", "dpad_right", "dpad_down", "dpad_left", "center",
                                    "k1", "k2", "k3", "k4", "k5", "k6", "k7"};
static const char *const actions[] = {"click", "hold_start", "hold_ping", "hold_stop"};
enum { GEN = 23, CONN = 9 };

bool __wrap_xiaotai_clock_synced(void) { return true; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1800000000000LL; }

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    const char *body = strstr(q->url, "/services")
        ? "{\"device-srv\":\"http://dev.test\",\"tirtc\":\"http://rtc.test\"}"
        : "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    reply->body = (const uint8_t *)body;
    reply->body_size = strlen(body);
}

static void event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    const xiaotai_cloud_service_rtc_event *rtc = e->data;
    assert(rtc->generation == GEN && !rtc->result);
    if (rtc->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) ++ready;
    if (rtc->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) ++closed;
}

static xiaotai_err_t subscribe(void)
{
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, event, NULL);
}

static void install(void *ctx)
{
    assert(!xiaotai_cloud_service_set_hw_ctrl_handler(session, ctx ? lua_hw_control_offer : NULL, ctx));
    ++installed;
}

static xiaotai_err_t start(void *ctx, const xiaotai_rtc_start_t *opts,
                           const xiaotai_rtc_upcalls_t *callbacks, int *detail)
{
    (void)ctx; (void)opts; (void)detail;
    peer = *callbacks;
    peer.on_system(peer.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    peer.on_inbound(peer.ctx, CONN);
    return XIAOTAI_OK;
}

static unsigned poll_peer(void *ctx)
{
    (void)ctx;
    unsigned n = atomic_exchange(&inject, 0);
    if (!n) return 0;
    char body[256];
    int size = snprintf(body, sizeof body,
        "{\"control\":\"%s\",\"field\":\"方向\",\"action\":\"%s\",\"value\":\"北\","
        "\"seq\":%u,\"req_id\":\"r%u\",\"ts\":%llu}",
        slots[(n-1)/4 % 12], actions[(n-1)%4], n, n, 1798500000000ULL + n);
    assert(size > 0 && (size_t)size < sizeof body);
    peer.on_command(peer.ctx, CONN, XIAOTAI_HW_CTRL_CMD_ID, (const uint8_t *)body, (size_t)size);
    return 1;
}

static xiaotai_err_t command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word,
                             const uint8_t *data, size_t size, int *detail)
{
    (void)ctx; (void)detail;
    assert(!xiaotai_on_owner() && conn == CONN && word == XIAOTAI_HW_CTRL_ACK_ID);
    unsigned n = sent + 1, action = (n-1)%4;
    char want[256];
    bool custom = n <= 48;
    int len = snprintf(want, sizeof want,
        "{\"control\":\"%s\",\"req_id\":\"r%u\",\"active\":%s,\"ok\":%s%s}",
        slots[(n-1)/4 % 12], n, custom || action == 1 || action == 2 ? "true" : "false",
        custom ? "false" : "true", custom ? ",\"message\":\"已收到\"" : "");
    assert(size == (size_t)len && !memcmp(data, want, size));
    ++sent;
    return XIAOTAI_OK;
}

static xiaotai_err_t disconnect_peer(void *ctx, xiaotai_rtc_conn_t conn, int *detail)
{
    (void)ctx; (void)detail;
    peer.on_closed(peer.ctx, conn);
    return XIAOTAI_OK;
}

static xiaotai_err_t stop(void *ctx, int *detail)
{
    (void)ctx; (void)detail;
    peer.on_system(peer.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void uninit(void *ctx) { (void)ctx; }

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *cfg)
{
    assert(cfg->accept_inbound);
    static const xiaotai_rtc_backend_ops_t ops = {.start = start, .poll = poll_peer, .command = command,
        .disconnect = disconnect_peer, .stop = stop, .uninit = uninit};
    return (xiaotai_rtc_backend_t){.ops = &ops};
}

static void wait_for(atomic_uint *counter, unsigned target)
{
    for (unsigned i = 0; i < 3000 && *counter < target; ++i) xiaotai_delay_ms(1);
    assert(*counter == target);
}

static const lv_font_t *font(void *ctx, lua_ui_font_t kind, int px)
{
    (void)ctx; (void)kind;
    return kit_font(px, false);
}

static lua_ui_t *mount_script(const char *handler)
{
    char source[2048], why[128];
    int n = snprintf(source, sizeof source,
        "return {api=1,id='t',name='t',mount=function(ui) return ui.box{} end,%s}", handler);
    lua_ui_t *ui = NULL;
    lua_ui_host_t host = {.font = font};
    assert(!lua_ui_open(&ui, &host, source, (size_t)n, "replay.lua", why, sizeof why));
    assert(!lua_ui_mount(ui, lv_screen_active(), 320, 240));
    lua_hw_control_bind(&bridge, lua_ui_has_hw_control(ui) ? lua_ui_hw_control : NULL, ui);
    return ui;
}

static xiaotai_err_t send_one(void)
{
    xiaotai_hw_ctrl_ack_t ack;
    xiaotai_err_t err = lua_hw_control_take(&bridge, &ack);
    return err ? err : xiaotai_cloud_service_send_hw_ctrl_ack(session, &ack);
}

static void dispatch(unsigned n)
{
    inject = n;
    for (unsigned i = 0; i < 3000; ++i) {
        if (lua_hw_control_tick(&bridge, GEN)) return;
        xiaotai_delay_ms(1);
    }
    assert(0 && "no delivery");
}

/* No transport dependency here. Exercise backpressure, ownership of the
 * borrowed bytes and a page replacement between the offer and LVGL tick. */
static void queue_lifecycle(void)
{
    xiaotai_hw_ctrl_cmd_t c = {
        .generation = GEN, .slot = XIAOTAI_HW_CTRL_SLOT_K1, .action = XIAOTAI_HW_CTRL_ACTION_HOLD_PING,
        .control = "k1", .field = "f", .value = "v", .req_id = "old"
    };
    xiaotai_hw_ctrl_ack_t ack;
    assert(!lua_hw_control_offer(NULL, &c));
    assert(!lua_hw_control_offer(&bridge, NULL));
    assert(lua_hw_control_take(NULL, &ack) == XIAOTAI_ERR_INVALID_ARG);
    assert(lua_hw_control_take(&bridge, NULL) == XIAOTAI_ERR_INVALID_ARG);
    lua_hw_control_bind(NULL, NULL, NULL);
    assert(!lua_hw_control_tick(NULL, GEN));
    assert(!lua_hw_control_offer(&bridge, &c));
    lua_ui_t *ui = mount_script("hw_control=function() error('stale') end");
    assert(lua_hw_control_offer(&bridge, &c));
    assert(lua_hw_control_tick(&bridge, GEN + 1));
    assert(lua_hw_control_take(&bridge, &ack) == XIAOTAI_ERR_INVALID_STATE);
    assert(!lua_ui_fault(ui, NULL));
    assert(lua_hw_control_offer(&bridge, &c));
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_ui_close(ui));

    ui = mount_script("hw_control=function(ui,c) return {ok=false,active=false,message=c.value} end");
    assert(lua_hw_control_tick(&bridge, GEN));
    assert(!lua_hw_control_take(&bridge, &ack));
    assert(ack.ok && ack.active && !ack.message[0] && !strcmp(ack.req_id, "old"));
    for (unsigned i = 0; i < LUA_HW_DEPTH; ++i) {
        c.value[0] = (char)('a' + i);
        assert(lua_hw_control_offer(&bridge, &c));
    }
    assert(!lua_hw_control_offer(&bridge, &c));
    for (unsigned i = 0; i < LUA_HW_DEPTH; ++i) assert(lua_hw_control_tick(&bridge, GEN));
    assert(!lua_hw_control_offer(&bridge, &c));
    for (unsigned i = 0; i < LUA_HW_DEPTH; ++i) {
        assert(!lua_hw_control_take(&bridge, &ack));
        assert(!ack.ok && !ack.active && ack.message[0] == (char)('a' + i));
    }
    assert(lua_hw_control_take(&bridge, &ack) == XIAOTAI_ERR_NOT_FOUND);
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_ui_close(ui));
}

static bool mount_face(lv_obj_t *root, int w, int h) { return root && w > 0 && h > 0; }
static void update_face(const xiaotai_ui_snapshot_t *now, const xiaotai_ui_snapshot_t *prev)
{
    (void)now; (void)prev;
}
static void unmount_face(void) {}

/* Mount under a cover and bind once. The same subscription must work after
 * uncovering. On fallback, retire pending input before dispatching again. */
static void switch_lifecycle(bool rescue)
{
    const ui_face_t face = {"fallback", mount_face, update_face, unmount_face};
    ui_switch_t *sw = ui_switch_create(lv_screen_active(), 320, 240, &face);
    assert(sw);
    kit_state(KIT_SETUP);
    const lua_ui_host_t host = {.font = font};
    const char source[] = "return {api=1,id='t',name='t',mount=function(ui) return ui.box{} end,"
        "hw_control=function(ui,c) if c.seq==2 then error('fault') end return {ok=false,active=true} end}";
    assert(!ui_switch_to_lua(sw, &host, source, sizeof source - 1, "cover.lua"));
    assert(ui_switch_report(sw).cover == UI_COVER_SETUP);
    lua_ui_t *ui = ui_switch_lua(sw);
    lua_hw_control_bind(&bridge, lua_ui_has_hw_control(ui) ? lua_ui_hw_control : NULL, ui);
    xiaotai_hw_ctrl_cmd_t c = {
        .generation = GEN, .slot = XIAOTAI_HW_CTRL_SLOT_K1, .action = XIAOTAI_HW_CTRL_ACTION_CLICK,
        .control = "k1", .field = "f", .value = "v", .req_id = "r"
    };
    xiaotai_hw_ctrl_ack_t ack;
    assert(lua_hw_control_offer(&bridge, &c));
    assert(lua_hw_control_tick(&bridge, GEN));
    assert(!lua_hw_control_take(&bridge, &ack) && ack.ok && !ack.active);
    kit_state(KIT_IDLE);
    ui_switch_tick(sw);
    assert(ui_switch_lua(sw) == ui && ui_switch_report(sw).cover == UI_COVER_NONE);
    c.seq = 1;
    assert(lua_hw_control_offer(&bridge, &c));
    assert(lua_hw_control_tick(&bridge, GEN));
    assert(!lua_hw_control_take(&bridge, &ack) && !ack.ok && ack.active);

    if (rescue) {
        ui_switch_rescue(sw);
    } else {
        c.seq = 2;
        assert(lua_hw_control_offer(&bridge, &c));
        assert(lua_hw_control_tick(&bridge, GEN));
        assert(!lua_hw_control_take(&bridge, &ack) && ack.ok);
    }
    c.seq = 3;
    assert(lua_hw_control_offer(&bridge, &c));
    ui_switch_tick(sw);
    assert(!ui_switch_lua(sw));
    assert(ui_switch_report(sw).reason == (rescue ? LUA_UI_ABORTED : LUA_UI_SCRIPT));
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_hw_control_tick(&bridge, GEN));
    assert(!lua_hw_control_take(&bridge, &ack) && ack.ok && !ack.active);
    assert(!lua_hw_control_offer(&bridge, &c));
    ui_switch_destroy(sw);
}

int main(void)
{
    kit_open(320, 240);
    queue_lifecycle();
    switch_lifecycle(false);
    switch_lifecycle(true);
    xiaotai_http_host_set_responder(respond, NULL, false);
    const xiaotai_cloud_service_session_options opts = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
    const xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    assert(!xiaotai_cloud_service_session_create(&opts, &session));
    assert(!xiaotai_cloud_service_session_login(session, &login, 500));
    static const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    static const xiaotai_module_t *const modules[] = {&module};
    static const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    assert(!xiaotai_framework_start(&config));
    assert(!xiaotai_run(install, &bridge));
    wait_for(&installed, 1);
    assert(!xiaotai_cloud_service_rtc_start(session, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, GEN));
    wait_for(&ready, 1);

    lua_ui_t *ui = mount_script(
        "hw_control=function(ui,c) local i=c.seq-1 "
        "local slots={'dpad_up','dpad_right','dpad_down','dpad_left','center','k1','k2','k3','k4','k5','k6','k7'} "
        "local actions={'click','hold_start','hold_ping','hold_stop'} "
        "assert(c.control==slots[i//4+1] and c.action==actions[i%4+1] and c.field=='方向' and c.value=='北') "
        "assert(c.req_id=='r'..c.seq and c.ts==1798500000000+c.seq and c.generation==23) "
        "c.req_id='other' c.control='other' c.generation=999 "
        "return {active=true,ok=false,message='已收到'} end");
    for (unsigned n = 1; n <= 48; ++n) {
        dispatch(n);
        assert(!send_one());
        wait_for(&sent, n);
        assert(send_one() == XIAOTAI_ERR_NOT_FOUND);
    }
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_ui_close(ui));
    ui = mount_script("");
    inject = 49;
    wait_for(&sent, 49);
    assert(!lua_hw_control_tick(&bridge, GEN));
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_ui_close(ui));

    ui = mount_script("hw_control=function(ui,c) if c.seq==50 then return nil end "
        "if c.seq==51 then return {ok=false,active=false,message=('中'):rep(161)} end error('oops') end");
    for (unsigned n = 50; n <= 52; ++n) {
        dispatch(n);
        assert(!send_one());
        wait_for(&sent, n);
    }
    assert(lua_ui_fault(ui, NULL) == LUA_UI_SCRIPT);
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_ui_close(ui));
    ui = mount_script("hw_control=function() return {active=true,ok=false} end");
    dispatch(53);
    assert(!xiaotai_run(install, NULL));
    wait_for(&installed, 2);
    assert(xiaotai_cloud_service_rtc_start(session, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, GEN) == XIAOTAI_ERR_BUSY);
    wait_for(&closed, 1);
    assert(send_one() == XIAOTAI_ERR_INVALID_STATE && sent == 52);
    lua_hw_control_bind(&bridge, NULL, NULL);
    assert(lua_ui_close(ui));
    assert(!xiaotai_cloud_service_session_destroy(&session));
    xiaotai_framework_reset();
    return 0;
}
