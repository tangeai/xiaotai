#include "tirtc_media_send.h"
/** \file tirtc_stream.c
 * \brief TiRTC passive streaming with encoded device media.
 */

#include "tirtc_stream.h"
#define LOG_MODULE "stream"
#include "common.h"

#include <pthread.h>
#include <string.h>

#include "device_adapter.h"
#include "media_format.h"
#include "media_rx_log.h"
#include "sdk_callback_guard.h"
#include "stream_connection_set.h"
#include "stream_media_timeline.h"
#include "tirtc_runtime.h"
#include "tirtc/tiRTC.h"

extern volatile sig_atomic_t g_stop;

static int s_service_active;
static int s_idle_reserved;

static pthread_mutex_t s_conn_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_handoff_mtx = PTHREAD_MUTEX_INITIALIZER;
/* Lifecycle calls serialize through stop's callback drain. Neither producer
 * nor deferred peer cleanup takes these locks while waiting for a send. */
static pthread_mutex_t s_lifecycle_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_peer_idle = PTHREAD_COND_INITIALIZER;
static uint64_t s_owner_epoch;
typedef struct { tirtc_conn_t handle; uint64_t serial, epoch; } StreamPeerToken;
static pthread_t s_push_thread;
static int s_push_thread_created;
static int s_push_running;
static int s_force_key;
static uint64_t s_media_generation;
static int s_media_failure, s_media_failure_taken;
static StreamConnectionSet s_connections;
/* Rejections also own handles until close completes. Keep room for the SDK's
 * maximum live handles plus retired records whose Disconnect has freed the SDK
 * slot but has not returned to its owner yet. Serials survive service restarts. */
#define STREAM_REJECT_MAX (2 * STREAM_MAX_CONNECTIONS)
static StreamConnection s_rejected[STREAM_REJECT_MAX];
static uint64_t s_rejected_serial;
static StreamServiceStats s_stats;

static DeviceMediaSource s_media;
static const AudioFormat *s_audio_format;
static const VideoFormat *s_video_format;
static char s_video_path[512];
static char s_audio_path[512];
static MediaRxLog s_rx_log = MEDIA_RX_LOG_INITIALIZER;
static SdkCallbackGuard s_callback_guard = SDK_CALLBACK_GUARD_INITIALIZER;

static void *_push_thread(void *arg);
static void _drain_closing_peers(void);
static void _release_idle_push_thread(uint64_t owner_epoch);
static void _flush_downlink_if_unused(void *opaque);

void stream_service_get_stats(StreamServiceStats *out) {
    if (!out) return;
    pthread_mutex_lock(&s_conn_mtx);
    *out = s_stats;
    out->service_active = s_service_active;
    out->media_generation = s_media_generation;
    for (size_t i = 0; i < STREAM_MAX_CONNECTIONS; ++i) {
        const StreamConnection *client = &s_connections.clients[i];
        if (client->state != STREAM_CONNECTION_ACTIVE) continue;
        ++out->connection_count;
        if (media_subscription_policy_audio_enabled(&client->send_policy))
            ++out->audio_subscriber_count;
        if (media_subscription_policy_video_enabled(&client->send_policy))
            ++out->video_subscriber_count;
    }
    pthread_mutex_unlock(&s_conn_mtx);
}

int stream_service_reserve_idle(void) {
    pthread_mutex_lock(&s_conn_mtx);
    int idle = !s_idle_reserved;
    for (size_t i = 0; idle && i < STREAM_MAX_CONNECTIONS; ++i) {
        StreamConnectionState state = s_connections.clients[i].state;
        idle = state != STREAM_CONNECTION_ACTIVE && state != STREAM_CONNECTION_PENDING;
    }
    if (idle) s_idle_reserved = 1;
    pthread_mutex_unlock(&s_conn_mtx);
    return idle;
}

void stream_service_release_idle(void) {
    pthread_mutex_lock(&s_conn_mtx);
    s_idle_reserved = 0;
    pthread_mutex_unlock(&s_conn_mtx);
}

static void _stats_increment(uint64_t *counter) {
    if (*counter != UINT64_MAX) ++*counter;
}

/* Called only by the push worker after a successful read and before fan-out. */
static void _stats_source_packet(int audio) {
    int64_t timestamp = audio ? 0 : now_ms();
    pthread_mutex_lock(&s_conn_mtx);
    _stats_increment(audio ? &s_stats.source_audio_packets
                           : &s_stats.source_video_packets);
    if (!audio && timestamp > 0 &&
        (uint64_t)timestamp > s_stats.last_source_video_monotonic_ms)
        s_stats.last_source_video_monotonic_ms = (uint64_t)timestamp;
    pthread_mutex_unlock(&s_conn_mtx);
}

