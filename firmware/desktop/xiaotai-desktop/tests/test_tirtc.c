#undef NDEBUG
#include <assert.h>

#include "../../../../platforms/desktop/src/desktop_tirtc.c"

static int subscribe_result, disconnects, uninitializations, transmissions;
static void *connect_scope;
static SDL_Thread *stop_notifier;
static SDL_AtomicInt stop_completed;

void desktop_thing_session_rtc_ready(desktop_thing_session_t *session, bool ready, uint32_t now)
{
    (void)now;
    session->rtc_ready = ready;
}

static int fake_init(void) { return 0; }

static void fake_uninit(void)
{
    assert(SDL_GetAtomicInt(&stop_completed) == 1);
    ++uninitializations;
}

static int fake_option(TIRTCOPTION option, const void *data, uint32_t length)
{
    (void)option; (void)data; (void)length;
    return 0;
}

static int fake_start(const char *id, const TIRTCCALLBACKS *table)
{
    (void)id;
    assert(table == &callbacks);
    SDL_SetAtomicInt(&stop_completed, 0);
    return 0;
}

static int finish_stop(void *unused)
{
    (void)unused;
    SDL_Delay(20);
    sdk_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    SDL_SetAtomicInt(&stop_completed, 1);
    sdk_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    return 0;
}

static int fake_stop(void)
{
    stop_notifier = SDL_CreateThread(finish_stop, "SDK simulated stop", NULL);
    assert(stop_notifier);
    return 0;
}

static int fake_connect(const char *peer, const char *token, TIRTCCONNECTCALLBACK ready, void *scope)
{
    (void)peer; (void)token;
    assert(ready == sdk_connected);
    connect_scope = scope;
    return 0;
}

static int fake_disconnect(tirtc_conn_t connection)
{
    assert(connection);
    ++disconnects;
    sdk_disconnected(connection);
    return 0;
}

static int fake_subscribe(tirtc_conn_t connection, uint8_t stream)
{
    assert(connection && stream == 10);
    if (subscribe_result >= 0) assert(sdk_subscribe(connection, 10) == 0);
    return subscribe_result;
}

static int fake_command(tirtc_conn_t connection, uint32_t command, const void *data, uint32_t length)
{
    assert(connection && command == ACCEPT_COMMAND && data && length);
    return 0;
}

static int fake_send(tirtc_conn_t connection, const TIRTCFRAMEINFO *frame, const void *data)
{
    assert(connection && frame->length == AUDIO_SAMPLES && data);
    ++transmissions;
    return 0;
}

static bool prepare_audio(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    assert(generation == rtc->generation);
    const SDL_AudioSpec format = {SDL_AUDIO_S16, 1, 8000};
    rtc->input = SDL_CreateAudioStream(&format, &format);
    rtc->output = SDL_CreateAudioStream(&format, &format);
    return rtc->input && rtc->output;
}

static bool request_info(void *context, uint32_t generation, const char *peer, const char *room)
{
    (void)context; (void)generation; (void)peer; (void)room;
    return true;
}

static void notify_end(void *context, const char *room, const char *reason, bool accepted)
{
    (void)context; (void)room; (void)reason; (void)accepted;
}

static void prepare_call(desktop_thing_session_t *session, desktop_tirtc_t *rtc, unsigned now)
{
    const xiaotai_device_call_port_t call = {.context = rtc, .request_info = request_info,
        .connect_rtc = connect_rtc, .start_audio = prepare_audio, .close_call = close_call, .notify_end = notify_end};
    xiaotai_device_core_t *core = &session->core;
    xiaotai_device_core_init(core, &call);
    xiaotai_device_core_online(core, true, now);
    xiaotai_device_core_audio(core, true, true, now);
    const xiaotai_signal_view_t signal = {.type = XIAOTAI_SIGNAL_DEVICE_CALL_INCOMING, .room_id = "room",
        .caller_id = "remote", .call_type = "audio"};
    xiaotai_device_core_signal(core, &signal, now);
    assert(xiaotai_device_core_accept(core, core->runtime.pending_generation, now));
    xiaotai_device_core_call_info(core, core->runtime.generation, "remote", "token", now);
}

