#undef NDEBUG
#include <assert.h>
#include <SDL3/SDL.h>
#include <string.h>

#include "desktop_thing_session.h"
#include "xiaotai_log.h"

static bool saw_update, saw_unknown;

static void check_log(int level, const char *message)
{
    (void)level;
    assert(!strstr(message, "13800138000") && !strstr(message, "secret-test") &&
           !strstr(message, "123456") && !strstr(message, "device_key"));
    if (strstr(message, "signal type=contacts_update")) saw_update = true;
    if (strstr(message, "signal type=unknown")) saw_unknown = true;
}


static const char grant[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"device\",\"device_key\":\"key\"}}";
static const char empty_grant[] = "{\"type\":\"auth_grant\",\"payload\":{}}";
static desktop_thing_identity_t disk;
static bool expect_video, fail_wx;
static bool reject_profile;
static bool fail_read, fail_write, fail_ack, mqtt_lost, broker_reply, broker_close_after_ack, backend_bound;
static bool test_network_retry, bind_waiter, pairing_retry;
static unsigned reports, bind_responses;
static unsigned acknowledgements, signed_reports, rtc_connects;
static const char *incoming;
static SDL_AtomicInt in_busy, cancelled_busy;
static _Thread_local bool (*request_cancelled)(void *);
static _Thread_local void *request_context;

desktop_identity_result_t desktop_identity_load(desktop_thing_identity_t *identity)
{
    if (fail_read) return DESKTOP_IDENTITY_ERROR;
    if (!disk.mac[0]) return DESKTOP_IDENTITY_MISSING;
    *identity = disk;
    return DESKTOP_IDENTITY_FOUND;
}

bool desktop_identity_save(const desktop_thing_identity_t *identity)
{
    if (fail_write) return false;
    disk = *identity;
    return true;
}

void desktop_thing_http_cancel_with(bool (*cancelled)(void *), void *context)
{
    request_cancelled = cancelled;
    request_context = context;
}

bool desktop_thing_discover(const char *endpoint, desktop_thing_services_t *services)
{
    assert(endpoint && services);
    return true;
}

bool desktop_thing_generate_mac(char mac[18])
{
    memcpy(mac, "02:01:02:03:04:05", 18);
    return true;
}

bool desktop_thing_report(const desktop_thing_services_t *services, const desktop_thing_identity_t *identity,
                          desktop_thing_report_t *report)
{
    (void)services;
    if (identity->id[0]) ++signed_reports;
    ++reports;
    *report = (desktop_thing_report_t){.code = "123456", .client = "temporary",
        .token = "x.eyJleHAiOjIwMH0.x"};
    if (pairing_retry) {
        SDL_strlcpy(report->token, "x.eyJleHAiOjQwMH0.x", sizeof(report->token));
        SDL_strlcpy(report->client, "signed-retry", sizeof(report->client));
        SDL_strlcpy(report->code, "345678", sizeof(report->code));
    }
    if (test_network_retry) {
        SDL_strlcpy(report->token, "x.eyJleHAiOjQyOTQ5NjcyOTB9.x", sizeof(report->token));
        SDL_strlcpy(report->code, reports == 1 ? "123456" : "234567", sizeof(report->code));
    }
    return true;
}

int desktop_thing_token(const desktop_thing_services_t *services, const desktop_thing_identity_t *identity,
                        char *token, unsigned capacity)
{
    (void)services;
    assert(identity->id[0]);
    if (!backend_bound) return 6006;
    SDL_strlcpy(token, "formal", capacity);
    return 200;
}

bool desktop_thing_voice_profile(const desktop_thing_services_t *services, const char *token,
                                 bool capture, bool playback)
{
    (void)services;
    (void)capture;
    (void)playback;
    return !reject_profile && strcmp(token, "formal") == 0;
}

bool desktop_thing_service(const desktop_thing_services_t *services, const char *token,
                           const char *path, const char *body, char *out, size_t size)
{
    (void)services; (void)token;
    const char *reply = "{\"code\":200}";
    if (!strcmp(path, "/v1/call/request")) {
        assert(strstr(body, "\"targets\":[\"dev-2\"]") && strstr(body, expect_video ? "\"video\"" : "\"audio\""));
        reply = "{\"code\":200,\"data\":{\"room_id\":\"out-room\"}}";
    } else if (!strcmp(path, "/v1/voip/device/call")) {
        assert(strstr(body, expect_video ? "\"wx_room_type\":\"video\"" : "\"wx_room_type\":\"voice\"") && strstr(body, "wx-1"));
        if (expect_video) assert(strstr(body, "\"wx_caller_camera_status\":0"));
        reply = fail_wx ? "{\"code\":50002,\"msg\":\"do not log raw responses\"}" :
            "{\"code\":200,\"data\":{\"call_id\":\"out-wx\"}}";
    } else if (strstr(path, "/assignment")) {
        assert(!body);
        reply = "{\"code\":0,\"data\":{\"desired_state\":\"joined\",\"assignment_version\":1,"
                "\"room_id\":\"room-1\",\"room_code\":\"123456\"}}";
    } else if (!strcmp(path, "/v1/call/group/device/create")) {
        assert(!strcmp(body, "{\"password\":\"0123\"}"));
        reply = "{\"code\":200,\"data\":{\"desired_state\":\"joined\",\"assignment_version\":3,"
                "\"room_id\":\"room-3\",\"room_code\":\"003456\"}}";
    } else if (!strcmp(path, "/v1/call/group/device/join")) {
        assert(!strcmp(body, "{\"room_code\":\"001234\",\"password\":\"\"}"));
        reply = "{\"code\":200,\"data\":{\"desired_state\":\"joined\",\"assignment_version\":5,"
                "\"room_id\":\"room-5\",\"room_code\":\"001234\"}}";
    } else if (!strcmp(path, "/v1/call/group/device/leave")) {
        assert(strstr(body, "room_id") && strstr(body, "assignment_version"));
        reply = strstr(body, "room-1") ?
            "{\"code\":200,\"data\":{\"desired_state\":\"left\",\"assignment_version\":2}}" :
            "{\"code\":200,\"data\":{\"desired_state\":\"left\",\"assignment_version\":4}}";
    } else if (!strcmp(path, "/v1/call/cancel")) {
        assert(!strcmp(body, "{\"room_id\":\"out-room\"}"));
    } else if (strstr(path, "/connect-token")) {
        reply = "{\"code\":0,\"data\":{\"peer_id\":\"peer\",\"token\":\"token\"}}";
    }
    return SDL_strlcpy(out, reply, size) < size;
}

bool desktop_thing_call_info(const desktop_thing_services_t *services, const char *token,
                             const char *caller, const char *room, char *peer, unsigned peer_size,
                             char *rtc_token, unsigned token_size)
{
    (void)services; (void)token; (void)caller; (void)room;
    SDL_strlcpy(peer, "remote", peer_size);
    SDL_strlcpy(rtc_token, "rtc", token_size);
    return true;
}

bool desktop_thing_call_end(const desktop_thing_services_t *services, const char *token,
                            const char *room, const char *reason, bool accepted)
{
    (void)services; (void)token; (void)room; (void)accepted;
    if (strcmp(reason, "busy") != 0) return true;
    SDL_SetAtomicInt(&in_busy, 1);
    const Uint64 deadline = SDL_GetTicks() + 3000;
    while (request_cancelled && !request_cancelled(request_context) && SDL_GetTicks() < deadline)
        SDL_Delay(1);
    if (request_cancelled && request_cancelled(request_context)) SDL_SetAtomicInt(&cancelled_busy, 1);
    return false;
}

bool desktop_thing_ai_token(const desktop_thing_services_t *services, const char *token,
                            char *rtc_peer, unsigned peer_capacity,
                            char *rtc_token, unsigned token_capacity,
                            char *role_id, unsigned role_capacity)
{
    (void)services;
    if (!token || strcmp(token, "formal") != 0) return false;
    SDL_strlcpy(rtc_peer, "whip://ai.test/session?role_id=xiao", peer_capacity);
    SDL_strlcpy(rtc_token, "ai-tok", token_capacity);
    SDL_strlcpy(role_id, "xiao", role_capacity);
    return true;
}

bool desktop_thing_contacts(const desktop_thing_services_t *services, const char *token,
                            char *json_out, size_t json_capacity)
{
    (void)services;
    if (!token || strcmp(token, "formal") != 0) return false;
    static const char sample[] =
        "{\"code\":200,\"data\":{\"contacts\":["
        "{\"type\":\"device\",\"device_id\":\"dev-2\",\"name\":\"客厅小钛\",\"online\":true},"
        "{\"type\":\"voip\",\"device_id\":\"wx-1\",\"wx_model_id\":\"model\",\"remark\":\"\"}"
        "]}}";
    if (sizeof(sample) > json_capacity) return false;
    memcpy(json_out, sample, sizeof(sample));
    return true;
}

bool desktop_thing_mqtt_open(desktop_thing_mqtt_t *mqtt, const desktop_thing_services_t *services,
    uint32_t generation, bool temporary, const char *identity, const char *token,
    void (*receive)(void *, uint32_t, const char *, size_t), void *context)
{
    (void)services; (void)identity; (void)token;
    *mqtt = (desktop_thing_mqtt_t){.client = (void *)mqtt, .generation = generation,
        .temporary = temporary, .receive = receive, .context = context};
    return true;
}

bool desktop_thing_mqtt_poll(desktop_thing_mqtt_t *mqtt, int timeout_ms)
{
    (void)timeout_ms;
    if (mqtt_lost || (test_network_retry && reports == 1)) return false;
    mqtt->ready = true;
    if (incoming) {
        mqtt->receive(mqtt->context, mqtt->generation, incoming, strlen(incoming));
        incoming = NULL;
    }
    if (mqtt->temporary && broker_reply) {
        mqtt->acknowledged = true;
        if (broker_close_after_ack) return false;
    }
    return true;
}

bool desktop_thing_mqtt_ack(desktop_thing_mqtt_t *mqtt)
{
    assert(mqtt->temporary && mqtt->ready && disk.pending_token[0]);
    if (fail_ack) return false;
    ++acknowledgements;
    if (bind_waiter) {
        bind_waiter = false;
        ++bind_responses;
    }
    return true;
}

bool desktop_thing_mqtt_heartbeat(desktop_thing_mqtt_t *mqtt, uint32_t sequence, uint32_t wall_seconds)
{
    (void)mqtt; (void)sequence; (void)wall_seconds;
    return true;
}

void desktop_thing_mqtt_close(desktop_thing_mqtt_t *mqtt)
{
    *mqtt = (desktop_thing_mqtt_t){0};
}

static bool open_rtc(void *context, const char *endpoint, const desktop_thing_identity_t *identity)
{
    (void)context; (void)endpoint; (void)identity;
    return true;
}

static void stop_rtc(void *context)
{
    (void)context;
}

static bool connect_rtc(void *context, uint32_t generation, const char *peer, const char *token)
{
    (void)context; (void)generation;
    assert(strcmp(peer, "remote") == 0 && strcmp(token, "rtc") == 0);
    ++rtc_connects;
    return true;
}

static bool start_audio(void *context, uint32_t generation)
{
    (void)context; (void)generation;
    return true;
}

static void close_call(void *context, uint32_t generation)
{
    (void)context; (void)generation;
}

static unsigned wx_rejections;

static void reject_voip(void *context, const char *body)
{
    (void)context;
    assert(strstr(body, "\"wx_room_id\":\"wx-old\"") || strstr(body, "\"wx_room_id\":\"wx-new\""));
    assert(strstr(body, "\"hangup_reason\":7"));
    ++wx_rejections;
}

static const desktop_thing_rtc_port_t rtc = {
    .reject_voip = reject_voip,
    .open = open_rtc, .close = stop_rtc,
    .call = {.connect_rtc = connect_rtc, .start_audio = start_audio, .close_call = close_call},
};

void test_tirtc(void);

bool test_busy_started(void) { return SDL_GetAtomicInt(&in_busy) != 0; }
bool test_busy_cancelled(void) { return SDL_GetAtomicInt(&cancelled_busy) != 0; }

static void test_retry_in_network_worker(void)
{
    test_network_retry = true;
    reports = 0;
    disk = (desktop_thing_identity_t){0};
    desktop_network_t *network = desktop_network_open("mock", "mock");
    assert(network);
    bool reported_failure = false, recovered = false;
    const Uint64 deadline = SDL_GetTicks() + 6000;
    do {
        const desktop_network_view_t view = desktop_network_view(network);
        if (view.binding == XIAOTAI_BINDING_FAILED) {
            assert(view.retrying && view.error == DESKTOP_BINDING_GRANT_INTERRUPTED);
            reported_failure = true;
        }
        recovered = strcmp(view.code, "234567") == 0;
        if (!recovered) SDL_Delay(5);
    } while (!recovered && SDL_GetTicks() < deadline);
    desktop_network_close(network);
    assert(reported_failure && recovered && reports == 2 && disk.mac[0]);
}

static void open_session(desktop_thing_session_t *session, uint32_t wall)
{
    assert(desktop_thing_session_open(session, "mock", &rtc));
    desktop_thing_session_poll(session, 1, wall);
}

static void await_online(desktop_thing_session_t *session, uint32_t wall)
{
    desktop_thing_session_rtc_ready(session, true, 2);
    for (uint32_t i = 2; i < 1000 && session->binding.state != XIAOTAI_BINDING_ONLINE; ++i) {
        desktop_thing_session_poll(session, i, wall);
        SDL_Delay(1);
    }
    assert(session->binding.state == XIAOTAI_BINDING_ONLINE);
}

int main(int argc, char **argv)
{
    xiaotai_log_install(check_log);
    if (argc == 2 && strcmp(argv[1], "--rtc") == 0) {
        test_tirtc();
        return 0;
    }
    assert(argc == 1);
    desktop_thing_session_t session;
    open_session(&session, 100);
    assert(session.binding.state == XIAOTAI_BINDING_WAITING_GRANT);
    desktop_thing_session_poll(&session, 2, 200);
    assert(session.binding.state == XIAOTAI_BINDING_FAILED && session.error == DESKTOP_BINDING_EXPIRED);
    desktop_thing_session_close(&session, 2);

    open_session(&session, 100);
    mqtt_lost = true;
    desktop_thing_session_poll(&session, 2, 101);
    assert(session.binding.state == XIAOTAI_BINDING_FAILED && session.error == DESKTOP_BINDING_GRANT_INTERRUPTED);
    desktop_thing_session_close(&session, 2);
    mqtt_lost = false;

    open_session(&session, 100);
    fail_write = true;
    incoming = grant;
    desktop_thing_session_poll(&session, 2, 101);
    assert(session.error == DESKTOP_BINDING_STORAGE && !disk.id[0] && !acknowledgements);
    desktop_thing_session_close(&session, 2);
    fail_write = false;
    fail_read = true;
    assert(!desktop_thing_session_open(&session, "mock", &rtc));
    assert(session.error == DESKTOP_BINDING_STORAGE && disk.mac[0] && !disk.id[0]);
    desktop_thing_session_close(&session, 2);
    fail_read = false;

    open_session(&session, 100);
    incoming = grant;
    fail_ack = true;
    desktop_thing_session_poll(&session, 2, 101);
    assert(disk.pending_token[0] && !disk.broker_confirmed && acknowledgements == 0);
    desktop_thing_session_close(&session, 2);

    /* Before the first publish, then before receipt. A ready formal token
     * cannot skip the broker replay while its original exchange is valid. */
    fail_ack = false;
    backend_bound = true;
    open_session(&session, 102);
    assert(session.binding.state == XIAOTAI_BINDING_WAITING_ACK && acknowledgements == 1);
    desktop_thing_session_close(&session, 2);
    open_session(&session, 103);
    assert(session.binding.state == XIAOTAI_BINDING_WAITING_ACK && acknowledgements == 2);
    broker_reply = true;
    desktop_thing_session_poll(&session, 2, 103);
    assert(disk.broker_confirmed == 1 && disk.pending_token[0]);
    assert(session.binding.state == XIAOTAI_BINDING_CONNECTING);
    desktop_thing_session_close(&session, 2);

    broker_reply = false;
    open_session(&session, 104);
    assert(session.binding.state == XIAOTAI_BINDING_CONNECTING && acknowledgements == 2);
    await_online(&session, 104);
    assert(disk.pending_token[0] && disk.broker_confirmed && !bind_responses);
    desktop_thing_session_close(&session, 3);

    /* The original Bind waiter has expired. Formal Token/profile still work
     * and do not answer the earlier request, even after a process restart. */
    disk.broker_confirmed = 0;
    open_session(&session, 200);
    assert(session.binding.state == XIAOTAI_BINDING_CONNECTING && acknowledgements == 2);
    await_online(&session, 200);
    assert(disk.pending_token[0] && !disk.broker_confirmed && !bind_responses);

    pairing_retry = true;
    desktop_thing_session_pairing(&session, DESKTOP_PAIRING_RETRY, 5);
    desktop_thing_session_poll(&session, 6, 200);
    assert(session.binding.state == XIAOTAI_BINDING_WAITING_GRANT);
    assert(strcmp(session.binding.code, "345678") == 0 && signed_reports == 1);
    incoming = empty_grant;
    bind_waiter = broker_reply = true;
    desktop_thing_session_poll(&session, 7, 200);
    await_online(&session, 200);
    assert(bind_responses == 1 && acknowledgements == 3);
    assert(strcmp(disk.pending_client, "signed-retry") == 0 && disk.broker_confirmed);
    fail_write = true;
    desktop_thing_session_pairing(&session, DESKTOP_PAIRING_USER_CONFIRMED, 9);
    assert(disk.pending_token[0] && session.error == DESKTOP_BINDING_STORAGE);
    fail_write = false;
    desktop_thing_session_pairing(&session, DESKTOP_PAIRING_USER_CONFIRMED, 10);
    assert(!disk.pending_token[0] && session.error == DESKTOP_BINDING_NO_ERROR);
    desktop_thing_session_close(&session, 11);

    pairing_retry = broker_reply = false;
    backend_bound = false;
    open_session(&session, 100);
    desktop_thing_session_poll(&session, 2, 100);
    assert(signed_reports == 2 && session.binding.state == XIAOTAI_BINDING_WAITING_GRANT);
    incoming = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"other\",\"device_key\":\"other-key\"}}";
    fail_write = true;
    desktop_thing_session_poll(&session, 3, 100);
    assert(strcmp(disk.id, "device") == 0 && !disk.pending_token[0] && acknowledgements == 3);
    desktop_thing_session_close(&session, 3);

    fail_write = false;
    open_session(&session, 100);
    desktop_thing_session_poll(&session, 2, 100);
    incoming = empty_grant;
    desktop_thing_session_poll(&session, 3, 100);
    assert(disk.pending_token[0] && acknowledgements == 4);
    broker_reply = backend_bound = true;
    desktop_thing_session_poll(&session, 4, 100);
    await_online(&session, 100);
    assert(disk.pending_token[0] && signed_reports == 3);

    /* Broker sends PUBACK and closes the temporary binding socket in the same
     * poll cycle: session must still persist broker_confirmed and come online
     * rather than dropping into GRANT_INTERRUPTED. */
    {
        desktop_thing_session_t close_session;
        disk = (desktop_thing_identity_t){0};
        broker_reply = false;
        broker_close_after_ack = false;
        backend_bound = true;
        open_session(&close_session, 100);
        assert(close_session.binding.state == XIAOTAI_BINDING_WAITING_GRANT);
        incoming = grant;
        desktop_thing_session_poll(&close_session, 2, 101);
        assert(close_session.binding.state == XIAOTAI_BINDING_WAITING_ACK && disk.id[0] && !disk.broker_confirmed);
        broker_reply = true;
        broker_close_after_ack = true;
        desktop_thing_session_poll(&close_session, 3, 101);
        broker_reply = false;
        broker_close_after_ack = false;
        assert(disk.broker_confirmed == 1);
        assert(close_session.binding.state == XIAOTAI_BINDING_CONNECTING);
        reject_profile = true;
        desktop_thing_session_rtc_ready(&close_session, true, 4);
        for (unsigned i = 4; i < 500 && !close_session.error; ++i) {
            desktop_thing_session_poll(&close_session, i, 101);
            SDL_Delay(1);
        }
        assert(close_session.error == DESKTOP_BINDING_PROFILE);
        assert(close_session.binding.state == XIAOTAI_BINDING_CONNECTING);
        reject_profile = false;
        for (unsigned i = 5010; i < 5510 && close_session.error; ++i) {
            desktop_thing_session_poll(&close_session, i, 106);
            SDL_Delay(1);
        }
        assert(close_session.error == DESKTOP_BINDING_NO_ERROR);
        assert(close_session.binding.state == XIAOTAI_BINDING_ONLINE);
        desktop_thing_session_close(&close_session, 10);
    }

    xiaotai_device_core_t *core = &session.core;
    xiaotai_device_core_audio(core, true, true, 10);
    xiaotai_device_ai_audio(&session.ai, true, true, 10);
    /* Verify real contacts snapshot loading from /v1/call/device/contacts. */
    for (uint32_t i = 10; i < 600 && !session.contacts_loaded; ++i) {
        desktop_thing_session_poll(&session, i, 100);
        SDL_Delay(1);
    }
    assert(session.contacts_loaded && session.contacts.count == 2);
    incoming = "{\"type\":\"contacts_update\",\"payload\":{\"token\":\"secret-test\"}}";
    desktop_thing_session_poll(&session, 10, 100);
    incoming = "{\"type\":\"13800138000\",\"payload\":{\"code\":\"123456\"}}";
    desktop_thing_session_poll(&session, 10, 100);
    assert(saw_update && saw_unknown);
    xiaotai_contact_t first_wx;
    assert(xiaotai_contacts_first_of_type(&session.contacts, XIAOTAI_CONTACT_VOIP, &first_wx) == XIAOTAI_CONTACT_MATCH_OK);
    assert(strcmp(first_wx.id, "wx-1") == 0 && !strcmp(first_wx.name, "微信联系人"));
    fail_wx=true;
    assert(desktop_thing_session_dial(&session,&first_wx,10));
    for (int i=0;i<500 && !session.dial_error;++i) {
        desktop_thing_session_poll(&session,10,100);
        SDL_Delay(1);
    }
    assert(session.dial_error && session.wx_result==50002);
    xiaotai_device_core_call_event(core,core->runtime.generation,XIAOTAI_DEVICE_CALL_CLOSED,10);
    fail_wx=false;
    xiaotai_contact_t stale = session.contacts.entries[0];
    session.contacts.entries[0].online=false;
    assert(!desktop_thing_session_dial(&session, &stale, 10));
    session.contacts.entries[0].online=true;
    for (int channel = 0; channel < 2; ++channel) {
        assert(desktop_thing_session_dial(&session, &session.contacts.entries[channel], 10));
        for (int i = 0; i < 500 && !(channel ? core->call.voip.call_id[0] : core->call.device.room_id[0]); ++i) {
            desktop_thing_session_poll(&session, 10, 100);
            SDL_Delay(1);
        }
        assert(session.wx_result==0);
        assert(!strcmp(channel ? core->call.voip.call_id : core->call.device.room_id,
                       channel ? "out-wx" : "out-room"));
        xiaotai_device_core_hangup(core, core->runtime.generation, 10);
        xiaotai_device_core_call_event(core, core->runtime.generation, XIAOTAI_DEVICE_CALL_CLOSED, 10);
    }
#if XIAOTAI_DESKTOP_VIDEO
    expect_video = true;
    assert(desktop_thing_session_dial_media(&session,&session.contacts.entries[0],10,true));
    for (int i=0;i<500 && !core->call.device.room_id[0];++i) {
        desktop_thing_session_poll(&session,10,100);
        SDL_Delay(1);
    }
    assert(!strcmp(core->call.device.type,"video") && !strcmp(core->call.device.room_id,"out-room"));
    xiaotai_device_core_hangup(core,core->runtime.generation,10);
    xiaotai_device_core_call_event(core,core->runtime.generation,XIAOTAI_DEVICE_CALL_CLOSED,10);
    assert(desktop_thing_session_dial_media(&session,&first_wx,10,true));
    for (int i=0;i<500 && !core->call.voip.call_id[0];++i) {
        desktop_thing_session_poll(&session,10,100);
        SDL_Delay(1);
    }
    assert(core->call.voip.video && !strcmp(core->call.voip.call_id,"out-wx"));
    assert(session.wx_trace==(WX_DIAL|WX_VIDEO|WX_HTTP_OK));
    desktop_thing_session_poll(&session,35010,100);
    assert(session.wx_trace & WX_TIMEOUT);
    assert(!(session.wx_trace & WX_PUSH));
    xiaotai_device_core_hangup(core,core->runtime.generation,10);
    xiaotai_device_core_call_event(core,core->runtime.generation,XIAOTAI_DEVICE_CALL_CLOSED,10);
    assert(!core->call.voip.video);
    expect_video = false;
#endif
    /* A cancelled outbound notification may arrive after the HTTP worker or
     * be delivered twice. It must never ring, or reject an unrelated caller. */
    incoming = "{\"type\":\"call_incoming\",\"channel\":\"wx\",\"payload\":{"
        "\"wx_room_id\":\"wx-old\",\"wx_call_id\":\"out-wx\",\"wx_user_openid\":\"wx-1\","
        "\"peer_id\":\"peer\",\"token\":\"t\",\"wx_app_id\":\"a\",\"wx_model_id\":\"m\",\"wx_server_token\":\"s\"}}";
    desktop_thing_session_poll(&session, 10, 100);
    assert(wx_rejections == 1 && xiaotai_runtime_home_allowed(&core->runtime));
    const char *wx = "{\"type\":\"call_incoming\",\"channel\":\"wx\",\"payload\":{"
        "\"wx_room_type\":\"video\",\"wx_room_id\":\"wx-new\",\"wx_call_id\":\"in-wx\",\"wx_user_openid\":\"wx-1\","
        "\"peer_id\":\"peer\",\"token\":\"t\",\"wx_app_id\":\"a\",\"wx_model_id\":\"m\",\"wx_server_token\":\"s\"}}";
    incoming = wx;
    desktop_thing_session_poll(&session, 10, 100);
#if XIAOTAI_DESKTOP_VIDEO
    assert(core->call.voip.video);
    assert(session.wx_trace==(WX_VIDEO|WX_PUSH|WX_MATCHED));
#endif
    const uint32_t ticket = core->runtime.pending_generation;
    incoming = wx;
    desktop_thing_session_poll(&session, 10, 100);
    assert(core->runtime.pending_incoming == XIAOTAI_OWNER_WECHAT_VOIP &&
           core->runtime.pending_generation == ticket && wx_rejections == 1);
    incoming = "{\"type\":\"call_cancel\",\"channel\":\"wx\",\"payload\":{\"wx_room_id\":\"wx-old\"}}";
    desktop_thing_session_poll(&session, 10, 100);
    assert(xiaotai_device_core_reject(core, ticket));
    assert(wx_rejections == 2 && xiaotai_runtime_home_allowed(&core->runtime));
    assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_SYNC, NULL));
    for (int i = 0; i < 500 && !session.room.assigned; ++i) {
        desktop_thing_session_poll(&session, 10, 100);
        SDL_Delay(1);
    }
    assert(session.room.assigned && !strcmp(session.room.room_code, "123456"));
    assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_END, NULL));
    assert(!session.room.foreground && session.room.assigned);
    const xiaotai_room_action_t operations[] = {XIAOTAI_ROOM_ACTION_LEAVE, XIAOTAI_ROOM_ACTION_CREATE,
                                               XIAOTAI_ROOM_ACTION_LEAVE, XIAOTAI_ROOM_ACTION_JOIN};
    const char *payloads[] = {NULL, "{\"password\":\"0123\"}", NULL,
                              "{\"room_code\":\"001234\",\"password\":\"\"}"};
    for (unsigned i = 0; i < SDL_arraysize(operations); ++i) {
        assert(!xiaotai_room_action(&session.room, operations[i], payloads[i]));
        for (int j = 0; j < 500 && session.room.assignment_version < i + 2; ++j) {
            desktop_thing_session_poll(&session, 10, 100);
            SDL_Delay(1);
        }
        assert(session.room.assignment_version == i + 2 && session.room.assigned == (i % 2 == 1));
        assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_END, NULL));
    }
    assert(!strcmp(session.room.room_code, "001234"));
    xiaotai_signal_view_t signal = {.type = XIAOTAI_SIGNAL_DEVICE_CALL_INCOMING,
        .room_id = "room-a", .caller_id = "caller", .call_type = "audio"};
    xiaotai_device_core_signal(core, &signal, 11);
    assert(xiaotai_device_core_accept(core, core->runtime.pending_generation, 12));
    for (uint32_t i = 13; i < 1000 && !rtc_connects; ++i) {
        desktop_thing_session_poll(&session, i, 100);
        SDL_Delay(1);
    }
    assert(rtc_connects == 1);
    const uint32_t generation = core->runtime.generation;
    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_UPLINK_READY, 1000);
    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_TRANSPORT_READY, 1001);
    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_DOWNLINK_READY, 1002);
    assert(core->runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    desktop_thing_session_pairing(&session, DESKTOP_PAIRING_RETRY, 1002);
    assert(core->runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    signal.room_id = "room-b";
    const Uint64 started = SDL_GetTicks();
    xiaotai_device_core_signal(core, &signal, 1003);
    assert(SDL_GetTicks() - started < 500);
    for (unsigned i = 0; i < 500 && !SDL_GetAtomicInt(&in_busy); ++i) SDL_Delay(1);
    assert(SDL_GetAtomicInt(&in_busy));
    desktop_thing_session_poll(&session, 1004, 100);
    assert(core->runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    xiaotai_device_core_hangup(core, generation, 1005);
    assert(core->runtime.state == XIAOTAI_STATE_CALL_ENDING);
    const Uint64 closing = SDL_GetTicks();
    desktop_thing_session_close(&session, 1006);
    assert(SDL_GetTicks() - closing < 500 && SDL_GetAtomicInt(&cancelled_busy));
    test_retry_in_network_worker();
    return 0;
}
