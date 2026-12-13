#include "desktop_tirtc.h"
#include "desktop_debug.h"
#include "starter_playback_scope.h"
#if XIAOTAI_DESKTOP_VIDEO
#include "desktop_video.h"
#endif
#include "desktop_aec.h"
#include "desktop_ai_audio_queue.h"
#include "desktop_call_audio_queue.h"

#include <SDL3/SDL.h>
#include <cJSON.h>
#include <openssl/crypto.h>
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
    SDK_STARTED, SDK_STOPPED, SDK_CONNECTED, SDK_INBOUND, SDK_CONFIRM, SDK_ROOM_COMMAND,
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
    char json[4096];
} sdk_event_t;

typedef struct {
    uint32_t generation;
    uint16_t length;
    char json[AI_CMD_MAX_LEN];
} ai_command_slot_t;

#if XIAOTAI_DESKTOP_VIDEO
// Reserve one handshake per viewer so simultaneous reloads can overlap.
// Only subscribed viewers count against the four-viewer product limit.
enum { WATCH_LIMIT=4, WATCH_SLOTS=WATCH_LIMIT*2 };
typedef struct {
    tirtc_conn_t handle;
    uint64_t order;
    uint32_t since;
    bool admitted, audio, video, waiting_idr, closed, failed, had_media;
} watch_peer_t;
#endif

