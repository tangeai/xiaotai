#include "desktop_tirtc.h"
#include "desktop_ai_audio_queue.h"
#include "desktop_call_audio_queue.h"

#include <SDL3/SDL.h>
#include <cJSON.h>
#include <openssl/evp.h>
#include <opus/opus.h>

/* This vendor header keys its MSVC typedefs and __pragma off WIN32.
 * MinGW needs its GCC packing branch while the DLL retains its x64 ABI. */
#if defined(__MINGW32__)
#pragma push_macro("WIN32")
#undef WIN32
#endif
#include <tirtc/tiRTC.h>
#if defined(__MINGW32__)
#pragma pop_macro("WIN32")
#endif

#include "xiaotai_ai_protocol.h"
#include "xiaotai_media_contract.h"
#include "xiaotai_media_policy.h"

enum {
    SESSION_EVENTS = 32,
    AI_CMD_QUEUE = 16,
    AI_CMD_MAX_LEN = 1024,
    AUDIO_SAMPLES = DESKTOP_CALL_AUDIO_SAMPLES,
    ACCEPT_COMMAND = 0x2000,
    HANGUP_COMMAND = 0x2001,
    STOP_TIMEOUT_MS = 3000,
};
_Static_assert(sizeof(TIRTCFRAMEINFO) == 12 && _Alignof(TIRTCFRAMEINFO) == 1,
               "TiRTC Nano frame header ABI");

typedef enum {
    RTC_MODE_NONE = 0,
    RTC_MODE_CALL,
    RTC_MODE_AI,
} rtc_mode_t;

typedef enum {
    SDK_STARTED, SDK_STOPPED, SDK_CONNECTED, SDK_UNEXPECTED_INBOUND,
    SDK_SUBSCRIBED, SDK_CONNECTION_ERROR, SDK_CLOSED, SDK_AI_COMMAND,
} sdk_event_kind_t;

typedef struct {
    sdk_event_kind_t kind;
    tirtc_conn_t connection;
    uint32_t generation;
    int error;
    uintptr_t ticket;
    rtc_mode_t mode;
    unsigned cmd_slot;
} sdk_event_t;

typedef struct {
    uint32_t generation;
    uint16_t length;
    char json[AI_CMD_MAX_LEN];
} ai_command_slot_t;

struct desktop_tirtc {
    SDL_SharedObject *library;
    SDL_SharedObject *companion;
    SDL_Mutex *mutex;
    __typeof__(&TiRtcInit) init;
    __typeof__(&TiRtcUninit) uninit;
    __typeof__(&TiRtcSetOption) option;
    __typeof__(&TiRtcGetVersion) version;
    __typeof__(&TiRtcStart) start;
    __typeof__(&TiRtcStop) stop;
    __typeof__(&TiRtcConnect) connect;
    __typeof__(&TiRtcWhipConnect) whip_connect;
    __typeof__(&TiRtcDisconnect) disconnect;
    __typeof__(&TiRtcSubscribeAudio) subscribe_audio;
    __typeof__(&TiRtcSendAudioStream) send_audio;
    __typeof__(&TiRtcSendCommand) send_command;
    sdk_event_t events[SESSION_EVENTS];
    unsigned event_head, event_count;
    ai_command_slot_t ai_cmds[AI_CMD_QUEUE];
    unsigned ai_cmd_write;
    desktop_call_audio_queue_t downlink;
    desktop_ai_audio_queue_t ai_downlink;
    desktop_audio_settings_t audio_settings;
    tirtc_conn_t connection;
    rtc_mode_t mode;
    uint32_t generation;
    uintptr_t ticket, first_ticket;
    xiaotai_media_contract_t media;
    xiaotai_media_contract_t ai_media;
    SDL_AudioStream *input, *output;
    OpusDecoder *opus;
    unsigned sent_frames, played_frames;
    uint32_t ai_tx_frames, ai_rx_frames, ai_played_frames;
    bool ai_uplink_enabled;
    bool initialized, starting, stopping, stopped, overflow, keep_library;
};

/* Callbacks without user data belong to the single SDK instance. The
 * process-wide gate also covers acquiring the instance pointer. */
static SDL_SpinLock callback_gate;
static desktop_tirtc_t *active_sdk;
static bool sdk_reserved, sdk_quarantined;
static uintptr_t last_ticket;

static desktop_tirtc_t *begin_callback(void)
{
    SDL_LockSpinlock(&callback_gate);
    return active_sdk;
}

static void end_callback(void)
{
    SDL_UnlockSpinlock(&callback_gate);
}

static bool verified_library(const char *path, const char *expected)
{
    SDL_PathInfo info;
    if (!path || !SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE || info.size > 64U * 1024U * 1024U)
        return false;
    size_t length = 0;
    void *data = SDL_LoadFile(path, &length);
    unsigned char digest[32];
    unsigned used = 0;
    const bool computed = data && EVP_Digest(data, length, digest, &used, EVP_sha256(), NULL) == 1 &&
                          used == sizeof(digest);
    SDL_free(data);
    if (!computed) return false;
    char hex[65];
    for (unsigned i = 0; i < sizeof(digest); ++i)
        SDL_snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    return SDL_strcmp(hex, expected) == 0;
}

bool desktop_tirtc_find_library(char *out, size_t capacity)
{
    if (!out || capacity == 0) return false;
    out[0] = '\0';
    const char *env = SDL_getenv("XIAOTAI_DESKTOP_TIRTC_LIBRARY");
    SDL_PathInfo info;
    if (env && *env && SDL_GetPathInfo(env, &info) && info.type == SDL_PATHTYPE_FILE) {
        SDL_strlcpy(out, env, capacity);
        return true;
    }
    const char *base = SDL_GetBasePath();
    if (!base || !*base) return false;
#if defined(_WIN32)
    static const char *const suffixes[] = {
        "tirtc\\libTiRTC.dll",
        "libTiRTC.dll",
    };
#else
    static const char *const suffixes[] = {
        "../Resources/tirtc/libTiRTC.dylib",
        "tirtc/libTiRTC.dylib",
        "libTiRTC.dylib",
    };
#endif
    for (unsigned i = 0; i < SDL_arraysize(suffixes); ++i) {
        char candidate[1024];
        const int n = SDL_snprintf(candidate, sizeof(candidate), "%s%s", base, suffixes[i]);
        if (n > 0 && (size_t)n < sizeof(candidate) &&
            SDL_GetPathInfo(candidate, &info) && info.type == SDL_PATHTYPE_FILE) {
            SDL_strlcpy(out, candidate, capacity);
            return true;
        }
    }
    return false;
}

