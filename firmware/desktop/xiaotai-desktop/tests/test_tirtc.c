#undef NDEBUG
#include <assert.h>

/* Exercise the real adapter with a deterministic SDK instead of loading a
 * vendor binary on CI runners. */
#define desktop_tirtc_create desktop_tirtc_load_verified
#include "../../../../platforms/desktop/src/desktop_tirtc.c"
#undef desktop_tirtc_create

static int subscribe_result, disconnects, uninitializations, transmissions, whip_connects, ai_commands_sent;
static void *connect_scope;
static char last_ai_command[512];
static SDL_Thread *stop_notifier;
static SDL_AtomicInt stop_completed;

bool test_busy_started(void);
bool test_busy_cancelled(void);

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

static int fake_whip_connect(const char *peer, const char *token, TIRTCCONNECTCALLBACK ready, void *scope)
{
    (void)peer; (void)token;
    assert(ready == sdk_connected);
    ++whip_connects;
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
    assert(connection && (stream == 10 || stream == 1));
    if (subscribe_result >= 0 && stream == 10) assert(sdk_subscribe(connection, 10) == 0);
    return subscribe_result;
}

static int fake_command(tirtc_conn_t connection, uint32_t command, const void *data, uint32_t length)
{
    assert(connection && data && length);
    if (command == XIAOTAI_AI_COMMAND) {
        ++ai_commands_sent;
        const size_t n = length < sizeof(last_ai_command) - 1 ? length : sizeof(last_ai_command) - 1;
        memcpy(last_ai_command, data, n);
        last_ai_command[n] = '\0';
        return 0;
    }
    assert(command == ACCEPT_COMMAND);
    return 0;
}

static int fake_send(tirtc_conn_t connection, const TIRTCFRAMEINFO *frame, const void *data)
{
    assert(connection && (frame->length == AUDIO_SAMPLES || frame->length == DESKTOP_AI_AUDIO_FRAME_SAMPLES) && data);
    ++transmissions;
    return 0;
}

static bool prepare_ai_test_audio(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    assert(generation == rtc->generation);
    int err = 0;
    rtc->opus = opus_decoder_create(16000, 1, &err);
    assert(rtc->opus && err == OPUS_OK);
    const SDL_AudioSpec fmt = {SDL_AUDIO_S16, 1, 16000};
    rtc->input = SDL_CreateAudioStream(&fmt, &fmt);
    rtc->output = SDL_CreateAudioStream(&fmt, &fmt);
    assert(rtc->input && rtc->output);
    return rtc->subscribe_audio(rtc->connection, 1) >= 0;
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

desktop_tirtc_t *desktop_tirtc_create(const char *library)
{
    (void)library;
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
    rtc->whip_connect = fake_whip_connect;
    rtc->disconnect = fake_disconnect;
    rtc->subscribe_audio = fake_subscribe;
    rtc->send_command = fake_command;
    rtc->send_audio = fake_send;
    rtc->audio_settings = (desktop_audio_settings_t){.volume = 7, .mic_sensitivity = 4};
    assert(xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_DEVICE_CALL, &rtc->media));
    assert(xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_AI, &rtc->ai_media));
    return rtc;
}

static const desktop_thing_identity_t identity = {
    .id = "device", .mac = "02:01:02:03:04:05", .key = "secret",
};

static void test_lifecycle_and_subscription(void)
{
    desktop_tirtc_t *rtc = desktop_tirtc_create(NULL);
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
}