struct desktop_tirtc {
    SDL_SharedObject *library;
    SDL_SharedObject *companion;
    SDL_Mutex *mutex;
    __typeof__(&TiRtcInit) init;
    __typeof__(&TiRtcUninit) uninit;
    __typeof__(&TiRtcSetOption) option;
    void (*log_level)(int);
    int applied_level;
    __typeof__(&TiRtcGetVersion) version;
    __typeof__(&TiRtcStart) start;
    __typeof__(&TiRtcStop) stop;
    __typeof__(&TiRtcServiceRequest) service_request;
    xiaotai_media_mode_t channel;
    bool room_speaking;
    tirtc_conn_t early_confirm, pending_connection;
    bool waiting_peer, peer_subscribed;
    bool wide, wide_local, wide_peer;
    char confirmed_room[XIAOTAI_CALL_ROOM_ID_SIZE];
    __typeof__(&TiRtcConnect) connect;
    __typeof__(&TiRtcWhipConnect) whip_connect;
    __typeof__(&TiRtcDisconnect) disconnect;
    __typeof__(&TiRtcSubscribeAudio) subscribe_audio;
    __typeof__(&TiRtcSendAudioStream) send_audio;
#if XIAOTAI_DESKTOP_VIDEO
    __typeof__(&TiRtcSendVideoStream) send_video;
    __typeof__(&TiRtcSubscribeVideo) subscribe_video;
    __typeof__(&TiRtcGetSendBufferUsed) buffer_used;
    uint8_t *packet;
    unsigned video_tx, video_rx, video_dropped;
    __typeof__(&TiRtcRequestKeyFrame) request_key;
    uint64_t resume_after, next_key;
    xiaotai_media_contract_t live;
    watch_peer_t viewers[WATCH_SLOTS];
    uint64_t watch_order, controller_order;
    bool watch_audio, watch_subscribed, device_video_requested;
    bool video_on, video_paused, force_video_key;
#endif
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
    desktop_aec_t *aec;
    OpusDecoder *opus;
    unsigned sent_frames, played_frames, voice_rx, voice_rejected;
    TIRTCFRAMEINFO first_rejected;
    uint8_t visit_rx[14];
    uint32_t visit_rx_gen, visit_rx_at, visit_tx_gen, visit_tx_at;
    starter_playback_scope_t scope;
    uint32_t ai_tx_frames, ai_rx_frames, ai_played_frames;
    char pending_peer[1536];
    char pending_token[2048];
    bool ai_audio_subscribed;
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

#if XIAOTAI_DESKTOP_VIDEO
// All peer state is protected by rtc->mutex. Only the worker calls SDK
// functions, always outside that mutex (SDK callbacks can be synchronous).
static watch_peer_t *watch_find(desktop_tirtc_t *rtc, tirtc_conn_t handle)
{
    if (handle) for (unsigned i=0;i<WATCH_SLOTS;++i)
        if (rtc->viewers[i].handle==handle) return &rtc->viewers[i];
    return NULL;
}

// SDK callbacks may race. Keep a pending subscription inert until accepted.
static watch_peer_t *watch_reserve(desktop_tirtc_t *rtc, tirtc_conn_t handle, int stream, bool video)
{
    if (!handle || !rtc->audio_settings.allow_watch || rtc->waiting_peer ||
        (rtc->generation && (rtc->mode!=RTC_MODE_CALL || rtc->channel!=XIAOTAI_MEDIA_MODE_STREAM))) return NULL;
    xiaotai_media_contract_get(XIAOTAI_MEDIA_MODE_STREAM,&rtc->live);
    if (stream>=0 && stream!=(video ? rtc->live.up_video_stream_id : rtc->live.up_audio_stream_id)) return NULL;
    watch_peer_t *peer=watch_find(rtc,handle);
    if (peer && !peer->closed) return peer;
    if (peer && stream>=0) return NULL;
    for (unsigned i=0;i<WATCH_SLOTS;++i) {
        if (!peer) {
            if (rtc->viewers[i].handle && !rtc->viewers[i].closed) continue;
            peer=&rtc->viewers[i];
        }
        *peer=(watch_peer_t){.handle=handle,.since=(uint32_t)SDL_GetTicks()};
        return peer;
    }
    return NULL;
}

// Called under rtc->mutex. A new subscription can arrive before the next
// worker poll, so revoke capture at the edge, even when audio continues.
static void revoke_last_video(desktop_tirtc_t *rtc)
{
    if (rtc->mode != RTC_MODE_CALL || rtc->channel != XIAOTAI_MEDIA_MODE_STREAM) return;
    for (unsigned i = 0; i < WATCH_SLOTS; ++i) {
        const watch_peer_t *peer = &rtc->viewers[i];
        if (peer->handle && peer->admitted && peer->video && !peer->closed && !peer->failed) return;
    }
    desktop_debug_video(false, false);
}

static bool watch_subscribe(desktop_tirtc_t *rtc, watch_peer_t *peer, bool video)
{
    if (!rtc->audio_settings.allow_watch || peer->closed || peer->failed) return false;
    unsigned count=0;
    for (unsigned i=0;i<WATCH_SLOTS;++i) {
        watch_peer_t *other=&rtc->viewers[i];
        if (other!=peer && !other->closed && (other->video || other->audio)) ++count;
    }
    if (count>=WATCH_LIMIT) { SDL_LogWarn(SDL_LOG_CATEGORY_CUSTOM, "H5 subscription at viewer limit"); return false; }
    peer->had_media=true;
    if (video) {
        peer->video=true;
        peer->waiting_idr=true;
        if (rtc->video_on) rtc->force_video_key=true;
    } else peer->audio=true;
    return true;
}
#endif

static void sdk_accepted(tirtc_conn_t connection)
{
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        if (rtc->waiting_peer && !rtc->connection && !rtc->pending_connection)
            rtc->pending_connection = connection;
#if XIAOTAI_DESKTOP_VIDEO
        if (connection && rtc->audio_settings.allow_watch && !rtc->waiting_peer &&
            (!rtc->generation || (rtc->mode==RTC_MODE_CALL && rtc->channel==XIAOTAI_MEDIA_MODE_STREAM))) {
            watch_peer_t *peer=watch_reserve(rtc,connection,-1,false);
            if (peer) {
                if (!peer->admitted) peer->order=++rtc->watch_order;
                peer->admitted=true;
                peer->since=(uint32_t)SDL_GetTicks();
                SDL_UnlockMutex(rtc->mutex);
                end_callback();
                return;
            }
        }
#endif
        enqueue_locked(rtc, (sdk_event_t){.kind = SDK_INBOUND, .connection = connection,
                                          .generation = rtc->generation});
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static void sdk_connected(int error, tirtc_conn_t connection, void *scope)
{
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        if (!error && !rtc->connection && rtc->ticket == (uintptr_t)scope)
            rtc->pending_connection = connection;
        enqueue_locked(rtc, (sdk_event_t){.kind = SDK_CONNECTED, .connection = connection,
                                          .error = error, .ticket = (uintptr_t)scope});
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

static void connection_event(sdk_event_kind_t kind, tirtc_conn_t connection, int error, int stream)
{
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
#if XIAOTAI_DESKTOP_VIDEO
        watch_peer_t *peer=watch_find(rtc,connection);
        if (peer) {
            if (stream < 0) {
                if (kind==SDK_CLOSED) peer->closed=true;
                else peer->failed=true;
                revoke_last_video(rtc);
            }
            else if (stream == rtc->live.up_audio_stream_id) peer->audio=false;
            SDL_UnlockMutex(rtc->mutex);
            end_callback();
            return;
        }
#endif
        if (stream==12 && connection && (rtc->connection==connection || rtc->pending_connection==connection)) rtc->wide_peer=false;
        const uint8_t expected_stream = rtc->mode == RTC_MODE_AI ?
            rtc->ai_media.up_audio_stream_id : rtc->media.up_audio_stream_id;
        if (connection && (rtc->connection == connection || rtc->pending_connection == connection) &&
            rtc->generation && (stream < 0 || expected_stream == (uint8_t)stream))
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
        if (stream==12 && connection && (rtc->connection==connection || rtc->pending_connection==connection) &&
            rtc->mode==RTC_MODE_CALL && rtc->channel==XIAOTAI_MEDIA_MODE_DEVICE_CALL && rtc->generation && rtc->wide) {
            rtc->wide_peer=true;
            SDL_UnlockMutex(rtc->mutex);
            end_callback();
            return 0;
        }
        const uint8_t expected = rtc->mode == RTC_MODE_AI ?
            rtc->ai_media.up_audio_stream_id : rtc->media.up_audio_stream_id;
        accepted = connection && (rtc->connection == connection || rtc->pending_connection == connection) &&
                   rtc->generation && expected == stream;
#if XIAOTAI_DESKTOP_VIDEO
        watch_peer_t *peer=watch_find(rtc,connection);
        if (!peer && !accepted) peer=watch_reserve(rtc,connection,stream,false);
        if (peer) {
            accepted=stream==rtc->live.up_audio_stream_id && watch_subscribe(rtc,peer,false);
        } else
#endif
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

#if XIAOTAI_DESKTOP_VIDEO
// A subscription can arrive between the WHIP callback and the network
// worker consuming it. A subscription alone never authorizes a camera.
// The worker also checks the call type or local web-viewing permission.
static int video_control(tirtc_conn_t connection, uint8_t stream, bool pause, bool key_only)
{
    desktop_tirtc_t *rtc = begin_callback();
    bool accepted = false;
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        accepted = connection && rtc->mode == RTC_MODE_CALL && rtc->generation &&
                   (rtc->channel == XIAOTAI_MEDIA_MODE_WECHAT_VOIP ||
                    rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL) &&
                   (connection == rtc->pending_connection || connection == rtc->connection) &&
                   rtc->media.up_video_stream_id == stream;
        watch_peer_t *peer=watch_find(rtc,connection);
        if (!peer && !accepted && !pause && !key_only) peer=watch_reserve(rtc,connection,stream,true);
        if (!accepted && !pause && !key_only && stream==11 && (!peer || peer->closed))
            SDL_LogWarn(SDL_LOG_CATEGORY_CUSTOM, "H5 no eligible slot closed=%d allowed=%d waiting=%d mode=%d channel=%d",
                    peer && peer->closed,rtc->audio_settings.allow_watch,rtc->waiting_peer,rtc->mode,rtc->channel);
        if (peer && stream==rtc->live.up_video_stream_id && !peer->closed) {
            if (pause) {
                peer->video = false;
                accepted = true;
                revoke_last_video(rtc);
            }
            else if (key_only) {
                if (peer->video) rtc->force_video_key=peer->waiting_idr=accepted=true;
            } else accepted=watch_subscribe(rtc,peer,true);
        } else if (accepted) {
            if (!key_only) {
                rtc->video_paused = pause;
                if (rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL)
                    rtc->device_video_requested = !pause;
            }
            if (pause && rtc->video_on) desktop_debug_video(false, true);
            if (!pause && rtc->video_on) rtc->force_video_key = true;
        }
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
    if (!key_only) SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "Video peer subscription stream=%u enabled=%d accepted=%d",stream,!pause,accepted);
    return accepted ? 0 : -1;
}

static int sdk_subscribe_video(tirtc_conn_t c, uint8_t stream)
{
    return video_control(c,stream,false,false);
}
static void sdk_unsubscribe_video(tirtc_conn_t c, uint8_t stream)
{
    (void)video_control(c,stream,true,false);
}
static void sdk_request_key_frame(tirtc_conn_t c, uint8_t stream)
{
    (void)video_control(c,stream,false,true);
}

static void sdk_video(tirtc_conn_t connection, const TIRTCFRAMEINFO *frame, void *payload)
{
    if (!frame || !payload || !frame->length ||
        frame->length > DESKTOP_VIDEO_MAX) return;
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        if (rtc->video_on && rtc->connection == connection && rtc->generation &&
            ((rtc->channel == XIAOTAI_MEDIA_MODE_WECHAT_VOIP && frame->media == TIRTC_VIDEO_H264) ||
             (rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL && frame->media == TIRTC_VIDEO_JPEG)) &&
            frame->stream_id == rtc->media.down_video_stream_id) {
            desktop_video_receive(rtc->generation, payload, frame->length);
            desktop_debug_packet(DBG_VIDEO_RX,frame->media,payload,frame->length);
            ++rtc->video_rx;
        }
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}
#endif

static void sdk_audio(tirtc_conn_t connection, const TIRTCFRAMEINFO *frame, void *payload)
{
    if (!frame || !payload) return;
    desktop_tirtc_t *rtc = begin_callback();
    if (rtc && !rtc->stopping) {
        SDL_LockMutex(rtc->mutex);
        bool receive=connection && rtc->connection==connection && rtc->generation;
#if XIAOTAI_DESKTOP_VIDEO
        if (receive && rtc->mode==RTC_MODE_CALL && rtc->channel==XIAOTAI_MEDIA_MODE_STREAM) {
            watch_peer_t *peer=watch_find(rtc,connection);
            receive=rtc->watch_subscribed && rtc->audio_settings.allow_watch &&
                    peer && peer->admitted && peer->order==rtc->controller_order && !peer->closed && !peer->failed;
        }
#endif
        if (receive) {
            if (rtc->mode == RTC_MODE_CALL) {
                if (rtc->channel==XIAOTAI_MEDIA_MODE_DEVICE_CALL && rtc->wide_local &&
                    frame->stream_id==12 && frame->media==TIRTC_AUDIO_ALAW &&
                    frame->flags==TIRTC_AUDIOSAMPLE_16K16B1C && frame->length==2*AUDIO_SAMPLES) {
                    desktop_call_audio_block(&rtc->downlink,rtc->generation,(uint32_t)SDL_GetTicks(),payload,true);
                    desktop_debug_packet(DBG_AUDIO_RX,frame->media,payload,frame->length);
                    ++rtc->voice_rx;
                } else if (frame->media == TIRTC_AUDIO_ALAW && frame->flags == TIRTC_AUDIOSAMPLE_8K16B1C &&
                    frame->stream_id == rtc->media.down_audio_stream_id &&
                    desktop_call_audio_receive(&rtc->downlink, rtc->generation, (uint32_t)SDL_GetTicks(),
                                               payload, frame->length)) {
                    desktop_debug_packet(DBG_AUDIO_RX,frame->media,payload,frame->length);
                    ++rtc->voice_rx;
                } else if (++rtc->voice_rejected == 1) {
                    rtc->first_rejected = *frame;
                }
            } else if (rtc->mode == RTC_MODE_AI &&
                       frame->media == TIRTC_AUDIO_OPUS &&
                       frame->flags == TIRTC_AUDIOSAMPLE_16K16B1C &&
                       frame->stream_id == rtc->ai_media.down_audio_stream_id &&
                       frame->length > 0 && frame->length <= DESKTOP_AI_AUDIO_MAX_BYTES) {
                if (desktop_ai_audio_push(&rtc->ai_downlink, rtc->generation,
                                          (uint32_t)SDL_GetTicks(), frame->ts,
                                          frame->stream_id, payload, frame->length)) {
                    desktop_debug_packet(DBG_AUDIO_RX,frame->media,payload,frame->length);
                    ++rtc->ai_rx_frames;
                }
            }
        }
        SDL_UnlockMutex(rtc->mutex);
    }
    end_callback();
}

/* S3 script mailbox: XAM1, six-byte package ID and a little-endian word. */
enum { VISIT_COMMAND = 0x18001U };

bool desktop_tirtc_visit(desktop_tirtc_t *rtc, uint32_t generation,
                         const uint8_t *out, uint8_t in[14], uint32_t now)
{
    memset(in, 0, 14);
    SDL_LockMutex(rtc->mutex);
    const bool active = generation && generation == rtc->generation && !rtc->stopping &&
        rtc->mode == RTC_MODE_CALL && rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL && rtc->connection;
    if (active && rtc->visit_rx_gen == generation && now - rtc->visit_rx_at <= 1000U)
        memcpy(in, rtc->visit_rx, 14);
    const bool send = active && out && (rtc->visit_tx_gen != generation || now - rtc->visit_tx_at >= 200U);
    tirtc_conn_t connection = rtc->connection;
    if (send) {
        rtc->visit_tx_at = now;
        rtc->visit_tx_gen = generation;
    }
    SDL_UnlockMutex(rtc->mutex);
    return send && rtc->send_command(connection, VISIT_COMMAND, out, 14) > 0;
}

static void sdk_command(tirtc_conn_t connection, uint32_t command, const void *data, uint32_t length)
{
    if (command == VISIT_COMMAND) {
        if (length != 14 || !data || memcmp(data, "XAM1", 4)) return;
        desktop_tirtc_t *rtc = begin_callback();
        if (rtc) {
            SDL_LockMutex(rtc->mutex);
            if (!rtc->stopping && connection && rtc->connection == connection &&
                rtc->mode == RTC_MODE_CALL && rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL) {
                memcpy(rtc->visit_rx, data, 14);
                rtc->visit_rx_gen = rtc->generation;
                rtc->visit_rx_at = (uint32_t)SDL_GetTicks();
            }
            SDL_UnlockMutex(rtc->mutex);
        }
        end_callback();
        return;
    }
    if (command == ACCEPT_COMMAND || command == HANGUP_COMMAND)
        SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "RTC call command=0x%x bytes=%u",command,length);
    if (command == ACCEPT_COMMAND || (command & ~1U) == XIAOTAI_ROOM_COMMAND) {
        sdk_event_t event = {.kind = command == ACCEPT_COMMAND ? SDK_CONFIRM : SDK_ROOM_COMMAND,
                             .connection = connection};
        if (length >= sizeof(event.json) || (length && !data)) return;
        if (length) memcpy(event.json, data, length);
        enqueue(event);
        return;
    }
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
#if XIAOTAI_DESKTOP_VIDEO
    .on_video = sdk_video, .on_subscribe_video = sdk_subscribe_video,
    .on_unsubscribe_video = sdk_unsubscribe_video, .on_request_key_frame = sdk_request_key_frame,
#endif
    .on_unsubscribe_audio = sdk_unsubscribe, .on_audio = sdk_audio,
    .on_command = sdk_command,
};

static bool set_string(desktop_tirtc_t *rtc, TIRTCOPTION option, const char *value)
{
    if (!value || !*value) return false;
    /* Match starter_tirtc.c: TiRTC copies C-string options with trailing NUL. */
    return rtc->option(option, value, (uint32_t)strlen(value) + 1U) == 0;
}

static void stop_audio(desktop_tirtc_t *rtc)
{
#if XIAOTAI_DESKTOP_VIDEO
    if (rtc->video_on) {
        SDL_LockMutex(rtc->mutex);
        rtc->video_on = false;
        SDL_UnlockMutex(rtc->mutex);
        desktop_video_stop();
        SDL_free(rtc->packet);
        rtc->packet = NULL;
        SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM, "Video stop tx=%u rx=%u dropped=%u",rtc->video_tx,rtc->video_rx,rtc->video_dropped);
    }
#endif
    desktop_aec_destroy(rtc->aec);
    rtc->aec = NULL;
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
    if (!stopped) SDL_LogError(SDL_LOG_CATEGORY_CUSTOM, "TiRTC stop did not complete; restart required");
    SDL_LockSpinlock(&callback_gate);
    sdk_reserved = false;
    SDL_UnlockSpinlock(&callback_gate);
    rtc->starting = rtc->initialized = false;
    SDL_LockMutex(rtc->mutex);
    rtc->connection = rtc->pending_connection = NULL;
    rtc->waiting_peer = false;
#if XIAOTAI_DESKTOP_VIDEO
    memset(rtc->viewers,0,sizeof(rtc->viewers));
#endif
    rtc->mode = RTC_MODE_NONE;
    desktop_debug_end();
    rtc->generation = 0;
    rtc->ticket = 0;
    rtc->event_head = rtc->event_count = rtc->downlink.head = rtc->downlink.count = 0;
    rtc->ai_audio_subscribed = false;
    OPENSSL_cleanse(rtc->pending_peer, sizeof(rtc->pending_peer));
    OPENSSL_cleanse(rtc->pending_token, sizeof(rtc->pending_token));
    desktop_ai_audio_reset(&rtc->ai_downlink);
    rtc->overflow = false;
    SDL_UnlockMutex(rtc->mutex);
}

bool desktop_tirtc_restart_required(void)
{
    SDL_LockSpinlock(&callback_gate);
    const bool required = sdk_quarantined;
    SDL_UnlockSpinlock(&callback_gate);
    return required;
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
#if XIAOTAI_DESKTOP_VIDEO
    const int max_connections = WATCH_SLOTS;
#else
    const int max_connections = 2;
#endif
    if (rtc->initialized && set_string(rtc, TIRTC_OPT_SERVICE_ENDPOINT, endpoint) &&
        set_string(rtc, TIRTC_OPT_DEVICE_SECRET_KEY, identity->key) &&
        set_string(rtc, TIRTC_OPT_CLIENT_ID, identity->rtc_client[0] ? identity->rtc_client : identity->mac) &&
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
#if XIAOTAI_DESKTOP_VIDEO
    if (!settings->allow_watch && rtc->mode == RTC_MODE_CALL && rtc->channel == XIAOTAI_MEDIA_MODE_STREAM)
        desktop_debug_video(false, false);
#endif
    rtc->audio_settings = *settings;
    SDL_UnlockMutex(rtc->mutex);
}

static void get_ai_stats(void *context, uint32_t *tx_frames, uint32_t *rx_frames, uint32_t *columns)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc) return;
    SDL_LockMutex(rtc->mutex);
    if (tx_frames) *tx_frames = rtc->ai_tx_frames;
    if (rx_frames) *rx_frames = rtc->ai_rx_frames;
    if (columns) {
        starter_playback_waveform_t wave;
        starter_playback_scope_read(&rtc->scope, (uint32_t)SDL_GetTicks(), rtc->generation,
                                    rtc->mode == RTC_MODE_AI, &wave);
        *columns = wave.columns;
    }
    SDL_UnlockMutex(rtc->mutex);
}

