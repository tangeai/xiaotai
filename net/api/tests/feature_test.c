// SPDX-License-Identifier: MIT
#include "xiaotai/api.h"
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/cloud_contacts.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai_http_host.h"
#include <assert.h>
#include <string.h>
#if WECHAT_RTC_REPLAY
#include "cloud_rtc_run.h"
#endif

_Static_assert(XIAOTAI_ERR_NOT_SUPPORTED == 0x106, "disabled feature ABI");
#define DISABLED(expr) assert((expr) == XIAOTAI_ERR_NOT_SUPPORTED)
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name
typedef xiaotai_cloud_service_session Session;

static unsigned requests;
static const char contacts[] = "{\"code\":200,\"data\":{\"contacts\":["
    "{\"type\":\"voip\",\"device_id\":\"wx\"},{\"type\":\"device\",\"device_id\":\"dev\"}]}}";

bool __wrap_xiaotai_clock_synced(void) { return true; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1800000000000LL; }

#if WECHAT_RTC_REPLAY
static unsigned confirmations, commands;
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)args;
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL)) {
        const xiaotai_cloud_service_rtc_signal *signal = data;
        assert(size == sizeof *signal && signal->kind == RTC(CALL_CONFIRMED));
        assert(signal->generation == 42 && !signal->result && !signal->room_id[0]);
        ++confirmations;
    } else if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND)) {
        ++commands;
    }
    return XIAOTAI_OK;
}