/* The SDK call has already returned; never hold s_conn_mtx across a send. */
static void _stats_send_result(int audio, int result, int attempted) {
    pthread_mutex_lock(&s_conn_mtx);
    uint64_t *counter;
    if (!attempted)
        counter = audio ? &s_stats.skipped_audio_sends
                        : &s_stats.skipped_video_sends;
    else if (result >= 0)
        counter = audio ? &s_stats.accepted_audio_sends
                        : &s_stats.accepted_video_sends;
    else if (result == TIRTC_E_BUSY)
        counter = audio ? &s_stats.busy_audio_sends
                        : &s_stats.busy_video_sends;
    else
        counter = audio ? &s_stats.failed_audio_sends
                        : &s_stats.failed_video_sends;
    _stats_increment(counter);
    pthread_mutex_unlock(&s_conn_mtx);
}

static void _record_media_failure(int error, uint64_t generation, int reading) {
    if (error >= 0 || !generation) return;
    pthread_mutex_lock(&s_conn_mtx);
    if (!g_stop && s_service_active && s_media_generation == generation &&
        (!reading || s_push_running) && !s_media_failure)
        s_media_failure = error;
    pthread_mutex_unlock(&s_conn_mtx);
}

int stream_service_take_media_failure(uint64_t *generation) {
    int error = 0;
    if (!generation) return 0;
    *generation = 0;
    pthread_mutex_lock(&s_conn_mtx);
    uint64_t owner_epoch = s_owner_epoch;
    pthread_mutex_unlock(&s_conn_mtx);
    _drain_closing_peers(); /* Control-thread fallback if the deferred queue was full. */
    _release_idle_push_thread(owner_epoch);
    pthread_mutex_lock(&s_conn_mtx);
    if (s_service_active && s_media_failure && !s_media_failure_taken) {
        error = s_media_failure;
        *generation = s_media_generation;
        s_media_failure_taken = 1;
    }
    pthread_mutex_unlock(&s_conn_mtx);
    return error;
}

/* Token identity survives a delayed task and includes the service epoch because
 * stream_connection_set_init intentionally resets its local serial counter. */
static StreamConnection *_peer_locked(StreamPeerToken token) {
    if (token.epoch && token.epoch != s_owner_epoch) return NULL;
    size_t capacity = token.epoch ? STREAM_MAX_CONNECTIONS : STREAM_REJECT_MAX;
    for (size_t i = 0; i < capacity; ++i) {
        StreamConnection *peer = token.epoch ? &s_connections.clients[i] : &s_rejected[i];
        if (peer->state != STREAM_CONNECTION_FREE &&
            peer->handle == token.handle && peer->serial == token.serial)
            return peer;
    }
    return NULL;
}

static StreamPeerToken _token_locked(tirtc_conn_t handle) {
    for (size_t i = 0; i < STREAM_MAX_CONNECTIONS; ++i) {
        StreamConnection *peer = &s_connections.clients[i];
        if (peer->state != STREAM_CONNECTION_FREE && peer->handle == handle)
            return (StreamPeerToken){handle, peer->serial, s_owner_epoch};
    }
    for (size_t i = 0; i < STREAM_REJECT_MAX; ++i) {
        StreamConnection *peer = &s_rejected[i];
        if (peer->state != STREAM_CONNECTION_FREE && peer->handle == handle)
            return (StreamPeerToken){handle, peer->serial, 0};
    }
    return (StreamPeerToken){0};
}

static StreamPeerToken _remember_rejected_locked(tirtc_conn_t handle) {
    if (!handle) return (StreamPeerToken){0};
    for (size_t i = 0; i < STREAM_REJECT_MAX; ++i) {
        StreamConnection *peer = &s_rejected[i];
        if (peer->state != STREAM_CONNECTION_FREE) continue;
        if (++s_rejected_serial == 0) ++s_rejected_serial;
        *peer = (StreamConnection){
            .handle = handle, .serial = s_rejected_serial,
            .state = STREAM_CONNECTION_CLOSING, .close_mode = 1};
        return (StreamPeerToken){handle, peer->serial, 0};
    }
    return (StreamPeerToken){0};
}

static int _mark_close_locked(StreamPeerToken token, int mode) {
    StreamConnection *peer = _peer_locked(token);
    if (!peer) return 0;
    peer->state = STREAM_CONNECTION_CLOSING;
    /* SDK completion / invalid handle takes precedence over a close request. */
    if (mode == 2 || peer->close_mode != 2) peer->close_mode = mode;
    return 1;
}