/* The callee can subscribe synchronously before the worker sees SDK_INBOUND.
 * Reserve only the device stream. Audio still requires the matching room ack. */
static bool await_device(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    SDL_LockMutex(rtc->mutex);
    bool free_slot = !rtc->connection && !rtc->generation;
    if (free_slot) {
        rtc->mode = RTC_MODE_CALL;
        rtc->channel = XIAOTAI_MEDIA_MODE_DEVICE_CALL;
        xiaotai_media_contract_get(rtc->channel, &rtc->media);
        rtc->generation = generation;
        desktop_debug_begin(generation);
        rtc->wide = desktop_debug_wide();
        rtc->wide_local = rtc->wide_peer = false;
        rtc->waiting_peer = true;
#if XIAOTAI_DESKTOP_VIDEO
        rtc->next_key = 0;
        rtc->device_video_requested = rtc->video_paused = rtc->force_video_key = false;
#endif
        rtc->peer_subscribed = false;
        rtc->pending_connection = NULL;
        rtc->confirmed_room[0] = 0;
        rtc->voice_rx = rtc->voice_rejected = rtc->played_frames = rtc->sent_frames = 0;
    }
    SDL_UnlockMutex(rtc->mutex);
    return free_slot;
}

static bool connect_voice(void *context, uint32_t generation, const char *peer, const char *token,
                          xiaotai_media_mode_t channel)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || !peer || !token ||
        strlen(peer) >= sizeof(rtc->pending_peer) || strlen(token) >= sizeof(rtc->pending_token))
        return false;
    SDL_LockMutex(rtc->mutex);
    const bool available = !rtc->connection && !rtc->generation && last_ticket != UINTPTR_MAX;
    uintptr_t ticket = 0;
    if (available) {
        rtc->voice_rx = rtc->voice_rejected = rtc->played_frames = rtc->sent_frames = 0;
        rtc->channel = channel;
        rtc->wide = channel==XIAOTAI_MEDIA_MODE_DEVICE_CALL && desktop_debug_wide();
        rtc->wide_local = rtc->wide_peer = false;
#if XIAOTAI_DESKTOP_VIDEO
        rtc->next_key = 0;
        rtc->device_video_requested = rtc->video_paused = rtc->force_video_key = false;
#endif
        rtc->early_confirm = NULL;
        rtc->room_speaking = false;
        xiaotai_media_contract_get(channel, &rtc->media);
        rtc->mode = RTC_MODE_CALL;
        rtc->generation = generation;
        desktop_debug_begin(generation);
        rtc->ticket = ticket = ++last_ticket;
        SDL_strlcpy(rtc->pending_peer, peer, sizeof(rtc->pending_peer));
        SDL_strlcpy(rtc->pending_token, token, sizeof(rtc->pending_token));
    }
    SDL_UnlockMutex(rtc->mutex);
    if (!available) return false;
    if ((channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL ? rtc->connect : rtc->whip_connect)(rtc->pending_peer, rtc->pending_token, sdk_connected, (void *)ticket) == 0) return true;
    SDL_LockMutex(rtc->mutex);
    if (rtc->generation == generation) {
        rtc->mode = RTC_MODE_NONE;
        desktop_debug_finish(rtc->generation);
        rtc->generation = 0;
        rtc->ticket = 0;
        OPENSSL_cleanse(rtc->pending_peer, sizeof(rtc->pending_peer));
        OPENSSL_cleanse(rtc->pending_token, sizeof(rtc->pending_token));
    }
    SDL_UnlockMutex(rtc->mutex);
    return false;
}