static void enqueue_locked(desktop_tirtc_t *rtc, sdk_event_t event)
{
    if (rtc->event_count == SESSION_EVENTS) {
        rtc->overflow = true;
        return;
    }
    rtc->events[(rtc->event_head + rtc->event_count++) % SESSION_EVENTS] = event;
}

static void enqueue(sdk_event_t event)
{
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        enqueue_locked(rtc, event);
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static void sdk_event(int event, const void *data, int length)
{
    (void)data;
    (void)length;
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && event == TIRTC_EVENT_SYS_STOPPED) {
        rtc->stopped = true;
        if (!rtc->stopping) {
            SDL_LockMutex(rtc->mutex);
            enqueue_locked(rtc, (sdk_event_t){.kind = SDK_STOPPED});
            SDL_UnlockMutex(rtc->mutex);
        }
    } else if (rtc && !rtc->stopping && !rtc->stopped && event == TIRTC_EVENT_SYS_STARTED) {
        SDL_LockMutex(rtc->mutex);
        enqueue_locked(rtc, (sdk_event_t){.kind = SDK_STARTED});
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static void sdk_accepted(tirtc_conn_t connection)
{
    enqueue((sdk_event_t){.kind = SDK_UNEXPECTED_INBOUND, .connection = connection});
}

static void sdk_connected(int error, tirtc_conn_t connection, void *scope)
{
    enqueue((sdk_event_t){.kind = SDK_CONNECTED, .connection = connection,
                          .error = error, .ticket = (uintptr_t)scope});
}

static void connection_event(sdk_event_kind_t kind, tirtc_conn_t connection, int error, int stream)
{
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        const uint8_t expected_stream = rtc->mode == RTC_MODE_AI ?
            rtc->ai_media.up_audio_stream_id : rtc->media.up_audio_stream_id;
        if (rtc->connection == connection && rtc->generation &&
            (stream < 0 || expected_stream == (uint8_t)stream))
            enqueue_locked(rtc, (sdk_event_t){.kind = kind, .connection = connection,
                                              .generation = rtc->generation, .error = error,
                                              .mode = rtc->mode});
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static void sdk_connection_error(tirtc_conn_t connection, int error)
{
    connection_event(SDK_CONNECTION_ERROR, connection, error, -1);
}

static void sdk_disconnected(tirtc_conn_t connection)
{
    connection_event(SDK_CLOSED, connection, 0, -1);
}

static int sdk_subscribe(tirtc_conn_t connection, uint8_t stream)
{
    desktop_tirtc_t *rtc = begin_callback();
    bool accepted = false;
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        const uint8_t expected = rtc->mode == RTC_MODE_AI ?
            rtc->ai_media.up_audio_stream_id : rtc->media.up_audio_stream_id;
        accepted = rtc->connection == connection && rtc->generation && expected == stream;
        if (accepted && rtc->mode == RTC_MODE_CALL)
            enqueue_locked(rtc, (sdk_event_t){.kind = SDK_SUBSCRIBED,
                .connection = connection, .generation = rtc->generation, .mode = rtc->mode});
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
    return accepted ? 0 : -1;
}

static void sdk_unsubscribe(tirtc_conn_t connection, uint8_t stream)
{
    connection_event(SDK_CONNECTION_ERROR, connection, TIRTC_E_CONN_REMOTECLOSE, stream);
}

static void sdk_audio(tirtc_conn_t connection, const TIRTCFRAMEINFO *frame, void *payload)
{
    if (!frame || !payload) return;
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        if (rtc->connection == connection && rtc->generation) {
            if (rtc->mode == RTC_MODE_CALL &&
                frame->media == TIRTC_AUDIO_ALAW &&
                frame->flags == TIRTC_AUDIOSAMPLE_8K16B1C &&
                frame->length == AUDIO_SAMPLES &&
                frame->stream_id == rtc->media.down_audio_stream_id) {
                desktop_call_audio_push(&rtc->downlink, rtc->generation,
                                        (uint32_t)SDL_GetTicks(), payload);
            } else if (rtc->mode == RTC_MODE_AI &&
                       frame->media == TIRTC_AUDIO_OPUS &&
                       frame->flags == TIRTC_AUDIOSAMPLE_16K16B1C &&
                       frame->stream_id == rtc->ai_media.down_audio_stream_id &&
                       frame->length > 0 && frame->length <= DESKTOP_AI_AUDIO_MAX_BYTES) {
                if (desktop_ai_audio_push(&rtc->ai_downlink, rtc->generation,
                                          (uint32_t)SDL_GetTicks(), frame->ts,
                                          frame->stream_id, payload, frame->length)) {
                    ++rtc->ai_rx_frames;
                }
            }
        }
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static void sdk_command(tirtc_conn_t connection, uint32_t command, const void *data, uint32_t length)
{
    if (command == HANGUP_COMMAND) {
        sdk_connection_error(connection, TIRTC_E_CONN_REMOTECLOSE);
        return;
    }
    if (!data || length == 0 || !xiaotai_ai_accepts_command(command, RESPONSE_BIT)) return;
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        if (rtc->connection == connection && rtc->generation && rtc->mode == RTC_MODE_AI &&
            length < AI_CMD_MAX_LEN) {
            const unsigned slot = rtc->ai_cmd_write % AI_CMD_QUEUE;
            rtc->ai_cmd_write = (rtc->ai_cmd_write + 1U) % AI_CMD_QUEUE;
            rtc->ai_cmds[slot].generation = rtc->generation;
            rtc->ai_cmds[slot].length = (uint16_t)length;
            memcpy(rtc->ai_cmds[slot].json, data, length);
            rtc->ai_cmds[slot].json[length] = '\0';
            enqueue_locked(rtc, (sdk_event_t){
                .kind = SDK_AI_COMMAND, .connection = connection,
                .generation = rtc->generation, .mode = RTC_MODE_AI, .cmd_slot = slot,
            });
        }
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static const TIRTCCALLBACKS callbacks = {
    .on_event = sdk_event, .on_conn_accepted = sdk_accepted, .on_conn_error = sdk_connection_error,
    .on_disconnected = sdk_disconnected, .on_subscribe_audio = sdk_subscribe,
    .on_unsubscribe_audio = sdk_unsubscribe, .on_audio = sdk_audio,
    .on_command = sdk_command,
};

static bool set_string(desktop_tirtc_t *rtc, TIRTCOPTION option, const char *value)
{
    return rtc->option(option, value, (uint32_t)strlen(value)) == 0;
}

static void stop_audio(desktop_tirtc_t *rtc)
{
    if (rtc->input) SDL_DestroyAudioStream(rtc->input);
    if (rtc->output) SDL_DestroyAudioStream(rtc->output);
    if (rtc->opus) opus_decoder_destroy(rtc->opus);
    rtc->input = rtc->output = NULL;
    rtc->opus = NULL;
    rtc->ai_uplink_enabled = false;
}

static void close_library_session(void *context)
{
    desktop_tirtc_t *rtc = context;
    stop_audio(rtc);
    SDL_LockSpinlock(&callback_gate);
    if (active_sdk != rtc) {
        SDL_UnlockSpinlock(&callback_gate);
        return;
    }
    rtc->stopping = true;
    bool stopped = !rtc->starting || rtc->stopped;
    SDL_UnlockSpinlock(&callback_gate);

    if (!stopped) {
        const int result = rtc->stop();
        const Uint64 deadline = SDL_GetTicks() + STOP_TIMEOUT_MS;
        do {
            SDL_LockSpinlock(&callback_gate);
            stopped = rtc->stopped;
            SDL_UnlockSpinlock(&callback_gate);
            if (stopped || result) break;
            SDL_Delay(1);
        } while (SDL_GetTicks() < deadline);
    }

    SDL_LockSpinlock(&callback_gate);
    stopped = stopped || rtc->stopped;
    active_sdk = NULL;
    if (!stopped) {
        /* The vendor runtime may still execute code in the SDK DLLs. */
        sdk_quarantined = rtc->keep_library = true;
    }
    SDL_UnlockSpinlock(&callback_gate);
    if (stopped && rtc->initialized) rtc->uninit();
    if (!stopped) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "TiRTC stop did not complete; restart required");
    SDL_LockSpinlock(&callback_gate);
    sdk_reserved = false;
    SDL_UnlockSpinlock(&callback_gate);
    rtc->starting = rtc->initialized = false;
    SDL_LockMutex(rtc->mutex);
    rtc->connection = NULL;
    rtc->mode = RTC_MODE_NONE;
    rtc->generation = 0;
    rtc->ticket = 0;
    rtc->event_head = rtc->event_count = rtc->downlink.head = rtc->downlink.count = 0;
    desktop_ai_audio_reset(&rtc->ai_downlink);
    rtc->overflow = false;
    SDL_UnlockMutex(rtc->mutex);
}

static bool open_library_session(void *context, const char *endpoint, const desktop_thing_identity_t *identity)
{
    desktop_tirtc_t *rtc = context;
    SDL_LockSpinlock(&callback_gate);
    if (sdk_reserved || sdk_quarantined) {
        SDL_UnlockSpinlock(&callback_gate);
        return false;
    }
    sdk_reserved = true;
    active_sdk = rtc;
    rtc->stopping = rtc->stopped = false;
    rtc->first_ticket = last_ticket + 1;
    SDL_UnlockSpinlock(&callback_gate);
    rtc->initialized = rtc->init() == 0;
    const int max_connections = 2;
    if (rtc->initialized && set_string(rtc, TIRTC_OPT_SERVICE_ENDPOINT, endpoint) &&
        set_string(rtc, TIRTC_OPT_DEVICE_SECRET_KEY, identity->key) &&
        set_string(rtc, TIRTC_OPT_CLIENT_ID, identity->mac) &&
        rtc->option(TIRTC_OPT_MAX_CONNECTIONS, &max_connections, sizeof(max_connections)) == 0)
        rtc->starting = rtc->start(identity->id, &callbacks) == 0;
    if (!rtc->starting) close_library_session(rtc);
    return rtc->starting;
}

static void set_audio_settings(void *context, const desktop_audio_settings_t *settings)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || !settings) return;
    SDL_LockMutex(rtc->mutex);
    rtc->audio_settings = *settings;
    SDL_UnlockMutex(rtc->mutex);
}

static void get_ai_stats(void *context, uint32_t *tx_frames, uint32_t *rx_frames)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc) return;
    SDL_LockMutex(rtc->mutex);
    if (tx_frames) *tx_frames = rtc->ai_tx_frames;
    if (rx_frames) *rx_frames = rtc->ai_rx_frames;
    SDL_UnlockMutex(rtc->mutex);
}

