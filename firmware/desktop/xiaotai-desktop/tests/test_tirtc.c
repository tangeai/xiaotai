#undef NDEBUG
#include <assert.h>

/* Exercise the real adapter with a deterministic SDK instead of loading a
 * vendor binary on CI runners. */
#if XIAOTAI_DESKTOP_VIDEO
#include "desktop_video.h"
static unsigned video_sent, video_subs, force_idr;
static uint32_t close_camera_during_query;
void test_camera_live(uint32_t generation);
static size_t backlog;
static bool ready_frame, delta_frame;
static void *slow_peer;
static void capture_stub(uint32_t generation, bool capture)
{
    assert(capture && generation);
    desktop_video_start(generation,false);
    test_camera_live(generation);
}
static size_t take_stub(uint32_t generation, void *out, bool *key, bool lost)
{
    assert(generation);
    if (lost) { ++force_idr; return 0; }
    if (!ready_frame) return 0;
    ready_frame=false;
    *key=!delta_frame;
    SDL_memcpy(out,"test",4);
    return 4;
}
#define desktop_video_start_mjpeg capture_stub
#define desktop_video_start capture_stub
#define desktop_video_take take_stub
#endif
#define desktop_tirtc_create desktop_tirtc_load_verified
#include "../../../../platforms/desktop/src/desktop_tirtc.c"
#undef desktop_tirtc_create
#if XIAOTAI_DESKTOP_VIDEO
#undef desktop_video_start_mjpeg
#undef desktop_video_start
#undef desktop_video_take
static int subscribe_camera(tirtc_conn_t c, uint8_t stream)
{
    assert(c && (stream==1 || stream==11));
    ++video_subs;
    return 0;
}
static tirtc_conn_t fail_query;
static size_t video_used(tirtc_conn_t c)
{
    assert(c);
    if (close_camera_during_query) {
        assert(desktop_video_set_camera(close_camera_during_query, false));
        close_camera_during_query = 0;
    }
    if (c==fail_query) sdk_connection_error(c,-1);
    return c==slow_peer ? 65536 : backlog;
}
static int send_camera(tirtc_conn_t c, const TIRTCFRAMEINFO *f, const void *data)
{
    assert(c && (f->stream_id==1 || f->stream_id==11) && f->length==4 &&
           f->flags==(delta_frame ? 0 : TIRTC_FRAME_FLAG_KEY_FRAME) && !memcmp(data,"test",4));
    assert(f->media==(c==(tirtc_conn_t)(uintptr_t)99 ? TIRTC_VIDEO_JPEG : TIRTC_VIDEO_H264));
    ++video_sent;
    return 4;
}
#endif

static int subscribe_result, disconnects, uninitializations, transmissions, whip_connects, ai_commands_sent, ai_subscribes;
static void *connect_scope;
static const char *last_whip_peer_ptr, *last_whip_token_ptr;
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
    assert(data && length > 0);
    if (option == TIRTC_OPT_SERVICE_ENDPOINT ||
        option == TIRTC_OPT_DEVICE_SECRET_KEY ||
        option == TIRTC_OPT_CLIENT_ID) {
        const char *str = (const char *)data;
        assert(length == strlen(str) + 1U && str[length - 1U] == '\0');
    }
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
    assert(peer && *peer && token && *token);
    assert(ready == sdk_connected);
    last_whip_peer_ptr = peer;
    last_whip_token_ptr = token;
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
    assert(connection && (stream == 12 || stream == 14 || stream == 0 || stream == 10 || stream == 1));
    if (stream == 1) ++ai_subscribes;
    if (subscribe_result >= 0 && stream == 10) assert(sdk_subscribe(connection, 10) == 0);
    return subscribe_result;
}

static uint8_t visit_wire[14];
static int fake_command(tirtc_conn_t connection, uint32_t command, const void *data, uint32_t length)
{
    assert(connection && data && length);
    if (command == 0x18001U) {
        assert(length == sizeof(visit_wire));
        memcpy(visit_wire, data, length);
        return (int)length;
    }
    if (command == XIAOTAI_AI_COMMAND) {
        ++ai_commands_sent;
        const size_t n = length < sizeof(last_ai_command) - 1 ? length : sizeof(last_ai_command) - 1;
        memcpy(last_ai_command, data, n);
        last_ai_command[n] = '\0';
        return (int)length;
    }
    assert(command == ACCEPT_COMMAND || command == HANGUP_COMMAND || command == XIAOTAI_ROOM_COMMAND);
    return (int)length;
}

static TIRTCFRAMEINFO last_voice;
static bool busy_once;

static int fake_send(tirtc_conn_t connection, const TIRTCFRAMEINFO *frame, const void *data)
{
    assert(connection && (frame->length == AUDIO_SAMPLES || frame->length == DESKTOP_AI_AUDIO_FRAME_SAMPLES) && data);
    last_voice = *frame;
    if (busy_once) {
        busy_once = false;
        return TIRTC_E_BUSY;
    }
    ++transmissions;
    return (int)frame->length;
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
    if (rtc->subscribe_audio(rtc->connection, 1) < 0) return false;
    rtc->ai_audio_subscribed = true;
    return true;
}