static bool connect_rtc(void *context, uint32_t generation, const char *peer, const char *token)
{
    return connect_voice(context, generation, peer, token, XIAOTAI_MEDIA_MODE_DEVICE_CALL);
}

static bool connect_whip(void *context, uint32_t generation, const char *peer, const char *token, bool room)
{
    return connect_voice(context, generation, peer, token,
                         room ? XIAOTAI_MEDIA_MODE_ROOM : XIAOTAI_MEDIA_MODE_WECHAT_VOIP);
}

static bool room_connected(void *context)
{
    desktop_tirtc_t *rtc = context;
    return rtc->mode == RTC_MODE_CALL && rtc->channel == XIAOTAI_MEDIA_MODE_ROOM && rtc->connection;
}

static int room_send(void *context, uint32_t command, const void *data, uint32_t length)
{
    desktop_tirtc_t *rtc = context;
    return room_connected(rtc) ? rtc->send_command(rtc->connection, command, data, length) : -1;
}

static void room_uplink(void *context, bool enabled)
{
    desktop_tirtc_t *rtc = context;
    if (!room_connected(rtc)) return;
    if (rtc->input) SDL_ClearAudioStream(rtc->input);
    rtc->room_speaking = enabled;
}

static void reject_result(const char *body, void *context)
{
    (void)body;
    (void)context;
}

static void reject_voip(void *context, const char *body)
{
    desktop_tirtc_t *rtc = context;
    if (rtc->service_request)
        (void)rtc->service_request("/v1/wxvoip/reject", body, NULL, reject_result, NULL);
}

static bool connect_ai_whip(void *context, uint32_t generation, const char *peer, const char *token)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || !rtc->whip_connect || !peer || !token ||
        strlen(peer) >= sizeof(rtc->pending_peer) || strlen(token) >= sizeof(rtc->pending_token))
        return false;
    SDL_LockMutex(rtc->mutex);
    const bool available = !rtc->connection && !rtc->generation && last_ticket != UINTPTR_MAX;
    uintptr_t ticket = 0;
    if (available) {
        rtc->mode = RTC_MODE_AI;
        rtc->generation = generation;
        desktop_debug_begin(generation);
        rtc->ticket = ticket = ++last_ticket;
        atomic_flag_clear(&rtc->scope.lock);
        atomic_init(&rtc->scope.disabled, false);
        rtc->scope.valid = false;
        rtc->ai_tx_frames = rtc->ai_rx_frames = rtc->ai_played_frames = 0;
        rtc->ai_uplink_enabled = false;
        rtc->ai_audio_subscribed = false;
        /* TiRtcWhipConnect is asynchronous; retain stable copies until close. */
        SDL_strlcpy(rtc->pending_peer, peer, sizeof(rtc->pending_peer));
        SDL_strlcpy(rtc->pending_token, token, sizeof(rtc->pending_token));
        desktop_ai_audio_reset(&rtc->ai_downlink);
    }
    SDL_UnlockMutex(rtc->mutex);
    if (!available) return false;
    if (rtc->whip_connect(rtc->pending_peer, rtc->pending_token, sdk_connected, (void *)ticket) == 0) return true;
    SDL_LockMutex(rtc->mutex);
    if (rtc->generation == generation) {
        rtc->mode = RTC_MODE_NONE;
        desktop_debug_finish(rtc->generation);
        rtc->generation = 0;
        rtc->ticket = 0;
        OPENSSL_cleanse(rtc->pending_peer, sizeof(rtc->pending_peer));
        OPENSSL_cleanse(rtc->pending_token, sizeof(rtc->pending_token));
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
    const SDL_AudioSpec format = {SDL_AUDIO_S16, 1,
        rtc->channel==XIAOTAI_MEDIA_MODE_DEVICE_CALL && rtc->wide ? 16000 : (int)rtc->media.sample_rate_hz};
#if XIAOTAI_DESKTOP_AEC
    rtc->aec = desktop_aec_create(format.freq);
    if (!rtc->aec) {
        stop_audio(rtc);
        return false;
    }
#endif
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
#if XIAOTAI_DESKTOP_AEC
    rtc->aec = desktop_aec_create(16000);
    if (!rtc->aec) {
        stop_audio(rtc);
        return false;
    }
#endif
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
    rtc->ai_audio_subscribed = true;
    rtc->ai_uplink_enabled = false;
    SDL_UnlockMutex(rtc->mutex);
    return true;
}

static bool ai_send_command(void *context, uint32_t generation, const char *json, size_t length)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation ||
        !rtc->connection || !json || length == 0) return false;
    return rtc->send_command(rtc->connection, XIAOTAI_AI_COMMAND, json, (uint32_t)length) > 0;
}

static bool ai_start_uplink(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    if (!rtc || rtc->mode != RTC_MODE_AI || rtc->generation != generation ||
        !rtc->connection || !rtc->input || !rtc->output) return false;
    if (!rtc->ai_audio_subscribed) {
        if (rtc->subscribe_audio(rtc->connection, rtc->ai_media.down_audio_stream_id) < 0) return false;
        rtc->ai_audio_subscribed = true;
    }
    SDL_ClearAudioStream(rtc->input);
    rtc->ai_uplink_enabled = true;
    SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM, "AI voice session media opened generation=%u", generation);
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
    if (!matches) {
        SDL_UnlockMutex(rtc->mutex);
        return;
    }
    rtc->ai_uplink_enabled = false;
    rtc->connection = NULL;
    if (immediate) {
        rtc->connection = rtc->pending_connection = NULL;
        rtc->waiting_peer = false;
        rtc->mode = RTC_MODE_NONE;
        rtc->ticket = 0;
        desktop_debug_finish(rtc->generation);
        rtc->generation = 0;
        rtc->ai_audio_subscribed = false;
        OPENSSL_cleanse(rtc->pending_peer, sizeof(rtc->pending_peer));
        OPENSSL_cleanse(rtc->pending_token, sizeof(rtc->pending_token));
        desktop_ai_audio_reset(&rtc->ai_downlink);
    }
    SDL_UnlockMutex(rtc->mutex);
    if (immediate) stop_audio(rtc);
    if (conn) rtc->disconnect(conn);
    if (!immediate) {
        enqueue((sdk_event_t){.kind = SDK_CLOSED, .generation = generation, .mode = RTC_MODE_AI});
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM, "AI session generation=%u close immediate=%d tx=%u rx=%u played=%u",
            generation, immediate ? 1 : 0, rtc->ai_tx_frames, rtc->ai_rx_frames, rtc->ai_played_frames);
}