static void _close_peer(StreamPeerToken token) {
    pthread_mutex_lock(&s_conn_mtx);
    StreamConnection *peer = _peer_locked(token);
    while (peer && peer->state == STREAM_CONNECTION_CLOSING &&
           peer->close_claimed) {
        pthread_cond_wait(&s_peer_idle, &s_conn_mtx);
        peer = _peer_locked(token);
    }
    if (!peer || peer->state != STREAM_CONNECTION_CLOSING) {
        pthread_mutex_unlock(&s_conn_mtx);
        return;
    }
    peer->close_claimed = 1;
    /* Only this owner can remove the claimed record, so peer stays allocated
     * while cond_wait releases the mutex for a sender to drop its final pin. */
    while (peer->in_flight) pthread_cond_wait(&s_peer_idle, &s_conn_mtx);
    int mode = peer->close_mode;
    pthread_mutex_unlock(&s_conn_mtx);

    /* No cached sender/subscriber can use this handle after its final pin.
     * Callback code only marks/queues and never waits on this barrier. */
    if (mode != 2) TiRtcDisconnect(token.handle);

    pthread_mutex_lock(&s_conn_mtx);
    peer = _peer_locked(token);
    if (peer) memset(peer, 0, sizeof(*peer));
    pthread_cond_broadcast(&s_peer_idle);
    pthread_mutex_unlock(&s_conn_mtx);
    if (token.epoch) _flush_downlink_if_unused(NULL);
}

static void _close_peer_deferred(void *opaque, const void *data, size_t length) {
    (void)opaque;
    if (data && length == sizeof(StreamPeerToken))
        _close_peer(*(const StreamPeerToken *)data);
}

static void _schedule_peer_close(StreamPeerToken token) {
    if (!token.serial) return;
    if (sdk_defer_copy_action(&s_callback_guard, _close_peer_deferred, NULL,
                              &token, sizeof(token)))
        LOG_W("STREAM cleanup queue full; control loop retains peer close request");
}

static void _request_peer_close(tirtc_conn_t handle, int mode) {
    pthread_mutex_lock(&s_conn_mtx);
    StreamPeerToken token = _token_locked(handle);
    int found = _mark_close_locked(token, mode);
    pthread_mutex_unlock(&s_conn_mtx);
    if (found) _schedule_peer_close(token);
}

static void _drain_closing_peers(void) {
    StreamPeerToken tokens[STREAM_MAX_CONNECTIONS + STREAM_REJECT_MAX];
    size_t count = 0;
    pthread_mutex_lock(&s_conn_mtx);
    for (size_t i = 0; i < STREAM_MAX_CONNECTIONS; ++i) {
        StreamConnection *peer = &s_connections.clients[i];
        if (peer->state == STREAM_CONNECTION_CLOSING)
            tokens[count++] = (StreamPeerToken){
                peer->handle, peer->serial, s_owner_epoch};
    }
    for (size_t i = 0; i < STREAM_REJECT_MAX; ++i) {
        StreamConnection *peer = &s_rejected[i];
        if (peer->state == STREAM_CONNECTION_CLOSING)
            tokens[count++] = (StreamPeerToken){peer->handle, peer->serial, 0};
    }
    pthread_mutex_unlock(&s_conn_mtx);
    for (size_t i = 0; i < count; ++i) _close_peer(tokens[i]);
}

static size_t _snapshot_tokens_locked(StreamPeerToken *tokens, int video) {
    size_t count = 0;
    for (size_t i = 0; i < STREAM_MAX_CONNECTIONS; ++i) {
        StreamConnection *peer = &s_connections.clients[i];
        if (peer->state == STREAM_CONNECTION_ACTIVE &&
            (video ? media_subscription_policy_video_enabled(&peer->send_policy)
                   : media_subscription_policy_audio_enabled(&peer->send_policy)))
            tokens[count++] = (StreamPeerToken){
                peer->handle, peer->serial, s_owner_epoch};
    }
    return count;
}

static int _begin_send(StreamPeerToken token, int audio, int key) {
    pthread_mutex_lock(&s_conn_mtx);
    StreamConnection *peer = _peer_locked(token);
    int allowed = s_service_active && peer &&
        peer->state == STREAM_CONNECTION_ACTIVE &&
        (audio ? stream_connection_audio_frame_allowed(&s_connections, token.handle)
               : stream_connection_video_frame_allowed(&s_connections, token.handle, key));
    if (allowed) ++peer->in_flight;
    pthread_mutex_unlock(&s_conn_mtx);
    return allowed;
}

static void _end_send(StreamPeerToken token, int audio, int key, int result) {
    pthread_mutex_lock(&s_conn_mtx);
    StreamConnection *peer = _peer_locked(token);
    if (peer && peer->state == STREAM_CONNECTION_ACTIVE) {
        if (result >= 0) {
            (void)stream_connection_note_send_result(&s_connections, token.handle, 1);
            if (!audio && key)
                stream_connection_complete_video_recovery(&s_connections, token.handle);
        } else if (result == TIRTC_E_INVALID_HANDLE) {
            _mark_close_locked(token, 2);
        } else if (result == TIRTC_E_CONN_TIMEOUTCLOSE ||
                   result == TIRTC_E_CONN_REMOTECLOSE ||
                   result == TIRTC_E_CONN_OTHER_ERROR) {
            _mark_close_locked(token, 1);
        } else if (result == TIRTC_E_BUSY) {
            if (!audio && stream_connection_mark_video_recovery(&s_connections, token.handle) &&
                stream_connection_video_subscriber_count(&s_connections) == 1)
                s_force_key = 1;
        } else if (stream_connection_note_send_result(&s_connections, token.handle, 0) >= 3) {
            _mark_close_locked(token, 1);
        }
    }
    int terminal = peer && peer->state == STREAM_CONNECTION_CLOSING;
    if (peer && peer->in_flight) --peer->in_flight;
    pthread_cond_broadcast(&s_peer_idle);
    pthread_mutex_unlock(&s_conn_mtx);
    if (terminal) _schedule_peer_close(token);
}