static bool prepare_audio(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    assert(generation == rtc->generation);
#ifdef __APPLE__
    rtc->aec = desktop_aec_create(rtc->wide && rtc->channel==XIAOTAI_MEDIA_MODE_DEVICE_CALL ? 16000 : 8000);
    assert(rtc->aec);
#endif
    const SDL_AudioSpec format = {SDL_AUDIO_S16, 1, rtc->wide && rtc->channel==XIAOTAI_MEDIA_MODE_DEVICE_CALL ? 16000 : 8000};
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
    char capture[128];
    assert(strstr(desktop_debug_command("audio-capture", "arm", false, false, capture, sizeof(capture)), "armed=1"));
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
    assert(strstr(desktop_debug_command("audio-capture", "status", false, false, capture, sizeof(capture)), "armed=0"));
    desktop_debug_command("audio-capture", "clear", false, false, capture, sizeof(capture));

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
    uint32_t gen = session.core.runtime.generation;
    uint32_t tick = (uint32_t)SDL_GetTicks();
    uint8_t incoming[14] = {0};
    uint8_t packet[14] = "XAM1test012345";
    assert(desktop_tirtc_visit(rtc, gen, packet, incoming, tick + 0));
    assert(!memcmp(packet, visit_wire, 14));
    sdk_command(handle, 0x18001U, packet, 14);
    assert(!desktop_tirtc_visit(rtc, gen, packet, incoming, tick + 1));
    assert(!memcmp(packet, incoming, 14));
    assert(!desktop_tirtc_visit(rtc, gen + 1, packet, incoming, tick + 300) && !incoming[0]);
    assert(desktop_tirtc_visit(rtc, gen, packet, incoming, tick + 1200) && !incoming[0]);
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
    ai_subscribes = 0;
    last_whip_peer_ptr = last_whip_token_ptr = NULL;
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
    /* Async TiRtcWhipConnect pointers must survive session.c cleansing ai_tok. */
    assert(last_whip_peer_ptr && strcmp(last_whip_peer_ptr, "whip://ai.test/session?role_id=xiao") == 0);
    assert(last_whip_token_ptr && strcmp(last_whip_token_ptr, "ai-tok") == 0);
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
    assert(ai_subscribes == 1); /* Do not double-subscribe downlink audio stream. */

    /* Round 1: Inject 3 fixed 16 kHz PCM uplink frames and verify 320-byte A-law frames on stream 1. */
    int16_t up_pcm[DESKTOP_AI_AUDIO_FRAME_SAMPLES];
    for (unsigned i = 0; i < DESKTOP_AI_AUDIO_FRAME_SAMPLES; ++i)
        up_pcm[i] = (int16_t)((i % 16U < 8U) ? 2400 : -2400);
    for (unsigned f = 0; f < 3U; ++f) {
        assert(SDL_PutAudioStreamData(rtc->input, up_pcm, sizeof(up_pcm)));
        desktop_tirtc_poll(rtc, &session, 60U + f * 20U);
    }
    assert(transmissions == 3 && rtc->ai_tx_frames == 3);

    /* Inject partial + final caption with Chinese text & emotion tag ("开心" -> "happy"). */
    static const char cap_partial[] =
        "{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":"
        "{\"caption_type\":1,\"utterance_id\":\"u1\",\"text\":\"你好\",\"is_final\":false,\"emotion\":\"开心\"}}";
    static const char cap_final[] =
        "{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":"
        "{\"caption_type\":1,\"utterance_id\":\"u1\",\"text\":\"你好，今天天气真不错！\",\"is_final\":true,\"emotion\":\"开心\"}}";
    sdk_command(handle, XIAOTAI_AI_COMMAND, cap_partial, sizeof(cap_partial) - 1);
    desktop_tirtc_poll(rtc, &session, 110);
    assert(strstr(session.ai.view.caption, "你好") != NULL &&
           strcmp(session.ai.view.emotion, "happy") == 0 &&
           session.ai.view.emotion_tag_present);
    sdk_command(handle, XIAOTAI_AI_COMMAND, cap_final, sizeof(cap_final) - 1);
    desktop_tirtc_poll(rtc, &session, 130);
    assert(strcmp(session.ai.view.caption, "你好，今天天气真不错！") == 0 &&
           session.ai.view.emotion_tag_present);

    int16_t waveform[320];
    for (int i = 0; i < 320; ++i) waveform[i] = (i & 1) ? 12000 : -12000;
    uint32_t dots = 0;
    assert(play_pcm(rtc, waveform, sizeof(waveform)));
    get_ai_stats(rtc, NULL, NULL, &dots);
    assert(dots != 0);
    memset(waveform, 0, sizeof(waveform));
    assert(play_pcm(rtc, waveform, sizeof(waveform)));
    get_ai_stats(rtc, NULL, NULL, &dots);
    assert(dots == 0);
    SDL_ClearAudioStream(rtc->output);
    /* Inject 2 valid 20ms Opus downlink packets (decoded via real libopus) + remote end_session -> verify drain. */
    uint8_t opus_pkt[3] = {0x08, 0x00, 0x00};
    for (unsigned f = 0; f < 2U; ++f) {
        const TIRTCFRAMEINFO down_frame = {
            .stream_id = 1, .media = TIRTC_AUDIO_OPUS, .flags = TIRTC_AUDIOSAMPLE_16K16B1C,
            .ts = 100U + f * 20U, .length = sizeof(opus_pkt),
        };
        sdk_audio(handle, &down_frame, opus_pkt);
    }
    static const char end_json[] = "{\"jsonrpc\":\"2.0\",\"method\":\"end_session\"}";
    sdk_command(handle, XIAOTAI_AI_COMMAND, end_json, sizeof(end_json) - 1);
    desktop_tirtc_poll(rtc, &session, 160);
    assert(!rtc->ai_uplink_enabled && session.ai.end_drain.pending && rtc->ai_played_frames == 2);
    const uint32_t r1_tx = rtc->ai_tx_frames, r1_rx = rtc->ai_played_frames;
    /* Verify decoded PCM actually landed in SDL playback stream, then drain speaker. */
    assert(SDL_GetAudioStreamAvailable(rtc->output) >= (int)(DESKTOP_AI_AUDIO_FRAME_SAMPLES * sizeof(int16_t) * 2U));
    SDL_ClearAudioStream(rtc->output);
    /* Before 1500 ms arrival grace: still open. Past 1500 ms: disconnects and releases all resources. */
    xiaotai_device_ai_tick(&session.ai, 1560);
    assert(session.core.runtime.owner == XIAOTAI_OWNER_AI);
    xiaotai_device_ai_tick(&session.ai, 1720);
    desktop_tirtc_poll(rtc, &session, 1730);
    assert(session.core.runtime.owner == XIAOTAI_OWNER_NONE &&
           session.ai.last_end_reason == XIAOTAI_AI_END_REMOTE_NORMAL &&
           !rtc->input && !rtc->output && !rtc->opus && !rtc->connection);

    /* Round 2: Re-enter fresh AI session, verify 2x A-law TX, untagged caption, Opus RX, and local stop release. */
    connect_scope = NULL;
    assert(desktop_thing_session_ai_start(&session, 1800) == XIAOTAI_AI_REJECT_NONE);
    const Uint64 deadline2 = SDL_GetTicks() + 1000;
    while (!connect_scope && SDL_GetTicks() < deadline2) {
        desktop_thing_session_poll(&session, 1810, 120);
        SDL_Delay(1);
    }
    assert(whip_connects == 2 && connect_scope);
    tirtc_conn_t handle2 = (tirtc_conn_t)(uintptr_t)3;
    sdk_connected(0, handle2, connect_scope);
    desktop_tirtc_poll(rtc, &session, 1820);
    assert(ai_commands_sent == 2 && !rtc->ai_uplink_enabled);
    SDL_snprintf(accept_json, sizeof(accept_json),
        "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"ai-2\","
        "\"input_audio\":{\"codec\":\"alaw\",\"sample_rate\":16000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}",
        session.ai.request_id);
    sdk_command(handle2, XIAOTAI_AI_COMMAND | RESPONSE_BIT, accept_json, (uint32_t)strlen(accept_json));
    desktop_tirtc_poll(rtc, &session, 1840);
    assert(session.core.runtime.state == XIAOTAI_STATE_AI_ACTIVE && rtc->ai_uplink_enabled);

    for (unsigned f = 0; f < 2U; ++f) {
        assert(SDL_PutAudioStreamData(rtc->input, up_pcm, sizeof(up_pcm)));
        desktop_tirtc_poll(rtc, &session, 1860U + f * 20U);
    }
    assert(transmissions == 5 && rtc->ai_tx_frames == 2);

    static const char cap_r2[] =
        "{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":"
        "{\"caption_type\":1,\"utterance_id\":\"u2\",\"text\":\"第二轮回复正常。\",\"is_final\":true}}";
    sdk_command(handle2, XIAOTAI_AI_COMMAND, cap_r2, sizeof(cap_r2) - 1);
    const TIRTCFRAMEINFO down_r2 = {
        .stream_id = 1, .media = TIRTC_AUDIO_OPUS, .flags = TIRTC_AUDIOSAMPLE_16K16B1C,
        .ts = 200, .length = sizeof(opus_pkt),
    };
    sdk_audio(handle2, &down_r2, opus_pkt);
    desktop_tirtc_poll(rtc, &session, 1920);
    assert(strcmp(session.ai.view.caption, "第二轮回复正常。") == 0 &&
           !session.ai.view.emotion_tag_present && rtc->ai_played_frames == 1);
    const uint32_t r2_tx = rtc->ai_tx_frames, r2_rx = rtc->ai_played_frames;

    /* User local stop -> immediate teardown & resource release (zero leaked streams/decoder). */
    desktop_thing_session_ai_stop(&session, session.core.runtime.generation, 2550);
    desktop_tirtc_poll(rtc, &session, 2560);
    assert(session.core.runtime.owner == XIAOTAI_OWNER_NONE &&
           session.ai.last_end_reason == XIAOTAI_AI_END_LOCAL &&
           !rtc->input && !rtc->output && !rtc->opus && !rtc->connection);
    SDL_Log("AI 2-round replay PASS: round1(tx=%u rx=%u end=remote_normal released=1) round2(tx=%u rx=%u end=local released=1)",
            (unsigned)r1_tx, (unsigned)r1_rx, (unsigned)r2_tx, (unsigned)r2_rx);

    connect_scope=NULL;
    assert(desktop_thing_session_ai_start(&session,2570)==XIAOTAI_AI_REJECT_NONE);
    const Uint64 until=SDL_GetTicks()+1000;
    while (!connect_scope && SDL_GetTicks()<until) {
        desktop_thing_session_poll(&session,2571,121);
        SDL_Delay(1);
    }
    assert(connect_scope);
    sdk_connected(0,handle2,connect_scope);
    desktop_tirtc_poll(rtc,&session,2572);
    int before_error=disconnects;
    sdk_connection_error(handle2,-1);
    sdk_connection_error(handle2,-1);
    desktop_tirtc_poll(rtc,&session,2573);
    assert(disconnects==before_error+1 && !rtc->connection);
    desktop_thing_session_close(&session, 2600);
    close_library_session(rtc);
    SDL_WaitThread(stop_notifier, NULL);
    desktop_tirtc_destroy(rtc);
}