static bool connect_rtc(void *context, uint32_t generation, const char *peer, const char *token)
{
    desktop_tirtc_t *rtc = context;
    SDL_LockMutex(rtc->mutex);
    const bool available = !rtc->connection && !rtc->generation && last_ticket != UINTPTR_MAX;
    uintptr_t ticket = 0;
    if (available) {
        rtc->mode = RTC_MODE_CALL;
        rtc->generation = generation;
        rtc->ticket = ticket = ++last_ticket;
    }
    SDL_UnlockMutex(rtc->mutex);
    if (!available) return false;
    if (rtc->connect(peer, token, sdk_connected, (void *)ticket) == 0) return true;
    SDL_LockMutex(rtc->mutex);
    if (rtc->generation == generation) {
        rtc->mode = RTC_MODE_NONE;
        rtc->generation = 0;
        rtc->ticket = 0;
    }
    SDL_UnlockMutex(rtc->mutex);
    return false;
}

static bool connect_ai_whip(void *context, uint32_t generation, const char *peer, const char *token)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || !rtc->whip_connect || !peer || !token) return false;
    SDL_LockMutex(rtc->mutex);
    const bool available = !rtc->connection && !rtc->generation && last_ticket != UINTPTR_MAX;
    uintptr_t ticket = 0;
    if (available) {
        rtc->mode = RTC_MODE_AI;
        rtc->generation = generation;
        rtc->ticket = ticket = ++last_ticket;
        rtc->ai_tx_frames = rtc->ai_rx_frames = rtc->ai_played_frames = 0;
        rtc->ai_uplink_enabled = false;
        desktop_ai_audio_reset(&rtc->ai_downlink);
    }
    SDL_UnlockMutex(rtc->mutex);
    if (!available) return false;
    if (rtc->whip_connect(peer, token, sdk_connected, (void *)ticket) == 0) return true;
    SDL_LockMutex(rtc->mutex);
    if (rtc->generation == generation) {
        rtc->mode = RTC_MODE_NONE;
        rtc->generation = 0;
        rtc->ticket = 0;
    }
    SDL_UnlockMutex(rtc->mutex);
    return false;
}