static void close_call(void *context, uint32_t generation)
{
    desktop_tirtc_t *rtc = context;
    SDL_LockMutex(rtc->mutex);
    if (rtc->mode != RTC_MODE_CALL || rtc->generation != generation) {
        SDL_UnlockMutex(rtc->mutex);
        return;
    }
    const bool room = rtc->channel == XIAOTAI_MEDIA_MODE_ROOM;
    const tirtc_conn_t connection = rtc->connection;
    rtc->downlink.count = 0;
    rtc->ticket = 0;
    desktop_debug_finish(rtc->generation);
    rtc->generation = 0;
    rtc->connection = rtc->pending_connection = NULL;
    rtc->waiting_peer = false;
    rtc->mode = RTC_MODE_NONE;
    OPENSSL_cleanse(rtc->pending_peer, sizeof(rtc->pending_peer));
    OPENSSL_cleanse(rtc->pending_token, sizeof(rtc->pending_token));
    SDL_UnlockMutex(rtc->mutex);
    stop_audio(rtc);
    if (connection && !room) {
        static const char reason[] = "{\"reason\":0}";
        rtc->send_command(connection, HANGUP_COMMAND, reason, sizeof(reason) - 1);
    }
    if (connection) rtc->disconnect(connection);
    SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM, "Voice close generation=%u stream=%u tx=%u rx=%u pcm20ms=%u rejected=%u",
            generation, rtc->media.up_audio_stream_id, rtc->sent_frames, rtc->voice_rx,
            rtc->played_frames, rtc->voice_rejected);
    if (rtc->voice_rejected) {
        const TIRTCFRAMEINFO f = rtc->first_rejected;
        SDL_LogWarn(SDL_LOG_CATEGORY_CUSTOM, "Voice rejected stream=%u media=%u flags=%u length=%u",
                    f.stream_id, f.media, f.flags, (unsigned)f.length);
    }
    if (room) return;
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
    IMPORT(service_request, TiRtcServiceRequest);
    IMPORT(connect, TiRtcConnect);
    IMPORT(whip_connect, TiRtcWhipConnect);
    IMPORT(disconnect, TiRtcDisconnect);
    IMPORT(subscribe_audio, TiRtcSubscribeAudio);
    IMPORT(send_audio, TiRtcSendAudioStream);
#if XIAOTAI_DESKTOP_VIDEO
    IMPORT(subscribe_video, TiRtcSubscribeVideo);
    IMPORT(send_video, TiRtcSendVideoStream);
    IMPORT(request_key, TiRtcRequestKeyFrame);
    IMPORT(buffer_used, TiRtcGetSendBufferUsed);
#endif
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
    rtc->log_level=(void (*)(int))SDL_LoadFunction(rtc->library,"TiRtcLogSetLevel");
    rtc->applied_level=-1;
    desktop_debug_sdk(true,rtc->log_level!=NULL);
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
        .await_device = await_device, .connect_whip = connect_whip, .room_connected = room_connected, .room_send = room_send,
        .room_uplink = room_uplink, .reject_voip = reject_voip,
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
    const bool sent = json && rtc->send_command(rtc->connection, ACCEPT_COMMAND, json, (uint32_t)strlen(json)) > 0;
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

static bool play_pcm(desktop_tirtc_t *rtc, const int16_t *pcm, int bytes)
{
#if XIAOTAI_DESKTOP_AEC
    const int queued = SDL_GetAudioStreamQueued(rtc->output);
    if (queued < 0) return false;
#endif
    if (!SDL_PutAudioStreamData(rtc->output, pcm, bytes)) return false;
    if (rtc->mode == RTC_MODE_AI)
        starter_playback_scope_publish_dots(&rtc->scope, pcm, bytes / sizeof(*pcm),
                                            (uint32_t)SDL_GetTicks(), rtc->generation);
#if XIAOTAI_DESKTOP_AEC
    desktop_aec_render(rtc->aec, pcm, bytes / 2, queued, SDL_GetTicks());
#endif
    return true;
}

#if XIAOTAI_DESKTOP_VIDEO
static bool watch_writable(const desktop_tirtc_t *rtc, const watch_peer_t *peer, bool video, bool key)
{
    return peer->admitted && !peer->closed && !peer->failed && rtc->audio_settings.allow_watch &&
           (video ? peer->video && (key || !peer->waiting_idr) : peer->audio);
}

static int watch_send(desktop_tirtc_t *rtc, TIRTCFRAMEINFO *frame, const void *bytes, bool video)
{
    int result=TIRTC_E_BUSY;
    const bool key=(frame->flags&TIRTC_FRAME_FLAG_KEY_FRAME)!=0;
    for (unsigned i=0;i<WATCH_SLOTS;++i) {
        SDL_LockMutex(rtc->mutex);
        watch_peer_t *peer=&rtc->viewers[i];
        bool enabled=watch_writable(rtc,peer,video,key);
        uint32_t generation=rtc->generation;
        tirtc_conn_t handle=peer->handle;
        uint64_t order=peer->order;
        SDL_UnlockMutex(rtc->mutex);
        if (!enabled) continue;
        const size_t limit=video ? 57344 : 65536;
        size_t used=rtc->buffer_used(handle);
        int rc=TIRTC_E_BUSY;
        if (used<limit && frame->length<=limit-used) {
            // buffer_used may synchronously invoke SDK callbacks. Borrow again
            // before submitting. Only this worker can run the disconnect pass.
            SDL_LockMutex(rtc->mutex);
            enabled=rtc->generation==generation && peer->handle==handle &&
                    peer->order==order && watch_writable(rtc,peer,video,key);
            SDL_UnlockMutex(rtc->mutex);
            if (!enabled) continue;
            rc=video ? rtc->send_video(handle,frame,bytes) : rtc->send_audio(handle,frame,bytes);
        }
        if (rc>=0) result=rc;
        SDL_LockMutex(rtc->mutex);
        if (peer->handle==handle && peer->order==order && video) {
            if (rc<0) { peer->waiting_idr=true; ++rtc->video_dropped; }
            else if (key) peer->waiting_idr=false;
        }
        SDL_UnlockMutex(rtc->mutex);
    }
    return result;
}
#endif

/* Always subscribe to the base stream. Stream 12 is optional in each direction. */
static int subscribe_call(desktop_tirtc_t *rtc, tirtc_conn_t connection)
{
    int result = rtc->subscribe_audio(connection, rtc->media.down_audio_stream_id);
    if (result >= 0 && rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL && rtc->wide) {
        bool ok = rtc->subscribe_audio(connection, 12) >= 0;
        SDL_LockMutex(rtc->mutex);
        rtc->wide_local = ok && connection == rtc->connection;
        SDL_UnlockMutex(rtc->mutex);
    }
    return result;
}