static void test_voice_channels(void)
{
    desktop_tirtc_t *rtc = desktop_tirtc_create(NULL);
    desktop_thing_session_t session = {0};
    assert(open_library_session(rtc, "simulated", &identity));
    desktop_thing_rtc_port_t port = desktop_tirtc_port(rtc);
    port.call.start_audio = prepare_audio;
    assert(desktop_thing_session_open(&session, "mock", &port));
    session.binding.state = XIAOTAI_BINDING_ONLINE;
    xiaotai_device_core_t *core = &session.core;
    xiaotai_device_core_online(core, true, 1);
    xiaotai_device_core_audio(core, true, true, 1);
    subscribe_result = 1;

    assert(xiaotai_device_core_dial(core, false, "remote", 2));
    char reply[128];
    assert(desktop_debug_command("call-wideband","on",false,false,reply,sizeof(reply)));
    tirtc_conn_t peer = (tirtc_conn_t)(uintptr_t)41;
    assert(port.await_device(rtc, core->runtime.generation));
    sdk_accepted(peer);
    assert(sdk_subscribe(peer, 10) == 0);
    const char ack[] = "{\"room_id\":\"p2p\"}";
    sdk_command(peer, ACCEPT_COMMAND, ack, sizeof(ack)-1);
    desktop_tirtc_poll(rtc, &session, 3);
    assert(!rtc->input);
    assert(xiaotai_device_core_dial_result(core, core->runtime.generation, "p2p", 4));
    desktop_tirtc_poll(rtc, &session, 5);
    desktop_tirtc_poll(rtc, &session, 6);
    assert(core->runtime.state == XIAOTAI_STATE_CALL_ACTIVE && rtc->media.up_audio_stream_id == 10);
    assert(rtc->wide_local && !rtc->wide_peer);
    int16_t wide_samples[320]={0};
    assert(SDL_PutAudioStreamData(rtc->input,wide_samples,sizeof(wide_samples)));
    run_call_audio(rtc,core,6);
    assert(last_voice.stream_id==10 && last_voice.length==160);
    assert(!sdk_subscribe(peer,12));
    assert(SDL_PutAudioStreamData(rtc->input,wide_samples,sizeof(wide_samples)));
    run_call_audio(rtc,core,6);
    assert(last_voice.stream_id==12 && last_voice.length==320 && last_voice.flags==TIRTC_AUDIOSAMPLE_16K16B1C);
    busy_once = true;
    assert(SDL_PutAudioStreamData(rtc->input, wide_samples, sizeof(wide_samples)));
    run_call_audio(rtc, core, 6);
    assert(!busy_once);
    assert(SDL_PutAudioStreamData(rtc->input, wide_samples, sizeof(wide_samples)));
    run_call_audio(rtc, core, 6);
    assert(last_voice.stream_id == 12 && last_voice.length == 320);
    sdk_audio(peer,&last_voice,wide_samples);
    run_call_audio(rtc,core,6);
    assert(SDL_GetAudioStreamQueued(rtc->output)==sizeof(wide_samples));
    sdk_unsubscribe(peer,12);
    assert(SDL_PutAudioStreamData(rtc->input,wide_samples,sizeof(wide_samples)));
    run_call_audio(rtc,core,6);
    assert(last_voice.stream_id==10 && last_voice.length==160);
    transmissions=0;
    sdk_disconnected(peer);
    desktop_tirtc_poll(rtc, &session, 7);
    desktop_debug_reset();
    assert(!rtc->input && !rtc->output);

    for (unsigned channel = 0; channel < 2; ++channel) {
        const tirtc_conn_t handle = (tirtc_conn_t)(uintptr_t)(42 + channel);
        if (!channel) {
            assert(xiaotai_device_core_dial(core, true, "contact", 10));
            assert(xiaotai_device_core_dial_result(core, core->runtime.generation, "id", 11));
            const xiaotai_signal_view_t signal = {.type = XIAOTAI_SIGNAL_VOIP_CALL_INCOMING,
                .wx_room_id = "wx", .wx_from = "self", .wx_call_id = "id", .wx_user_openid = "contact",
                .peer_id = "whip", .token = "token"};
            assert(xiaotai_device_core_voip(core, "self", &signal, 12));
        } else {
            assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_SYNC, NULL));
            for (int i = 0; i < 500 && !session.room.connecting; ++i) {
                desktop_thing_session_poll(&session, 13, 100);
                SDL_Delay(1);
            }
            assert(session.room.connecting && core->runtime.owner == XIAOTAI_OWNER_ROOM);
        }
        sdk_connected(0, handle, connect_scope);