static bool open_default_audio(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (rtc->generation != generation || !rtc->connection || rtc->input || rtc->output) return false;
    const char *driver = SDL_GetCurrentAudioDriver();
    if (!driver || SDL_strcmp(driver, "dummy") == 0 || SDL_strcmp(driver, "disk") == 0) return false;
    rtc->sent_frames = rtc->played_frames = 0;
    const SDL_AudioSpec format = {SDL_AUDIO_S16, 1, (int)rtc->media.sample_rate_hz};
    rtc->input = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &format, NULL, NULL);
    rtc->output = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &format, NULL, NULL);
    if (rtc->input && rtc->output && SDL_ResumeAudioStreamDevice(rtc->input) &&
        SDL_ResumeAudioStreamDevice(rtc->output)) return true;
    stop_audio(rtc);
    return false;
}

static bool ai_prepare_media(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation ||
        !rtc->connection || rtc->input || rtc->output || rtc->opus) return false;
    const char *driver = SDL_GetCurrentAudioDriver();
    if (!driver || SDL_strcmp(driver, "dummy") == 0 || SDL_strcmp(driver, "disk") == 0) return false;
    int opus_err = 0;
    rtc->opus = opus_decoder_create((opus_int32)rtc->ai_media.down_sample_rate_hz, 1, &opus_err);
    if (!rtc->opus || opus_err != OPUS_OK) {
        stop_audio(rtc);
        return false;
    }
    const SDL_AudioSpec up_spec = {SDL_AUDIO_S16, 1, (int)rtc->ai_media.sample_rate_hz};
    const SDL_AudioSpec down_spec = {SDL_AUDIO_S16, 1, (int)rtc->ai_media.down_sample_rate_hz};
    rtc->input = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &up_spec, NULL, NULL);
    rtc->output = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &down_spec, NULL, NULL);
    if (!rtc->input || !rtc->output || !SDL_ResumeAudioStreamDevice(rtc->input) ||
        !SDL_ResumeAudioStreamDevice(rtc->output)) {
        stop_audio(rtc);
        return false;
    }
    if (rtc->subscribe_audio(rtc->connection, rtc->ai_media.down_audio_stream_id) < 0) {
        stop_audio(rtc);
        return false;
    }
    SDL_LockMutex(rtc->mutex);
    desktop_ai_audio_reset(&rtc->ai_downlink);
    rtc->ai_uplink_enabled = false;
    SDL_UnlockMutex(rtc->mutex);
    return true;
}

static bool ai_send_command(void *context, uint32_t generation, const char *json, size_t length)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation ||
        !rtc->connection || !json || length == 0) return false;
    return rtc->send_command(rtc->connection, XIAOTAI_AI_COMMAND, json, (uint32_t)length) == 0;
}

static bool ai_start_uplink(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation ||
        !rtc->connection || !rtc->input || !rtc->output) return false;
    if (rtc->subscribe_audio(rtc->connection, rtc->ai_media.down_audio_stream_id) < 0) return false;
    SDL_ClearAudioStream(rtc->input);
    rtc->ai_uplink_enabled = true;
    SDL_Log("AI voice session media opened generation=%u", generation);
    return true;
}

static void ai_stop_uplink(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation) return;
    rtc->ai_uplink_enabled = false;
}

static void ai_set_playback_end(void *context, uint32_t generation, bool ended)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation) return;
    SDL_LockMutex(rtc->mutex);
    rtc->ai_downlink.ended = ended;
    SDL_UnlockMutex(rtc->mutex);
}

static void ai_begin_round(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation) return;
    SDL_LockMutex(rtc->mutex);
    desktop_ai_audio_begin_round(&rtc->ai_downlink);
    SDL_UnlockMutex(rtc->mutex);
}

static bool ai_playback_drained(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation) return true;
    SDL_LockMutex(rtc->mutex);
    const unsigned pending_packets = rtc->ai_downlink.count;
    SDL_UnlockMutex(rtc->mutex);
    if (pending_packets > 0) return false;
    if (rtc->output && SDL_GetAudioStreamQueued(rtc->output) > 0) return false;
    return true;
}