int main(void)
{
    desktop_tirtc_t *rtc = SDL_calloc(1, sizeof(*rtc));
    assert(rtc);
    rtc->mutex = SDL_CreateMutex();
    assert(rtc->mutex);
    rtc->init = fake_init;
    rtc->uninit = fake_uninit;
    rtc->option = fake_option;
    rtc->start = fake_start;
    rtc->stop = fake_stop;
    rtc->connect = fake_connect;
    rtc->disconnect = fake_disconnect;
    rtc->subscribe_audio = fake_subscribe;
    rtc->send_command = fake_command;
    rtc->send_audio = fake_send;
    assert(xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_DEVICE_CALL, &rtc->media));
    const desktop_thing_identity_t identity = {.id = "device", .mac = "02:01:02:03:04:05", .key = "secret"};
    desktop_thing_session_t session = {0};
    assert(open_library_session(rtc, "simulated", &identity));
    sdk_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    desktop_tirtc_poll(rtc, &session, 1);
    assert(session.rtc_ready);

    prepare_call(&session, rtc, 2);
    void *old_scope = connect_scope;
    tirtc_conn_t connection = (tirtc_conn_t)(uintptr_t)1;
    subscribe_result = 1;
    sdk_connected(0, connection, connect_scope);
    desktop_tirtc_poll(rtc, &session, 3);
    assert(session.core.runtime.state == XIAOTAI_STATE_CALL_CONNECTING);
    desktop_tirtc_poll(rtc, &session, 4);
    assert(session.core.runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    uint8_t encoded[AUDIO_SAMPLES] = {0};
    int16_t pcm[AUDIO_SAMPLES] = {0};
    const TIRTCFRAMEINFO frame = {.stream_id = 10, .media = TIRTC_AUDIO_ALAW,
        .flags = TIRTC_AUDIOSAMPLE_8K16B1C, .length = sizeof(encoded)};
    sdk_audio(connection, &frame, encoded);
    assert(SDL_PutAudioStreamData(rtc->input, pcm, sizeof(pcm)));
    desktop_tirtc_poll(rtc, &session, 5);
    assert(transmissions == 1 && SDL_GetAudioStreamQueued(rtc->output) == sizeof(pcm));
    xiaotai_device_core_hangup(&session.core, session.core.runtime.generation, 6);
    desktop_tirtc_poll(rtc, &session, 7);
    assert(!rtc->input && !rtc->output && disconnects == 1);

    close_library_session(rtc);
    SDL_WaitThread(stop_notifier, NULL);
    assert(uninitializations == 1 && !rtc->event_count && !active_sdk);
    assert(open_library_session(rtc, "simulated", &identity));
    session.rtc_ready = false;
    desktop_tirtc_poll(rtc, &session, 8);
    assert(!session.rtc_ready);
    prepare_call(&session, rtc, 9);
    assert(connect_scope != old_scope);
    sdk_connected(0, connection, old_scope);
    desktop_tirtc_poll(rtc, &session, 10);
    assert(!rtc->connection && disconnects == 1);

    subscribe_result = -5;
    sdk_connected(0, connection, connect_scope);
    desktop_tirtc_poll(rtc, &session, 11);
    assert(session.core.runtime.state == XIAOTAI_STATE_CALL_ENDING && disconnects == 2);
    desktop_tirtc_poll(rtc, &session, 12);
    assert(session.core.runtime.state == XIAOTAI_STATE_WAITING);

    for (unsigned i = 0; i <= SESSION_EVENTS; ++i)
        sdk_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    desktop_tirtc_poll(rtc, &session, 13);
    SDL_WaitThread(stop_notifier, NULL);
    assert(!session.rtc_ready && !active_sdk && uninitializations == 2);
    desktop_tirtc_destroy(rtc);
    sdk_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    return 0;
}