static void _flush_downlink_if_unused(void *opaque) {
    (void)opaque;
    pthread_mutex_lock(&s_conn_mtx);
    int in_use = stream_connection_has_down_media(&s_connections);
    pthread_mutex_unlock(&s_conn_mtx);
    if (!in_use)
        device_media_sink_flush(
            DEVICE_BUSINESS_STREAM,
            device_adapter_session_generation(DEVICE_BUSINESS_STREAM));
}

static void _stop_push_thread(void) {
    pthread_t thread;
    int join_thread = 0;
    pthread_mutex_lock(&s_conn_mtx);
    s_push_running = 0;
    if (s_push_thread_created && !pthread_equal(pthread_self(), s_push_thread)) {
        thread = s_push_thread;
        s_push_thread_created = 0;
        join_thread = 1;
    }
    pthread_mutex_unlock(&s_conn_mtx);
    if (join_thread) pthread_join(thread, NULL);
}

/* This control-thread tick owns source teardown, never an SDK callback.
 * Use the same lock order as service start/stop. A new accept may add PENDING
 * after the predicate, but its deferred handoff cannot open the source until
 * the old worker has joined; it will then reopen through _ensure_push_thread.
 * Epoch validation keeps a delayed old tick away from a restarted service. */
static void _release_idle_push_thread(uint64_t owner_epoch) {
    pthread_mutex_lock(&s_lifecycle_mtx);
    pthread_mutex_lock(&s_handoff_mtx);
    pthread_mutex_lock(&s_conn_mtx);
    int idle = s_service_active && s_owner_epoch == owner_epoch;
    for (size_t i = 0; idle && i < STREAM_MAX_CONNECTIONS; ++i) {
        StreamConnectionState state = s_connections.clients[i].state;
        if (state == STREAM_CONNECTION_ACTIVE || state == STREAM_CONNECTION_PENDING)
            idle = 0;
    }
    int had_worker = s_push_thread_created || s_push_running;
    pthread_mutex_unlock(&s_conn_mtx);
    if (idle) {
        /* Joining also collects an already-exited producer. Its close callback
         * runs exactly once in that producer; media failure state stays sticky. */
        _stop_push_thread();
        if (had_worker) LOG_I("No active or pending STREAM peer; capture source released");
    }
    pthread_mutex_unlock(&s_handoff_mtx);
    pthread_mutex_unlock(&s_lifecycle_mtx);
}

static int _push_should_run(void) {
    pthread_mutex_lock(&s_conn_mtx);
    int running = s_push_running;
    pthread_mutex_unlock(&s_conn_mtx);
    return running;
}

static int _take_force_key(void) {
    pthread_mutex_lock(&s_conn_mtx);
    int force_key = s_force_key;
    s_force_key = 0;
    pthread_mutex_unlock(&s_conn_mtx);
    return force_key;
}

static int _ensure_push_thread(void) {
    pthread_t finished_thread;
    int join_finished = 0;
    pthread_mutex_lock(&s_conn_mtx);
    if (s_media_failure) {
        pthread_mutex_unlock(&s_conn_mtx);
        return 0; /* Control must handle this generation before any retry. */
    }
    uint64_t generation = s_media_generation;
    if (s_push_running) {
        pthread_mutex_unlock(&s_conn_mtx);
        return 1;
    }
    if (s_push_thread_created) {
        finished_thread = s_push_thread;
        s_push_thread_created = 0;
        join_finished = 1;
    }
    pthread_mutex_unlock(&s_conn_mtx);
    if (join_finished) pthread_join(finished_thread, NULL);

    DeviceMediaSourceConfig media_config = {
        .audio_locator = s_audio_path,
        .audio_format = s_audio_format ? s_audio_format->name : NULL,
        .video_locator = s_video_path,
        .video_format = s_video_format ? s_video_format->name : NULL,
        .audio_packet_ms = AUDIO_PKT_MS_VOIP,
        .business = DEVICE_BUSINESS_STREAM,
    };
    if (device_media_source_open(&s_media, &media_config) != 0) {
        LOG_E("无法打开实时流上行媒体源");
        _record_media_failure(-EIO, generation, 0);
        return 0;
    }

    pthread_mutex_lock(&s_conn_mtx);
    if (!s_service_active) {
        pthread_mutex_unlock(&s_conn_mtx);
        device_media_source_close(&s_media);
        return 0;
    }
    s_push_running = 1;
    s_force_key = 1;
    if (pthread_create(&s_push_thread, NULL, _push_thread, NULL) != 0) {
        s_push_running = 0;
        pthread_mutex_unlock(&s_conn_mtx);
        device_media_source_close(&s_media);
        LOG_E("无法启动实时流媒体线程");
        return 0;
    }
    s_push_thread_created = 1;
    pthread_mutex_unlock(&s_conn_mtx);
    return 1;
}