static void ai_close(void *context, uint32_t generation, bool immediate)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc) return;
    SDL_LockMutex(rtc->mutex);
    const bool matches = rtc->mode == RTC_MODE_AI && rtc->generation == generation;
    const tirtc_conn_t conn = matches ? rtc->connection : NULL;
    rtc->ai_uplink_enabled = false;
    if (matches && immediate) {
        rtc->connection = NULL;
        rtc->mode = RTC_MODE_NONE;
        rtc->ticket = 0;
        rtc->generation = 0;
        desktop_ai_audio_reset(&rtc->ai_downlink);
    }
    SDL_UnlockMutex(rtc->mutex);
    if (immediate) stop_audio(rtc);
    if (conn) rtc->disconnect(conn);
    if (!immediate && !conn && matches) {
        enqueue((sdk_event_t){.kind = SDK_CLOSED, .generation = generation, .mode = RTC_MODE_AI});
    }
    SDL_Log("AI session generation=%u close immediate=%d tx=%u rx=%u played=%u",
            generation, immediate ? 1 : 0, rtc->ai_tx_frames, rtc->ai_rx_frames, rtc->ai_played_frames);
}

static void close_call(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    SDL_LockMutex(rtc->mutex);
    const tirtc_conn_t connection = (rtc->mode == RTC_MODE_CALL && rtc->generation == generation) ?
                                    rtc->connection : NULL;
    if (rtc->mode == RTC_MODE_CALL && rtc->generation == generation) {
        rtc->downlink.count = 0;
        rtc->ticket = 0;
        rtc->generation = 0;
        rtc->connection = NULL;
        rtc->mode = RTC_MODE_NONE;
    }
    SDL_UnlockMutex(rtc->mutex);
    stop_audio(rtc);
    if (connection) rtc->disconnect(connection);
    SDL_Log("Device call generation %u closed, SDK tx=%u, PCM submitted=%u",
            generation, rtc->sent_frames, rtc->played_frames);
    enqueue((sdk_event_t){.kind = SDK_CLOSED, .generation = generation, .mode = RTC_MODE_CALL});
}

desktop_tirtc_t *desktop_tirtc_create(const char *library)
{
#if defined(_WIN32)
    static const char expected_sdk[] = "00209f35f878c9fe898215ec73d2e188323773b13f02a61cd40f503c0a459855";
    static const char expected_companion[] = "880bfd4ae2e5d69c53de2235ffe61471b27b01484ef6fef351c6de83d07bbf9d";
    static const char companion_name[] = "webrtc.dll";
    const bool absolute = library && SDL_strlen(library) >= 3 && SDL_isalpha(library[0]) &&
                          library[1] == ':' && (library[2] == '\\' || library[2] == '/');
#else
    static const char expected_sdk[] = "22babe6f5b16bd75ba8f0cf439b54854af1ba7684e029ea60b7143a547ae2b25";
    static const char expected_companion[] = "df7831858f2594b1bf353085dd3c57a0e4d8c27a40082f915f71b2988fb33f04";
    static const char companion_name[] = "libtgrtc.dylib";
    const bool absolute = library && library[0] == '/';
#endif
    if (!absolute || !verified_library(library, expected_sdk)) {
        SDL_SetError("TiRTC SDK v2.6.3 checksum does not match the host manifest");
        return NULL;
    }
    const char *slash = SDL_strrchr(library, '/');
    const char *backslash = SDL_strrchr(library, '\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
    const int prefix = slash ? (int)(slash - library + 1) : 0;
    char *companion = NULL;
    if (SDL_asprintf(&companion, "%.*s%s", prefix, library, companion_name) < 0) return NULL;
    if (!verified_library(companion, expected_companion)) {
        SDL_free(companion);
        SDL_SetError("TiRTC companion library checksum does not match the host manifest");
        return NULL;
    }
    desktop_tirtc_t *rtc = SDL_calloc(1, sizeof(*rtc));
    if (rtc) {
        rtc->audio_settings = (desktop_audio_settings_t){
            .volume = 7, .mic_sensitivity = 4, .speaker_muted = false, .mic_muted = false,
        };
        rtc->companion = SDL_LoadObject(companion);
    }
    SDL_free(companion);
    if (!rtc) return NULL;
    rtc->library = rtc->companion ? SDL_LoadObject(library) : NULL;
    rtc->mutex = SDL_CreateMutex();
    if (!rtc->library || !rtc->mutex ||
        !xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_DEVICE_CALL, &rtc->media) ||
        !xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_AI, &rtc->ai_media)) goto failure;
#define IMPORT(member, symbol) do { \
    rtc->member = (__typeof__(rtc->member))SDL_LoadFunction(rtc->library, #symbol); \
    if (!rtc->member) goto failure; \
} while (0)
    IMPORT(init, TiRtcInit);
    IMPORT(uninit, TiRtcUninit);
    IMPORT(option, TiRtcSetOption);
    IMPORT(version, TiRtcGetVersion);
    IMPORT(start, TiRtcStart);
    IMPORT(stop, TiRtcStop);
    IMPORT(connect, TiRtcConnect);
    IMPORT(whip_connect, TiRtcWhipConnect);
    IMPORT(disconnect, TiRtcDisconnect);
    IMPORT(subscribe_audio, TiRtcSubscribeAudio);
    IMPORT(send_audio, TiRtcSendAudioStream);
    IMPORT(send_command, TiRtcSendCommand);
#undef IMPORT
    if (SDL_strcmp(rtc->version(), "v2.6.3") != 0 || rtc->media.sample_rate_hz / 50U != AUDIO_SAMPLES ||
        rtc->media.down_sample_rate_hz / 50U != AUDIO_SAMPLES || rtc->media.codec != XIAOTAI_MEDIA_CODEC_ALAW ||
        rtc->media.down_codec != XIAOTAI_MEDIA_CODEC_ALAW ||
        rtc->ai_media.sample_rate_hz != DESKTOP_AI_AUDIO_RATE_HZ ||
        rtc->ai_media.down_sample_rate_hz != DESKTOP_AI_AUDIO_RATE_HZ ||
        rtc->ai_media.codec != XIAOTAI_MEDIA_CODEC_ALAW ||
        rtc->ai_media.down_codec != XIAOTAI_MEDIA_CODEC_OPUS) {
        SDL_SetError("TiRTC version or media wire format is incompatible");
        goto failure;
    }
    return rtc;