static void check_wechat_confirmation(Session *s)
{
    /* Replay the owner's connected callback. WeChat sends no room JSON. */
    RunData data = {0};
    Run run = {.session = s, .data = &data, .generation = 42, .mode = RTC(DIAL), .phase = CONNECTED, .conn = 7};
    xiaotai_critical_init(&run.lock);
    cloud_rtc_notify(&run, 7, false, 0, 0x2000, NULL, 0);
    assert(commands == 1 && !confirmations);
    run.invitation = 1;
    cloud_rtc_notify(&run, 7, false, 0, 0x2000, NULL, 0);
    assert(commands == 2 && confirmations == 1);
}
#endif

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    ++requests;
    const char *body = "{\"code\":200,\"data\":{\"room_id\":\"abc\",\"assignment_version\":1,"
                       "\"peer_id\":\"bot\",\"token\":\"access\",\"role_id\":\"role\"}}";
    if (strstr(q->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\",\"ai-srv\":\"http://ai.test\"}";
    else if (strstr(q->url, XIAOTAI_API_PATH_TOKEN))
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    else if (strstr(q->url, XIAOTAI_API_PATH_CONTACTS))
        body = contacts;
    reply->body = (const uint8_t *)body;
    reply->body_size = strlen(body);
}

static void check_ai(Session *s)
{
    xiaotai_cloud_service_access access = {.heartbeat_s = 42};
    xiaotai_cloud_ai_packet packet = {.size = 1};
    xiaotai_cloud_ai_message msg = {.kind = XIAOTAI_CLOUD_AI_END};
    xiaotai_cloud_ai_scratch_t scratch;
    char role[16] = "old";
    unsigned before = requests;
#if XIAOTAI_FEATURE_AI_TALK
    assert(!xiaotai_cloud_service_ai_access(s, &access) && requests == before + 1);
    assert(!xiaotai_cloud_service_ai_role_id(s, access.ref, role, sizeof role) && !strcmp(role, "role"));
    assert(!xiaotai_cloud_ai_submit(&packet) && packet.size && xiaotai_cloud_ai_is_command(packet.word));
    const char tool[] = "{\"method\":\"call_wechat\",\"params\":{\"target\":\"alice\"}}";
    assert(!xiaotai_cloud_ai_read(tool, sizeof tool - 1, NULL, 0, &scratch, &msg, NULL));
    assert((msg.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT) == XIAOTAI_FEATURE_WECHAT);
    msg = (xiaotai_cloud_ai_message){.kind = XIAOTAI_CLOUD_AI_METHOD,
        .u.method = {.reply_required = true, .id_kind = XIAOTAI_CLOUD_AI_ID_INT, .id_int = 1}};
    const xiaotai_cloud_ai_channel channels[] = {XIAOTAI_CLOUD_AI_CHANNEL_DEVICE, XIAOTAI_CLOUD_AI_CHANNEL_WECHAT};
    const bool enabled[] = {XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL, XIAOTAI_FEATURE_WECHAT};
    for (unsigned i = 0; i < 2; ++i) {
        memset(&packet, 0xa5, sizeof packet);
        xiaotai_err_t e = xiaotai_cloud_ai_tool_reply(&msg, true, 0, "ok", "ok", channels[i], NULL, NULL, &packet);
        if (enabled[i]) {
            assert(!e && packet.size);
        } else {
            DISABLED(e);
            static const unsigned char cleared[sizeof packet] = {0};
            assert(!memcmp(&packet, cleared, sizeof packet));
            DISABLED(xiaotai_cloud_ai_tool_reply(&msg, true, 0, "ok", "ok", channels[i], NULL, NULL, NULL));
        }
    }
#else
    DISABLED(xiaotai_cloud_service_ai_access(s, NULL));
    DISABLED(xiaotai_cloud_service_ai_role_id(s, access.ref, NULL, 0));
    DISABLED(xiaotai_cloud_ai_tool_reply(NULL, false, 0, NULL, NULL, 0, NULL, NULL, NULL));
    DISABLED(xiaotai_cloud_service_ai_access(s, &access));
    assert(!access.heartbeat_s && !access.ref.opaque[0]);
    DISABLED(xiaotai_cloud_service_ai_role_id(s, access.ref, role, 0));
    assert(!strcmp(role, "old"));
    DISABLED(xiaotai_cloud_service_ai_role_id(s, access.ref, role, sizeof role));
    assert(!role[0]);
    DISABLED(xiaotai_cloud_ai_read("{}", 2, NULL, 0, &scratch, &msg, &packet));
    assert(!msg.kind && !packet.size && !xiaotai_cloud_ai_is_command(0x2100));
    DISABLED(xiaotai_cloud_ai_start("r", "d", NULL, 0, &packet));
    DISABLED(xiaotai_cloud_ai_submit(&packet));
    DISABLED(xiaotai_cloud_ai_end(NULL));
    DISABLED(xiaotai_cloud_ai_tool_reply(&msg, false, 0, NULL, NULL, 0, NULL, NULL, &packet));
    xiaotai_api_ai_t token = {.peer = "old"};
    DISABLED(xiaotai_api_ai_token(NULL, NULL, NULL, &token, NULL));
    assert(!token.peer[0] && before == requests);
#endif
}

static void check_room(Session *s)
{
    unsigned before = requests;
    xiaotai_cloud_service_room room = {.assigned = true};
#if XIAOTAI_FEATURE_ROOM
    assert(!xiaotai_cloud_service_room_assignment(s, &room) && room.assigned && !strcmp(room.id, "abc"));
    assert(requests == before + 1);
#else
    xiaotai_cloud_service_access access = {.heartbeat_s = 42};
    xiaotai_cloud_service_room_member member = {.revision = 1};
    DISABLED(xiaotai_cloud_service_room_assignment(s, NULL));
    DISABLED(xiaotai_cloud_service_room_connect(s, NULL, NULL));
    DISABLED(xiaotai_cloud_service_room_member_read(s, 1, 0, 0, NULL));
    DISABLED(xiaotai_cloud_service_room_assignment(s, &room));
    DISABLED(xiaotai_cloud_service_room_create(s, "1234"));
    DISABLED(xiaotai_cloud_service_room_join(s, "123456", "1234"));
    DISABLED(xiaotai_cloud_service_room_connect(s, NULL, &access));
    DISABLED(xiaotai_cloud_service_room_presence(s, NULL, XIAOTAI_CLOUD_SERVICE_JOINED));
    DISABLED(xiaotai_cloud_service_room_leave(s, &room));
    DISABLED(xiaotai_cloud_service_room_rtc_join(s, 1));
    DISABLED(xiaotai_cloud_service_room_rtc_mic(s, 1, true));
    DISABLED(xiaotai_cloud_service_room_rtc_leave(s, 1));
    DISABLED(xiaotai_cloud_service_room_member_read(s, 1, 0, 0, &member));
    xiaotai_cloud_service_rtc_request action = {.generation = 1, .action = RTC(JOIN_ROOM), .request_id = 1};
    DISABLED(xiaotai_cloud_service_rtc_send(s, &action));
    assert(!room.assigned && !access.heartbeat_s && !member.revision && requests == before);
#endif
}

static void check_calls(Session *s)
{
    char id[64] = "old";
    unsigned before = requests;
#if XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL
    assert(!xiaotai_cloud_service_call_request(s, "peer", false, id, sizeof id) && !strcmp(id, "abc"));
    ++before;
    assert(requests == before);
#else
    xiaotai_cloud_service_access access = {.heartbeat_s = 42};
    DISABLED(xiaotai_cloud_service_call_request(s, "peer", false, id, sizeof id));
    DISABLED(xiaotai_cloud_service_call_request(s, "peer", false, NULL, 0));
    DISABLED(xiaotai_cloud_service_call_info(s, "peer", "abc", NULL));
    DISABLED(xiaotai_cloud_service_call_info(s, "peer", "abc", &access));
    DISABLED(xiaotai_cloud_service_call_reject(s, "abc"));
    DISABLED(xiaotai_cloud_service_call_cancel(s, "abc"));
    DISABLED(xiaotai_cloud_service_call_hangup(s, "abc"));
    xiaotai_cloud_service_rtc_request action = {.generation = 1, .action = RTC(CONFIRM_CALL), .room_id = "abc"};
    DISABLED(xiaotai_cloud_service_rtc_send(s, &action));
    assert(!id[0] && !access.heartbeat_s && before == requests);
#endif
#if XIAOTAI_FEATURE_VIDEO_CALL
    assert(!xiaotai_cloud_service_call_request(s, "peer", true, id, sizeof id) && !strcmp(id, "abc"));
    assert(requests == before + 1);
#else
    id[0] = 'x';
    DISABLED(xiaotai_cloud_service_call_request(s, "peer", true, NULL, 0));
    DISABLED(xiaotai_cloud_service_call_request(s, "peer", true, id, 0));
    assert(id[0] == 'x');
    DISABLED(xiaotai_cloud_service_call_request(s, "peer", true, id, sizeof id));
    assert(!id[0] && before == requests);
#endif
#if !XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_VIDEO_CALL
    xiaotai_cloud_service_rtc_request pull = {.generation = 1, .action = RTC(PULL_VIDEO)};
    DISABLED(xiaotai_cloud_service_rtc_send(s, &pull));
#endif
    const int expected = XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_LIVE_VIEW
        ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_NOT_SUPPORTED;
    assert(xiaotai_cloud_service_rtc_subscribe_video(s, 1, 1, true) == expected);
    assert(xiaotai_cloud_service_rtc_request_key(s, 1, 1) == expected);
    assert(xiaotai_cloud_service_rtc_subscribe_audio(s, 1, 1, true) == XIAOTAI_ERR_INVALID_STATE);
}

static void check_contacts(Session *s)
{
    xiaotai_cloud_service_contact book[2];
    xiaotai_cloud_contacts decoded;
    assert(!xiaotai_cloud_contacts_decode(contacts, sizeof contacts - 1, book, 2, &decoded));
    assert(decoded.devices == 1 && decoded.wechat == XIAOTAI_FEATURE_WECHAT);
    assert(decoded.skipped == !XIAOTAI_FEATURE_WECHAT && !strcmp(book[decoded.count - 1].id, "dev"));
    xiaotai_cloud_service_contact_stats stats = {.count = 2};
    unsigned before = requests;
#if XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_WECHAT
    assert(!xiaotai_cloud_service_contacts(s, book, 2, &stats));
    ++before;
    assert(stats.devices == 1 && stats.wechat == XIAOTAI_FEATURE_WECHAT && requests == before);
#else
    DISABLED(xiaotai_cloud_service_contacts(s, book, 2, &stats));
    assert(!stats.count && !book[0].id[0]);
    DISABLED(xiaotai_cloud_service_contacts(s, NULL, 0, NULL));
    book[0].id[0] = 'x';
    DISABLED(xiaotai_cloud_service_contacts(s, book, 0, NULL));
    assert(book[0].id[0] == 'x');
    size_t size = 1;
    DISABLED(xiaotai_api_contacts(NULL, NULL, NULL, &size, NULL));
    assert(!size);
#endif
    xiaotai_cloud_service_wechat_entry entry = {.name = "old"};
#if XIAOTAI_FEATURE_WECHAT
    assert(!xiaotai_cloud_service_wechat_contact_get(s, 0, &entry) && entry.ref.opaque[0]);
#if !XIAOTAI_FEATURE_VIDEO_CALL
    const xiaotai_cloud_service_voip_contact peer = {.wx_user_openid = "wx"};
    for (uint8_t dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY; dir <= XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY; ++dir) {
        DISABLED(xiaotai_cloud_service_voip_call(s, &peer, dir, 1));
        DISABLED(xiaotai_cloud_service_voip_call_by_ref(s, entry.ref, dir, 1));
    }
    assert(xiaotai_cloud_service_voip_call(s, NULL, 1, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_voip_call_by_ref(s, entry.ref, 1, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_voip_call(s, &peer, 0, 1) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_service_voip_call_by_ref(s, entry.ref, 0, 1) == XIAOTAI_ERR_INVALID_STATE);
#endif
#else
    xiaotai_cloud_service_voip_ref ref = {{1, 1}};
    xiaotai_cloud_service_access access = {.heartbeat_s = 42};
    DISABLED(xiaotai_cloud_service_wechat_contact_get(s, 0, &entry));
    DISABLED(xiaotai_cloud_service_wechat_contact_get(s, 0, NULL));
    DISABLED(xiaotai_cloud_service_voip_access(s, ref, NULL));
    DISABLED(xiaotai_cloud_service_voip_call_by_ref(s, entry.ref, 0, 1));
    DISABLED(xiaotai_cloud_service_voip_call(s, NULL, 0, 1));
    DISABLED(xiaotai_cloud_service_voip_reject(s, ref, 0));
    DISABLED(xiaotai_cloud_service_voip_access(s, ref, &access));
    DISABLED(xiaotai_cloud_service_voip_cancel(s, 1));
    DISABLED(xiaotai_cloud_service_reject_invitation(s, NULL));
    assert(!entry.name[0] && !access.heartbeat_s);
#endif
    assert(requests == before);
}

int main(void)
{
    xiaotai_http_host_set_responder(respond, NULL, false);
    Session *s = NULL;
    const xiaotai_cloud_service_session_options opts = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
    const xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    assert(!xiaotai_cloud_service_session_create(&opts, &s));
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    const xiaotai_cloud_service_profile_fields profile = {.version = "3.0.0", .chip = "model", .board = "board"};
    xiaotai_cloud_service_selftest_result diagnostic;
    assert(!xiaotai_cloud_service_selftest(s, NULL, &profile, &diagnostic));
    assert(diagnostic.logged_in && diagnostic.granted && diagnostic.profiled);
#if XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_WECHAT
    assert(diagnostic.faults_safe == 16 && diagnostic.devices == 2 && diagnostic.wechat == 2 * XIAOTAI_FEATURE_WECHAT);
#else
    assert(diagnostic.faults_safe == 8 && !diagnostic.contacts);
#endif
    check_calls(s);
    check_ai(s);
    check_room(s);
#if WECHAT_RTC_REPLAY
    check_wechat_confirmation(s);
#endif
    check_contacts(s);
    assert(!xiaotai_cloud_service_session_destroy(&s) && !s);
    return 0;
}