static void run_call_audio(desktop_tirtc_t *rtc, xiaotai_device_core_t *core, uint32_t now)
{
    if (rtc->mode != RTC_MODE_CALL ||
        (rtc->channel == XIAOTAI_MEDIA_MODE_STREAM ? core->runtime.state != XIAOTAI_STATE_STREAM_ACTIVE
         : room_connected(rtc)                     ? core->runtime.state != XIAOTAI_STATE_ROOM_ACTIVE
                                                   : core->runtime.state != XIAOTAI_STATE_CALL_ACTIVE) ||
        !rtc->input || !rtc->output)
        return;
    desktop_audio_packet_t packet;
    SDL_LockMutex(rtc->mutex);
    desktop_audio_settings_t cfg = rtc->audio_settings;
#if XIAOTAI_DESKTOP_VIDEO
    if (rtc->channel == XIAOTAI_MEDIA_MODE_STREAM && !rtc->watch_audio) cfg.mic_muted = true;
#endif
    if (room_connected(rtc) && !rtc->room_speaking) cfg.mic_muted = true;
    const bool wide_io = rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL && rtc->wide;
    const bool wide_tx = wide_io && rtc->wide_local && rtc->wide_peer;
    const bool received =
        desktop_call_audio_pop(&rtc->downlink, rtc->generation, (uint32_t)SDL_GetTicks(), &packet);
    SDL_UnlockMutex(rtc->mutex);
    int16_t pcm[2 * AUDIO_SAMPLES];
    const unsigned block = wide_io ? 2 * AUDIO_SAMPLES : AUDIO_SAMPLES;
    const int bytes = (int)(block * sizeof(*pcm));
    if (received) {
        for (unsigned i = 0; i < block; i++)
            pcm[i] = decode_alaw(packet.bytes[wide_io && !packet.wide ? i / 2 : i]);
        apply_speaker_gain(pcm, block, &cfg);
        if (SDL_GetAudioStreamQueued(rtc->output) >= bytes * XIAOTAI_LIVE_RX_SLOTS)
            SDL_ClearAudioStream(rtc->output);
        if (!play_pcm(rtc, pcm, bytes)) {
            xiaotai_device_core_audio(core, true, false, now);
            return;
        }
        ++rtc->played_frames;
    }
    const unsigned samples = rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL
                                 ? (wide_tx ? 2 * AUDIO_SAMPLES : AUDIO_SAMPLES)
                                 : rtc->media.frame_samples;
    const unsigned step = wide_tx ? 2 * AUDIO_SAMPLES : AUDIO_SAMPLES;
    const int available = SDL_GetAudioStreamAvailable(rtc->input);
    if (available < 0) {
        xiaotai_device_core_audio(core, false, true, now);
    } else if (available >= bytes * (int)XIAOTAI_UPLINK_MAX_AGE_MS / 20) {
        SDL_ClearAudioStream(rtc->input);
    } else if ((samples == AUDIO_SAMPLES || samples == 2 * AUDIO_SAMPLES) &&
               available >= bytes * (int)(samples / step)) {
        uint8_t encoded[2 * AUDIO_SAMPLES];
        for (unsigned offset = 0; offset < samples; offset += step) {
            if (SDL_GetAudioStreamData(rtc->input, pcm, bytes) != bytes) return;
            if (cfg.mic_muted) continue;
            desktop_aec_capture(rtc->aec, pcm, available - (int)(offset / step) * bytes, SDL_GetTicks());
            apply_mic_gain(pcm, block, cfg.mic_sensitivity);
            for (unsigned i = 0; i < step; i++) {
                int16_t value = wide_io && !wide_tx ? (int16_t)((pcm[2 * i] + pcm[2 * i + 1]) / 2) : pcm[i];
                encoded[offset + i] = encode_alaw(value);
            }
        }
        if (cfg.mic_muted) return;
        TIRTCFRAMEINFO frame = {.stream_id = wide_tx ? 12 : rtc->media.up_audio_stream_id,
                                .media = TIRTC_AUDIO_ALAW,
                                .flags = wide_tx ? TIRTC_AUDIOSAMPLE_16K16B1C : TIRTC_AUDIOSAMPLE_8K16B1C,
                                .ts = now,
                                .length = samples};
        const int result =
#if XIAOTAI_DESKTOP_VIDEO
            rtc->channel == XIAOTAI_MEDIA_MODE_STREAM ? watch_send(rtc, &frame, encoded, false) :
#endif
                                                      rtc->send_audio(rtc->connection, &frame, encoded);
        if (result > 0) desktop_debug_packet(DBG_AUDIO_TX, frame.media, encoded, frame.length);
        // Backpressure drops one packet without changing the negotiated stream.
        if (wide_tx && result < 0 && result != TIRTC_E_BUSY) {
            SDL_LockMutex(rtc->mutex);
            rtc->wide_peer = false;
            SDL_UnlockMutex(rtc->mutex);
            return;
        }
        if (result > 0 && ++rtc->sent_frames == 1)
            SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "Voice first SDK tx generation=%u stream=%u length=%u", rtc->generation, frame.stream_id,
                    samples);
        if (result < 0 && result != TIRTC_E_BUSY) {
            if (room_connected(rtc) || rtc->channel == XIAOTAI_MEDIA_MODE_STREAM)
                sdk_connection_error(rtc->connection, result);
            else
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
                if (!play_pcm(rtc, silence, sizeof(silence))) break;
                remaining -= 20U;
            }
        }
        apply_speaker_gain(pcm, (unsigned)decoded, &cfg);
        if (!play_pcm(rtc, pcm, (int)(decoded * (int)sizeof(int16_t)))) {
            xiaotai_device_ai_audio(&session->ai, true, false, now);
            return;
        }
        SDL_LockMutex(rtc->mutex);
        xiaotai_audio_buffer_written(&rtc->ai_downlink.playout,
                                     (uint32_t)(decoded / 16), now);
        SDL_UnlockMutex(rtc->mutex);
        if (++rtc->ai_played_frames == 1)
            SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "AI voice first PCM submitted, generation %u", rtc->generation);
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
            desktop_aec_capture(rtc->aec, up_pcm, available, SDL_GetTicks());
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
            if (result > 0) desktop_debug_packet(DBG_AUDIO_TX,frame.media,encoded,frame.length);
            if (result > 0 && ++rtc->ai_tx_frames == 1)
                SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "AI voice first SDK tx, generation %u", rtc->generation);
            if (result < 0 && result != TIRTC_E_BUSY)
                xiaotai_device_ai_closed(&session->ai, rtc->generation, true, now);
        }
    }
}

static void confirm_voice(desktop_tirtc_t *rtc, xiaotai_device_core_t *core, uint32_t now)
{
    if (!rtc->connection || core->runtime.state != XIAOTAI_STATE_CALL_CONNECTING ||
        core->downlink_ready || rtc->generation != core->runtime.generation) return;
    const uint32_t generation = rtc->generation;
    if (rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL) {
        if (!core->call.device.outbound || !core->call.device.room_id[0] || !rtc->confirmed_room[0]) return;
        if (strcmp(core->call.device.room_id, rtc->confirmed_room)) {
            xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_FAILED, now);
            return;
        }
    } else if (rtc->channel != XIAOTAI_MEDIA_MODE_WECHAT_VOIP ||
               rtc->early_confirm != rtc->connection) return;
    if (subscribe_call(rtc,rtc->connection) < 0) {
        xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_FAILED, now);
        return;
    }
    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_TRANSPORT_READY, now);
    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_DOWNLINK_READY, now);
    if (rtc->channel == XIAOTAI_MEDIA_MODE_WECHAT_VOIP || rtc->peer_subscribed)
        xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_UPLINK_READY, now);
}

#if XIAOTAI_DESKTOP_VIDEO
static void poll_video(desktop_tirtc_t *rtc, const xiaotai_device_core_t *core)
{
    const bool device = rtc->channel == XIAOTAI_MEDIA_MODE_DEVICE_CALL &&
                        core->runtime.state == XIAOTAI_STATE_CALL_ACTIVE &&
                        !strcmp(core->call.device.type,"video");
    const bool watch = rtc->channel == XIAOTAI_MEDIA_MODE_STREAM &&
                       core->runtime.state == XIAOTAI_STATE_STREAM_ACTIVE;
    const bool wx = rtc->channel == XIAOTAI_MEDIA_MODE_WECHAT_VOIP &&
                    core->runtime.state == XIAOTAI_STATE_CALL_ACTIVE && core->call.voip.video;
    if (!rtc->connection || !rtc->send_video || rtc->mode != RTC_MODE_CALL ||
        core->runtime.generation != rtc->generation || (!watch && !wx && !device)) return;
    if (device) {
        SDL_LockMutex(rtc->mutex);
        const bool requested = rtc->device_video_requested;
        SDL_UnlockMutex(rtc->mutex);
        // Subscribe to the peer before waiting for its reciprocal subscription.
        if (!rtc->video_on && !rtc->next_key) {
            if (rtc->subscribe_video(rtc->connection,rtc->media.down_video_stream_id)<0) {
                sdk_connection_error(rtc->connection,TIRTC_E_CONN_REMOTECLOSE);
                return;
            }
            rtc->next_key=SDL_GetTicks()+10000;
        }
        if (!requested && !rtc->video_on) {
            if (SDL_GetTicks()>=rtc->next_key)
                sdk_connection_error(rtc->connection,TIRTC_E_CONN_REMOTECLOSE);
            return;
        }
    }
    if (!rtc->video_on) {
        rtc->packet = SDL_malloc(DESKTOP_VIDEO_MAX);
        if (!rtc->packet) return;
        rtc->video_tx = rtc->video_rx = rtc->video_dropped = 0;
        rtc->resume_after = rtc->next_key = 0;
        if (device) desktop_video_start_mjpeg(rtc->generation,true);
        else desktop_video_start(rtc->generation,true);
        SDL_LockMutex(rtc->mutex);
        rtc->video_on = true;
        SDL_UnlockMutex(rtc->mutex);
        if (wx) {
            int rc = rtc->subscribe_video(rtc->connection, rtc->media.down_video_stream_id);
            SDL_LogMessage(SDL_LOG_CATEGORY_CUSTOM,rc<0 ? SDL_LOG_PRIORITY_ERROR : SDL_LOG_PRIORITY_DEBUG, "Video subscribe stream=%u rc=%d",rtc->media.down_video_stream_id,rc);
            if (rc < 0) {
                sdk_connection_error(rtc->connection,rc);
                return;
            }
        }
    }
    bool key = false;
    const uint64_t now = SDL_GetTicks();
    if (wx && rtc->request_key && now>=rtc->next_key && desktop_video_needs_key(rtc->generation)) {
        rtc->request_key(rtc->connection,rtc->media.down_video_stream_id);
        rtc->next_key=now+1000;
    }
    SDL_LockMutex(rtc->mutex);
    const bool paused = rtc->video_paused;
    if (!watch) desktop_debug_video(!paused, true);
    const bool force = rtc->force_video_key;
    rtc->force_video_key = false;
    SDL_UnlockMutex(rtc->mutex);
    if (force) desktop_video_take(rtc->generation,NULL,NULL,true);
    if (paused || (device && desktop_debug_paused()) || now < rtc->resume_after) return;
    const uint32_t generation = rtc->generation;
    const uint64_t epoch = desktop_video_epoch(generation);
    size_t n = desktop_video_take(generation, rtc->packet, &key, false);
    if (!n) return;
    TIRTCFRAMEINFO frame = {.media=device ? TIRTC_VIDEO_JPEG : TIRTC_VIDEO_H264, .stream_id=rtc->media.up_video_stream_id,
        .flags=key ? TIRTC_FRAME_FLAG_KEY_FRAME : 0, .ts=(uint32_t)now, .length=(uint32_t)n};
    if (watch) {
        desktop_debug_packet(DBG_VIDEO_TX,frame.media,rtc->packet,frame.length);
        if (watch_send(rtc,&frame,rtc->packet,true)>=0 && ++rtc->video_tx==1)
            SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "Video first SDK tx stream=%u bytes=%zu",frame.stream_id,n);
        return;
    }
    // Bound video backlog separately. After a drop resume at an IDR, preserving voice.
    const tirtc_conn_t connection = rtc->connection;
    size_t used = rtc->buffer_used(connection);
    const size_t limit=device ? DESKTOP_VIDEO_MAX : 65536;
    SDL_LockMutex(rtc->mutex);
    bool valid = generation == rtc->generation && connection == rtc->connection &&
                 rtc->video_on && !rtc->video_paused && !rtc->stopping;
    SDL_UnlockMutex(rtc->mutex);
    if (!valid) return;
    void *lease = desktop_video_begin_send(generation, epoch);
    if (!lease) return;
    bool dropped = used > limit || n > limit-used;
    if (!dropped) {
        desktop_debug_packet(DBG_VIDEO_TX,frame.media,rtc->packet,frame.length);
        dropped = rtc->send_video(connection, &frame, rtc->packet) < 0;
    }
    desktop_video_end_send(lease);
    if (dropped) {
        ++rtc->video_dropped;
        rtc->resume_after=now+300;
        desktop_video_take(rtc->generation,NULL,NULL,true);
    } else if (++rtc->video_tx==1) SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "Video first SDK tx stream=%u bytes=%zu",frame.stream_id,n);
}
#endif