failure:
    desktop_tirtc_destroy(rtc);
    return NULL;
}

bool desktop_tirtc_check_abi(desktop_tirtc_t *rtc)
{
    if (!rtc || rtc->init() != 0) return SDL_SetError("TiRTC initialization failed");
    rtc->uninit();
    return true;
}

desktop_thing_rtc_port_t desktop_tirtc_port(desktop_tirtc_t *rtc)
{
    return (desktop_thing_rtc_port_t){
        .call = {.context = rtc, .connect_rtc = connect_rtc, .start_audio = open_default_audio, .close_call = close_call},
        .ai = {
            .context = rtc,
            .connect_whip = connect_ai_whip,
            .prepare_media = ai_prepare_media,
            .send_command = ai_send_command,
            .start_uplink = ai_start_uplink,
            .stop_uplink = ai_stop_uplink,
            .set_playback_end = ai_set_playback_end,
            .begin_round = ai_begin_round,
            .playback_drained = ai_playback_drained,
            .close_ai = ai_close,
        },
        .open = open_library_session,
        .close = close_library_session,
        .set_audio_settings = set_audio_settings,
        .ai_stats = get_ai_stats,
    };
}

static bool send_accept(desktop_tirtc_t *rtc, const char *room)
{
    cJSON *command = cJSON_CreateObject();
    char *json = cJSON_AddStringToObject(command, "room_id", room) ? cJSON_PrintUnformatted(command) : NULL;
    cJSON_Delete(command);
    const bool sent = json && rtc->send_command(rtc->connection, ACCEPT_COMMAND, json, (uint32_t)strlen(json)) == 0;
    cJSON_free(json);
    return sent;
}

static uint8_t encode_alaw(int16_t sample)
{
    const unsigned magnitude = (unsigned)(sample < 0 ? -1 - sample : sample) / 8;
    unsigned segment = 0;
    while (segment < 7 && magnitude > (0x1fU << segment | ((1U << segment) - 1U))) ++segment;
    const unsigned mantissa = (magnitude >> (segment < 2 ? 1 : segment)) & 15U;
    return (uint8_t)(((segment << 4) | mantissa) ^ (sample < 0 ? 0x55U : 0xd5U));
}

static int16_t decode_alaw(uint8_t sample)
{
    sample ^= 0x55;
    const unsigned segment = (sample >> 4) & 7;
    int value = (sample & 15) << 4;
    value = segment == 0 ? value + 8 : (value + 0x108) << (segment - 1);
    return (int16_t)((sample & 0x80) ? value : -value);
}

static void apply_speaker_gain(int16_t *pcm, unsigned count, const desktop_audio_settings_t *cfg)
{
    if (cfg->speaker_muted || cfg->volume == 0) {
        memset(pcm, 0, count * sizeof(int16_t));
        return;
    }
    if (cfg->volume >= 10) return;
    const int32_t scale = (int32_t)cfg->volume;
    for (unsigned i = 0; i < count; ++i) {
        pcm[i] = (int16_t)(((int32_t)pcm[i] * scale) / 10);
    }
}

static void apply_mic_gain(int16_t *pcm, unsigned count, uint8_t sensitivity)
{
    /* Level 3 is unity (1.0x), matching PRODUCT_INTERACTION_PROFILES §4. */
    static const int32_t num[5] = {5, 3, 1, 7, 9};
    static const int32_t den[5] = {10, 4, 1, 5, 5};
    const unsigned idx = (sensitivity >= 1 && sensitivity <= 5) ? (unsigned)(sensitivity - 1) : 2U;
    if (idx == 2U) return;
    for (unsigned i = 0; i < count; ++i) {
        int32_t v = ((int32_t)pcm[i] * num[idx]) / den[idx];
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        pcm[i] = (int16_t)v;
    }
}

static void run_call_audio(desktop_tirtc_t *rtc, xiaotai_device_core_t *core, uint32_t now)
{
    if (rtc->mode != RTC_MODE_CALL || core->runtime.state != XIAOTAI_STATE_CALL_ACTIVE ||
        !rtc->input || !rtc->output) return;
    desktop_audio_packet_t packet;
    SDL_LockMutex(rtc->mutex);
    const desktop_audio_settings_t cfg = rtc->audio_settings;
    const bool received = desktop_call_audio_pop(&rtc->downlink, rtc->generation, (uint32_t)SDL_GetTicks(), &packet);
    SDL_UnlockMutex(rtc->mutex);
    int16_t pcm[AUDIO_SAMPLES];
    if (received) {
        for (unsigned i = 0; i < AUDIO_SAMPLES; ++i) pcm[i] = decode_alaw(packet.bytes[i]);
        apply_speaker_gain(pcm, AUDIO_SAMPLES, &cfg);
        if (SDL_GetAudioStreamQueued(rtc->output) >= (int)(sizeof(pcm) * XIAOTAI_LIVE_RX_SLOTS))
            SDL_ClearAudioStream(rtc->output);
        if (!SDL_PutAudioStreamData(rtc->output, pcm, sizeof(pcm))) {
            xiaotai_device_core_audio(core, true, false, now);
            return;
        }
        if (++rtc->played_frames == 1) SDL_Log("Device call first PCM submitted, generation %u", rtc->generation);
    }
    const int available = SDL_GetAudioStreamAvailable(rtc->input);
    if (available < 0) {
        xiaotai_device_core_audio(core, false, true, now);
    } else if (available >= (int)(sizeof(pcm) * XIAOTAI_UPLINK_MAX_AGE_MS / 20U)) {
        SDL_ClearAudioStream(rtc->input);
    } else if (available >= (int)sizeof(pcm) && SDL_GetAudioStreamData(rtc->input, pcm, sizeof(pcm)) == sizeof(pcm)) {
        if (!cfg.mic_muted) {
            apply_mic_gain(pcm, AUDIO_SAMPLES, cfg.mic_sensitivity);
            uint8_t encoded[AUDIO_SAMPLES];
            for (unsigned i = 0; i < AUDIO_SAMPLES; ++i) encoded[i] = encode_alaw(pcm[i]);
            const TIRTCFRAMEINFO frame = {.stream_id = rtc->media.up_audio_stream_id,
                .media = TIRTC_AUDIO_ALAW, .flags = TIRTC_AUDIOSAMPLE_8K16B1C, .ts = now, .length = sizeof(encoded)};
            const int result = rtc->send_audio(rtc->connection, &frame, encoded);
            if (!result && ++rtc->sent_frames == 1) SDL_Log("Device call first SDK tx, generation %u", rtc->generation);
            if (result && result != TIRTC_E_BUSY)
                xiaotai_device_core_call_event(core, rtc->generation, XIAOTAI_DEVICE_CALL_FAILED, now);
        }
    }
}

