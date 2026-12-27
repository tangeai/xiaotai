// SPDX-License-Identifier: MIT
/* The signalling chain both ways over the host port's in-process MQTT broker
 * (xiaotai_mqtt_host.h): the broker's messages on the frame topic reach
 * presence (net/signaling), the bridge hands them to the desk, the protocol
 * layer parses them and they drive the call module (an incoming call from a
 * device contact and from a WeChat contact named through core/contacts,
 * accept, reject, hangup) and the AI chat (subtitles and emotions); what the
 * device did (accept, reject, hangup) and its profile (each time it comes
 * online, with the configured version and hardware revision) come back as
 * frames on the reply topic. Refused: a frame the protocol layer does not
 * take, a message longer than a frame, a profile with no real version. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/contacts.h"
#include "xiaotai/desk.h"
#include "xiaotai/intercom.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/port/os.h"
#include "xiaotai/presence.h"
#include "xiaotai/cloud_protocol.h"
#include "xiaotai/cloud_contacts.h"
#include "xiaotai_mqtt_host.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

#define STATUS "dev/bridge/status"
#define FRAME "dev/bridge/frame"
#define REPLY "dev/bridge/reply"

static xiaotai_signal_t s_sync;
static xiaotai_presence_t *s_presence;
static char s_said[64][160];
static size_t s_said_count;

static void say(const char *text, void *ctx)
{
    (void)ctx;
    printf("  [desk] %s\n", text);
    if (s_said_count < sizeof s_said / sizeof s_said[0]) snprintf(s_said[s_said_count++], sizeof s_said[0], "%s", text);
}

static bool said(const char *text)
{
    for (size_t i = 0; i < s_said_count; ++i)
        if (strstr(s_said[i], text)) return true;
    return false;
}

static xiaotai_err_t publish(const char *json, size_t length, void *ctx)
{
    return xiaotai_presence_publish(ctx, json, length);
}

static void give(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_sync);
}

/* The client task, the business task and the client task again (what the
 * business task published) have handled everything so far. */
static void drain(void)
{
    xiaotai_mqtt_t *client = xiaotai_presence_client(s_presence);
    for (int i = 0; i < 3; ++i) {
        CHECK(xiaotai_mqtt_host_flush(client, 3000) == XIAOTAI_OK);
        CHECK(xiaotai_run(give, NULL) == XIAOTAI_OK);
        CHECK(xiaotai_signal_take(&s_sync, 3000));
    }
}

static void broker_says(const char *json)
{
    CHECK(xiaotai_mqtt_host_message(xiaotai_presence_client(s_presence), FRAME, json, strlen(json), 1, 9, false,
                                    false, NULL, 0) == XIAOTAI_OK);
    drain();
}

/* The next publication on the reply topic, parsed. */
static void next_reply(xiaotai_cloud_protocol_frame *frame, char *json, size_t capacity)
{
    xiaotai_mqtt_host_publication_t publication;
    char topic[64];
    /* Under load (the sanitized pass runs tests in parallel) the hop from the
     * business task back to the client task can trail one drain. */
    for (int attempts = 0;;) {
        if (xiaotai_mqtt_host_take(xiaotai_presence_client(s_presence), &publication, topic, sizeof topic, json,
                                   capacity - 1U) != XIAOTAI_OK) {
            CHECK(++attempts < 50);
            drain();
            continue;
        }
        json[publication.size] = '\0';
        if (!strcmp(topic, REPLY)) break; /* the status topic's online records are not ours */
    }
    CHECK(publication.qos == 1);
    printf("  [reply] %s\n", json);
    CHECK(xiaotai_cloud_protocol_parse(json, publication.size, frame) == XIAOTAI_OK);
}

static void no_reply(void)
{
    xiaotai_mqtt_host_publication_t publication;
    char topic[64], json[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX + 1U];
    while (xiaotai_mqtt_host_take(xiaotai_presence_client(s_presence), &publication, topic, sizeof topic, json,
                                  sizeof json) == XIAOTAI_OK)
        CHECK(strcmp(topic, REPLY) != 0);
}

static void expect_profile(void)
{
    xiaotai_cloud_protocol_frame frame;
    char json[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX + 1U];
    next_reply(&frame, json, sizeof json);
    const xiaotai_cloud_protocol_profile *p = &frame.u.profile;
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_DEVICE_PROFILE);
    CHECK(!strcmp(p->firmware_version, "3.0.0") && p->has_build && p->build_number == XIAOTAI_CLOUD_PROTOCOL_BUILD_DEV);
    CHECK(!strcmp(p->chip_model, "host") && !strcmp(p->board_model, "bridge-test-v3") && !strcmp(p->hw_rev, "v3"));
    CHECK(!strcmp(p->firmware_family, "xiaotai"));
}