#if XIAOTAI_DESKTOP_VIDEO
static void poll_watch(desktop_tirtc_t *rtc, desktop_thing_session_t *s, uint32_t now, bool end)
{
    xiaotai_device_core_t *core = &s->core;
    SDL_LockMutex(rtc->mutex);
    bool active=rtc->mode==RTC_MODE_CALL && rtc->channel==XIAOTAI_MEDIA_MODE_STREAM;
    bool allowed=!end && rtc->audio_settings.allow_watch && core->online && s->rtc_ready &&
        s->binding.state==XIAOTAI_BINDING_ONLINE && s->mqtt.ready && !s->mqtt.temporary &&
        core->capture_available && core->playback_available &&
        (active ? core->runtime.owner==XIAOTAI_OWNER_STREAM && core->runtime.generation==rtc->generation :
         (!rtc->generation && xiaotai_runtime_home_allowed(&core->runtime)));
    tirtc_conn_t drop[WATCH_SLOTS];
    unsigned drops=0,count=0;
    bool video=false,audio=false;
    watch_peer_t *first=NULL;
    for (unsigned i=0;i<WATCH_SLOTS;i++) {
        watch_peer_t *peer=&rtc->viewers[i];
        if (!peer->handle) continue;
        if (!peer->admitted) {
            uint32_t age=now-peer->since;
            if (peer->closed || peer->failed || !allowed || (age<0x80000000U && age>=2000U)) *peer=(watch_peer_t){0};
            continue;
        }
        bool subscribed=peer->video || peer->audio;
        // A reload can leave an unsubscribed transport around for seconds.
        // Keep a short grace period for track switches, longer for initial setup.
        uint32_t idle_limit=peer->had_media ? 300U : 3000U;
        if (peer->closed || peer->failed || !allowed || (!subscribed && (uint32_t)(now-peer->since)<0x80000000U &&
            (uint32_t)(now-peer->since)>=idle_limit)) {
            if (!peer->closed) drop[drops++]=peer->handle;
            *peer=(watch_peer_t){0};
            continue;
        }
        // Control follows admission order even if a later viewer subscribes first.
        if (!first || peer->order<first->order) first=peer;
        if (!subscribed) continue;
        peer->since=now;
        audio |= peer->audio;
        video |= peer->video;
        ++count;
    }
    if (!count) first=NULL;
    if (s->watch_count!=count) SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "H5 viewers=%u",count);
    s->watch_count=count;
    bool handover=first && (rtc->connection!=first->handle || rtc->controller_order!=first->order);
    if (first && !active && xiaotai_runtime_begin(&core->runtime,XIAOTAI_OWNER_STREAM,false)) {
        rtc->mode=RTC_MODE_CALL;
        rtc->channel=XIAOTAI_MEDIA_MODE_STREAM;
        rtc->media=rtc->live;
        rtc->generation=core->runtime.generation;
        desktop_debug_begin(rtc->generation);
        rtc->video_paused=rtc->force_video_key=false;
        rtc->voice_rx=rtc->voice_rejected=rtc->played_frames=rtc->sent_frames=0;
        active=true;
    }
    if (active) {
        desktop_debug_video(video, false);
        rtc->watch_audio=audio;
        if (!first || handover) {
            rtc->watch_subscribed=false;
            rtc->downlink.count=rtc->downlink.head=0;
        }
        rtc->controller_order=first ? first->order : 0;
        rtc->connection=first ? first->handle : NULL;
        if (!first) {
            xiaotai_runtime_finish(&core->runtime,rtc->generation);
            rtc->mode=RTC_MODE_NONE;
            desktop_debug_finish(rtc->generation);
            rtc->generation=0;
        }
    }
    SDL_UnlockMutex(rtc->mutex);
    for (unsigned i=0;i<drops;++i) rtc->disconnect(drop[i]);
    if (!active) return;
    if (!count) { stop_audio(rtc); return; }
    if (handover) {
        if (rtc->output) SDL_ClearAudioStream(rtc->output);
        if (rtc->input) SDL_ClearAudioStream(rtc->input);
        if ((!rtc->input && !s->rtc.call.start_audio(rtc,rtc->generation)) ||
            rtc->subscribe_audio(rtc->connection,rtc->media.down_audio_stream_id)<0) {
            SDL_LogError(SDL_LOG_CATEGORY_CUSTOM, "H5 media setup failed");
            desktop_tirtc_end_watch(rtc,s);
            return;
        }
        SDL_LockMutex(rtc->mutex);
        rtc->watch_subscribed=first->order==rtc->controller_order && !first->failed && !first->closed;
        SDL_UnlockMutex(rtc->mutex);
    }
    if (video) poll_video(rtc,core);
    else if (rtc->video_on) {
        SDL_LockMutex(rtc->mutex);
        rtc->video_on=false;
        SDL_UnlockMutex(rtc->mutex);
        desktop_video_stop();
        SDL_free(rtc->packet);
        rtc->packet=NULL;
    }
    run_call_audio(rtc,core,now);
}
#endif

/* The network worker serializes sends and teardown. SDK callbacks only mark peers. */
void desktop_tirtc_end_watch(desktop_tirtc_t *rtc, desktop_thing_session_t *s)
{
#if XIAOTAI_DESKTOP_VIDEO
    poll_watch(rtc,s,(uint32_t)SDL_GetTicks(),true);
#else
    (void)rtc;
    (void)s;
#endif
}