#if XIAOTAI_DESKTOP_VIDEO
        assert(callbacks.on_subscribe_video && callbacks.on_request_key_frame && callbacks.on_unsubscribe_video);
        assert(callbacks.on_subscribe_video(peer,1)<0);
        assert(callbacks.on_subscribe_video(handle,11)<0);
        assert(callbacks.on_subscribe_video(handle,1)==(channel ? -1 : 0));
        assert(!rtc->video_on && video_sent == (channel ? 3U : 0U));
#endif
        desktop_tirtc_poll(rtc, &session, 14);
        assert(!rtc->input && !rtc->output);
        if (!channel) sdk_command(handle, ACCEPT_COMMAND, NULL, 0);
        else {
            const char join[] = "{\"id\":1,\"result\":{\"session_id\":\"s\","
                "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
                "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}";
            sdk_command(handle, XIAOTAI_ROOM_COMMAND | 1, join, sizeof(join)-1);
        }
        desktop_tirtc_poll(rtc, &session, 15);
        assert(rtc->input && rtc->output && rtc->media.up_audio_stream_id == channel);
#if XIAOTAI_DESKTOP_VIDEO
        // No camera access during tests. Replay the actual SDK ingress gate.
        assert(!rtc->video_on);
        if (!channel) {
            TIRTCFRAMEINFO image = {.stream_id=1,.media=TIRTC_VIDEO_H264,.length=4};
            unsigned char nal[] = {0,0,1,0x65};
            sdk_video(handle,&image,nal);
            assert(!rtc->video_rx);
            rtc->send_video=send_camera;
            rtc->subscribe_video=subscribe_camera;
            rtc->buffer_used=video_used;
            ready_frame=true;
            poll_video(rtc,core);
            assert(!rtc->video_on && !video_subs && !video_sent);
            core->call.voip.video=true;
            poll_video(rtc,core);
            assert(rtc->video_on && video_subs==1 && video_sent==1);
            backlog=65534;
            ready_frame=true;
            poll_video(rtc,core);
            assert(video_sent==1 && force_idr==1 && rtc->video_dropped==1);
            backlog=0;
            ready_frame=true;
            assert(rtc->resume_after);
            rtc->resume_after=0;
            poll_video(rtc,core);
            assert(video_sent==2 && video_subs==1);
            callbacks.on_unsubscribe_video(handle,1);
            ready_frame=true;
            poll_video(rtc,core);
            assert(video_sent==2);
            assert(callbacks.on_subscribe_video(handle,1)==0);
            callbacks.on_request_key_frame(handle,1);
            poll_video(rtc,core);
            assert(force_idr==2);
            assert(video_sent==3);
            sdk_video(peer,&image,nal);
            image.stream_id = 11;
            sdk_video(handle,&image,nal);
            image.stream_id = 1;
            image.media = TIRTC_VIDEO_JPEG;
            sdk_video(handle,&image,nal);
            assert(!rtc->video_rx);
            image.media = TIRTC_VIDEO_H264;
            sdk_video(handle,&image,nal);
            assert(rtc->video_rx == 1);
        }
