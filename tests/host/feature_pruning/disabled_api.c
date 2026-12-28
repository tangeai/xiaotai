// SPDX-License-Identifier: MIT
#include "xiaotai/api.h"
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai_http_host.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(XIAOTAI_ERR_NOT_SUPPORTED == 0x106, "disabled API ABI");
#define DISABLED(expr) assert((expr) == XIAOTAI_ERR_NOT_SUPPORTED)
typedef xiaotai_cloud_service_session Session;
extern bool allow_setup;
static unsigned requests;

bool __wrap_xiaotai_clock_synced(void) { return true; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1800000000000LL; }

xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    (void)fn;
    (void)ctx;
    abort();
}

static void respond(void *ctx, const xiaotai_http_host_request_t *req, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    ++requests;
    const char *body = "{\"code\":200,\"data\":{\"room_id\":\"abc\",\"assignment_version\":1,"
                       "\"peer_id\":\"bot\",\"token\":\"access\",\"role_id\":\"role\"}}";
    if (strstr(req->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\",\"ai-srv\":\"http://ai.test\"}";
    else if (strstr(req->url, XIAOTAI_API_PATH_TOKEN))
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    else if (strstr(req->url, XIAOTAI_API_PATH_CONTACTS))
        body = "{\"code\":200,\"data\":{\"contacts\":[{\"type\":\"voip\",\"device_id\":\"wx\"},"
               "{\"type\":\"device\",\"device_id\":\"dev\"}]}}";
    reply->body = (const uint8_t *)body;
    reply->body_size = strlen(body);
}

static void check_ai(Session *s)
{
    const unsigned before = requests;
    xiaotai_cloud_service_access access = {.heartbeat_s = 42};
    char role[32] = "old";
    xiaotai_cloud_ai_packet packet = {.size = 1};
    if (EXPECT_AI_TALK) {
        assert(!xiaotai_cloud_service_ai_access(s, &access));
        assert(!xiaotai_cloud_service_ai_role_id(s, access.ref, role, sizeof role) && !strcmp(role, "role"));
        assert(!xiaotai_cloud_ai_submit(&packet) && packet.size && xiaotai_cloud_ai_is_command(packet.word));
    } else {
        DISABLED(xiaotai_cloud_service_ai_access(s, &access));
        assert(!access.heartbeat_s);
        DISABLED(xiaotai_cloud_service_ai_role_id(s, access.ref, role, sizeof role));
        assert(!role[0]);
        const char text[] = "{\"method\":\"round_start\"}";
        xiaotai_cloud_ai_scratch_t scratch;
        xiaotai_cloud_ai_message msg = {.kind = XIAOTAI_CLOUD_AI_END};
        DISABLED(xiaotai_cloud_ai_read(text, sizeof text - 1, "1", 0, &scratch, &msg, &packet));
        assert(!msg.kind && !packet.size && !xiaotai_cloud_ai_is_command(0x2100));
        DISABLED(xiaotai_cloud_ai_start("1", "dev", "role", 0, &packet));
        DISABLED(xiaotai_cloud_ai_submit(&packet));
        DISABLED(xiaotai_cloud_ai_end(&packet));
        msg = (xiaotai_cloud_ai_message){.kind = XIAOTAI_CLOUD_AI_METHOD,
            .u.method = {.reply_required = true, .id_kind = XIAOTAI_CLOUD_AI_ID_INT, .id_int = 1}};
        DISABLED(xiaotai_cloud_ai_tool_reply(&msg, true, 0, "ok", "ok", XIAOTAI_CLOUD_AI_CHANNEL_AUTO,
                                             NULL, NULL, &packet));
        assert(!packet.size);
    }
    assert(requests == before + EXPECT_AI_TALK);
}

static void check_room(Session *s)
{
    const unsigned before = requests;
    xiaotai_cloud_service_room room = {.assigned = true};
    if (EXPECT_ROOM) {
        assert(!xiaotai_cloud_service_room_assignment(s, &room) && room.assigned && !strcmp(room.id, "abc"));
    } else {
        const xiaotai_cloud_service_link link = {
            .room = {.id = "abc", .code = "123456", .version = 1, .assigned = true}, .session_id = "session",
        };
        xiaotai_cloud_service_access access = {.heartbeat_s = 42};
        xiaotai_cloud_service_room_member member = {.revision = 1};
        DISABLED(xiaotai_cloud_service_room_assignment(s, &room));
        DISABLED(xiaotai_cloud_service_room_join(s, "123456", "1234"));
        DISABLED(xiaotai_cloud_service_room_create(s, "1234"));
        DISABLED(xiaotai_cloud_service_room_connect(s, &link, &access));
        DISABLED(xiaotai_cloud_service_room_presence(s, &link, XIAOTAI_CLOUD_SERVICE_JOINED));
        DISABLED(xiaotai_cloud_service_room_leave(s, &link.room));
        DISABLED(xiaotai_cloud_service_room_rtc_join(s, 1));
        DISABLED(xiaotai_cloud_service_room_rtc_mic(s, 1, true));
        DISABLED(xiaotai_cloud_service_room_rtc_leave(s, 1));
        DISABLED(xiaotai_cloud_service_room_member_read(s, 1, 1, 0, &member));
        const xiaotai_cloud_service_rtc_request join = {
            .generation = 1, .action = XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM, .request_id = 1,
        };
        DISABLED(xiaotai_cloud_service_rtc_send(s, &join));
        assert(!room.assigned && !access.heartbeat_s && !member.revision);
    }
    assert(requests == before + EXPECT_ROOM);
}

static void check_calls(Session *s)
{
    unsigned expected = requests;
    char id[64] = "old";
    /* The service shares the device endpoint for audio and video products.
     * The UI independently gates the audio action on CALL. */
    if (EXPECT_CALL || EXPECT_VIDEO_CALL) {
        assert(!xiaotai_cloud_service_call_request(s, "peer", false, id, sizeof id) && !strcmp(id, "abc"));
        ++expected;
    } else {
        xiaotai_cloud_service_access access = {.heartbeat_s = 42};
        DISABLED(xiaotai_cloud_service_call_request(s, "peer", false, id, sizeof id));
        DISABLED(xiaotai_cloud_service_call_info(s, "peer", "abc", &access));
        DISABLED(xiaotai_cloud_service_call_reject(s, "abc"));
        DISABLED(xiaotai_cloud_service_call_cancel(s, "abc"));
        DISABLED(xiaotai_cloud_service_call_hangup(s, "abc"));
        const xiaotai_cloud_service_rtc_request confirm = {
            .generation = 1, .action = XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL, .room_id = "abc",
        };
        DISABLED(xiaotai_cloud_service_rtc_send(s, &confirm));
        assert(!id[0] && !access.heartbeat_s);
    }
    assert(requests == expected);
    id[0] = 'x';
    if (EXPECT_VIDEO_CALL) {
        assert(!xiaotai_cloud_service_call_request(s, "peer", true, id, sizeof id) && !strcmp(id, "abc"));
        ++expected;
    } else {
        DISABLED(xiaotai_cloud_service_call_request(s, "peer", true, id, sizeof id));
        assert(!id[0]);
    }
    const int result = EXPECT_VIDEO_CALL || EXPECT_LIVE_VIEW ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_NOT_SUPPORTED;
    assert(xiaotai_cloud_service_rtc_subscribe_video(s, 1, 1, true) == result);
    assert(xiaotai_cloud_service_rtc_request_key(s, 1, 1) == result);
    if (!EXPECT_WECHAT || !EXPECT_VIDEO_CALL) {
        const xiaotai_cloud_service_rtc_request pull = {
            .generation = 1, .action = XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO,
        };
        DISABLED(xiaotai_cloud_service_rtc_send(s, &pull));
    }
    assert(requests == expected);
}

static void check_contacts(Session *s)
{
    const unsigned before = requests;
    const bool book = EXPECT_CALL || EXPECT_VIDEO_CALL || EXPECT_WECHAT;
    xiaotai_cloud_service_contact contacts[2] = {{.id = "old"}};
    xiaotai_cloud_service_contact_stats stats = {.count = 2};
    if (book) {
        assert(!xiaotai_cloud_service_contacts(s, contacts, 2, &stats));
        assert(stats.devices == 1 && stats.wechat == EXPECT_WECHAT);
    } else {
        DISABLED(xiaotai_cloud_service_contacts(s, contacts, 2, &stats));
        assert(!stats.count && !contacts[0].id[0]);
    }
    xiaotai_cloud_service_wechat_entry entry = {.name = "old"};
    const xiaotai_cloud_service_voip_contact peer = {.wx_user_openid = "wx"};
    if (EXPECT_WECHAT) {
        assert(!xiaotai_cloud_service_wechat_contact_get(s, 0, &entry) && entry.ref.opaque[0]);
        if (!EXPECT_VIDEO_CALL) {
            DISABLED(xiaotai_cloud_service_voip_call(s, &peer, XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY, 1));
            DISABLED(xiaotai_cloud_service_voip_call_by_ref(s, entry.ref, XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY, 1));
        }
    } else {
        const xiaotai_cloud_service_reject_request reject = {
            .invitation = {{1, 1}}, .reason = XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED,
        };
        const xiaotai_cloud_service_wechat_ref ref = {{1, 1}};
        xiaotai_cloud_service_access access = {.heartbeat_s = 42};
        DISABLED(xiaotai_cloud_service_wechat_contact_get(s, 0, &entry));
        DISABLED(xiaotai_cloud_service_voip_call(s, &peer, 0, 1));
        DISABLED(xiaotai_cloud_service_voip_call_by_ref(s, ref, 0, 1));
        DISABLED(xiaotai_cloud_service_voip_access(s, reject.invitation, &access));
        DISABLED(xiaotai_cloud_service_voip_cancel(s, 1));
        DISABLED(xiaotai_cloud_service_voip_reject(s, reject.invitation, reject.reason));
        DISABLED(xiaotai_cloud_service_reject_invitation(s, &reject));
        assert(!entry.name[0] && !access.heartbeat_s);
    }
    assert(requests == before + book);
}

int main(void)
{
    xiaotai_http_host_set_responder(respond, NULL, false);
    const xiaotai_cloud_service_session_options opts = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000,
    };
    const xiaotai_cloud_service_login_fields login = {.identity = {"fixture", "test"}, .fingerprint = "fixture"};
    Session *s = NULL;
    allow_setup = true;
    assert(!xiaotai_cloud_service_session_create(&opts, &s));
    assert(!xiaotai_cloud_service_session_login(s, &login, 500));
    allow_setup = false;
    check_calls(s);
    check_ai(s);
    check_room(s);
    check_contacts(s);
    assert(!xiaotai_cloud_service_session_destroy(&s) && !s);
    return 0;
}