static void _accept_connection(void *opaque, const void *data, size_t length) {
    (void)opaque;
    if (!data || length != sizeof(StreamPeerToken)) return;
    StreamPeerToken token = *(const StreamPeerToken *)data;
    pthread_mutex_lock(&s_handoff_mtx);
    pthread_mutex_lock(&s_conn_mtx);
    StreamConnection *peer = _peer_locked(token);
    int announced = s_service_active && peer &&
                    peer->state == STREAM_CONNECTION_PENDING;
    pthread_mutex_unlock(&s_conn_mtx);
    if (!announced) {
        pthread_mutex_unlock(&s_handoff_mtx);
        return;
    }
    if (!_ensure_push_thread()) {
        pthread_mutex_lock(&s_conn_mtx);
        int found = _mark_close_locked(token, 1);
        pthread_mutex_unlock(&s_conn_mtx);
        pthread_mutex_unlock(&s_handoff_mtx);
        if (found) _schedule_peer_close(token);
        return;
    }
    pthread_mutex_lock(&s_conn_mtx);
    peer = _peer_locked(token);
    int current = s_service_active && peer &&
                  stream_connection_activate(&s_connections, token.handle);
    if (current) {
        ++peer->in_flight;
        media_rx_log_reset(&s_rx_log);
    }
    pthread_mutex_unlock(&s_conn_mtx);
    if (!current) {
        pthread_mutex_unlock(&s_handoff_mtx);
        return;
    }

    /* Subscriptions also use the connection, so close waits for this pin. */
    int audio_rc = TiRtcSubscribeAudio(token.handle, STREAM_ID_DOWN_AUDIO);
    int video_rc = TiRtcSubscribeVideo(token.handle, STREAM_ID_DOWN_VIDEO);
    pthread_mutex_lock(&s_conn_mtx);
    peer = _peer_locked(token);
    current = s_service_active && peer && peer->state == STREAM_CONNECTION_ACTIVE;
    if (current) {
        stream_connection_set_down_audio(&s_connections, token.handle, audio_rc >= 0);
        stream_connection_set_down_video(&s_connections, token.handle, video_rc >= 0);
    }
    size_t active_count = stream_connection_active_count(&s_connections);
    int terminal = peer && peer->state == STREAM_CONNECTION_CLOSING;
    if (peer && peer->in_flight) --peer->in_flight;
    pthread_cond_broadcast(&s_peer_idle);
    pthread_mutex_unlock(&s_conn_mtx);
    pthread_mutex_unlock(&s_handoff_mtx);
    if (terminal) _schedule_peer_close(token);
    if (current)
        LOG_I("客户端已连接（%zu/%d），下行订阅 audio=%s video=%s；上行媒体等待该端订阅",
              active_count, STREAM_MAX_CONNECTIONS,
              audio_rc >= 0 ? "成功" : "失败", video_rc >= 0 ? "成功" : "失败");
}

static void _on_conn_accepted(tirtc_conn_t hconn) {
    sdk_callback_enter(&s_callback_guard);
    pthread_mutex_lock(&s_conn_mtx);
    StreamPeerToken token = _token_locked(hconn);
    int duplicate = token.serial != 0;
    int added = s_service_active && !s_idle_reserved && !duplicate &&
                stream_connection_add_pending(&s_connections, hconn);
    if (added) token = _token_locked(hconn);
    else if (!duplicate) token = _remember_rejected_locked(hconn);
    pthread_mutex_unlock(&s_conn_mtx);
    if (duplicate) {
        LOG_D("忽略重复的客户端连接回调");
    } else if (!added) {
        if (token.serial)
            _schedule_peer_close(token);
        else
            LOG_E("STREAM rejected-peer owner capacity exceeds configured SDK limit");
    } else if (sdk_defer_copy_action(&s_callback_guard, _accept_connection, NULL,
                                     &token, sizeof(token))) {
        pthread_mutex_lock(&s_conn_mtx);
        (void)_mark_close_locked(token, 1);
        pthread_mutex_unlock(&s_conn_mtx);
        _schedule_peer_close(token);
    }
    sdk_callback_leave(&s_callback_guard);
}

static void _on_conn_error(tirtc_conn_t hconn, int error) {
    sdk_callback_enter(&s_callback_guard);
    LOG_E("on_conn_error: %s", TiRtcGetErrorStr(error));
    _request_peer_close(hconn, 1);
    sdk_callback_leave(&s_callback_guard);
}