#endif
        uint8_t encoded[320] = {0};
        int16_t pcm[320] = {0};
        TIRTCFRAMEINFO frame = {.stream_id = 10, .media = TIRTC_AUDIO_ALAW,
            .flags = TIRTC_AUDIOSAMPLE_8K16B1C, .length = sizeof(encoded)};
        sdk_audio(handle, &frame, encoded);
        frame.stream_id = (uint8_t)channel;
        sdk_audio(peer, &frame, encoded);
        frame.flags = TIRTC_AUDIOSAMPLE_16K16B1C;
        sdk_audio(handle, &frame, encoded);
        frame.flags = TIRTC_AUDIOSAMPLE_8K16B1C;
        assert(!rtc->downlink.count && rtc->voice_rejected == 2);
        sdk_audio(handle, &frame, encoded);
        transmissions = 0;
        desktop_tirtc_poll(rtc, &session, 16);
        desktop_tirtc_poll(rtc, &session, 21);
        assert(SDL_GetAudioStreamQueued(rtc->output) == sizeof(pcm));
        if (channel) {
            assert(SDL_PutAudioStreamData(rtc->input, pcm, sizeof(pcm)));
            desktop_tirtc_poll(rtc, &session, 22);
            assert(!transmissions);
            assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_TALK_START, NULL));
        }
        assert(SDL_PutAudioStreamData(rtc->input, pcm, sizeof(pcm) / 2));
        desktop_tirtc_poll(rtc, &session, 42);
        assert(!transmissions);
        assert(SDL_PutAudioStreamData(rtc->input, pcm, sizeof(pcm) / 2));
        desktop_tirtc_poll(rtc, &session, 62);
        assert(transmissions == 1 && last_voice.length == 320 && last_voice.stream_id == channel &&
               last_voice.media == TIRTC_AUDIO_ALAW && last_voice.flags == TIRTC_AUDIOSAMPLE_8K16B1C);
        if (channel) {
            assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_TALK_STOP, NULL));
            assert(SDL_PutAudioStreamData(rtc->input, pcm, sizeof(pcm)));
            desktop_tirtc_poll(rtc, &session, 82);
            assert(transmissions == 1 && !session.room.ptt && session.room.joined);
            assert(!xiaotai_room_action(&session.room, XIAOTAI_ROOM_ACTION_END, NULL));
            assert(session.room.assigned && !session.room.joined && !session.room.foreground);
        } else {
            sdk_command(handle, HANGUP_COMMAND, NULL, 0);
            desktop_tirtc_poll(rtc, &session, 83);
            desktop_tirtc_poll(rtc, &session, 84);
        }
        assert(!rtc->input && !rtc->output && !rtc->aec && core->runtime.owner == XIAOTAI_OWNER_NONE);
