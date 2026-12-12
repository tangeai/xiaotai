#include <assert.h>
#include <string.h>

#include "xiaotai_device_core.h"

typedef struct {
    unsigned requested, connected, started, ended, notified;
    uint32_t generation;
} fixture_t;

static bool request_info(void *context, uint32_t generation, const char *peer, const char *room)
{
    fixture_t *fixture = context;
    assert(!strcmp(peer, "board-device") && room && *room);
    fixture->generation = generation;
    ++fixture->requested;
    return true;
}

static bool connect_rtc(void *context, uint32_t generation, const char *peer, const char *token)
{
    fixture_t *fixture = context;
    assert(generation == fixture->generation && !strcmp(peer, "rtc-peer") && !strcmp(token, "token"));
    ++fixture->connected;
    return true;
}

static bool start_audio(void *context, uint32_t generation)
{
    fixture_t *fixture = context;
    assert(generation == fixture->generation);
    ++fixture->started;
    return true;
}

static void close_call(void *context, uint32_t generation)
{
    fixture_t *fixture = context;
    assert(generation == fixture->generation);
    ++fixture->ended;
}

static void notify_end(void *context, const char *room, const char *reason, bool accepted)
{
    fixture_t *fixture = context;
    assert(room && *room && reason && *reason);
    assert(accepted);
    ++fixture->notified;
}