static void run_ai_audio(desktop_tirtc_t *rtc, desktop_thing_session_t *session, uint32_t now)
{
    if (rtc->mode != RTC_MODE_AI || !rtc->output || !rtc->opus) return;
    SDL_LockMutex(rtc->mutex);
    const desktop_audio_settings_t cfg = rtc->audio_settings;
    SDL_UnlockMutex(rtc->mutex);

    /* Downlink Opus decode -> sender pause restoration -> SDL 16 kHz output. */
    for (unsigned step = 0; step < 3; ++step) {
        const int queued_bytes = SDL_GetAudioStreamQueued(rtc->output);
        const uint32_t tail_ms = now + (queued_bytes > 0 ? (uint32_t)(queued_bytes / 32) : 0U);
        desktop_ai_audio_packet_t packet;
        SDL_LockMutex(rtc->mutex);
        const bool have = desktop_ai_audio_pop_ready(&rtc->ai_downlink, rtc->generation,
                                                     now, tail_ms, &packet);
        SDL_UnlockMutex(rtc->mutex);
        if (!have) break;
        int16_t pcm[DESKTOP_AI_OPUS_MAX_DECODE_SAMPLES];
        const int decoded = opus_decode(rtc->opus, packet.bytes, packet.length,
                                        pcm, DESKTOP_AI_OPUS_MAX_DECODE_SAMPLES, 0);
        if (decoded <= 0 || decoded > DESKTOP_AI_OPUS_MAX_DECODE_SAMPLES) continue;
        SDL_LockMutex(rtc->mutex);
        const uint32_t pause_ms = xiaotai_audio_pause_plan(
            &rtc->ai_downlink.pause, packet.media_ts_ms, packet.stream_id,
            (uint32_t)decoded, 0U);
        if (pause_ms > 0) xiaotai_audio_pause_stats_add(&rtc->ai_downlink.pause_stats, pause_ms);
        SDL_UnlockMutex(rtc->mutex);
        if (pause_ms > 0 && !cfg.speaker_muted && cfg.volume > 0) {
            static const int16_t silence[DESKTOP_AI_AUDIO_FRAME_SAMPLES] = {0};
            uint32_t remaining = pause_ms;
            while (remaining >= 20U) {
                if (!SDL_PutAudioStreamData(rtc->output, silence, sizeof(silence))) break;
                remaining -= 20U;
            }
        }
        apply_speaker_gain(pcm, (unsigned)decoded, &cfg);
        if (!SDL_PutAudioStreamData(rtc->output, pcm, (int)(decoded * (int)sizeof(int16_t)))) {
            xiaotai_device_ai_audio(&session->ai, true, false, now);
            return;
        }
        SDL_LockMutex(rtc->mutex);
        xiaotai_audio_buffer_written(&rtc->ai_downlink.playout,
                                     (uint32_t)(decoded / 16), now);
        SDL_UnlockMutex(rtc->mutex);
        if (++rtc->ai_played_frames == 1)
            SDL_Log("AI voice first PCM submitted, generation %u", rtc->generation);
    }

    /* Uplink 16 kHz mono 20 ms (320 samples) A-law stream 1. */
    if (!rtc->ai_uplink_enabled || !rtc->connection || !rtc->input) return;
    int16_t up_pcm[DESKTOP_AI_AUDIO_FRAME_SAMPLES];
    const int available = SDL_GetAudioStreamAvailable(rtc->input);
    if (available < 0) {
        xiaotai_device_ai_audio(&session->ai, false, true, now);
    } else if (available >= (int)(sizeof(up_pcm) * XIAOTAI_UPLINK_MAX_AGE_MS / 20U)) {
        SDL_ClearAudioStream(rtc->input);
    } else if (available >= (int)sizeof(up_pcm) &&
               SDL_GetAudioStreamData(rtc->input, up_pcm, sizeof(up_pcm)) == sizeof(up_pcm)) {
        if (!cfg.mic_muted) {
            apply_mic_gain(up_pcm, DESKTOP_AI_AUDIO_FRAME_SAMPLES, cfg.mic_sensitivity);
            uint8_t encoded[DESKTOP_AI_AUDIO_FRAME_SAMPLES];
            for (unsigned i = 0; i < DESKTOP_AI_AUDIO_FRAME_SAMPLES; ++i)
                encoded[i] = encode_alaw(up_pcm[i]);
            const TIRTCFRAMEINFO frame = {
                .stream_id = rtc->ai_media.up_audio_stream_id,
                .media = TIRTC_AUDIO_ALAW,
                .flags = TIRTC_AUDIOSAMPLE_16K16B1C,
                .ts = now,
                .length = sizeof(encoded),
            };
            const int result = rtc->send_audio(rtc->connection, &frame, encoded);
            if (!result && ++rtc->ai_tx_frames == 1)
                SDL_Log("AI voice first SDK tx, generation %u", rtc->generation);
            if (result && result != TIRTC_E_BUSY)
                xiaotai_device_ai_closed(&session->ai, rtc->generation, true, now);
        }
    }
}