#if XIAOTAI_DESKTOP_VIDEO
        assert(!rtc->video_on && !rtc->packet);
        assert(callbacks.on_subscribe_video(handle,1)<0);
#endif
        sdk_audio(handle, &frame, encoded);
        assert(!rtc->downlink.count);
    }
#if XIAOTAI_DESKTOP_VIDEO
    tirtc_conn_t camera_peer=(tirtc_conn_t)(uintptr_t)99;
    assert(xiaotai_device_core_dial(core,false,"remote",85));
    memcpy(core->call.device.type,"video",6);
    assert(port.await_device(rtc,core->runtime.generation));
    sdk_accepted(camera_peer);
    assert(sdk_subscribe(camera_peer,10)==0);
    assert(callbacks.on_subscribe_video(camera_peer,11)==0);
    assert(!rtc->video_on);
    sdk_command(camera_peer,ACCEPT_COMMAND,ack,sizeof(ack)-1);
    assert(xiaotai_device_core_dial_result(core,core->runtime.generation,"p2p",86));
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,87);
    desktop_tirtc_poll(rtc,&session,88);
    assert(rtc->video_on && rtc->video_tx==1);
    const uint32_t camera_generation = rtc->generation;
    const uint64_t old_epoch = desktop_video_epoch(camera_generation);
    void *lease = desktop_video_begin_send(camera_generation, old_epoch);
    assert(lease);
    close_camera_during_query = camera_generation;
    ready_frame = true;
    poll_video(rtc, core);
    assert(!close_camera_during_query && rtc->video_tx == 1);
    assert(desktop_video_camera(camera_generation) == DESKTOP_CAMERA_PENDING);
    assert(!desktop_video_begin_send(camera_generation, old_epoch));
    desktop_video_end_send(lease);
    for (int i = 0; i < 500 && desktop_video_camera(camera_generation) == DESKTOP_CAMERA_PENDING; ++i)
        SDL_Delay(2);
    assert(desktop_video_camera(camera_generation) == DESKTOP_CAMERA_OFF);
    test_camera_live(camera_generation);
    assert(!desktop_video_begin_send(camera_generation, old_epoch));
    ready_frame = true;
    poll_video(rtc, core);
    assert(rtc->video_tx == 2);
    TIRTCFRAMEINFO jpg={.stream_id=11,.media=TIRTC_VIDEO_H264,.length=4};
    unsigned char bad_jpg[4]={0};
    sdk_video(camera_peer,&jpg,bad_jpg);
    assert(!rtc->video_rx);
    jpg.media=TIRTC_VIDEO_JPEG;
    sdk_video(camera_peer,&jpg,bad_jpg);
    assert(rtc->video_rx==1);
    sdk_disconnected(camera_peer);
    desktop_tirtc_poll(rtc,&session,89);
    assert(!rtc->video_on && !rtc->input);
    // H5 may subscribe before the network worker consumes the inbound event.
    sdk_accepted(peer);
    assert(sdk_subscribe(peer,10)<0);
    desktop_tirtc_poll(rtc,&session,90);
    assert(!rtc->connection && !rtc->input);
    desktop_audio_settings_t prefs = {.volume=7,.mic_sensitivity=4,.allow_watch=true};
    set_audio_settings(rtc,&prefs);
    session.rtc_ready=session.mqtt.ready=true;
    session.mqtt.temporary=false;
    sdk_accepted(peer);
    assert(sdk_subscribe(peer,1)<0 && callbacks.on_subscribe_video(peer,1)<0);
    assert(sdk_subscribe(peer,10)==0 && callbacks.on_subscribe_video(peer,11)==0);
    unsigned before=video_sent;
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,91);
    assert(core->runtime.owner==XIAOTAI_OWNER_STREAM && rtc->video_on && video_sent==before+1);
    assert(!desktop_video_begin_send(camera_generation, old_epoch));
    const uint32_t watch_gen = rtc->generation;
#define VIDEO_CMD(name, arg) desktop_debug_command(name, arg, true, false, reply, sizeof(reply))
    assert(strstr(VIDEO_CMD("downlink-capture", "start"), "requires"));
    assert(strstr(VIDEO_CMD("video-capture", "start"), "armed=1"));
    callbacks.on_unsubscribe_video(peer, 11);
    desktop_tirtc_poll(rtc, &session, 91);
    assert(rtc->generation == watch_gen && session.watch_count == 1 && !rtc->video_on);
    assert(strstr(VIDEO_CMD("video-capture", "status"), "armed=0"));
    VIDEO_CMD("video-capture", "clear");
    assert(strstr(VIDEO_CMD("video-capture", "start"), "requires"));
    assert(!callbacks.on_subscribe_video(peer, 11));
    desktop_tirtc_poll(rtc, &session, 91);
    assert(rtc->generation == watch_gen && rtc->video_on);
    assert(strstr(VIDEO_CMD("video-capture", "status"), "armed=0"));
    // No poll between the last video unsubscribe and the next subscribe.
    assert(strstr(VIDEO_CMD("video-capture", "start"), "armed=1"));
    callbacks.on_unsubscribe_video(peer, 11);
    assert(!callbacks.on_subscribe_video(peer, 11));
    desktop_tirtc_poll(rtc, &session, 91);
    desktop_debug_packet(DBG_VIDEO_TX, 1, "xyz", 3);
    assert(strstr(VIDEO_CMD("video-capture", "status"), "armed=0"));
    assert(strstr(VIDEO_CMD("video-capture", "status"), "frames=0"));
    VIDEO_CMD("video-capture", "clear");