static void test_media_during_slow_http(void)
{
    desktop_tirtc_t *rtc = desktop_tirtc_create(NULL);
    desktop_thing_session_t session = {0};
    connect_scope = NULL;
    transmissions = 0;
    assert(open_library_session(rtc, "simulated", &identity));
    desktop_thing_rtc_port_t port = desktop_tirtc_port(rtc);
    port.call.start_audio = prepare_audio;
    assert(desktop_thing_session_open(&session, "mock", &port));
    session.binding.state = XIAOTAI_BINDING_ONLINE;
    SDL_strlcpy(session.authorization, "formal", sizeof(session.authorization));
    xiaotai_device_core_online(&session.core, true, 2);
    xiaotai_device_core_audio(&session.core, true, true, 2);
    xiaotai_signal_view_t offer = {.type = XIAOTAI_SIGNAL_DEVICE_CALL_INCOMING, .room_id = "room",
        .caller_id = "remote", .call_type = "audio"};
    xiaotai_device_core_signal(&session.core, &offer, 2);
    assert(xiaotai_device_core_accept(&session.core, session.core.runtime.pending_generation, 2));
    const Uint64 info_deadline = SDL_GetTicks() + 500;
    while (!connect_scope && SDL_GetTicks() < info_deadline) {
        desktop_thing_session_poll(&session, 2, 100);
        SDL_Delay(1);
    }
    assert(connect_scope);
    subscribe_result = 1;
    tirtc_conn_t handle = (tirtc_conn_t)(uintptr_t)1;
    sdk_connected(0, handle, connect_scope);
    desktop_tirtc_poll(rtc, &session, 3);
    desktop_tirtc_poll(rtc, &session, 4);
    assert(session.core.runtime.state == XIAOTAI_STATE_CALL_ACTIVE);
    offer.room_id = "another-room";
    xiaotai_device_core_signal(&session.core, &offer, 5);
    const Uint64 busy_deadline = SDL_GetTicks() + 500;
    while (!test_busy_started() && SDL_GetTicks() < busy_deadline) SDL_Delay(1);
    assert(test_busy_started());
    uint8_t adata[AUDIO_SAMPLES] = {0};
    int16_t pcm[AUDIO_SAMPLES] = {0};
    const TIRTCFRAMEINFO aframe = {.stream_id = 10, .media = TIRTC_AUDIO_ALAW,
        .flags = TIRTC_AUDIOSAMPLE_8K16B1C, .length = sizeof(adata)};
    for (unsigned i = 0; i < 3; ++i) {
        sdk_audio(handle, &aframe, adata);
        assert(SDL_PutAudioStreamData(rtc->input, pcm, sizeof(pcm)));
        desktop_tirtc_poll(rtc, &session, 6 + 20 * i);
        desktop_thing_session_poll(&session, 6 + 20 * i, 100);
        SDL_Delay(20);
    }
    assert(transmissions == 3 && rtc->played_frames == 3);
    xiaotai_device_core_hangup(&session.core, session.core.runtime.generation, 66);
    assert(session.core.runtime.state == XIAOTAI_STATE_CALL_ENDING && !rtc->input && !rtc->output);
    const Uint64 closing = SDL_GetTicks();
    desktop_thing_session_close(&session, 67);
    assert(test_busy_cancelled() && SDL_GetTicks() - closing < 500);
    close_library_session(rtc);
    SDL_WaitThread(stop_notifier, NULL);
    desktop_tirtc_destroy(rtc);
}