void desktop_tirtc_poll(desktop_tirtc_t *rtc, desktop_thing_session_t *session, uint32_t now)
{
    int level=desktop_debug_log_level();
    if (rtc->log_level && level>=0 && level!=rtc->applied_level) {
        rtc->log_level(level);
        rtc->applied_level=level;
    }
    sdk_event_t events[SESSION_EVENTS];
    SDL_LockMutex(rtc->mutex);
    const unsigned count = rtc->event_count;
    const bool overflow = rtc->overflow;
    for (unsigned i = 0; i < count; ++i) events[i] = rtc->events[(rtc->event_head + i) % SESSION_EVENTS];
    rtc->event_head = rtc->event_count = 0;
    rtc->overflow = false;
    SDL_UnlockMutex(rtc->mutex);
    if (overflow) {
        if (session->core.runtime.owner == XIAOTAI_OWNER_STREAM)
            xiaotai_runtime_finish(&session->core.runtime,session->core.runtime.generation);
        desktop_thing_session_rtc_ready(session, false, now);
        close_library_session(rtc);
        return;
    }
    xiaotai_device_core_t *core = &session->core;
    for (unsigned i = 0; i < count; ++i) {
        const sdk_event_t event = events[i];
        if (event.kind == SDK_STARTED || event.kind == SDK_STOPPED) {
            desktop_thing_session_rtc_ready(session, event.kind == SDK_STARTED, now);
        } else if (event.kind == SDK_INBOUND) {
            SDL_LockMutex(rtc->mutex);
            if (event.connection && rtc->waiting_peer && event.connection == rtc->pending_connection &&
                event.generation == core->runtime.generation && core->call.device.outbound &&
                core->runtime.state == XIAOTAI_STATE_CALL_CONNECTING) {
                rtc->waiting_peer = false;
                rtc->pending_connection = NULL;
                rtc->connection = event.connection;
            }
            const bool unexpected = event.connection && event.connection != rtc->connection;
            SDL_UnlockMutex(rtc->mutex);
            if (unexpected) {
#if XIAOTAI_DESKTOP_VIDEO
                if (!rtc->audio_settings.allow_watch && !rtc->generation) ++session->watch_denied;
#endif
                rtc->disconnect(event.connection);
            }
        } else if (event.kind == SDK_CONFIRM && rtc->mode == RTC_MODE_CALL) {
            if (rtc->channel == XIAOTAI_MEDIA_MODE_WECHAT_VOIP &&
                (!rtc->connection || rtc->connection == event.connection)) {
                rtc->early_confirm = event.connection;
                session->wx_trace |= WX_ACCEPT;
            } else if (core->call.device.outbound && rtc->connection == event.connection) {
                cJSON *json = cJSON_Parse(event.json);
                const cJSON *room = cJSON_GetObjectItemCaseSensitive(json, "room_id");
                if (cJSON_IsString(room) && strlen(room->valuestring) < sizeof(rtc->confirmed_room))
                    SDL_strlcpy(rtc->confirmed_room, room->valuestring, sizeof(rtc->confirmed_room));
                cJSON_Delete(json);
            }
        } else if (event.kind == SDK_ROOM_COMMAND && room_connected(rtc) && event.connection == rtc->connection) {
            xiaotai_room_handle_command(&session->room, rtc->generation, event.json);
        } else if (event.kind == SDK_CONNECTED) {
            if (event.ticket < rtc->first_ticket || (event.connection == rtc->connection && rtc->connection))
                continue;
            const bool room_expecting = rtc->mode == RTC_MODE_CALL && rtc->channel == XIAOTAI_MEDIA_MODE_ROOM &&
                                        session->room.connecting && session->room.generation == rtc->generation;
            const bool call_expecting = rtc->mode == RTC_MODE_CALL &&
                                        core->runtime.state == XIAOTAI_STATE_CALL_CONNECTING;
            const bool ai_expecting = rtc->mode == RTC_MODE_AI &&
                                      core->runtime.state == XIAOTAI_STATE_AI_CONNECTING;
            if (event.ticket != rtc->ticket || (!call_expecting && !ai_expecting && !room_expecting)) {
                if (event.connection) rtc->disconnect(event.connection);
                continue;
            }
            const uint32_t generation = rtc->generation;
            if (event.error || !event.connection) {
                if (room_expecting) {
                    close_call(rtc, generation);
                    xiaotai_room_handle_disconnected(&session->room, generation, -1);
                } else if (ai_expecting) xiaotai_device_ai_connected(&session->ai, generation, false, now);
                else xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_FAILED, now);
                continue;
            }
            SDL_LockMutex(rtc->mutex);
            rtc->connection = event.connection;
            rtc->pending_connection = NULL;
            SDL_UnlockMutex(rtc->mutex);
            if (room_expecting) {
                xiaotai_room_handle_connected(&session->room, generation);
            } else if (rtc->channel == XIAOTAI_MEDIA_MODE_WECHAT_VOIP && call_expecting) {
                session->wx_trace |= WX_WHIP_READY;
                /* WHIP is registered. Only the server's 0x2000 starts media. */
            } else if (ai_expecting) {
                xiaotai_device_ai_connected(&session->ai, generation, true, now);
            } else {
                if (subscribe_call(rtc,event.connection) < 0 ||
                    !send_accept(rtc, core->call.device.room_id)) {
                    xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_FAILED, now);
                    continue;
                }
                xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_TRANSPORT_READY, now);
                xiaotai_device_core_call_event(core, generation, XIAOTAI_DEVICE_CALL_DOWNLINK_READY, now);
            }
        } else if (event.kind == SDK_SUBSCRIBED) {
            if (event.mode == RTC_MODE_CALL && !room_connected(rtc) && event.connection == rtc->connection) {
                if (core->call.device.outbound) rtc->peer_subscribed = true;
                xiaotai_device_core_call_event(core, event.generation, XIAOTAI_DEVICE_CALL_UPLINK_READY, now);
            }
        } else if (event.kind == SDK_AI_COMMAND) {
            ai_command_slot_t cmd;
            SDL_LockMutex(rtc->mutex);
            cmd = rtc->ai_cmds[event.cmd_slot % AI_CMD_QUEUE];
            SDL_UnlockMutex(rtc->mutex);
            if (cmd.generation == event.generation && cmd.length > 0) {
                xiaotai_device_ai_command(&session->ai, event.generation, cmd.json,
                                          cmd.length, &session->contacts, now);
            }
        } else if ((event.kind == SDK_CONNECTION_ERROR || event.kind == SDK_CLOSED) &&
                   room_connected(rtc) && event.connection == rtc->connection && event.generation == rtc->generation) {
            close_call(rtc, event.generation);
            xiaotai_room_handle_disconnected(&session->room, event.generation, -1);
        } else if (event.kind == SDK_CONNECTION_ERROR) {
            if (event.mode == RTC_MODE_AI) {
                SDL_LockMutex(rtc->mutex);
                bool current=event.connection && rtc->connection==event.connection &&
                    rtc->mode==RTC_MODE_AI && rtc->generation==event.generation;
                if (current) {
                    rtc->connection=NULL;
                    rtc->ai_uplink_enabled=false;
                }
                SDL_UnlockMutex(rtc->mutex);
                if (!current) continue;
                rtc->disconnect(event.connection);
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
                    desktop_debug_finish(rtc->generation);
                    rtc->generation = rtc->downlink.head = rtc->downlink.count = 0;
                    SDL_UnlockMutex(rtc->mutex);
                    stop_audio(rtc);
                }
                xiaotai_device_core_call_event(core, event.generation, XIAOTAI_DEVICE_CALL_CLOSED, now);
            }
        }
    }
#if XIAOTAI_DESKTOP_VIDEO
    poll_watch(rtc,session,now,false);
    if (rtc->mode==RTC_MODE_CALL && rtc->channel==XIAOTAI_MEDIA_MODE_STREAM) return;
#endif
    if (rtc->mode == RTC_MODE_AI) run_ai_audio(rtc, session, now);
    else {
        confirm_voice(rtc, core, now);
        if (core->runtime.owner==XIAOTAI_OWNER_WECHAT_VOIP && core->runtime.state==XIAOTAI_STATE_CALL_ACTIVE)
            session->wx_trace |= WX_MEDIA;
        run_call_audio(rtc, core, now);
#if XIAOTAI_DESKTOP_VIDEO
        poll_video(rtc, core);
#endif
    }
}

void desktop_tirtc_destroy(desktop_tirtc_t *rtc)
{
    if (!rtc) return;
    desktop_debug_sdk(false,false);
    if (rtc->initialized) close_library_session(rtc);
    if (rtc->mutex) SDL_DestroyMutex(rtc->mutex);
    if (rtc->library && !rtc->keep_library) SDL_UnloadObject(rtc->library);
    if (rtc->companion && !rtc->keep_library) SDL_UnloadObject(rtc->companion);
    SDL_free(rtc);
}