#undef VIDEO_CMD
    assert(xiaotai_runtime_offer_incoming(&core->runtime,XIAOTAI_OWNER_DEVICE_CALL,91,500));
    desktop_tirtc_poll(rtc,&session,91);
    assert(rtc->video_on && session.watch_count==1);
    assert(xiaotai_runtime_cancel_incoming(&core->runtime,NULL));
    assert(xiaotai_runtime_offer_incoming(&core->runtime,XIAOTAI_OWNER_WECHAT_VOIP,91,1));
    assert(xiaotai_runtime_expire_incoming(&core->runtime,92,NULL));
    desktop_tirtc_poll(rtc,&session,92);
    assert(rtc->video_on && session.watch_count==1);
    int16_t samples[320]={0};
    uint8_t audio[320]={0};
    TIRTCFRAMEINFO talk={.stream_id=14,.media=TIRTC_AUDIO_ALAW,.flags=TIRTC_AUDIOSAMPLE_8K16B1C,.length=320};
    sdk_audio(peer,&talk,audio);
    assert(SDL_PutAudioStreamData(rtc->input,samples,sizeof(samples)));
    desktop_tirtc_poll(rtc,&session,92);
    desktop_tirtc_poll(rtc,&session,93);
    assert(last_voice.stream_id==10 && last_voice.length==320 && rtc->played_frames==2);
    sdk_unsubscribe(peer,10);
    before=transmissions;
    assert(SDL_PutAudioStreamData(rtc->input,samples,sizeof(samples)));
    desktop_tirtc_poll(rtc,&session,94);
    assert(before==transmissions && rtc->video_on);
    prefs.allow_watch=false;
    set_audio_settings(rtc,&prefs);
    desktop_tirtc_poll(rtc,&session,95);
    assert(!rtc->connection && !rtc->video_on && !rtc->input && !rtc->output);
    assert(core->runtime.owner==XIAOTAI_OWNER_NONE && sdk_subscribe(peer,10)<0);
    prefs.allow_watch=true;
    set_audio_settings(rtc,&prefs);
    tirtc_conn_t next=(tirtc_conn_t)(uintptr_t)98;
    sdk_accepted(peer); // Idle setup connection must not occupy the only viewing slot.
    desktop_tirtc_poll(rtc,&session,95);
    assert(core->runtime.owner==XIAOTAI_OWNER_NONE);
    assert(callbacks.on_subscribe_video(next,11)==0);
    desktop_tirtc_poll(rtc,&session,95);
    assert(!rtc->video_on && session.watch_count==0);
    sdk_accepted(next);
    desktop_tirtc_poll(rtc,&session,96);
    assert(rtc->connection==peer && rtc->video_on);
    sdk_audio(next,&talk,audio);
    assert(!rtc->downlink.count);
    uint32_t stream_generation=rtc->generation;
    sdk_disconnected(peer);
    desktop_tirtc_poll(rtc,&session,97);
    assert(rtc->generation==stream_generation);
    assert(rtc->video_on && rtc->connection==next && !rtc->watch_audio);
    callbacks.on_unsubscribe_video(next,11);
    sdk_accepted(peer);
    assert(callbacks.on_subscribe_video(peer,11)==0);
    desktop_tirtc_poll(rtc,&session,97);
    desktop_tirtc_poll(rtc,&session,98);
    assert(rtc->connection==next && rtc->video_on);
    sdk_disconnected(next);
    desktop_tirtc_poll(rtc,&session,98);
    assert(rtc->connection==peer && rtc->generation==stream_generation);
    sdk_disconnected(peer);
    desktop_tirtc_poll(rtc,&session,98);
    assert(!rtc->video_on && !rtc->input && core->runtime.owner==XIAOTAI_OWNER_NONE);
    int previous_disconnects=disconnects;
    subscribe_result=-5;
    sdk_accepted(peer);
    assert(callbacks.on_subscribe_video(peer,11)==0);
    desktop_tirtc_poll(rtc,&session,98);
    assert(!rtc->connection && !rtc->input && !rtc->video_on && !session.watch_count);
    assert(disconnects==previous_disconnects+1 && core->runtime.owner==XIAOTAI_OWNER_NONE);
    subscribe_result=1;
    sdk_accepted(peer);
    assert(callbacks.on_subscribe_video(peer,11)==0);
    desktop_tirtc_poll(rtc,&session,99);
    sdk_connection_error(peer,-1);
    sdk_connection_error(peer,-1);
    desktop_tirtc_poll(rtc,&session,99);
    assert(disconnects==previous_disconnects+2 && !rtc->connection);
    sdk_accepted(peer);
    assert(callbacks.on_subscribe_video(peer,11)==0);
    desktop_tirtc_poll(rtc,&session,99);
    assert(xiaotai_runtime_offer_incoming(&core->runtime,XIAOTAI_OWNER_DEVICE_CALL,99,500));
    desktop_tirtc_end_watch(rtc,&session);
    assert(!session.watch_count && !rtc->input && !rtc->video_on);
    assert(xiaotai_runtime_has_incoming(&core->runtime));
    assert(xiaotai_runtime_cancel_incoming(&core->runtime,NULL));
    assert(disconnects==previous_disconnects+3);
    // A browser reload unsubscribes before its transport is destroyed.
    // Exercise repeated replacements without SDK disconnect callbacks.
    for (int i=0;i<12;i++) {
        tirtc_conn_t tab=(tirtc_conn_t)(uintptr_t)(200+i);
        sdk_accepted(tab);
        assert(callbacks.on_subscribe_video(tab,11)==0);
        desktop_tirtc_poll(rtc,&session,100+i*500);
        assert(session.watch_count==1);
        callbacks.on_unsubscribe_video(tab,11);
        desktop_tirtc_poll(rtc,&session,500+i*500);
        assert(!watch_find(rtc,tab) && !session.watch_count);
    }
    tirtc_conn_t viewers[5];
    for (int i=0;i<5;i++) {
        viewers[i]=(tirtc_conn_t)(uintptr_t)(120+i);
        sdk_accepted(viewers[i]);
        assert((callbacks.on_subscribe_video(viewers[i],11)==0)==(i<4));
        assert((sdk_subscribe(viewers[i],10)==0)==(i<4));
    }
    before=video_sent;
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,99);
    assert(video_sent==before+4 && rtc->connection==viewers[0] && session.watch_count==4);
    assert(strstr(desktop_debug_command("video-capture", "start", true, false, reply, sizeof(reply)), "armed=1"));
    callbacks.on_unsubscribe_video(viewers[3], 11);
    assert(strstr(desktop_debug_command("video-capture", "status", true, false, reply, sizeof(reply)), "armed=1"));
    assert(!callbacks.on_subscribe_video(viewers[3], 11));
    desktop_debug_command("video-capture", "clear", true, false, reply, sizeof(reply));
    slow_peer=viewers[0];
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,99);
    assert(video_sent==before+7);
    slow_peer=NULL;
    ready_frame=delta_frame=true;
    desktop_tirtc_poll(rtc,&session,99);
    assert(video_sent==before+10);
    delta_frame=false;
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,99);
    assert(video_sent==before+14);
    before=transmissions;
    assert(SDL_PutAudioStreamData(rtc->input,samples,sizeof(samples)));
    desktop_tirtc_poll(rtc,&session,100);
    assert(transmissions==before+4);
    sdk_audio(viewers[1],&talk,audio);
    assert(!rtc->downlink.count);
    sdk_disconnected(viewers[0]);
    before=video_sent;
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,101);
    assert(video_sent==before+3 && rtc->connection==viewers[1]);
    sdk_audio(viewers[1],&talk,audio);
    assert(rtc->downlink.count==2);
    before=video_sent;
    int prior=disconnects;
    fail_query=viewers[1];
    ready_frame=true;
    desktop_tirtc_poll(rtc,&session,101);
    assert(video_sent==before+2 && disconnects==prior);
    fail_query=NULL;
    desktop_tirtc_poll(rtc,&session,102);
    assert(disconnects==prior+1 && rtc->connection==viewers[2]);
    for(int i=2;i<4;i++) sdk_disconnected(viewers[i]);
    desktop_tirtc_poll(rtc,&session,102);
    assert(!rtc->input && !rtc->video_on && !rtc->connection);
    sdk_accepted(peer);
    desktop_tirtc_poll(rtc,&session,99);
    assert(!rtc->input && !rtc->video_on);
    desktop_tirtc_poll(rtc,&session,10099);
    assert(!rtc->connection && core->runtime.owner==XIAOTAI_OWNER_NONE);
#endif
    desktop_thing_session_close(&session, 100);
    close_library_session(rtc);
    SDL_WaitThread(stop_notifier, NULL);
    desktop_tirtc_destroy(rtc);
}

static int refuse_stop(void) { return -1; }

static void test_process_restart_gate(void)
{
    desktop_tirtc_t *rtc = desktop_tirtc_create(NULL);
    assert(!desktop_tirtc_restart_required());
    assert(open_library_session(rtc, "simulated", &identity));
    rtc->stop = refuse_stop;
    close_library_session(rtc);
    assert(desktop_tirtc_restart_required() && rtc->keep_library);
    assert(!open_library_session(rtc, "simulated", &identity));
    desktop_tirtc_destroy(rtc);
}

#if defined(_WIN32) && XIAOTAI_DESKTOP_VIDEO
void test_video_codecs(void);
#endif

void test_tirtc(void)
{
#if defined(_WIN32) && XIAOTAI_DESKTOP_VIDEO
    test_video_codecs();
#endif
    test_lifecycle_and_subscription();
    test_media_during_slow_http();
    test_ai_voice_session_and_drain();
    test_voice_channels();
    test_process_restart_gate();
}
