#undef NDEBUG
#include <assert.h>
#include <SDL3/SDL.h>
#include <string.h>

#include "desktop_thing_session.h"


static const char grant[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"device\",\"device_key\":\"key\"}}";
static const char empty_grant[] = "{\"type\":\"auth_grant\",\"payload\":{}}";
static desktop_thing_identity_t disk;
static bool fail_read, fail_write, fail_ack, mqtt_lost, broker_reply, backend_bound;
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
    return strcmp(token, "formal") == 0;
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
        "{\"type\":\"voip\",\"device_id\":\"wx-1\",\"name\":\"妈妈微信\"}"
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
    if (mqtt->temporary && broker_reply) mqtt->acknowledged = true;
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

static const desktop_thing_rtc_port_t rtc = {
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

    xiaotai_device_core_t *core = &session.core;
    xiaotai_device_core_audio(core, true, true, 10);
    xiaotai_device_ai_audio(&session.ai, true, true, 10);
    /* Verify real contacts snapshot loading from /v1/call/device/contacts. */
    for (uint32_t i = 10; i < 600 && !session.contacts_loaded; ++i) {
        desktop_thing_session_poll(&session, i, 100);
        SDL_Delay(1);
    }
    assert(session.contacts_loaded && session.contacts.count == 2);
    xiaotai_contact_t first_wx;
    assert(xiaotai_contacts_first_of_type(&session.contacts, XIAOTAI_CONTACT_VOIP, &first_wx) == XIAOTAI_CONTACT_MATCH_OK);
    assert(strcmp(first_wx.id, "wx-1") == 0);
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