static void test_ai_voice_session_and_drain(void)
{
    desktop_tirtc_t *rtc = desktop_tirtc_create(NULL);
    desktop_thing_session_t session = {0};
    connect_scope = NULL;
    transmissions = 0;
    whip_connects = 0;
    ai_commands_sent = 0;
    subscribe_result = 0;
    assert(open_library_session(rtc, "simulated", &identity));
    desktop_thing_rtc_port_t port = desktop_tirtc_port(rtc);
    port.ai.prepare_media = prepare_ai_test_audio;
    assert(desktop_thing_session_open(&session, "mock", &port));
    session.binding.state = XIAOTAI_BINDING_ONLINE;
    session.rtc_ready = true;
    SDL_strlcpy(session.authorization, "formal", sizeof(session.authorization));
    xiaotai_device_core_online(&session.core, true, 10);
    xiaotai_device_ai_online(&session.ai, true, 10);
    xiaotai_device_ai_audio(&session.ai, true, true, 10);

    /* Global mic mute blocks AI start without requesting token. */
    const desktop_audio_settings_t muted = {.volume = 7, .mic_sensitivity = 4, .mic_muted = true};
    desktop_thing_session_audio_settings(&session, &muted);
    assert(desktop_thing_session_ai_start(&session, 11) == XIAOTAI_AI_REJECT_MIC_MUTED);
    assert(whip_connects == 0);
    const desktop_audio_settings_t unmuted = {.volume = 7, .mic_sensitivity = 4, .mic_muted = false};
    desktop_thing_session_audio_settings(&session, &unmuted);

    /* Start AI session -> async token -> WHIP connect -> start_session -> accepted -> 16k A-law TX & Opus RX. */
    assert(desktop_thing_session_ai_start(&session, 20) == XIAOTAI_AI_REJECT_NONE);
    const Uint64 deadline = SDL_GetTicks() + 1000;
    while (!connect_scope && SDL_GetTicks() < deadline) {
        desktop_thing_session_poll(&session, 25, 100);
        SDL_Delay(1);
    }
    assert(whip_connects == 1 && connect_scope);
    tirtc_conn_t handle = (tirtc_conn_t)(uintptr_t)2;
    sdk_connected(0, handle, connect_scope);
    desktop_tirtc_poll(rtc, &session, 30);
    assert(ai_commands_sent == 1 && strstr(last_ai_command, "start_session") != NULL);
    assert(!rtc->ai_uplink_enabled); /* Must stay gated until server accepts. */

    char accept_json[256];
    SDL_snprintf(accept_json, sizeof(accept_json),
        "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"ai-1\","
        "\"input_audio\":{\"codec\":\"alaw\",\"sample_rate\":16000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}",
        session.ai.request_id);
    sdk_command(handle, XIAOTAI_AI_COMMAND | RESPONSE_BIT, accept_json, (uint32_t)strlen(accept_json));
    desktop_tirtc_poll(rtc, &session, 40);
    assert(session.core.runtime.state == XIAOTAI_STATE_AI_ACTIVE && rtc->ai_uplink_enabled);

    /* Inject 16 kHz PCM uplink and verify 320-byte A-law frame transmitted on stream 1. */
    int16_t up_pcm[DESKTOP_AI_AUDIO_FRAME_SAMPLES] = {1000, -1000};
    assert(SDL_PutAudioStreamData(rtc->input, up_pcm, sizeof(up_pcm)));
    desktop_tirtc_poll(rtc, &session, 60);
    assert(transmissions == 1 && rtc->ai_tx_frames == 1);

    /* Inject valid 20ms Opus silence packet (TOC=0x08 + 2 zero bytes) and end_session -> verify drain & decode. */
    uint8_t opus_pkt[3] = {0x08, 0x00, 0x00};
    const TIRTCFRAMEINFO down_frame = {
        .stream_id = 1, .media = TIRTC_AUDIO_OPUS, .flags = TIRTC_AUDIOSAMPLE_16K16B1C,
        .ts = 100, .length = sizeof(opus_pkt),
    };
    sdk_audio(handle, &down_frame, opus_pkt);
    static const char end_json[] = "{\"jsonrpc\":\"2.0\",\"method\":\"end_session\"}";
    sdk_command(handle, XIAOTAI_AI_COMMAND, end_json, sizeof(end_json) - 1);
    desktop_tirtc_poll(rtc, &session, 100);
    assert(!rtc->ai_uplink_enabled && session.ai.end_drain.pending && rtc->ai_played_frames == 1);
    /* Consume decoded PCM from output stream to simulate speaker drain. */
    SDL_ClearAudioStream(rtc->output);
    /* Before 1500 ms arrival grace: still open. At 1600 ms: disconnects and finishes cleanly. */
    xiaotai_device_ai_tick(&session.ai, 1500);
    assert(session.core.runtime.owner == XIAOTAI_OWNER_AI);
    xiaotai_device_ai_tick(&session.ai, 1650);
    desktop_tirtc_poll(rtc, &session, 1660);
    assert(session.core.runtime.owner == XIAOTAI_OWNER_NONE && !rtc->input && !rtc->output && !rtc->opus);

    desktop_thing_session_close(&session, 1700);
    close_library_session(rtc);
    SDL_WaitThread(stop_notifier, NULL);
    desktop_tirtc_destroy(rtc);
}

void test_tirtc(void)
{
    test_lifecycle_and_subscription();
    test_media_during_slow_http();
    test_ai_voice_session_and_drain();
}