int main(void)
{
    fixture_t fixture = {0};
    const xiaotai_device_call_port_t port = {
        .context = &fixture, .request_info = request_info, .connect_rtc = connect_rtc,
        .start_audio = start_audio, .close_call = close_call, .notify_end = notify_end,
    };
    xiaotai_device_core_t core;
    xiaotai_device_core_init(&core, &port);

    xiaotai_signal_view_t offer = {.type = XIAOTAI_SIGNAL_DEVICE_CALL_INCOMING,
        .room_id = "first", .caller_id = "board-device", .call_type = "audio"};
    xiaotai_device_core_signal(&core, &offer, 0);
    assert(!xiaotai_runtime_has_incoming(&core.runtime)); /* Offline. */
    xiaotai_device_core_online(&core, true, 1);
    xiaotai_device_core_signal(&core, &offer, 2);
    assert(xiaotai_runtime_has_incoming(&core.runtime) && core.runtime.owner == XIAOTAI_OWNER_NONE);
    const uint32_t offer_generation = core.runtime.pending_generation;
    xiaotai_device_core_signal(&core, &offer, 3); /* MQTT redelivery. */
    assert(core.runtime.pending_generation == offer_generation && !fixture.notified);
    assert(!xiaotai_device_core_accept(&core, offer_generation, 4)); /* Capture and output unavailable. */
    xiaotai_device_core_audio(&core, true, false, 5);
    assert(!xiaotai_device_core_accept(&core, offer_generation, 6));
    xiaotai_device_core_audio(&core, true, true, 7);
    assert(xiaotai_device_core_accept(&core, offer_generation, 8));
    const uint32_t first = core.runtime.generation;
    assert(fixture.requested == 1 && core.runtime.state == XIAOTAI_STATE_CALL_CONNECTING);
    xiaotai_device_core_call_info(&core, first, "rtc-peer", "token", 9);
    xiaotai_device_core_call_info(&core, first, "rtc-peer", "token", 10);
    assert(fixture.connected == 1);
    xiaotai_device_core_call_event(&core, first, XIAOTAI_DEVICE_CALL_TRANSPORT_READY, 11);
    xiaotai_device_core_call_event(&core, first, XIAOTAI_DEVICE_CALL_DOWNLINK_READY, 12);
    assert(!fixture.started && core.runtime.state == XIAOTAI_STATE_CALL_CONNECTING);
    xiaotai_device_core_call_event(&core, first, XIAOTAI_DEVICE_CALL_UPLINK_READY, 13);
    assert(fixture.started == 1 && core.runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    xiaotai_device_core_hangup(&core, first, 14);
    assert(fixture.ended == 1 && core.runtime.state == XIAOTAI_STATE_CALL_ENDING);
    xiaotai_device_core_call_event(&core, first, XIAOTAI_DEVICE_CALL_CLOSED, 15);
    assert(core.runtime.owner == XIAOTAI_OWNER_NONE);

    offer.room_id = "second";
    xiaotai_device_core_signal(&core, &offer, 16);
    assert(!xiaotai_device_core_accept(&core, offer_generation, 17));
    assert(xiaotai_device_core_accept(&core, core.runtime.pending_generation, 18));
    const uint32_t second = core.runtime.generation;
    assert(second != first && fixture.requested == 2);
    xiaotai_device_core_call_event(&core, first, XIAOTAI_DEVICE_CALL_CLOSED, 19);
    xiaotai_device_core_call_info(&core, first, "rtc-peer", "token", 20);
    assert(fixture.connected == 1 && core.runtime.state == XIAOTAI_STATE_CALL_CONNECTING);
    xiaotai_device_core_call_info(&core, second, "rtc-peer", "token", 21);
    xiaotai_device_core_call_event(&core, second, XIAOTAI_DEVICE_CALL_UPLINK_READY, 22);
    xiaotai_device_core_call_event(&core, second, XIAOTAI_DEVICE_CALL_DOWNLINK_READY, 23);
    assert(fixture.started == 1);
    xiaotai_device_core_call_event(&core, second, XIAOTAI_DEVICE_CALL_TRANSPORT_READY, 24);
    assert(fixture.started == 2 && core.runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    xiaotai_device_core_audio(&core, true, false, 25);
    assert(fixture.ended == 2 && core.runtime.state == XIAOTAI_STATE_CALL_ENDING);
    xiaotai_device_core_tick(&core, 10000); /* Close callback lost. */
    assert(core.runtime.owner == XIAOTAI_OWNER_NONE && fixture.ended == 2);

    xiaotai_device_core_audio(&core, true, true, 10001);
    assert(xiaotai_device_core_dial(&core, false, "board-device", 10002));
    fixture.generation = core.runtime.generation;
    assert(!xiaotai_device_core_dial(&core, true, "wx", 10003));
    assert(!xiaotai_device_core_dial_result(&core, first, "stale", 10004));
    assert(xiaotai_device_core_dial_result(&core, fixture.generation, "third", 10005));
    assert(core.call.device.outbound && core.rtc_requested);
    xiaotai_device_core_call_event(&core, fixture.generation, XIAOTAI_DEVICE_CALL_CLOSED, 10006);
    assert(xiaotai_device_core_dial(&core, true, "wx", 10007));
    fixture.generation = core.runtime.generation;
    assert(xiaotai_device_core_dial_result(&core, fixture.generation, "wx-call", 10008));
    xiaotai_signal_view_t wx = {.type = XIAOTAI_SIGNAL_VOIP_CALL_INCOMING,
        .peer_id = "rtc-peer", .token = "token", .wx_room_id = "wx-room",
        .wx_call_id = "wrong", .wx_user_openid = "wx", .wx_from = "self"};
    assert(!xiaotai_device_core_voip(&core, "self", &wx, 10009));
    assert(!core.rtc_requested);
    wx.wx_call_id = "wx-call";
    assert(xiaotai_device_core_voip(&core, "self", &wx, 10010));
    assert(core.rtc_requested && fixture.connected == 3);
    assert(!xiaotai_device_core_voip(&core, "self", &wx, 10011));
    xiaotai_device_core_call_event(&core, fixture.generation, XIAOTAI_DEVICE_CALL_CLOSED, 10012);
    assert(!xiaotai_device_core_voip(&core, "self", &wx, 10013));
    wx.wx_call_id = "late-self";
    assert(!xiaotai_device_core_voip(&core, "self", &wx, 10014));
    assert(!xiaotai_runtime_has_incoming(&core.runtime));
    wx.wx_from = "user";
    wx.wx_call_id = "incoming";
    assert(xiaotai_device_core_voip(&core, "self", &wx, 10014));
    assert(core.runtime.pending_incoming == XIAOTAI_OWNER_WECHAT_VOIP);
    fixture.generation++;
    assert(xiaotai_device_core_accept(&core, core.runtime.pending_generation, 10015));
    assert(fixture.connected == 4 && fixture.requested == 2);

    xiaotai_signal_view_t ended = {.type = XIAOTAI_SIGNAL_CALL_ENDED, .wx_room_id = "another"};
    xiaotai_device_core_signal(&core, &ended, 10016);
    assert(core.runtime.state == XIAOTAI_STATE_CALL_CONNECTING);
    ended.wx_room_id = "wx-room";
    xiaotai_device_core_signal(&core, &ended, 10017);
    assert(core.runtime.state == XIAOTAI_STATE_CALL_ENDING);
    xiaotai_device_core_call_event(&core, fixture.generation, XIAOTAI_DEVICE_CALL_CLOSED, 10018);
    assert(xiaotai_device_core_dial(&core, true, "wx", 10020));
    fixture.generation = core.runtime.generation;
    assert(xiaotai_device_core_dial_result(&core, fixture.generation, "cancelled", 10021));
    xiaotai_device_core_hangup(&core, fixture.generation, 10022);
    xiaotai_device_core_call_event(&core, fixture.generation, XIAOTAI_DEVICE_CALL_CLOSED, 10023);
    wx.wx_call_id = "cancelled";
    wx.wx_from = "";
    assert(!xiaotai_device_core_voip(&core, "self", &wx, 10024));
    assert(xiaotai_device_core_dial(&core, true, "wx", 10025));
    fixture.generation = core.runtime.generation;
    assert(xiaotai_device_core_dial_result(&core, fixture.generation, "timed-out", 10026));
    xiaotai_device_core_tick(&core, 50000);
    xiaotai_device_core_tick(&core, 53000);
    wx.wx_call_id = "timed-out";
    assert(!xiaotai_device_core_voip(&core, "self", &wx, 53001));
    assert(xiaotai_runtime_home_allowed(&core.runtime));

    assert(xiaotai_device_core_dial(&core, true, "wx", 53002));
    fixture.generation = core.runtime.generation;
    wx.wx_call_id = "early-whip";
    wx.wx_from = "self";
    assert(xiaotai_device_core_voip(&core, "self", &wx, 53003));
    const unsigned notifications = fixture.notified;
    xiaotai_device_core_hangup(&core, fixture.generation, 53004);
    assert(fixture.notified == notifications + 1);
}