static void _on_disconnected(tirtc_conn_t hconn) {
    sdk_callback_enter(&s_callback_guard);
    _request_peer_close(hconn, 2);
    sdk_callback_leave(&s_callback_guard);
}

static void _on_audio(tirtc_conn_t hconn, const TIRTCFRAMEINFO *frame, void *data) {
    sdk_callback_enter(&s_callback_guard);
    pthread_mutex_lock(&s_conn_mtx);
    int accepted = frame && data &&
                   stream_connection_accepts_down_audio(&s_connections, hconn) &&
                   frame->stream_id == STREAM_ID_DOWN_AUDIO;
    pthread_mutex_unlock(&s_conn_mtx);
    int sink_result = 0;
    if (accepted)
        sink_result = device_media_sink_submit(
            DEVICE_BUSINESS_STREAM, 0, frame->stream_id, frame->media,
            frame->flags, frame->ts, data, frame->length);
    MediaRxNotice notice;
    if (accepted && media_rx_log_note_sink_error(
            &s_rx_log, "实时流", frame, 0, sink_result, &notice))
        (void)sdk_defer_copy_action(
            &s_callback_guard, media_rx_log_emit, NULL, &notice, sizeof(notice));
    sdk_callback_leave(&s_callback_guard);
}

static void _on_video(tirtc_conn_t hconn, const TIRTCFRAMEINFO *frame, void *data) {
    sdk_callback_enter(&s_callback_guard);
    pthread_mutex_lock(&s_conn_mtx);
    int accepted = frame && data &&
                   stream_connection_accepts_down_video(&s_connections, hconn) &&
                   frame->stream_id == STREAM_ID_DOWN_VIDEO;
    pthread_mutex_unlock(&s_conn_mtx);
    int sink_result = 0;
    if (accepted)
        sink_result = device_media_sink_submit(
            DEVICE_BUSINESS_STREAM, 1, frame->stream_id, frame->media,
            frame->flags, frame->ts, data, frame->length);
    MediaRxNotice notice;
    if (accepted && media_rx_log_note_sink_error(
            &s_rx_log, "实时流", frame, 1, sink_result, &notice))
        (void)sdk_defer_copy_action(
            &s_callback_guard, media_rx_log_emit, NULL, &notice, sizeof(notice));
    sdk_callback_leave(&s_callback_guard);
}

static void _on_message(tirtc_conn_t hconn, const TIRTCFRAMEINFO *frame, void *data) {
    sdk_callback_enter(&s_callback_guard);
    (void)hconn;
    (void)frame;
    (void)data;
    sdk_callback_leave(&s_callback_guard);
}

static void _on_command(tirtc_conn_t hconn, uint32_t cmd, const void *data,
                        uint32_t length) {
    sdk_callback_enter(&s_callback_guard);
    (void)hconn;
    (void)cmd;
    (void)data;
    (void)length;
    sdk_callback_leave(&s_callback_guard);
}

static void _on_request_key_frame(tirtc_conn_t hconn, uint8_t stream_id) {
    sdk_callback_enter(&s_callback_guard);
    LOG_D("请求关键帧 stream_id=%u", stream_id);
    pthread_mutex_lock(&s_conn_mtx);
    if (stream_id == STREAM_ID_VIDEO &&
        stream_connection_is_active(&s_connections, hconn)) {
        (void)stream_connection_mark_video_recovery(&s_connections, hconn);
        if (stream_connection_video_subscriber_count(&s_connections) == 1)
            s_force_key = 1;
    }
    pthread_mutex_unlock(&s_conn_mtx);
    sdk_callback_leave(&s_callback_guard);
}

static int _on_sub_video(tirtc_conn_t hconn, uint8_t stream_id) {
    sdk_callback_enter(&s_callback_guard);
    LOG_D("订阅视频 stream_id=%u", stream_id);
    pthread_mutex_lock(&s_conn_mtx);
    int media_was_active = stream_connection_has_send_media(&s_connections);
    int accepted = stream_id == STREAM_ID_VIDEO &&
                   stream_connection_subscribe_video(&s_connections, hconn);
    if (accepted && !media_was_active) {
        /* H5 subscribes after connect completes and may have missed the IDR
         * sent when the connection was accepted. */
        s_force_key = 1;
    }
    pthread_mutex_unlock(&s_conn_mtx);
    sdk_callback_leave(&s_callback_guard);
    return accepted ? 0 : -1;
}

static int _on_sub_audio(tirtc_conn_t hconn, uint8_t stream_id) {
    sdk_callback_enter(&s_callback_guard);
    LOG_D("订阅音频 stream_id=%u", stream_id);
    pthread_mutex_lock(&s_conn_mtx);
    int accepted = stream_id == STREAM_ID_AUDIO &&
                   stream_connection_subscribe_audio(&s_connections, hconn);
    pthread_mutex_unlock(&s_conn_mtx);
    sdk_callback_leave(&s_callback_guard);
    return accepted ? 0 : -1;
}