void desktop_tirtc_poll(desktop_tirtc_t *rtc, desktop_thing_session_t *session, uint32_t now)
{
    sdk_event_t events[SESSION_EVENTS];
    SDL_LockMutex(rtc->mutex);
    const unsigned count = rtc->event_count;
    const bool overflow = rtc->overflow;
    for (unsigned i = 0; i < count; ++i) events[i] = rtc->events[(rtc->event_head + i) % SESSION_EVENTS];
    rtc->event_head = rtc->event_count = 0;
    rtc->overflow = false;
    SDL_UnlockMutex(rtc->mutex);
    if (overflow) {
        desktop_thing_session_rtc_ready(session, false, now);
        close_library_session(rtc);
        return;
    }
    xiaotai_device_core_t *core = &session->core;
    for (unsigned i = 0; i < count; ++i) {
        const sdk_event_t event = events[i];
        if (event.kind == SDK_STARTED || event.kind == SDK_STOPPED) {
            desktop_thing_session_rtc_ready(session, event.kind == SDK_STARTED, now);
        } else if (event.kind == SDK_UNEXPECTED_INBOUND) {
            if (event.connection && event.connection != rtc->connection) rtc->disconnect(event.connection);
        } else if (event.kind == SDK_CONNECTED) {
            if (event.ticket < rtc->first_ticket || (event.connection == rtc->connection && rtc->connection))
                continue;
            const bool call_expecting = rtc->mode == RTC_MODE_CALL &&
                                        core->runtime.state == XIAOTAI_STATE_CALL_CONNECTING;
            const bool ai_expecting = rtc->mode == RTC_MODE_AI &&
                                      core->runtime.state == XIAOTAI_STATE_AI_CONNECTING;
            if (event.ticket != rtc->ticket || (!call_expecting && !ai_expecting)) {
                if (event.connection) rtc->disconnect(event.connection);
                continue;
            }
            const uint32_t generation = rtc->generation;
            if (event.error || !event.connection) {
                if (ai_expecting) xiaotai_device_ai_connected(&session->ai, generation, false, now);
                else xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_FAILED, now);
                continue;
            }
            SDL_LockMutex(rtc->mutex);
            rtc->connection = event.connection;
            SDL_UnlockMutex(rtc->mutex);
            if (ai_expecting) {
                xiaotai_device_ai_connected(&session->ai, generation, true, now);
            } else {
                if (rtc->subscribe_audio(event.connection, rtc->media.down_audio_stream_id) < 0 ||
                    !send_accept(rtc, core->call.device.room_id)) {
                    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_FAILED, now);
                    continue;
                }
                xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_TRANSPORT_READY, now);
                xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_DOWNLINK_READY, now);
            }
        } else if (event.kind == SDK_SUBSCRIBED) {
            if (event.mode == RTC_MODE_CALL)
                xiaotai_device_core_call_event(core, event.generation, XIAOTAI_DEVICE_CALL_UPLINK_READY, now);
        } else if (event.kind == SDK_AI_COMMAND) {
            ai_command_slot_t cmd;
            SDL_LockMutex(rtc->mutex);
            cmd = rtc->ai_cmds[event.cmd_slot % AI_CMD_QUEUE];
            SDL_UnlockMutex(rtc->mutex);
            if (cmd.generation == event.generation && cmd.length > 0) {
                xiaotai_device_ai_command(&session->ai, event.generation, cmd.json,
                                          cmd.length, &session->contacts, now);
            }
        } else if (event.kind == SDK_CONNECTION_ERROR) {
            if (event.mode == RTC_MODE_AI) {
                SDL_LockMutex(rtc->mutex);
                if (rtc->connection == event.connection) rtc->connection = NULL;
                rtc->ai_uplink_enabled = false;
                SDL_UnlockMutex(rtc->mutex);
                xiaotai_device_ai_closed(&session->ai, event.generation, true, now);
            } else {
                xiaotai_device_core_call_event(core, event.generation, XIAOTAI_DEVICE_CALL_FAILED, now);
            }
        } else if (event.kind == SDK_CLOSED) {
            if (event.mode == RTC_MODE_AI) {
                SDL_LockMutex(rtc->mutex);
                if (event.generation == rtc->generation && event.connection && event.connection == rtc->connection) {
                    rtc->connection = NULL;
                    rtc->ai_uplink_enabled = false;
                }
                SDL_UnlockMutex(rtc->mutex);
                xiaotai_device_ai_closed(&session->ai, event.generation, false, now);
            } else {
                if (event.generation == rtc->generation && event.connection && event.connection == rtc->connection) {
                    SDL_LockMutex(rtc->mutex);
                    rtc->connection = NULL;
                    rtc->mode = RTC_MODE_NONE;
                    rtc->ticket = 0;
                    rtc->generation = rtc->downlink.head = rtc->downlink.count = 0;
                    SDL_UnlockMutex(rtc->mutex);
                    stop_audio(rtc);
                }
                xiaotai_device_core_call_event(core, event.generation, XIAOTAI_DEVICE_CALL_CLOSED, now);
            }
        }
    }
    if (rtc->mode == RTC_MODE_AI) run_ai_audio(rtc, session, now);
    else run_call_audio(rtc, core, now);
}

void desktop_tirtc_destroy(desktop_tirtc_t *rtc)
{
    if (!rtc) return;
    if (rtc->initialized) close_library_session(rtc);
    if (rtc->mutex) SDL_DestroyMutex(rtc->mutex);
    if (rtc->library && !rtc->keep_library) SDL_UnloadObject(rtc->library);
    if (rtc->companion && !rtc->keep_library) SDL_UnloadObject(rtc->companion);
    SDL_free(rtc);
}