static void expect_call_reply(xiaotai_cloud_protocol_kind kind, uint32_t session, const char *reason)
{
    xiaotai_cloud_protocol_frame frame;
    char json[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX + 1U];
    next_reply(&frame, json, sizeof json);
    CHECK(frame.kind == kind && frame.u.call.session == session && !strcmp(frame.u.call.reason, reason));
}

static xiaotai_call_status_t call_now(void)
{
    xiaotai_call_status_t status;
    xiaotai_call_status(&status);
    return status;
}

static void configurations(void)
{
    char json[8];
    CHECK(xiaotai_bridge_profile(json, sizeof json, NULL) == XIAOTAI_ERR_INVALID_STATE && !json[0]);
    xiaotai_bridge_config_t config = {.send = publish, .version = "host", .chip = "host", .board = "b"};
    CHECK(xiaotai_bridge_configure(&config) == XIAOTAI_ERR_INVALID_ARG); /* not a version */
    config.version = "3.0.0-dev";
    config.board = "";
    CHECK(xiaotai_bridge_configure(&config) == XIAOTAI_ERR_INVALID_ARG);
    config.board = "b";
    config.send = NULL;
    CHECK(xiaotai_bridge_configure(&config) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_bridge_configure(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_bridge_profile(json, sizeof json, NULL) == XIAOTAI_ERR_INVALID_STATE);
}

int main(void)
{
    CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    configurations();

    /* Contacts: a device with a dial number and a WeChat user (made up). */
    static xiaotai_contact_t storage[4];
    static xiaotai_contacts_t book;
    xiaotai_cloud_service_contact items[4];
    xiaotai_cloud_contacts list;
    static const char LIST[] =
        "{\"code\":200,\"data\":{\"contacts\":["
        "{\"type\":\"device\",\"device_id\":\"dev-kitchen\",\"remark\":\"Kitchen\",\"online\":true,\"number\":\"8001\"},"
        "{\"type\":\"voip\",\"device_id\":\"wx-alice\",\"name\":\"Alice\"}]}}";
    CHECK(xiaotai_contacts_init(&book, storage, 4) == XIAOTAI_OK);
    CHECK(!xiaotai_cloud_contacts_decode(LIST, sizeof LIST - 1U, items, 4, &list));
    CHECK(!xiaotai_contacts_import(&book, &list) && book.count == 2);

    const xiaotai_presence_config_t presence = {
        .uri = "mqtt://broker.invalid", .client_id = "bridge-test", .reconnect_ms = 1000,
        .status_topic = STATUS, .frame_topic = FRAME, .reply_topic = REPLY,
    };
    CHECK(xiaotai_presence_create(&presence, &s_presence) == XIAOTAI_OK);
    const xiaotai_bridge_config_t config = {
        .send = publish, .ctx = s_presence, .version = "3.0.0-dev", .chip = "host",
        .board = "bridge-test-v3", .hw_rev = "v3", .family = "xiaotai",
    };
    CHECK(xiaotai_bridge_configure(&config) == XIAOTAI_OK);
    char profile[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX];
    CHECK(xiaotai_bridge_profile(profile, sizeof profile, NULL) == XIAOTAI_OK);
    CHECK(strstr(profile, "\"firmware_version\":\"3.0.0\",\"build_number\":0") != NULL);
    CHECK(strstr(profile, "\"hw_rev\":\"v3\"") != NULL);
    CHECK(xiaotai_bridge_profile(profile, 16, NULL) == XIAOTAI_ERR_INVALID_SIZE);

    CHECK(xiaotai_desk_use_loopback() == XIAOTAI_OK);
    CHECK(xiaotai_desk_contacts(&book) == XIAOTAI_OK);
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(), xiaotai_intercom_module(),
                                         xiaotai_desk_module(say, NULL), xiaotai_bridge_module()};
    const xiaotai_framework_config_t framework = {.modules = modules, .module_count = 5};
    CHECK(xiaotai_framework_start(&framework) == XIAOTAI_OK);

    /* Online: the device profile goes out on the reply topic. */
    CHECK(xiaotai_presence_start(s_presence) == XIAOTAI_OK);
    drain();
    CHECK(xiaotai_mqtt_host_subscriptions(xiaotai_presence_client(s_presence)) == 1);
    expect_profile();

    /* An incoming call from the device contact's dial number: named, rings;
     * the service accepts it, the device says so with call.accept. */
    broker_says("{\"type\":\"call.incoming\",\"session\":41,\"peer\":\"8001\"}");
    CHECK(said("来电联系人：Kitchen（设备 8001）") && said("来电响铃"));
    CHECK(call_now().state == XIAOTAI_CALL_RINGING && !strcmp(call_now().peer, "8001"));
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    CHECK(status.call == XIAOTAI_CALL_RINGING);
    const uint32_t first = call_now().session;
    broker_says("{\"type\":\"call.accept\",\"session\":0}");
    CHECK(call_now().state == XIAOTAI_CALL_TALKING && said("已接听，通话中"));
    expect_call_reply(XIAOTAI_CLOUD_PROTOCOL_CALL_ACCEPT, first, "");
    xiaotai_desk_status_get(&status);
    CHECK(status.call == XIAOTAI_CALL_TALKING);

    /* The service hangs up: the call ends, the device confirms with call.hangup. */
    broker_says("{\"type\":\"call.hangup\",\"session\":0}");
    CHECK(call_now().state == XIAOTAI_CALL_IDLE && said("已挂断，设备空闲"));
    expect_call_reply(XIAOTAI_CLOUD_PROTOCOL_CALL_HANGUP, first, "");

    /* The AI chat: a part of a sentence is only said; a whole one with an
     * emotion becomes the subtitle and the emotion. */
    CHECK(xiaotai_intent_post("desk.ai", NULL) == XIAOTAI_OK);
    drain();
    broker_says("{\"type\":\"ai.caption\",\"caption_type\":1,\"text\":\"Hel\",\"is_final\":false}");
    CHECK(said("AI 字幕（句中）：Hel"));
    broker_says("{\"type\":\"ai.caption\",\"caption_type\":1,\"text\":\"Hello there.\",\"is_final\":true,"
                "\"emotion\":\"开心\"}");
    xiaotai_ai_chat_status_t chat;
    xiaotai_ai_chat_status(&chat);
    CHECK(!strcmp(chat.subtitle, "Hello there.") && !strcmp(chat.emotion, "happy"));
    CHECK(chat.state == XIAOTAI_AI_CHAT_SPEAKING);

    /* While the AI speaks a WeChat contact calls: a notice, named; the
     * service rejects it, the AI goes on and the device sends call.reject. */
    broker_says("{\"type\":\"call.incoming\",\"session\":42,\"peer\":\"wx-alice\"}");
    CHECK(said("来电联系人：Alice（微信）") && call_now().state == XIAOTAI_CALL_WAITING);
    const uint32_t second = call_now().session;
    broker_says("{\"type\":\"call.reject\",\"session\":0}");
    CHECK(call_now().state == XIAOTAI_CALL_IDLE && said("已拒接来电，AI 对话继续"));
    expect_call_reply(XIAOTAI_CLOUD_PROTOCOL_CALL_REJECT, second, "user");
    xiaotai_ai_chat_status(&chat);
    CHECK(chat.state == XIAOTAI_AI_CHAT_SPEAKING && chat.holds_audio);

    /* A stranger calls: no contact line; the caller gives up. */
    const size_t before = s_said_count;
    broker_says("{\"type\":\"call.incoming\",\"session\":43,\"peer\":\"dev-unknown\"}");
    for (size_t i = before; i < s_said_count; ++i) CHECK(strstr(s_said[i], "来电联系人") == NULL);
    broker_says("{\"type\":\"call.hangup\",\"session\":0}");
    CHECK(call_now().state == XIAOTAI_CALL_IDLE);
    no_reply();

    /* Refused: an emotion word the service does not have, and a message
     * longer than a frame. Nothing reaches the desk or goes back. */
    broker_says("{\"type\":\"ai.caption\",\"text\":\"x\",\"is_final\":true,\"emotion\":\"angry\"}");
    static char longer[XIAOTAI_PRESENCE_FRAME_MAX + 2U];
    memset(longer, ' ', sizeof longer - 1U);
    broker_says(longer);
    no_reply();

    /* The connection breaks and comes back: the profile goes out again. */
    xiaotai_mqtt_t *client = xiaotai_presence_client(s_presence);
    CHECK(xiaotai_mqtt_host_disconnect(client) == XIAOTAI_OK);
    drain();
    xiaotai_mqtt_host_advance_ms(client, 1000);
    drain();
    expect_profile();

    xiaotai_bridge_stats_t stats;
    xiaotai_bridge_stats(&stats);
    printf("bridge: in %u refused %u out %u profiles %u failures %u\n", (unsigned)stats.frames_in,
           (unsigned)stats.frames_refused, (unsigned)stats.frames_out, (unsigned)stats.profiles,
           (unsigned)stats.send_failures);
    CHECK(stats.frames_in == 9 && stats.frames_refused == 1);
    CHECK(stats.frames_out == 5 && stats.profiles == 2 && stats.send_failures == 0);
    xiaotai_presence_stats_t link;
    xiaotai_presence_stats(s_presence, &link);
    CHECK(link.frames == 10 && link.frames_rejected == 1 && link.frames_sent == 5);

    CHECK(xiaotai_presence_stop(s_presence) == XIAOTAI_OK);
    xiaotai_framework_reset();
    CHECK(xiaotai_presence_destroy(s_presence) == XIAOTAI_OK);
    puts("core_bridge: broker -> presence -> protocol -> call / ai_chat / contacts -> replies and profile back");
    return 0;
}