static void _on_unsubscribe_video(tirtc_conn_t hconn, uint8_t stream_id) {
    sdk_callback_enter(&s_callback_guard);
    pthread_mutex_lock(&s_conn_mtx);
    if (stream_id == STREAM_ID_VIDEO)
        stream_connection_unsubscribe_video(&s_connections, hconn);
    pthread_mutex_unlock(&s_conn_mtx);
    sdk_callback_leave(&s_callback_guard);
}

static void _on_unsubscribe_audio(tirtc_conn_t hconn, uint8_t stream_id) {
    sdk_callback_enter(&s_callback_guard);
    pthread_mutex_lock(&s_conn_mtx);
    if (stream_id == STREAM_ID_AUDIO)
        stream_connection_unsubscribe_audio(&s_connections, hconn);
    pthread_mutex_unlock(&s_conn_mtx);
    sdk_callback_leave(&s_callback_guard);
}

static void *_push_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&s_conn_mtx);
    uint64_t generation = s_media_generation;
    pthread_mutex_unlock(&s_conn_mtx);
    int source_result = 0;
    int has_video = device_media_source_has_video(&s_media);
    StreamMediaTimeline timeline;
    stream_media_timeline_init(&timeline);
    int64_t wall_start_ms = now_ms();

    while (_push_should_run() && !g_stop) {
        StreamPeerToken audio_targets[STREAM_MAX_CONNECTIONS];
        StreamPeerToken video_targets[STREAM_MAX_CONNECTIONS];
        pthread_mutex_lock(&s_conn_mtx);
        size_t audio_count = _snapshot_tokens_locked(audio_targets, 0);
        size_t video_count = has_video ? _snapshot_tokens_locked(video_targets, 1) : 0;
        pthread_mutex_unlock(&s_conn_mtx);
        int audio_enabled = audio_count > 0;
        int video_enabled = video_count > 0;
        int64_t elapsed = now_ms() - wall_start_ms;
        int audio_started = 0;
        int video_started = 0;
        int media_active = stream_media_timeline_observe(
            &timeline, has_video, audio_enabled, video_enabled, elapsed,
            &audio_started, &video_started);
        (void)audio_started;
        if (!media_active) {
            sleep_ms(10);
            continue;
        }
        if (video_started) {
            pthread_mutex_lock(&s_conn_mtx);
            s_force_key = 1;
            pthread_mutex_unlock(&s_conn_mtx);
        }
        double target_pts = stream_media_timeline_target(&timeline, has_video);
        int64_t wait_ms = (int64_t)target_pts - elapsed;
        if (wait_ms > 2) {
            sleep_ms((int)(wait_ms > 50 ? 50 : wait_ms));
            continue;
        }

        int send_audio = stream_media_timeline_next_is_audio(
            &timeline, has_video);
        TIRTCFRAMEINFO frame;
        memset(&frame, 0, sizeof(frame));
        DeviceMediaPacket packet;
        if (send_audio) {
            source_result = device_media_source_next_audio(&s_media, &packet);
            if (source_result <= 0)
                break;
            stream_media_timeline_rebase_after_read(
                &timeline.audio_pts_ms, &timeline.video_pts_ms,
                timeline.audio_was_enabled, timeline.video_was_enabled,
                now_ms() - wall_start_ms);
            frame.stream_id = STREAM_ID_AUDIO;
            frame.media = s_audio_format->media;
            frame.flags = s_audio_format->flags;
            frame.ts = (uint32_t)timeline.audio_pts_ms;
            frame.length = (uint32_t)packet.length;
            stream_media_timeline_advance_audio(
                &timeline, packet.duration_ms);
        } else {
            source_result = device_media_source_next_video(
                &s_media, _take_force_key(), &packet);
            if (source_result <= 0)
                break;
            stream_media_timeline_rebase_after_read(
                &timeline.audio_pts_ms, &timeline.video_pts_ms,
                timeline.audio_was_enabled, timeline.video_was_enabled,
                now_ms() - wall_start_ms);
            frame.stream_id = STREAM_ID_VIDEO;
            frame.media = s_video_format->media;
            frame.flags = packet.key_frame ? TIRTC_FRAME_FLAG_KEY_FRAME : 0;
            frame.ts = (uint32_t)timeline.video_pts_ms;
            frame.length = (uint32_t)packet.length;
            stream_media_timeline_advance_video(
                &timeline, 1000.0 / VIDEO_FPS);
        }

        _stats_source_packet(send_audio);
        StreamPeerToken *targets = send_audio ? audio_targets : video_targets;
        size_t target_count = send_audio ? audio_count : video_count;
        for (size_t i = 0; i < target_count; ++i) {
            StreamPeerToken token = targets[i];
            if (!_begin_send(token, send_audio, packet.key_frame)) continue;
            int attempted = 0;
            int rc = send_audio
                ? device_tirtc_send_audio_traced(
                      &s_media, token.handle, &frame, packet.data, &attempted)
                : device_tirtc_send_video_traced(
                      &s_media, token.handle, &frame, packet.data, &attempted);
            _stats_send_result(send_audio, rc, attempted);
            _end_send(token, send_audio, packet.key_frame, rc);
        }
    }

    if (source_result < 0)
        _record_media_failure(source_result, generation, 1);
    device_media_source_close(&s_media);
    pthread_mutex_lock(&s_conn_mtx);
    s_push_running = 0;
    pthread_mutex_unlock(&s_conn_mtx);
    LOG_I("推流线程退出");
    return NULL;
}

int stream_service_register(void) {
    TIRTCCALLBACKS callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.on_conn_accepted = _on_conn_accepted;
    callbacks.on_conn_error = _on_conn_error;
    callbacks.on_disconnected = _on_disconnected;
    callbacks.on_audio = _on_audio;
    callbacks.on_video = _on_video;
    callbacks.on_message = _on_message;
    callbacks.on_command = _on_command;
    callbacks.on_request_key_frame = _on_request_key_frame;
    callbacks.on_subscribe_video = _on_sub_video;
    callbacks.on_unsubscribe_video = _on_unsubscribe_video;
    callbacks.on_subscribe_audio = _on_sub_audio;
    callbacks.on_unsubscribe_audio = _on_unsubscribe_audio;
    return tirtc_runtime_register_service(
        TIRTC_SERVICE_STREAM, &callbacks, &s_callback_guard);
}

int stream_service_start(const char *video_path, const char *audio_path,
                         const char *audio_format, const char *video_format) {
    const AudioFormat *audio = audio_format_find(audio_format);
    const VideoFormat *video = video_format_find(video_format);
    if (!audio || ((video_path && video_path[0]) && !video)) return -1;
    pthread_mutex_lock(&s_lifecycle_mtx);
    pthread_mutex_lock(&s_handoff_mtx);
    pthread_mutex_lock(&s_conn_mtx);
    if (s_service_active) {
        pthread_mutex_unlock(&s_conn_mtx);
        pthread_mutex_unlock(&s_handoff_mtx);
        pthread_mutex_unlock(&s_lifecycle_mtx);
        return -EBUSY;
    }
    s_audio_format = audio;
    s_video_format = video;
    STR_COPY(s_video_path, video_path ? video_path : "");
    STR_COPY(s_audio_path, audio_path ? audio_path : "");
    stream_connection_set_init(&s_connections, s_video_path[0] != '\0');
    if (++s_owner_epoch == 0) ++s_owner_epoch;
    s_media_generation = device_adapter_session_generation(DEVICE_BUSINESS_STREAM);
    s_media_failure = s_media_failure_taken = 0;
    s_service_active = 1;
    pthread_mutex_unlock(&s_conn_mtx);
    pthread_mutex_unlock(&s_handoff_mtx);
    pthread_mutex_unlock(&s_lifecycle_mtx);
    LOG_I("实时流业务已就绪（上行 audio=%s video=%s；下行提交 media sink）",
          audio->name, s_video_path[0] ? video->name : "关闭");
    return 0;
}

void stream_service_stop(void) {
    pthread_mutex_lock(&s_lifecycle_mtx);
    pthread_mutex_lock(&s_handoff_mtx);
    pthread_mutex_lock(&s_conn_mtx);
    if (!s_service_active) {
        pthread_mutex_unlock(&s_conn_mtx);
        pthread_mutex_unlock(&s_handoff_mtx);
        _drain_closing_peers();
        sdk_callback_wait_all(&s_callback_guard);
        pthread_mutex_unlock(&s_lifecycle_mtx);
        return;
    }
    s_service_active = 0;
    StreamPeerToken tokens[STREAM_MAX_CONNECTIONS];
    size_t count = 0;
    for (size_t i = 0; i < STREAM_MAX_CONNECTIONS; ++i) {
        StreamConnection *peer = &s_connections.clients[i];
        if (peer->state != STREAM_CONNECTION_FREE) {
            StreamPeerToken token = {peer->handle, peer->serial, s_owner_epoch};
            _mark_close_locked(token, 1);
            tokens[count++] = token;
        }
    }
    pthread_mutex_unlock(&s_conn_mtx);
    _stop_push_thread();
    for (size_t i = 0; i < count; ++i) _close_peer(tokens[i]);
    _drain_closing_peers();
    /* A queued accept can be waiting for handoff. Let it see the retired token
     * before draining callbacks; lifecycle still prevents a new service start. */
    pthread_mutex_unlock(&s_handoff_mtx);
    sdk_callback_wait_all(&s_callback_guard);
    pthread_mutex_unlock(&s_lifecycle_mtx);
    LOG_I("实时流业务已停止");
}

int stream_is_active(void) {
    pthread_mutex_lock(&s_conn_mtx);
    int active = s_service_active;
    pthread_mutex_unlock(&s_conn_mtx);
    return active;
}
