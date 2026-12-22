#include "xiaotai_start209.h"
#include "xiaotai_tirtc.h"
#include "xiaotai_build_identity.h"
#include "xiaotai_session_diag.h"

#include "xiaotai_log.h"
#include "xiaotai_mem_diag.h"
#include <components/system.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "tirtc/tirtc_jl701n.h"
#include "../../../common/tirtc/h5_fanout_api.h"
#include "xiaotai_audio.h"
#include "xiaotai_time.h"
#include "xiaotai_tirtc_recovery.h"
#include "xiaotai_video.h"

#define TAG "xiaotai_tirtc"
#define TIRTC_LOG_LEVEL_MAX 17
#define TIRTC_SDK_LOG_CHUNK_LEN 255U
/* Bound queued AI audio independently of the shared transport budget. */
#define AI_UPLINK_QUEUE_BUDGET_BYTES (8U * 1024U)
#define AI_UPLINK_BACKPRESSURE_LOG_MS 2000U

static volatile xiaotai_tirtc_state_t s_state = XIAOTAI_TIRTC_STOPPED;
static bool s_initialized;
/* Preserve the SDK's own default until the console explicitly overrides it.
 * Values above 10 select tgtrp level (value - 10); 17 enables level 7. */
static int s_log_level = XIAOTAI_TIRTC_LOG_LEVEL_SDK_DEFAULT;
static xiaotai_tirtc_handlers_t s_handlers;

/* TiRTC passes a byte span, not a NUL-terminated string.  Copy bounded
 * chunks so SDK messages never become a printf format string.  The SDK can
 * call this on its transport thread, so console buffer exhaustion must drop
 * a log instead of waiting for the shell task while transport locks are held. */
static void tirtc_sdk_log_callback(const char *log, uint32_t length)
{
    if (log == NULL || length == 0U) return;

    while (length > 0U) {
        uint32_t chunk_length = length;
        if (chunk_length > TIRTC_SDK_LOG_CHUNK_LEN) {
            chunk_length = TIRTC_SDK_LOG_CHUNK_LEN;
        }

        char chunk[TIRTC_SDK_LOG_CHUNK_LEN + 1U];
        memcpy(chunk, log, chunk_length);
        chunk[chunk_length] = '\0';
        bk_printf_raw_nonblock(BK_LOG_NONE, NULL, "%s", chunk);

        log += chunk_length;
        length -= chunk_length;
    }
}

#define STREAM_UP_AUDIO_ID 10U
#define STREAM_UP_VIDEO_ID 11U
#define STREAM_DOWN_AUDIO_ID 14U
#define VOIP_AUDIO_ID 0U
#define AI_AUDIO_ID 1U
#define ROOM_AUDIO_ID 1U
#define MEDIA_QUEUE_DEPTH 8U
#define OUTGOING_CONNECT_MIN_HEAP (64U * 1024U)
#define OUTGOING_CLEANUP_GRACE_MS 3000U
#define OUTGOING_RETAINED_HEAP_LIMIT (12U * 1024U)
#define AI_CLOSE_PLAYBACK_QUIET_MS 120U
#define AI_CLOSE_DRAIN_TIMEOUT_MS 3000U
#define AI_CLOSE_DRAIN_POLL_MS 10U

typedef enum {
    CONNECTION_NONE = 0,
    CONNECTION_STREAM,
    CONNECTION_AI,
    CONNECTION_CALL,
    CONNECTION_VOIP,
    CONNECTION_ROOM,
} connection_mode_t;

typedef enum {
    MEDIA_EVENT_CONNECTED = 1,
    MEDIA_EVENT_DISCONNECT,
    MEDIA_EVENT_CLOSED,
    MEDIA_EVENT_AI_CONNECTED = 7, /* Keep existing event numbers in diagnostics. */
    MEDIA_EVENT_AI_COMMAND,
    MEDIA_EVENT_CALL_CONNECTED,
    MEDIA_EVENT_CALL_ACCEPT,
    MEDIA_EVENT_VOIP_CONNECTED,
    MEDIA_EVENT_VOIP_ACCEPT,
    MEDIA_EVENT_ROOM_CONNECTED,
    MEDIA_EVENT_ROOM_COMMAND,
    MEDIA_EVENT_WAKE,
} media_event_type_t;

typedef struct {
    media_event_type_t type;
    tirtc_conn_t connection;
    uint32_t generation;
    int error;
    connection_mode_t mode;
    uint32_t command;
    void *data;
    uint32_t length;
    uint32_t received_ms;
    unsigned sdk_serial;
} media_event_t;

static beken_mutex_t s_media_lifecycle_mutex;
/* Explicitly initialized before workers; BR28 exclusive accesses require SRAM. */
static atomic_uint s_lc_start_gate
    __attribute__((used, section(".sram_spinlock_section")));
static beken_queue_t s_media_queue;
static beken_thread_t s_media_thread;
static atomic_uintptr_t s_connection;
static atomic_uint_fast32_t s_generation_counter;
static atomic_uint_fast32_t s_active_generation;
static atomic_int s_connection_error;
static atomic_int s_connection_mode;
static atomic_uint s_ai_cancel_tail_generation;
static atomic_uint_fast32_t s_pending_ai_generation;
static atomic_uint_fast32_t s_pending_call_generation;
static atomic_uint_fast32_t s_pending_outbound_call_generation;
static atomic_bool s_call_is_caller;
static atomic_bool s_call_accept_seen;
static atomic_uint_fast32_t s_pending_voip_generation;
static atomic_uint_fast32_t s_pending_room_generation;
/* Remote hangup and the SDK error callback can arrive in the same transport
 * turn.  Only one owner may ask the SDK to destroy the active connection. */
static atomic_bool s_active_disconnect_queued;
/* Keep ownership until a failed/stale handle emits on_disconnected(). The
 * SDK can still own DTLS and PeerConnection memory after a connect result. */
static atomic_bool s_outgoing_connect_inflight;
static atomic_uintptr_t s_outgoing_cleanup_connection;
static atomic_bool s_recovery_required;
/* The SDK destroy callback may run while its transport holds SMP locks.
 * Publish one completed close to the media worker without entering an RTOS
 * queue from that callback. 0=empty, 1=publishing/cleaning media, 2=ready,
 * 3=worker wake queued by the control task. */
/* Keep exclusive accesses in the SDK's reserved SRAM section. The BR28
 * packer omits this section from the boot image, so explicitly initialize it
 * before the control task can poll it. */
static atomic_int s_pending_close_state
    __attribute__((used, section(".sram_spinlock_section")));
static media_event_t s_pending_close_event;
static atomic_bool s_cleanup_probe_active;
static atomic_uint_fast32_t s_cleanup_probe_started_ms;
static atomic_uint_fast32_t s_outgoing_heap_baseline;
static atomic_bool s_voip_accept_seen;
static atomic_bool s_audio_subscribed;
static atomic_bool s_video_subscribed;
static atomic_uint_fast32_t s_rejected_audio_frames;
static atomic_uint_fast32_t s_received_audio_frames;
static char s_active_call_room[128];


#include "xiaotai_conn_calls.inc"
#include "xiaotai_handoff202.h"
#include "xiaotai_voip_gate.inc"
#include "xiaotai_uplink_counts.inc"
#include "xiaotai_uplink_coarse143.h"
#include "xiaotai_uplink_coarse143.inc"
/* clean137: intrusive library observers deliberately absent. */

/* Active or published close identity owns media; failed connects with a NULL
 * handle never own the next generation's prepared audio. Called under gate. */
static bool media_event_owns_media(const media_event_t *event)
{
    uintptr_t live = atomic_load_explicit(&s_connection, memory_order_acquire);
    uint32_t generation = atomic_load_explicit(&s_active_generation, memory_order_acquire);
    if (event->connection == NULL) return false;
    if (live != 0U)
        return live == (uintptr_t)event->connection && generation == event->generation;
    return atomic_load_explicit(&s_pending_close_state, memory_order_acquire) != 0 &&
           event->connection == s_pending_close_event.connection &&
           event->generation == s_pending_close_event.generation;
}

void xiaotai_tirtc_log_lifecycle(void)
{
    if (s_media_lifecycle_mutex == NULL) return;
    conn_calls_log();
    tx_counts_log();
    BK_LOGI(TAG, "XLC media g=%u conn=%u mode=%d running=%u close=%u gate=%u\n",
        (unsigned)atomic_load(&s_active_generation), atomic_load(&s_connection) != 0,
        (int)atomic_load(&s_connection_mode), xiaotai_audio_running(),
        (unsigned)atomic_load(&s_pending_close_state), (unsigned)atomic_load(&s_lc_start_gate));
}

static bool connection_matches(tirtc_conn_t connection)
{
    return atomic_load_explicit(&s_connection, memory_order_acquire) ==
           (uintptr_t)connection;
}

/* TiRTC media/command APIs return a non-negative accepted byte/count value,
 * not necessarily zero.  Keep the SDK value at the boundary only long enough
 * to detect errors, then expose the BK-style zero-success contract internally. */
static int normalize_tirtc_result(int rc)
{
    return rc < 0 ? rc : BK_OK;
}

void xiaotai_tirtc_ai_cancel_tail(uint32_t generation)
{
    if (generation == 0U) return;
    /* Local intent can arrive after on_disconnected cleared the SDK handle,
     * or while the media worker is draining. Never stop drivers on this core. */
    atomic_store_explicit(&s_ai_cancel_tail_generation, generation,
                          memory_order_release);
}

static void drain_ai_playback_after_transport_close(uint32_t generation)
{
    xiaotai_audio_playback_boundary(true);
    xiaotai_audio_log_playback_status("transport-close");
    uint32_t started_ms = rtos_get_time();
    while (!(generation != 0U && atomic_load_explicit(
                 &s_ai_cancel_tail_generation, memory_order_acquire) == generation) &&
           xiaotai_audio_running() &&
           !xiaotai_audio_playback_is_drained(AI_CLOSE_PLAYBACK_QUIET_MS) &&
           (int32_t)(rtos_get_time() - started_ms) <
               (int32_t)AI_CLOSE_DRAIN_TIMEOUT_MS) {
        rtos_delay_milliseconds(AI_CLOSE_DRAIN_POLL_MS);
    }
    bool cancelled = generation != 0U && atomic_load_explicit(
        &s_ai_cancel_tail_generation, memory_order_acquire) == generation;
    bool drained = !cancelled && xiaotai_audio_playback_is_drained(
        AI_CLOSE_PLAYBACK_QUIET_MS);
    xiaotai_audio_log_playback_status(cancelled ? "cancelled" : (drained ? "drained" : "timeout"));
    BK_LOGI(TAG, "AI playback after transport close %s elapsed=%u ms\n",
            cancelled ? "cancelled" : (drained ? "drained" : "timeout"),
            (unsigned)(rtos_get_time() - started_ms));
}

static const char *connection_mode_name(connection_mode_t mode)
{
    switch (mode) {
        case CONNECTION_STREAM: return "stream";
        case CONNECTION_AI: return "ai";
        case CONNECTION_CALL: return "call";
        case CONNECTION_VOIP: return "voip";
        case CONNECTION_ROOM: return "room";
        default: return "none";
    }
}

static uint8_t expected_downlink_audio_stream(connection_mode_t mode)
{
    switch (mode) {
        case CONNECTION_STREAM: return STREAM_DOWN_AUDIO_ID;
        case CONNECTION_AI: return AI_AUDIO_ID;
        case CONNECTION_VOIP: return VOIP_AUDIO_ID;
        case CONNECTION_ROOM: return ROOM_AUDIO_ID;
        case CONNECTION_CALL: return STREAM_UP_AUDIO_ID;
        default: return UINT8_MAX;
    }
}



static int subscribe_stream_talkback_audio(tirtc_conn_t connection)
{
    int rc = TiRtcSubscribeAudio(connection, STREAM_DOWN_AUDIO_ID);
    if (rc >= 0) {
        BK_LOGI(TAG,
                "H5 talkback audio subscribed stream=%u\n",
                STREAM_DOWN_AUDIO_ID);
    }
    return normalize_tirtc_result(rc);
}

static bool queue_media_event(media_event_type_t type,
                              tirtc_conn_t connection,
                              uint32_t generation,
                              int error)
{
    media_event_t event = {
        .type = type,
        .connection = connection,
        .generation = generation,
        .sdk_serial = conn_calls_serial(connection),
        .error = error,
        .mode = (connection_mode_t)atomic_load_explicit(
            &s_connection_mode, memory_order_acquire),
    };
    if (s_media_queue == NULL ||
        rtos_push_to_queue(&s_media_queue, &event, 0) != BK_OK) {
        BK_LOGE(TAG, "media event queue full type=%d\n", (int)type);
        return false;
    }
    return true;
}

static bool queue_active_disconnect_once(tirtc_conn_t connection,
                                         uint32_t generation,
                                         int error)
{
    if (connection == NULL || !connection_matches(connection)) return false;
    bool expected = false;
    if (!atomic_compare_exchange_strong_explicit(
            &s_active_disconnect_queued, &expected, true,
            memory_order_acq_rel, memory_order_acquire)) {
        BK_LOGI(TAG,
                "duplicate disconnect ignored handle=%p generation=%u error=%d\n",
                connection, (unsigned)generation, error);
        return true;
    }
    if (atomic_load(&s_connection_mode) == CONNECTION_VOIP) X202("disc", generation, error);
    conn_calls_quiesce(connection);
    if (error != 0) {
        int unset = 0;
        (void)atomic_compare_exchange_strong_explicit(
            &s_connection_error, &unset, error,
            memory_order_acq_rel, memory_order_acquire);
    }
    if (!queue_media_event(MEDIA_EVENT_DISCONNECT, connection, generation,
                           error)) {
        /* QUIET + active flag are a persistent fallback. The media worker
         * synthesizes this event even if the RTOS queue was full. */
        return true;
    }
    return true;
}

static bool claim_outgoing_connect(void)
{
    if (conn_calls_busy()) return false;
    uint32_t free_heap = rtos_get_free_heap_size();
    if (free_heap < OUTGOING_CONNECT_MIN_HEAP) {
        atomic_store_explicit(&s_recovery_required, true,
                              memory_order_release);
        BK_LOGE(TAG,
                "outgoing connect blocked: heap=%u requires=%u; recovery scheduled\n",
                (unsigned)free_heap,
                (unsigned)OUTGOING_CONNECT_MIN_HEAP);
        return false;
    }
    bool expected = false;
    bool claimed = atomic_compare_exchange_strong_explicit(
        &s_outgoing_connect_inflight, &expected, true,
        memory_order_acq_rel, memory_order_acquire);
    if (claimed) {
        atomic_store_explicit(&s_outgoing_heap_baseline, free_heap,
                              memory_order_release);
    }
    return claimed;
}

static void release_outgoing_connect(void)
{
    atomic_store_explicit(&s_outgoing_connect_inflight, false,
                          memory_order_release);
}

static void require_recovery_if_heap_low(const char *reason)
{
    uint32_t free_heap = rtos_get_free_heap_size();
    if (free_heap >= OUTGOING_CONNECT_MIN_HEAP) return;
    atomic_store_explicit(&s_recovery_required, true, memory_order_release);
    BK_LOGE(TAG, "TiRTC recovery required reason=%s heap=%u requires=%u\n",
            reason, (unsigned)free_heap,
            (unsigned)OUTGOING_CONNECT_MIN_HEAP);
}

static void release_outgoing_without_handle(const char *reason)
{
    uint32_t free_heap = rtos_get_free_heap_size();
    uint32_t baseline = (uint32_t)atomic_load_explicit(
        &s_outgoing_heap_baseline, memory_order_acquire);
    if (free_heap < OUTGOING_CONNECT_MIN_HEAP) {
        atomic_store_explicit(&s_recovery_required, true,
                              memory_order_release);
        BK_LOGE(TAG,
                "TiRTC recovery required reason=%s heap=%u baseline=%u\n",
                reason, (unsigned)free_heap, (unsigned)baseline);
        return;
    }
    /* A NULL callback handle gives the application nothing it can drain.
     * Keep the adapter busy while the SDK gets a bounded opportunity to
     * destroy its WHIP/DTLS worker. Recovery polling compares against the
     * pre-connect heap before allowing another outgoing session. */
    atomic_store_explicit(&s_cleanup_probe_started_ms, rtos_get_time(),
                          memory_order_release);
    atomic_store_explicit(&s_cleanup_probe_active, true,
                          memory_order_release);
    BK_LOGW(TAG,
            "waiting for TiRTC null-handle cleanup reason=%s heap=%u baseline=%u grace=%u\n",
            reason, (unsigned)free_heap, (unsigned)baseline,
            (unsigned)OUTGOING_CLEANUP_GRACE_MS);
}

static bool queue_outgoing_cleanup(tirtc_conn_t connection,
                                   uint32_t generation,
                                   const char *reason)
{
    if (connection == NULL) return false;
    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(
            &s_outgoing_cleanup_connection, &expected,
            (uintptr_t)connection, memory_order_acq_rel,
            memory_order_acquire)) {
        BK_LOGE(TAG,
                "outgoing cleanup collision handle=%p owned=%p reason=%s\n",
                connection, (void *)expected, reason);
        return false;
    }
    if (!queue_media_event(MEDIA_EVENT_DISCONNECT, connection, generation,
                           TIRTC_E_CONN_OTHER_ERROR)) {
        BK_LOGE(TAG,
                "outgoing cleanup queue failed handle=%p reason=%s\n",
                connection, reason);
        return false;
    }
    BK_LOGI(TAG, "outgoing cleanup queued handle=%p reason=%s\n",
            connection, reason);
    return true;
}

static int send_encoded_audio(const uint8_t *audio,
                              size_t size,
                              uint32_t timestamp_ms,
                              void *context)
{
    (void)context;
    tirtc_conn_t connection = (tirtc_conn_t)atomic_load_explicit(
        &s_connection, memory_order_acquire);
    connection_mode_t mode = (connection_mode_t)atomic_load_explicit(
        &s_connection_mode, memory_order_acquire);
    /* H5 and AI publishing are subscription-driven. Device calls and WeChat
     * VoIP start capture after call acceptance; group-room audio is driven by
     * the local PTT state. None of those paths may wait for an optional
     * on_subscribe_audio callback before publishing. */
    bool subscription_required = mode == CONNECTION_STREAM ||
                                 mode == CONNECTION_AI;
    if (connection==NULL) return tx_count(TX_NONE,TIRTC_E_BUSY);
    if (atomic_load(&s_active_disconnect_queued)) return tx_count(TX_CLOSING,TIRTC_E_BUSY);
    if (subscription_required && !atomic_load(&s_audio_subscribed))
        return tx_count(TX_UNSUB,TIRTC_E_BUSY);
    TIRTCFRAMEINFO frame = {
        .stream_id = mode == CONNECTION_AI ? AI_AUDIO_ID :
                     (mode == CONNECTION_ROOM ? ROOM_AUDIO_ID :
                      (mode == CONNECTION_VOIP ? VOIP_AUDIO_ID :
                                                STREAM_UP_AUDIO_ID)),
        .media = TIRTC_AUDIO_ALAW,
        .flags = mode == CONNECTION_AI ? TIRTC_AUDIOSAMPLE_16K16B1C :
                                         TIRTC_AUDIOSAMPLE_8K16B1C,
        .ts = timestamp_ms,
        .length = (uint32_t)size,
    };
    if (mode == CONNECTION_AI) {
        size_t queued = (TiRtcGetSendBufferUsed)(connection);
        uint32_t physical = byle_get_free_physical_bytes();
        /* Admission itself is cheap; the accepted frame and later history are not.
         * Keep stack remapping headroom plus a conservative per-frame allocation. */
        uint32_t floor_bytes = xiaotai_audio_uplink_physical_floor();
        bool queue_full = queued >= AI_UPLINK_QUEUE_BUDGET_BYTES ||
                          size > AI_UPLINK_QUEUE_BUDGET_BYTES - queued;
        const uint32_t frame_reserve = 1024U + (uint32_t)size;
        static bool physical_throttled;
        uint32_t needed = floor_bytes + frame_reserve + (physical_throttled ? 4096U : 0U);
        physical_throttled = physical < needed;
        if (queue_full || physical_throttled) {
            static bool logged;
            static uint32_t last_log_ms;
            const uint32_t now_ms = rtos_get_time();
            if (!logged || (uint32_t)(now_ms - last_log_ms) >=
                           AI_UPLINK_BACKPRESSURE_LOG_MS) {
                logged = true;
                last_log_ms = now_ms;
                BK_LOGW(TAG, "AI uplink backpressure reason=%s queued_bytes=%u frame_bytes=%u budget_bytes=%u physical_bytes=%u floor_bytes=%u\n",
                        queue_full ? "queue" : "physical", (unsigned)queued,
                        (unsigned)size, (unsigned)AI_UPLINK_QUEUE_BUDGET_BYTES,
                        (unsigned)physical, (unsigned)floor_bytes);
            }
            return tx_count(queue_full?TX_QUEUE:TX_PHYSICAL,TIRTC_E_BUSY);
        }
    }
    uc143_product((unsigned)mode);
    int rc=TiRtcSendAudioStream(connection,&frame,audio);
    return tx_count(rc>=0?TX_OK:rc==-3?TX_LIB3:TX_LIB_OTHER,rc);
}

static bool take_pending_close_event(media_event_t *event)
{
    int ready = 3;
    if (!atomic_compare_exchange_strong_explicit(
            &s_pending_close_state, &ready, 1,
            memory_order_acq_rel, memory_order_acquire)) {
        return false;
    }
    *event = s_pending_close_event;
    /* Keep admission closed until the worker has stopped the old media. */
    return true;
}

static bool media_wait_next_event(media_event_t *event)
{
    /* Independent of the control task, which can be waiting in WHIP HTTP.
     * No new thread. Unknown errors and full-queue closes remain observable. */
    byle_reaper_guard();
    byle_reap_threads();
    /* Retry failed/no-followup detached exits from an external task. */
    static uint32_t last_sa_reap;
    uint32_t reap_now=rtos_get_time();
    if ((uint32_t)(reap_now-last_sa_reap)>=500U) {
        last_sa_reap=reap_now; byle_thread_reap_finished();
    }
    conn_calls_service();
    tirtc_conn_t active = (tirtc_conn_t)atomic_load(&s_connection);
    if (active && atomic_load(&s_active_disconnect_queued) && conn_calls_quiet(active)) {
        *event = (media_event_t){.type=MEDIA_EVENT_DISCONNECT, .connection=active,
            .generation=(uint32_t)atomic_load(&s_active_generation),
            .sdk_serial=conn_calls_serial(active),
            .mode=(connection_mode_t)atomic_load(&s_connection_mode),
            .error=atomic_load(&s_connection_error)};
        return true;
    }
    int ready = 2;
    if (atomic_compare_exchange_strong(&s_pending_close_state, &ready, 1)) {
        *event = s_pending_close_event;
        return true;
    }
    if (rtos_pop_from_queue(&s_media_queue, event, 100U) != BK_OK) return false;
    if (event->type != MEDIA_EVENT_WAKE) return true;
    return take_pending_close_event(event);
}

void xiaotai_tirtc_service_close_wakeup(void)
{
    int ready = 2;
    if (s_media_queue == NULL ||
        atomic_load_explicit(&s_pending_close_state, memory_order_acquire) != ready ||
        !atomic_compare_exchange_strong_explicit(
            &s_pending_close_state, &ready, 3,
            memory_order_acq_rel, memory_order_acquire)) return;
    media_event_t wake = {.type = MEDIA_EVENT_WAKE};
    if (rtos_push_to_queue(&s_media_queue, &wake, 0) != BK_OK)
        atomic_store_explicit(&s_pending_close_state, 2,
                              memory_order_release);
}

/* Media worker owns these counters. Callback only timestamps and queues. */
static void ai_signal_timing(const media_event_t *event)
{
    static uint32_t generation, count, maximum, reported_ms;
    uint32_t now = rtos_get_time();
    if (generation != event->generation) {
        generation = event->generation;
        count = maximum = reported_ms = 0U;
    }
    uint32_t delay = now - event->received_ms;
    if (delay > maximum) maximum = delay;
    ++count;
    if (count == 1U || now - reported_ms >= 1000U) {
        BK_LOGD(TAG, "AI_SIGNAL generation=%u count=%u rx_ms=%u at_ms=%u "
                "queue_ms=%u queue_max_ms=%u bytes=%u\n",
                (unsigned)generation, (unsigned)count,
                (unsigned)event->received_ms, (unsigned)now,
                (unsigned)delay, (unsigned)maximum, (unsigned)event->length);
        reported_ms = now;
    }
}

static void media_worker(beken_thread_arg_t argument)
{
    (void)argument;
    media_event_t event;
    byle_log_task_stack("tirtc_media_worker_enter");
    for (;;) {
        if (!media_wait_next_event(&event)) {
            continue;
        }
        if (event.type == MEDIA_EVENT_DISCONNECT) {
            if (!conn_calls_event_matches(event.connection, event.sdk_serial)) continue;
            if (event.connection != NULL) {
                /* The SDK connection must outlive every media callback. Stop
                 * and join capture first so xiaotai_mic cannot enter
                 * TiRtcSendAudioStream while TiRtcDisconnect frees its
                 * channel/KCP state. Stale outgoing cleanup does not own the
                 * active media pipeline and must not stop it. */
                rtos_lock_mutex(&s_media_lifecycle_mutex);
                if (connection_matches(event.connection) &&
                    event.generation != atomic_load(&s_active_generation)) {
                    BK_LOGW(TAG, "XLC stale-disconnect ignored g=%u\n", (unsigned)event.generation);
                    rtos_unlock_mutex(&s_media_lifecycle_mutex);
                    continue;
                }
                if (media_event_owns_media(&event)) {
#if XIAOTAI_MEM_DIAG
                    xiaotai_mem_mark(event.generation, "pre_end");
#endif
                    (void)xiaotai_video_stop();
                    /* A remote AI close can race end_session while decoded
                     * speech remains queued. Drain before audio_stop clears
                     * that queue; user hangup still stops immediately. */
                    if (event.mode == CONNECTION_AI && event.error != 0) {
                        xiaotai_audio_set_uplink_enabled(false);
                        drain_ai_playback_after_transport_close(event.generation);
                    }
                    if (xiaotai_audio_stop() != BK_OK) {
                        conn_calls_fail();
                        BK_LOGW(TAG, "XLC disconnect blocked by worker join g=%u\n", (unsigned)event.generation);
                        rtos_unlock_mutex(&s_media_lifecycle_mutex);
                        continue;
                    }
                }
                rtos_unlock_mutex(&s_media_lifecycle_mutex);
                BK_LOGI(TAG,
                        "TiRtcDisconnect begin handle=%p mode=%d generation=%u\n",
                        event.connection, (int)event.mode,
                        (unsigned)event.generation);
                (void)TiRtcDisconnect(event.connection);
                BK_LOGI(TAG, "TiRtcDisconnect returned handle=%p\n",
                        event.connection);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_CONNECTED) {
            /* First viewer may leave before this queued start is serviced.
             * Remaining viewers retain the same product generation/encoder. */
            if (event.generation == atomic_load(&s_active_generation) &&
                atomic_load(&s_connection_mode) == CONNECTION_STREAM)
                event.connection = (tirtc_conn_t)atomic_load(&s_connection);
            if (!connection_matches(event.connection)) continue;
            xiaotai_audio_set_uplink_enabled(false);
            bool accepted = s_handlers.on_stream_connected == NULL ||
                s_handlers.on_stream_connected(event.generation,
                                                s_handlers.context);
            int rc = accepted ?
                xiaotai_audio_start(XIAOTAI_AUDIO_CODEC_ALAW_8K,
                                    send_encoded_audio, NULL) :
                TIRTC_E_BUSY;
            if (rc == BK_OK) {
                rc = subscribe_stream_talkback_audio(event.connection);
            }
            if (rc < 0) {
                BK_LOGE(TAG, "stream media start failed rc=%d\n", rc);
                (void)xiaotai_audio_stop();
                (void)queue_active_disconnect_once(
                    event.connection, event.generation, rc);
            } else {
                BK_LOGI(TAG, "STREAM audio active generation=%u\n",
                        (unsigned)event.generation);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_AI_CONNECTED) {
            if (connection_matches(event.connection) &&
                s_handlers.on_ai_connected != NULL) {
                s_handlers.on_ai_connected(event.generation,
                                           s_handlers.context);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_CALL_CONNECTED) {
            if (!connection_matches(event.connection)) continue;
            xiaotai_audio_set_uplink_enabled(true); /* call-active */
            int rc = xiaotai_audio_start(XIAOTAI_AUDIO_CODEC_ALAW_8K,
                                         send_encoded_audio, NULL);
            if (rc == BK_OK) {
                rc = normalize_tirtc_result(
                    TiRtcSubscribeAudio(event.connection, STREAM_UP_AUDIO_ID));
            }
            char command[176];
            int length = snprintf(command, sizeof(command),
                                  "{\"room_id\":\"%s\"}",
                                  s_active_call_room);
            if (rc == BK_OK) {
                rc = length > 0 && (size_t)length < sizeof(command) ?
                    conn_calls_command(event.connection, 0x2000U, command,
                                     (uint32_t)length) :
                    TIRTC_E_INVALID_PARAMETER;
            }
            if (rc < 0) {
                BK_LOGE(TAG, "call media start failed rc=%d\n", rc);
                (void)xiaotai_audio_stop();
                (void)queue_active_disconnect_once(
                    event.connection, event.generation, rc);
            } else if (s_handlers.on_call_connected != NULL) {
                BK_LOGI(TAG,
                        "device-call uplink active role=callee stream=%u subscription-gate=0\n",
                        STREAM_UP_AUDIO_ID);
                s_handlers.on_call_connected(event.generation,
                                             s_handlers.context);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_CALL_ACCEPT) {
            if (!connection_matches(event.connection)) continue;
            xiaotai_audio_set_uplink_enabled(true); /* call-active */
            int rc = xiaotai_audio_start(XIAOTAI_AUDIO_CODEC_ALAW_8K,
                                         send_encoded_audio, NULL);
            if (rc == BK_OK) {
                rc = normalize_tirtc_result(
                    TiRtcSubscribeAudio(event.connection, STREAM_UP_AUDIO_ID));
            }
            if (rc < 0) {
                BK_LOGE(TAG, "outbound call media start failed rc=%d\n", rc);
                (void)xiaotai_audio_stop();
                (void)queue_active_disconnect_once(
                    event.connection, event.generation, rc);
            } else if (s_handlers.on_call_connected != NULL) {
                BK_LOGI(TAG,
                        "device-call uplink active role=caller stream=%u subscription-gate=0\n",
                        STREAM_UP_AUDIO_ID);
                s_handlers.on_call_connected(event.generation,
                                             s_handlers.context);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_VOIP_CONNECTED || event.type == MEDIA_EVENT_VOIP_ACCEPT) {
            /* A queued event can outlive a close, even at the same handle address. */
            if (!connection_matches(event.connection) ||
                !conn_calls_event_matches(event.connection, event.sdk_serial) ||
                event.generation != atomic_load(&s_active_generation) ||
                atomic_load(&s_connection_mode) != CONNECTION_VOIP ||
                atomic_load(&s_active_disconnect_queued)) {
                X202("stale", event.generation, event.type);
                continue;
            }
        }
        if (event.type == MEDIA_EVENT_VOIP_CONNECTED) {
            if (s_handlers.on_voip_connected != NULL) {
                s_handlers.on_voip_connected(event.generation,
                                             s_handlers.context);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_VOIP_ACCEPT) {
            X202("accept_run", event.generation, event.sdk_serial);
            xiaotai_audio_set_uplink_enabled(true); /* call-active */
#ifdef XIAOTAI_WECHAT_ANS
            int rc = xiaotai_audio_start_wechat(send_encoded_audio, NULL);
#else
            int rc = xiaotai_audio_start(XIAOTAI_AUDIO_CODEC_ALAW_8K,
                                         send_encoded_audio, NULL);
#endif
            X202("audio", event.generation, rc);
            if (rc == BK_OK) {
                rc = normalize_tirtc_result(
                    TiRtcSubscribeAudio(event.connection, VOIP_AUDIO_ID));
                X202("sub", event.generation, rc);
            }
            if (rc < 0) {
                BK_LOGE(TAG, "VoIP media start failed rc=%d\n", rc);
                (void)xiaotai_audio_stop();
                (void)queue_active_disconnect_once(
                    event.connection, event.generation, rc);
            } else if (s_handlers.on_voip_active != NULL) {
                BK_LOGI(TAG,
                        "VoIP uplink enabled by call-active gate stream=%u\n",
                        VOIP_AUDIO_ID);
                s_handlers.on_voip_active(event.generation,
                                          s_handlers.context);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_ROOM_CONNECTED) {
            if (!connection_matches(event.connection)) continue;
            if (s_handlers.on_room_connected != NULL) {
                s_handlers.on_room_connected(event.generation,
                                             s_handlers.context);
            }
            continue;
        }
        if (event.type == MEDIA_EVENT_AI_COMMAND) {
            ai_signal_timing(&event);
            if (s_handlers.on_ai_command != NULL) {
                s_handlers.on_ai_command(event.generation, event.command,
                                         event.data, event.length,
                                         s_handlers.context);
            }
            xsd_audio_free(event.data);
            continue;
        }
        if (event.type == MEDIA_EVENT_ROOM_COMMAND) {
            if (s_handlers.on_room_command != NULL) {
                s_handlers.on_room_command(event.generation, event.command,
                                           event.data, event.length,
                                           s_handlers.context);
            }
            xsd_audio_free(event.data);
            continue;
        }
        if (event.type == MEDIA_EVENT_CLOSED) {
            rtos_lock_mutex(&s_media_lifecycle_mutex);
            bool owns_media = media_event_owns_media(&event);
            bool close_complete = true;
            if (owns_media) {
#if XIAOTAI_MEM_DIAG
                xiaotai_mem_mark(event.generation, "pre_end");
#endif
                (void)xiaotai_video_stop();
                if (event.mode == CONNECTION_AI && xiaotai_audio_running()) {
                    xiaotai_audio_set_uplink_enabled(false);
                    drain_ai_playback_after_transport_close(event.generation);
                }
                close_complete = xiaotai_audio_stop() == BK_OK;
                if (event.mode == CONNECTION_ROOM || event.mode == CONNECTION_STREAM) {
                    xiaotai_audio_set_uplink_enabled(true);
                }
            } else {
                BK_LOGW(TAG, "XLC stale-close ignored g=%u mode=%d\n", (unsigned)event.generation, event.mode);
            }
            rtos_unlock_mutex(&s_media_lifecycle_mutex);
            /* Notifications can immediately schedule an answer or an AI
             * requested call on the control core. Release admission after
             * all old media changes, before publishing that notification. */
            if (close_complete && event.connection != NULL &&
                event.connection == s_pending_close_event.connection &&
                event.generation == s_pending_close_event.generation) {
                atomic_store_explicit(&s_pending_close_state, 0,
                                      memory_order_release);
            }
#ifdef XIAOTAI_202D1
            if (event.mode == CONNECTION_AI || event.mode == CONNECTION_VOIP)
                X202(owns_media ? "closed" : "no_media", event.generation,
                     close_complete ? event.error : BK_ERR_BUSY);
#endif
            if (event.mode == CONNECTION_AI &&
                s_handlers.on_ai_disconnected != NULL) {
                s_handlers.on_ai_disconnected(event.generation, event.error,
                                              s_handlers.context);
            } else if (event.mode == CONNECTION_CALL &&
                       s_handlers.on_call_disconnected != NULL) {
                s_handlers.on_call_disconnected(event.generation, event.error,
                                                s_handlers.context);
            } else if (event.mode == CONNECTION_VOIP &&
                       s_handlers.on_voip_disconnected != NULL) {
                s_handlers.on_voip_disconnected(event.generation, event.error,
                                                s_handlers.context);
            } else if (event.mode == CONNECTION_STREAM &&
                       s_handlers.on_stream_disconnected != NULL) {
                s_handlers.on_stream_disconnected(event.generation,
                                                  event.error,
                                                  s_handlers.context);
            } else if (event.mode == CONNECTION_ROOM &&
                       s_handlers.on_room_disconnected != NULL) {
                s_handlers.on_room_disconnected(event.generation, event.error,
                                                s_handlers.context);
            }
            BK_LOGI(TAG, "connection closed mode=%d generation=%u error=%d\n",
                    event.mode, (unsigned)event.generation, event.error);
        }
    }
}

static int start_media_worker(void)
{
    if (s_media_queue != NULL) return BK_OK;
    if (s_media_lifecycle_mutex == NULL) {
        atomic_init(&s_lc_start_gate, 1U);
        int lock_rc = rtos_init_mutex(&s_media_lifecycle_mutex);
        if (lock_rc != BK_OK) return lock_rc;
    }
    int rc = rtos_init_queue(&s_media_queue, "xiaotai_tirtc_media",
                             sizeof(media_event_t), MEDIA_QUEUE_DEPTH);
    if (rc != BK_OK) return rc;
    byle_log_stack_snapshot("media_worker_before");
    rc = rtos_create_sram_thread(&s_media_thread, 5, "xiaotai_rtc_media",
                                 media_worker, 4096, NULL);
    BK_LOGI(TAG, "media worker create stack_bytes=4096 rc=%d\n", rc);
    byle_log_stack_snapshot("media_worker_after");
    if (rc != BK_OK) {
        rtos_deinit_queue(&s_media_queue);
        s_media_queue = NULL;
    }
    return rc;
}

static void on_event(int event, const void *data, int len)
{
    (void)data;
    (void)len;
    if (event == TIRTC_EVENT_SYS_STARTED) {
        s_state = XIAOTAI_TIRTC_READY;
        BK_LOGI(TAG, "SDK ready version=%s\n", TiRtcGetVersion());
        byle_log_runtime_memory("tirtc_started_event");
    } else if (event == TIRTC_EVENT_SYS_STOPPED) {
        s_state = XIAOTAI_TIRTC_STOPPED;
        BK_LOGI(TAG, "SDK stopped\n");
    }
}

static void on_conn_accepted(tirtc_conn_t connection)
{
    if (atomic_load_explicit(&s_outgoing_connect_inflight,
                             memory_order_acquire) ||
        atomic_load_explicit(&s_pending_close_state, memory_order_acquire) != 0) {
        BK_LOGW(TAG, "inbound connection rejected during media cleanup\n");
        (void)queue_media_event(MEDIA_EVENT_DISCONNECT, connection, 0,
                                TIRTC_E_BUSY);
        return;
    }
    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_connection,
                                                  &expected,
                                                  (uintptr_t)connection,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        BK_LOGW(TAG, "additional inbound connection rejected\n");
        (void)queue_media_event(MEDIA_EVENT_DISCONNECT, connection, 0,
                                TIRTC_E_BUSY);
        return;
    }
    /* Close may have published after the first check, before this CAS took
     * the now-empty handle. Do not initialize a new session in that window. */
    if (atomic_load_explicit(&s_pending_close_state, memory_order_acquire) != 0) {
        uintptr_t rejected = (uintptr_t)connection;
        (void)atomic_compare_exchange_strong_explicit(
            &s_connection, &rejected, 0, memory_order_acq_rel,
            memory_order_acquire);
        (void)queue_media_event(MEDIA_EVENT_DISCONNECT, connection, 0,
                                TIRTC_E_BUSY);
        return;
    }
    atomic_store_explicit(&s_active_disconnect_queued, false,
                          memory_order_release);
    uint32_t outbound_generation = (uint32_t)atomic_exchange_explicit(
        &s_pending_outbound_call_generation, 0, memory_order_acq_rel);
    if (outbound_generation != 0U) {
        atomic_store_explicit(&s_active_generation, outbound_generation,
                              memory_order_release);
        atomic_store_explicit(&s_connection_mode, CONNECTION_CALL,
                              memory_order_release);
        atomic_store_explicit(&s_connection_error, 0, memory_order_release);
        atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
        atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
        atomic_store_explicit(&s_call_is_caller, true, memory_order_release);
        atomic_store_explicit(&s_call_accept_seen, false, memory_order_release);
        BK_LOGI(TAG,
                "outbound device call transport accepted generation=%u room=%s\n",
                (unsigned)outbound_generation, s_active_call_room);
        return;
    }

    uint32_t generation = (uint32_t)atomic_fetch_add_explicit(
                              &s_generation_counter, 1,
                              memory_order_acq_rel) + 1U;
    if (generation == 0U) {
        generation = 1U;
        atomic_store_explicit(&s_generation_counter, generation,
                              memory_order_release);
    }
    atomic_store_explicit(&s_active_generation, generation,
                          memory_order_release);
    atomic_store_explicit(&s_connection_mode, CONNECTION_STREAM,
                          memory_order_release);
    atomic_store_explicit(&s_connection_error, 0, memory_order_release);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_voip_accept_seen, false, memory_order_release);
    atomic_store_explicit(&s_call_is_caller, false, memory_order_release);
    atomic_store_explicit(&s_call_accept_seen, false, memory_order_release);
    s_active_call_room[0] = '\0';
    BK_LOGI(TAG, "inbound STREAM accepted generation=%u\n",
            (unsigned)generation);
    if (!queue_media_event(MEDIA_EVENT_CONNECTED, connection, generation, 0)) {
        atomic_store_explicit(&s_connection_error, TIRTC_E_LACK_OF_RESOURCE,
                              memory_order_release);
        (void)queue_active_disconnect_once(connection, generation,
                                           TIRTC_E_LACK_OF_RESOURCE);
    }
}

static void on_conn_error(tirtc_conn_t connection, int error)
{
    if (!connection_matches(connection)) {
        /* The SDK still owns a live failed inbound handle even when its
         * channels never reached accepted(). Record once; worker disconnects. */
        (void)conn_calls_close(connection, true);
        return;
    }
    /* A submitted disconnect already owns teardown and its original result.
     * TiRtcDisconnect may subsequently emit a generic close error. Like the
     * ESP adapter's invalidated local handle, this callback must not re-enter
     * teardown or replace a successful local exit with that SDK error. Keep
     * the connection handle until on_disconnected so deferred room HTTP still waits
     * for transport release. */
    if (atomic_load_explicit(&s_active_disconnect_queued,
                             memory_order_acquire)) return;
    atomic_store_explicit(&s_connection_error, error, memory_order_release);
    BK_LOGW(TAG, "connection error=%d\n", error);
    (void)queue_active_disconnect_once(connection,
                                       xiaotai_tirtc_generation(), error);
}

static void on_disconnected(tirtc_conn_t connection)
{
    /* This runs on the SDK transport thread. Serial logging here can stall
     * the AP and ultimately trip the CP IPC heartbeat during room teardown. */
    uintptr_t cleanup = (uintptr_t)connection;
    if (atomic_compare_exchange_strong_explicit(
            &s_outgoing_cleanup_connection, &cleanup, 0,
            memory_order_acq_rel, memory_order_acquire)) {
        release_outgoing_connect();
        BK_LOGI(TAG,
                "outgoing cleanup complete handle=%p heap=%u psram=%u\n",
                connection, (unsigned)rtos_get_free_heap_size(),
                (unsigned)rtos_get_psram_free_heap_size());
        require_recovery_if_heap_low("failed-handle-cleanup");
    }
    if (atomic_load_explicit(&s_connection, memory_order_acquire) !=
        (uintptr_t)connection || connection == NULL) return;
    /* Publish the admission barrier before releasing the transport handle.
     * connected() can then report transport closure while busy() continues
     * to protect the old audio/video until the worker finishes cleanup. */
    int empty = 0;
    if (!atomic_compare_exchange_strong_explicit(
            &s_pending_close_state, &empty, 1,
            memory_order_acq_rel, memory_order_acquire)) {
        atomic_store_explicit(&s_recovery_required, true,
                              memory_order_release);
        return;
    }
    uintptr_t expected = (uintptr_t)connection;
    if (!atomic_compare_exchange_strong_explicit(&s_connection,
                                                  &expected, 0,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        atomic_store_explicit(&s_pending_close_state, 0, memory_order_release);
        return;
    }
    atomic_store_explicit(&s_active_disconnect_queued, false,
                          memory_order_release);
    uint32_t generation = (uint32_t)atomic_exchange_explicit(
        &s_active_generation, 0, memory_order_acq_rel);
    int error = atomic_exchange_explicit(&s_connection_error, 0,
                                         memory_order_acq_rel);
    connection_mode_t mode = (connection_mode_t)atomic_exchange_explicit(
        &s_connection_mode, CONNECTION_NONE, memory_order_acq_rel);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    if (mode == CONNECTION_CALL) {
        s_active_call_room[0] = '\0';
        atomic_store_explicit(&s_call_is_caller, false, memory_order_release);
        atomic_store_explicit(&s_call_accept_seen, false, memory_order_release);
    }
    if (mode == CONNECTION_VOIP) {
        atomic_store_explicit(&s_voip_accept_seen, false,
                              memory_order_release);
    }
    media_event_t event = {
        .type = MEDIA_EVENT_CLOSED,
        .connection = connection,
        .generation = generation,
        .error = error,
        .mode = mode,
    };
    s_pending_close_event = event;
    atomic_store_explicit(&s_pending_close_state, 2, memory_order_release);
}

static void on_command(tirtc_conn_t connection, uint32_t command,
                       const void *data, uint32_t length)
{
    uint32_t received_ms = rtos_get_time();
    if (!connection_matches(connection)) {
        return;
    }
    connection_mode_t mode = (connection_mode_t)atomic_load_explicit(
        &s_connection_mode, memory_order_acquire);
    if (mode == CONNECTION_CALL) {
        if (command == 0x2000U && data != NULL && length > 0U &&
            atomic_load_explicit(&s_call_is_caller, memory_order_acquire)) {
            cJSON *root = cJSON_ParseWithLength((const char *)data, length);
            const cJSON *room = root == NULL ? NULL :
                cJSON_GetObjectItemCaseSensitive(root, "room_id");
            bool valid = cJSON_IsString(room) && room->valuestring != NULL &&
                         strcmp(room->valuestring, s_active_call_room) == 0;
            cJSON_Delete(root);
            bool already_seen = valid && atomic_exchange_explicit(
                &s_call_accept_seen, true, memory_order_acq_rel);
            if (!valid) {
                BK_LOGW(TAG, "outbound call ignored mismatched accept\n");
            } else if (!already_seen &&
                       !queue_media_event(MEDIA_EVENT_CALL_ACCEPT, connection,
                                          xiaotai_tirtc_generation(), 0)) {
                atomic_store_explicit(&s_connection_error,
                                      TIRTC_E_LACK_OF_RESOURCE,
                                      memory_order_release);
                (void)queue_active_disconnect_once(
                    connection, xiaotai_tirtc_generation(),
                    TIRTC_E_LACK_OF_RESOURCE);
            }
        } else if (command == 0x2001U) {
            BK_LOGI(TAG, "device call remote hangup command received\n");
            (void)queue_active_disconnect_once(
                connection, xiaotai_tirtc_generation(), 0);
        }
        return;
    }
    if (mode == CONNECTION_VOIP) {
        if (command == 0x2000U) {
            bool already_seen = atomic_exchange_explicit(
                &s_voip_accept_seen, true, memory_order_acq_rel);
            uint32_t generation = xiaotai_tirtc_generation();
            if (already_seen) {
                X202("dup2000", generation, 0);
                return;
            }
            bool queued = queue_media_event(MEDIA_EVENT_VOIP_ACCEPT, connection, generation, 0);
            X202("queue2000", generation, queued);
            if (!queued) {
                atomic_store_explicit(&s_connection_error,
                                      TIRTC_E_LACK_OF_RESOURCE,
                                      memory_order_release);
                (void)queue_active_disconnect_once(
                    connection, xiaotai_tirtc_generation(),
                    TIRTC_E_LACK_OF_RESOURCE);
            }
        } else if (command == 0x2001U) {
            X202("remote_end", xiaotai_tirtc_generation(), 0);
            BK_LOGI(TAG, "VoIP remote hangup command received\n");
            (void)queue_active_disconnect_once(
                connection, xiaotai_tirtc_generation(), 0);
        }
        return;
    }
    if ((mode != CONNECTION_AI && mode != CONNECTION_ROOM) ||
        data == NULL || length == 0U) return;
    void *copy = xsd_audio_malloc(length + 1U);
    if (copy == NULL) return;
    memcpy(copy, data, length);
    ((char *)copy)[length] = '\0';
    media_event_t event = {
        .type = mode == CONNECTION_ROOM ? MEDIA_EVENT_ROOM_COMMAND :
                                          MEDIA_EVENT_AI_COMMAND,
        .generation = xiaotai_tirtc_generation(),
        .mode = mode,
        .command = command,
        .data = copy,
        .length = length,
        .received_ms = received_ms,
    };
    if (rtos_push_to_queue(&s_media_queue, &event, 0) != BK_OK) {
        xsd_audio_free(copy);
        BK_LOGE(TAG, "AI command queue full\n");
    }
}

static void on_audio(tirtc_conn_t connection,
                     const TIRTCFRAMEINFO *frame,
                     void *data)
{
    if (frame == NULL || data == NULL || !connection_matches(connection)) return;
    connection_mode_t mode = (connection_mode_t)atomic_load_explicit(
        &s_connection_mode, memory_order_acquire);
    bool is_ai_opus = mode == CONNECTION_AI &&
                      frame->media == TIRTC_AUDIO_OPUS &&
                      frame->flags == TIRTC_AUDIOSAMPLE_16K16B1C;
    bool is_alaw = mode != CONNECTION_AI &&
                   frame->media == TIRTC_AUDIO_ALAW &&
                   frame->flags == TIRTC_AUDIOSAMPLE_8K16B1C;
    /* The stream id identifies the remote publisher; it is independent of
     * this device's local sending and subscription stream numbers. */
    if (!is_ai_opus && !is_alaw) {
        uint32_t rejected = (uint32_t)atomic_fetch_add_explicit(
                                &s_rejected_audio_frames, 1,
                                memory_order_relaxed) + 1U;
        if (rejected <= 3U || (rejected % 100U) == 0U) {
            BK_LOGW(TAG,
                    "unsupported downlink audio stream=%u media=%u flags=%u count=%u\n",
                    frame->stream_id, frame->media, frame->flags,
                    (unsigned)rejected);
        }
        return;
    }
    xsd_observe(1,0,frame->length,0);
    int rc = is_ai_opus ?
        xiaotai_audio_play_opus((const uint8_t *)data, frame->length, frame->ts, frame->stream_id) :
        xiaotai_audio_play_alaw_timestamped((const uint8_t *)data, frame->length, frame->ts);
    uint32_t received = (uint32_t)atomic_fetch_add_explicit(
                            &s_received_audio_frames, 1,
                            memory_order_relaxed) + 1U;
#ifdef XIAOTAI_START209
    /* Opus reports accepted bytes. x209_mark latches once per wake. */
    if (is_ai_opus && rc > 0) x209_mark(X9_RX);
#endif
    if (received == 1U || rc < 0) {
        if (received <= 3U || rc >= 0 || (received % 100U) == 0U) {
            BK_LOGI(TAG,
                    "downlink audio stream=%u media=%u flags=%u bytes=%u rc=%d count=%u\n",
                    frame->stream_id, frame->media, frame->flags,
                    (unsigned)frame->length, rc, (unsigned)received);
        }
    }
}

static int on_subscribe_audio(tirtc_conn_t connection, uint8_t stream_id)
{
    connection_mode_t mode = (connection_mode_t)atomic_load_explicit(
        &s_connection_mode, memory_order_acquire);
    uint8_t expected = mode == CONNECTION_AI ? AI_AUDIO_ID :
                       (mode == CONNECTION_ROOM ? ROOM_AUDIO_ID :
                        (mode == CONNECTION_VOIP ? VOIP_AUDIO_ID :
                                                  STREAM_UP_AUDIO_ID));
    bool active = connection_matches(connection) && stream_id == expected;
    bool supported = stream_id == VOIP_AUDIO_ID ||
                     stream_id == AI_AUDIO_ID ||
                     stream_id == STREAM_UP_AUDIO_ID;
    if (active) {
        atomic_store_explicit(&s_audio_subscribed, true,
                              memory_order_release);
        if (mode == CONNECTION_STREAM) {
            xiaotai_audio_set_uplink_enabled(true);
        }
    }
    /* TiRTC can deliver this callback while an outgoing WHIP connection is
     * still completing.  Acknowledge supported streams immediately and apply
     * active media ownership only after the connection handle is published. */
    BK_LOGI(TAG, "audio subscription stream=%u supported=%d active=%d\n",
            stream_id, supported, active);
    return supported ? 0 : -1;
}

static void on_unsubscribe_audio(tirtc_conn_t connection, uint8_t stream_id)
{
    connection_mode_t mode = (connection_mode_t)atomic_load_explicit(
        &s_connection_mode, memory_order_acquire);
    if (connection_matches(connection) &&
        stream_id == (mode == CONNECTION_AI ? AI_AUDIO_ID :
                     (mode == CONNECTION_ROOM ? ROOM_AUDIO_ID :
                      (mode == CONNECTION_VOIP ? VOIP_AUDIO_ID :
                                                STREAM_UP_AUDIO_ID)))) {
        atomic_store_explicit(&s_audio_subscribed, false,
                              memory_order_release);
        if (mode == CONNECTION_STREAM) {
            xiaotai_audio_set_uplink_enabled(false);
        }
    }
}

/* Reject stale camera requests before the H5 viewer table or media queue
 * records a video subscription. Keep audio on the shared fanout path. */
static int on_subscribe_video(tirtc_conn_t connection, uint8_t stream_id)
{
    (void)connection;
    (void)stream_id;
    return -1;
}

static void on_unsubscribe_video(tirtc_conn_t connection, uint8_t stream_id)
{
    (void)connection;
    (void)stream_id;
}

static void on_request_key_frame(tirtc_conn_t connection, uint8_t stream_id)
{
    (void)connection;
    (void)stream_id;
}

static unsigned h5_fanout_lock(void) { return rtos_enter_critical(); }
static void h5_fanout_unlock(unsigned token) { rtos_exit_critical(token); }

/* PI32V2 lowers even relaxed C11 loads and stores to helpers that use lockset.
 * The SDK critical section already owns the hardware lock. Use single aligned
 * accesses here, with ordering for state also accessed outside the section. */
_Static_assert(sizeof(atomic_int) == 4 && _Alignof(atomic_int) >= 4 &&
               sizeof(atomic_uintptr_t) == 4 && _Alignof(atomic_uintptr_t) >= 4 &&
               sizeof(atomic_bool) == 1,
               "Unexpected PI32V2 H5 atomic storage layout");

static unsigned h5_load_word(const volatile void *address)
{
    unsigned value;
    __asm__ volatile("%0 = [%1]\n\tcsync;" : "=r"(value) : "r"(address) : "memory");
    return value;
}

static unsigned h5_load_byte(const volatile void *address)
{
    unsigned value;
    __asm__ volatile("%0 = b[%1] (u)\n\tcsync;" : "=r"(value) : "r"(address) : "memory");
    return value;
}

static void h5_store_word(volatile void *address, unsigned value)
{
    __asm__ volatile("csync;\n\t[%0] = %1" :: "r"(address), "r"(value) : "memory");
}

static void h5_store_byte(volatile void *address, unsigned value)
{
    __asm__ volatile("csync;\n\tb[%0] = %1" :: "r"(address), "r"(value) : "memory");
}

#define H5_FANOUT_LOCKED_LOAD(address) \
    _Generic((address), atomic_bool *: h5_load_byte, \
             atomic_int *: h5_load_word, atomic_uintptr_t *: h5_load_word)(address)
#define H5_FANOUT_LOCKED_STORE(address, value) \
    _Generic((address), atomic_bool *: h5_store_byte, \
             atomic_uintptr_t *: h5_store_word)(address, value)
/* Microphone owns both product submission and real SDK audio calls.
 * The mode is the submitting callback's already-loaded value, not a task or
 * connection query. H5 can gate or fan out one submission into several calls. */
static UC143_RAM int uc143_sdk_audio(tirtc_conn_t c,const TIRTCFRAMEINFO *f,const void *data)
{
    unsigned mode=s_uc143.mode;
    uc143_enter(mode,f->length);
    int rc=(TiRtcSendAudioStream)(c,f,data);
    uc143_return(mode,rc,f->length);
    return rc;
}
#define H5_FANOUT_SEND_AUDIO(c,f,d) uc143_sdk_audio((c),(f),(d))
#define H5_FANOUT_ACTIVE() (H5_FANOUT_LOCKED_LOAD(&s_connection_mode) == CONNECTION_STREAM)
#define H5_FANOUT_ACCEPTING() (!H5_FANOUT_LOCKED_LOAD(&s_outgoing_connect_inflight) && \
    H5_FANOUT_LOCKED_LOAD(&s_pending_close_state) == 0 && \
    !H5_FANOUT_LOCKED_LOAD(&s_active_disconnect_queued))
#define H5_FANOUT_NOW_MS() rtos_get_time()
#define H5_FANOUT_AUDIO_ID STREAM_UP_AUDIO_ID
#define H5_FANOUT_VIDEO_ID STREAM_UP_VIDEO_ID
#define H5_FANOUT_DOWN_AUDIO_ID STREAM_DOWN_AUDIO_ID
#define H5_FANOUT_SEND_LIMIT() XIAOTAI_TIRTC_SEND_BUFFER_BYTES
#define H5_FANOUT_LAST_CLOSED() ((void)0)
#define H5_FANOUT_UPLINK_CHANGED() xiaotai_audio_set_uplink_enabled(atomic_load(&s_audio_subscribed))
#define H5_FANOUT_SDK_DISCONNECT(c) conn_calls_disconnect(c)
#include "../../../common/tirtc/h5_fanout_impl.h"

static void guarded_on_accepted(tirtc_conn_t connection)
{
    if (!conn_calls_adopt(connection)) {
        (void)conn_calls_close(connection, true);
        return;
    }
    h5_fanout_on_conn_accepted(connection);
}

static void guarded_on_disconnected(tirtc_conn_t connection)
{
    voip_forget(connection);
    h5_fanout_on_disconnected(connection);
    conn_calls_done(connection);
}

static void guarded_on_command(tirtc_conn_t connection, uint32_t command,
                               const void *data, uint32_t size)
{
    if (command == 0x2000U || command == 0x2001U) {
        if (voip_hold(connection, command)) {
            X202("early", atomic_load(&s_pending_voip_generation), command);
            return;
        }
        X202(connection_matches(connection) ? "cmd" : "unmatched",
             xiaotai_tirtc_generation(), command);
    }
    h5_fanout_on_command(connection, command, data, size);
}

static const TIRTCCALLBACKS s_callbacks = {
    .on_event = on_event,
    .on_conn_accepted = guarded_on_accepted,
    .on_conn_error = h5_fanout_on_conn_error,
    .on_disconnected = guarded_on_disconnected,
    .on_audio = h5_fanout_on_audio,
    .on_command = guarded_on_command,
    .on_request_key_frame = on_request_key_frame,
    .on_subscribe_video = on_subscribe_video,
    .on_unsubscribe_video = on_unsubscribe_video,
    .on_subscribe_audio = h5_fanout_on_subscribe_audio,
    .on_unsubscribe_audio = h5_fanout_on_unsubscribe_audio,
};

void xiaotai_tirtc_init_close_state(void)
{
    int prior = atomic_load_explicit(&s_pending_close_state, memory_order_relaxed);
    atomic_store_explicit(&s_pending_close_state, 0, memory_order_release);
    BK_LOGI(TAG, "TiRTC close state initialized previous=%d current=0\n", prior);
}

void xiaotai_tirtc_set_handlers(const xiaotai_tirtc_handlers_t *handlers)
{
    if (handlers == NULL) {
        memset(&s_handlers, 0, sizeof(s_handlers));
    } else {
        s_handlers = *handlers;
    }
}

static int set_string_option(TIRTCOPTION option, const char *value)
{
    if (value == NULL || value[0] == '\0') return 0;
    /* The SDK's explicit length excludes the trailing NUL.  This matches the
     * TiRTC C reference for SERVICE_ENDPOINT, DEVICE_SECRET_KEY and CLIENT_ID.
     * Including NUL changes the byte identity of CLIENT_ID in SDK builds that
     * retain the option as a length-delimited string. */
    return TiRtcSetOption(option, value, (uint32_t)strlen(value));
}

static int set_poll_timeout_option(int requested_ms)
{
    if (requested_ms <= 0) return 0;

    int timeout_ms = requested_ms;
    int applied_ms = TiRtcSetOption(TIRTC_OPT_TGTRP_POLL_TIMEOUT,
                                    &timeout_ms,
                                    sizeof(timeout_ms));
    /* Unlike the other options, TGTRP_POLL_TIMEOUT returns the actual
     * timeout (1..50 ms) on success.  Treating that positive value as an
     * error caused an Init/Uninit retry loop and eventually corrupted the
     * SDK's RTOS task state. */
    if (applied_ms > 0) {
        BK_LOGI(TAG, "TiRTC transport poll timeout=%d ms\n", applied_ms);
        return 0;
    }
    return applied_ms;
}

int xiaotai_tirtc_start(const xiaotai_tirtc_config_t *config)
{
    if (config == NULL || config->device_id == NULL ||
        config->device_id[0] == '\0' || config->device_secret == NULL ||
        config->device_secret[0] == '\0') {
        return TIRTC_E_INVALID_PARAMETER;
    }
    if (s_state != XIAOTAI_TIRTC_STOPPED || s_initialized) {
        return TIRTC_E_BUSY;
    }

    s_state = XIAOTAI_TIRTC_STARTING;
    TiRtcLogSetCallback(tirtc_sdk_log_callback);
    /* Keep release logging opt-in even with an application callback installed. */
    s_log_level = 0;
    TiRtcLogSetLevel(s_log_level);
    if (s_log_level == XIAOTAI_TIRTC_LOG_LEVEL_SDK_DEFAULT) {
        BK_LOGI(TAG, "TiRTC SDK serial callback installed log level=SDK default\n");
    } else {
        BK_LOGI(TAG,
                "TiRTC SDK serial callback installed log level=%d (tgtrp=%d)\n",
                s_log_level, s_log_level > 10 ? s_log_level - 10 : 0);
    }
    BK_LOGI(TAG,
            "TiRTC start args device_id=%s device-id-len=%u client_id=%s client-id-len=%u endpoint=%s endpoint-len=%u secret-len=%u app-id-len=%u\n",
            config->device_id, (unsigned)strlen(config->device_id),
            config->client_id == NULL ? "<none>" : config->client_id,
            config->client_id == NULL ? 0U :
                (unsigned)strlen(config->client_id),
            config->service_endpoint == NULL ? "<default>" :
                config->service_endpoint,
            config->service_endpoint == NULL ? 0U :
                (unsigned)strlen(config->service_endpoint),
            (unsigned)strlen(config->device_secret),
            config->app_id == NULL ? 0U : (unsigned)strlen(config->app_id));
    int rc;
    if (config->max_send_buffer > 0) {
        uint32_t bytes = (uint32_t)config->max_send_buffer;
        rc = TiRtcSetOption(TIRTC_OPT_MAX_SEND_BUFFER, &bytes, sizeof(bytes));
        if (rc != 0) goto fail;
    }
#if CONFIG_LOG_LEVEL > 3
    bk_printf_raw_nonblock(BK_LOG_NONE, NULL, "HBTRACE tirtc-init-enter\n");
#endif
    /* JL701N stack size is in bytes and must be set before initialization. */
    tgtrp_set_thread_stack_size(12 * 1024);
    rc = TiRtcInit();
#if CONFIG_LOG_LEVEL > 3
    bk_printf_raw_nonblock(BK_LOG_NONE, NULL, "HBTRACE tirtc-init-exit rc=%d\n", rc);
#endif
    if (rc != 0) goto fail;
    s_initialized = true;
    if (TiRtcSetAudioRedundancyLossThreshold(100) != 100) {
        rc = -1;
        goto rollback;
    }
    BK_LOGI(TAG, "TiRTC initialization completed\n");

    rc = start_media_worker();
    if (rc != BK_OK) goto rollback;

    rc = set_string_option(TIRTC_OPT_DEVICE_SECRET_KEY,
                           config->device_secret);
    if (rc == 0) rc = set_string_option(TIRTC_OPT_CLIENT_ID, config->client_id);
    if (rc == 0) rc = set_string_option(TIRTC_OPT_APP_ID, config->app_id);
    if (rc == 0) {
        rc = set_string_option(TIRTC_OPT_SERVICE_ENDPOINT,
                               config->service_endpoint);
    }
    if (rc == 0) {
        int network_type = TIRTC_NETCONN_WIFI;
        rc = TiRtcSetOption(TIRTC_OPT_NETWORK_TYPE,
                            &network_type,
                            sizeof(network_type));
    }
    if (rc == 0 && config->max_connections > 0) {
        int count = config->max_connections;
        rc = TiRtcSetOption(TIRTC_OPT_MAX_CONNECTIONS,
                            &count,
                            sizeof(count));
    }
    if (rc == 0) rc = set_poll_timeout_option(config->poll_timeout_ms);
    if (rc == 0) {
        time_t sdk_time = time(NULL);
        time_t platform_time = xiaotai_time_now();
        BK_LOGI(TAG, "submitting SDK start sdk_utc=%lu platform_utc=%lu delta_s=%ld\n",
                (unsigned long)sdk_time, (unsigned long)platform_time,
                (long)(sdk_time - platform_time));
        byle_log_stack_snapshot("sdk_start_before");
#if CONFIG_LOG_LEVEL > 3
        bk_printf_raw_nonblock(BK_LOG_NONE, NULL, "HBTRACE tirtc-start-enter\n");
#endif
        rc = TiRtcStart(config->device_id, &s_callbacks);
        BK_LOGI(TAG, "SDK start returned rc=%d\n", rc);
        byle_log_stack_snapshot("sdk_start_after");
#if CONFIG_LOG_LEVEL > 3
        bk_printf_raw_nonblock(BK_LOG_NONE, NULL, "HBTRACE tirtc-start-exit rc=%d\n", rc);
#endif
    }
    if (rc == 0) {
        BK_LOGI(TAG, "TiRTC SDK start submitted\n");
        return 0;
    }

rollback:
    TiRtcUninit();
    s_initialized = false;
fail:
    /* Submission failures are retryable after rollback; no SDK instance owns
     * resources at this point. Keep FAILED for failures during a live stop. */
    s_state = XIAOTAI_TIRTC_STOPPED;
    BK_LOGE(TAG, "SDK start submission failed rc=%d (%s)\n",
            rc, TiRtcGetErrorStr(rc));
    return rc;
}

static void on_ai_connect(int error, tirtc_conn_t connection,
                          void *user_data)
{
    if (connection != NULL && !conn_calls_adopt(connection)) error = TIRTC_E_BUSY;
    uint32_t requested = (uint32_t)(uintptr_t)user_data;
    BK_LOGD(TAG,
            "TiRtcWhipConnect callback mode=ai error=%d connection=%p generation=%u\n",
            error, connection, (unsigned)requested);
    uint32_t pending = (uint32_t)atomic_exchange_explicit(
        &s_pending_ai_generation, 0, memory_order_acq_rel);
    if (pending != requested || requested == 0U) {
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "stale-ai");
        } else {
            release_outgoing_without_handle("stale-ai-no-handle");
        }
        return;
    }
    if (error != 0 || connection == NULL) {
        int failure = error != 0 ? error : TIRTC_E_CONN_OTHER_ERROR;
        BK_LOGW(TAG,
                "AI WHIP connect failed rc=%d (%s) generation=%u handle=%p heap=%u psram=%u\n",
                failure, TiRtcGetErrorStr(failure), (unsigned)requested,
                connection, (unsigned)rtos_get_free_heap_size(),
                (unsigned)rtos_get_psram_free_heap_size());
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "failed-ai");
        } else {
            release_outgoing_without_handle("failed-ai-no-handle");
        }
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = failure,
            .mode = CONNECTION_AI,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }

    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_connection, &expected,
                                                  (uintptr_t)connection,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        (void)queue_outgoing_cleanup(connection, requested, "conflict-ai");
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = TIRTC_E_BUSY,
            .mode = CONNECTION_AI,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }
    release_outgoing_connect();
    atomic_store_explicit(&s_active_disconnect_queued, false,
                          memory_order_release);
    atomic_store_explicit(&s_active_generation, requested,
                          memory_order_release);
    atomic_store_explicit(&s_connection_mode, CONNECTION_AI,
                          memory_order_release);
    atomic_store_explicit(&s_connection_error, 0, memory_order_release);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_call_is_caller, false, memory_order_release);
    atomic_store_explicit(&s_call_accept_seen, false, memory_order_release);
    BK_LOGI(TAG, "AI WHIP connected generation=%u\n", (unsigned)requested);
    if (!queue_media_event(MEDIA_EVENT_AI_CONNECTED, connection,
                           requested, 0)) {
        atomic_store_explicit(&s_connection_error,
                              TIRTC_E_LACK_OF_RESOURCE,
                              memory_order_release);
        (void)queue_active_disconnect_once(connection, requested,
                                           TIRTC_E_LACK_OF_RESOURCE);
    }
}

int xiaotai_tirtc_service_request(const char *path,
                                  TIRTCSERVICEREQUESTCALLBACK callback,
                                  void *context)
{
    if (!xiaotai_tirtc_ready() || path == NULL || callback == NULL) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    return TiRtcServiceRequest(path, NULL, NULL, callback, context);
}

int xiaotai_tirtc_service_request_json(const char *path, const char *json,
                                       TIRTCSERVICEREQUESTCALLBACK callback,
                                       void *context)
{
    if (!xiaotai_tirtc_ready() || path == NULL || json == NULL ||
        callback == NULL) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    return TiRtcServiceRequest(path, json, NULL, callback, context);
}

typedef struct {
    uint32_t generation;
    char room_id[128];
} call_connect_context_t;

static void on_call_connect(int error, tirtc_conn_t connection,
                            void *user_data)
{
    if (connection != NULL && !conn_calls_adopt(connection)) error = TIRTC_E_BUSY;
    call_connect_context_t *context = user_data;
    uint32_t requested = context == NULL ? 0U : context->generation;
    BK_LOGD(TAG,
            "TiRtcConnect callback error=%d connection=%p generation=%u\n",
            error, connection, (unsigned)requested);
    char room_id[128] = {0};
    if (context != NULL) {
        snprintf(room_id, sizeof(room_id), "%s", context->room_id);
        os_free(context);
    }
    uint32_t pending = (uint32_t)atomic_exchange_explicit(
        &s_pending_call_generation, 0, memory_order_acq_rel);
    if (pending != requested || requested == 0U) {
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "stale-call");
        } else {
            release_outgoing_without_handle("stale-call-no-handle");
        }
        return;
    }
    if (error != 0 || connection == NULL) {
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "failed-call");
        } else {
            release_outgoing_without_handle("failed-call-no-handle");
        }
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = error != 0 ? error : TIRTC_E_CONN_OTHER_ERROR,
            .mode = CONNECTION_CALL,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }

    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_connection, &expected,
                                                  (uintptr_t)connection,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        (void)queue_outgoing_cleanup(connection, requested, "conflict-call");
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = TIRTC_E_BUSY,
            .mode = CONNECTION_CALL,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }
    release_outgoing_connect();
    atomic_store_explicit(&s_active_disconnect_queued, false,
                          memory_order_release);
    atomic_store_explicit(&s_active_generation, requested,
                          memory_order_release);
    atomic_store_explicit(&s_connection_mode, CONNECTION_CALL,
                          memory_order_release);
    atomic_store_explicit(&s_connection_error, 0, memory_order_release);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_call_is_caller, false, memory_order_release);
    atomic_store_explicit(&s_call_accept_seen, false, memory_order_release);
    snprintf(s_active_call_room, sizeof(s_active_call_room), "%s", room_id);
    if (!queue_media_event(MEDIA_EVENT_CALL_CONNECTED, connection,
                           requested, 0)) {
        atomic_store_explicit(&s_connection_error,
                              TIRTC_E_LACK_OF_RESOURCE,
                              memory_order_release);
        (void)queue_active_disconnect_once(connection, requested,
                                           TIRTC_E_LACK_OF_RESOURCE);
        return;
    }
    BK_LOGI(TAG, "device call connected generation=%u room=%s\n",
            (unsigned)requested, room_id);
}

int xiaotai_tirtc_call_connect(const char *peer_id, const char *token,
                               const char *room_id, uint32_t generation)
{
    if (!xiaotai_tirtc_ready() || peer_id == NULL || peer_id[0] == '\0' ||
        token == NULL || token[0] == '\0' || room_id == NULL ||
        room_id[0] == '\0' || generation == 0U || xiaotai_tirtc_busy()) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    if (!claim_outgoing_connect()) return TIRTC_E_BUSY;
    uint32_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_pending_call_generation,
                                                  &expected, generation,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        release_outgoing_connect();
        return TIRTC_E_BUSY;
    }
    call_connect_context_t *context = os_malloc(sizeof(*context));
    if (context == NULL) {
        atomic_store_explicit(&s_pending_call_generation, 0,
                              memory_order_release);
        release_outgoing_connect();
        return TIRTC_E_LACK_OF_RESOURCE;
    }
    context->generation = generation;
    snprintf(context->room_id, sizeof(context->room_id), "%s", room_id);
    BK_LOGD(TAG,
            "TiRtcConnect request peer_id=%s room_id=%s generation=%u\n",
            peer_id, room_id, (unsigned)generation);
    int rc = TiRtcConnect(peer_id, token, on_call_connect, context);
    BK_LOGD(TAG, "TiRtcConnect result rc=%d generation=%u\n",
            rc, (unsigned)generation);
    if (rc != 0) {
        atomic_store_explicit(&s_pending_call_generation, 0,
                              memory_order_release);
        release_outgoing_connect();
        os_free(context);
    }
    return rc;
}

int xiaotai_tirtc_expect_outbound_call(const char *room_id,
                                       uint32_t generation)
{
    if (!xiaotai_tirtc_ready() || room_id == NULL || room_id[0] == '\0' ||
        strlen(room_id) >= sizeof(s_active_call_room) || generation == 0U ||
        xiaotai_tirtc_busy() ||
        atomic_load_explicit(&s_pending_outbound_call_generation,
                             memory_order_acquire) != 0U) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    snprintf(s_active_call_room, sizeof(s_active_call_room), "%s", room_id);
    uint32_t expected = 0U;
    if (!atomic_compare_exchange_strong_explicit(
            &s_pending_outbound_call_generation, &expected, generation,
            memory_order_release, memory_order_acquire)) {
        s_active_call_room[0] = '\0';
        return TIRTC_E_BUSY;
    }
    BK_LOGI(TAG, "waiting outbound device call generation=%u room=%s\n",
            (unsigned)generation, room_id);
    return 0;
}

static void on_voip_connect(int error, tirtc_conn_t connection,
                            void *user_data)
{
    if (connection != NULL && !conn_calls_adopt(connection)) error = TIRTC_E_BUSY;
    uint32_t requested = (uint32_t)(uintptr_t)user_data;
    BK_LOGD(TAG,
            "TiRtcWhipConnect callback mode=voip error=%d connection=%p generation=%u\n",
            error, connection, (unsigned)requested);
    X202("whip_cb", requested, error);
    uint32_t pending = requested;
    if (!requested || !atomic_compare_exchange_strong_explicit(
            &s_pending_voip_generation, &pending, 0, memory_order_acq_rel,
            memory_order_acquire)) {
        (void)voip_take(requested, NULL);
        X202("stale_cb", requested, pending);
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "stale-voip");
        } else {
            release_outgoing_without_handle("stale-voip-no-handle");
        }
        return;
    }
    if (error != 0 || connection == NULL) {
        (void)voip_take(requested, NULL);
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "failed-voip");
        } else {
            release_outgoing_without_handle("failed-voip-no-handle");
        }
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = error != 0 ? error : TIRTC_E_CONN_OTHER_ERROR,
            .mode = CONNECTION_VOIP,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }
    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_connection, &expected,
                                                  (uintptr_t)connection,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        (void)voip_take(requested, NULL);
        (void)queue_outgoing_cleanup(connection, requested, "conflict-voip");
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = TIRTC_E_BUSY,
            .mode = CONNECTION_VOIP,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }
    atomic_store_explicit(&s_active_disconnect_queued, false,
                          memory_order_release);
    atomic_store_explicit(&s_active_generation, requested,
                          memory_order_release);
    atomic_store_explicit(&s_connection_mode, CONNECTION_VOIP,
                          memory_order_release);
    atomic_store_explicit(&s_connection_error, 0, memory_order_release);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_voip_accept_seen, false, memory_order_release);
    release_outgoing_connect();
    BK_LOGI(TAG, "VoIP WHIP connected generation=%u; waiting command 0x2000\n",
            (unsigned)requested);
    if (!queue_media_event(MEDIA_EVENT_VOIP_CONNECTED, connection,
                           requested, 0)) {
        (void)voip_take(requested, NULL);
        X202("whip_full", requested, 0);
        atomic_store_explicit(&s_connection_error,
                              TIRTC_E_LACK_OF_RESOURCE,
                              memory_order_release);
        (void)queue_active_disconnect_once(connection, requested,
                                           TIRTC_E_LACK_OF_RESOURCE);
        return;
    }
    unsigned held = voip_take(requested, connection);
    X202("published", requested, held);
    if (held && connection_matches(connection) &&
        atomic_load(&s_active_generation) == requested &&
        atomic_load(&s_connection_mode) == CONNECTION_VOIP &&
        !atomic_load(&s_active_disconnect_queued))
        on_command(connection, held, NULL, 0);
}

int xiaotai_tirtc_voip_connect(const char *peer_id, const char *token,
                               uint32_t generation)
{
    if (!xiaotai_tirtc_ready() || peer_id == NULL || peer_id[0] == '\0' ||
        token == NULL || token[0] == '\0' || generation == 0U ||
        xiaotai_tirtc_busy()) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    if (!claim_outgoing_connect()) return TIRTC_E_BUSY;
    uint32_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_pending_voip_generation,
                                                  &expected, generation,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        release_outgoing_connect();
        return TIRTC_E_BUSY;
    }
    BK_LOGD(TAG,
            "TiRtcWhipConnect request mode=voip generation=%u\n",
            (unsigned)generation);
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_bind_wechat(generation);
#endif
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_mark(generation, "whip_begin");
#endif
    uint32_t whip_wait_started = rtos_get_time();
    voip_arm(generation);
    if (atomic_load(&s_pending_voip_generation) != generation) {
        (void)voip_take(generation, NULL);
        release_outgoing_connect();
        return TIRTC_E_BUSY;
    }
    X202("whip", generation, 0);
    int rc = TiRtcWhipConnect(peer_id, token, on_voip_connect,
                              (void *)(uintptr_t)generation);
    BK_LOGI(TAG, "XLC WHIP caller-wait ms=%u rc=%d\n",
            (unsigned)(rtos_get_time() - whip_wait_started), rc);
    BK_LOGD(TAG, "TiRtcWhipConnect result mode=voip rc=%d generation=%u\n",
            rc, (unsigned)generation);
    X202("whip_rc", generation, rc);
    if (rc != 0) {
        (void)voip_take(generation, NULL);
        atomic_store_explicit(&s_pending_voip_generation, 0,
                              memory_order_release);
        release_outgoing_connect();
    }
    return rc;
}

static void on_room_connect(int error, tirtc_conn_t connection,
                            void *user_data)
{
    if (connection != NULL && !conn_calls_adopt(connection)) error = TIRTC_E_BUSY;
    uint32_t requested = (uint32_t)(uintptr_t)user_data;
    BK_LOGD(TAG,
            "TiRtcWhipConnect callback mode=room error=%d connection=%p generation=%u\n",
            error, connection, (unsigned)requested);
    uint32_t pending = (uint32_t)atomic_exchange_explicit(
        &s_pending_room_generation, 0, memory_order_acq_rel);
    if (pending != requested || requested == 0U) {
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "stale-room");
        } else {
            release_outgoing_without_handle("stale-room-no-handle");
        }
        return;
    }
    if (error != 0 || connection == NULL) {
        if (connection != NULL) {
            (void)queue_outgoing_cleanup(connection, requested, "failed-room");
        } else {
            release_outgoing_without_handle("failed-room-no-handle");
        }
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = error != 0 ? error : TIRTC_E_CONN_OTHER_ERROR,
            .mode = CONNECTION_ROOM,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }
    uintptr_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_connection, &expected,
                                                  (uintptr_t)connection,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        (void)queue_outgoing_cleanup(connection, requested, "conflict-room");
        media_event_t event = {
            .type = MEDIA_EVENT_CLOSED,
            .generation = requested,
            .error = TIRTC_E_BUSY,
            .mode = CONNECTION_ROOM,
        };
        (void)rtos_push_to_queue(&s_media_queue, &event, 0);
        return;
    }
    release_outgoing_connect();
    atomic_store_explicit(&s_active_disconnect_queued, false,
                          memory_order_release);
    atomic_store_explicit(&s_active_generation, requested,
                          memory_order_release);
    atomic_store_explicit(&s_connection_mode, CONNECTION_ROOM,
                          memory_order_release);
    atomic_store_explicit(&s_connection_error, 0, memory_order_release);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    if (!queue_media_event(MEDIA_EVENT_ROOM_CONNECTED, connection,
                           requested, 0)) {
        atomic_store_explicit(&s_connection_error,
                              TIRTC_E_LACK_OF_RESOURCE,
                              memory_order_release);
        (void)queue_active_disconnect_once(connection, requested,
                                           TIRTC_E_LACK_OF_RESOURCE);
    }
}

int xiaotai_tirtc_room_connect(const char *peer_id, const char *token,
                               uint32_t generation)
{
    if (!xiaotai_tirtc_ready() || peer_id == NULL || peer_id[0] == '\0' ||
        token == NULL || token[0] == '\0' || generation == 0U ||
        xiaotai_tirtc_busy()) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    if (!claim_outgoing_connect()) return TIRTC_E_BUSY;
    uint32_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_pending_room_generation,
                                                  &expected, generation,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        release_outgoing_connect();
        return TIRTC_E_BUSY;
    }
    BK_LOGD(TAG,
            "TiRtcWhipConnect request mode=room generation=%u\n",
            (unsigned)generation);
    uint32_t whip_wait_started = rtos_get_time();
    int rc = TiRtcWhipConnect(peer_id, token, on_room_connect,
                              (void *)(uintptr_t)generation);
    BK_LOGI(TAG, "XLC WHIP caller-wait ms=%u rc=%d\n",
            (unsigned)(rtos_get_time() - whip_wait_started), rc);
    BK_LOGD(TAG, "TiRtcWhipConnect result mode=room rc=%d generation=%u\n",
            rc, (unsigned)generation);
    if (rc != 0) {
        atomic_store_explicit(&s_pending_room_generation, 0,
                              memory_order_release);
        release_outgoing_connect();
    }
    return rc;
}

int xiaotai_tirtc_ai_connect(const char *peer_id, const char *token,
                             uint32_t generation)
{
    if (!xiaotai_tirtc_ready() || peer_id == NULL || peer_id[0] == '\0' ||
        token == NULL || token[0] == '\0' || generation == 0U ||
        xiaotai_tirtc_busy()) {
        return TIRTC_E_INVALID_PARAMETER;
    }
    if (!claim_outgoing_connect()) return TIRTC_E_BUSY;
    uint32_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_pending_ai_generation,
                                                  &expected, generation,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire)) {
        release_outgoing_connect();
        return TIRTC_E_BUSY;
    }
    BK_LOGI(TAG,
            "AI WHIP memory before submit heap=%u min=%u psram=%u psram-min=%u\n",
            (unsigned)rtos_get_free_heap_size(),
            (unsigned)rtos_get_minimum_free_heap_size(),
            (unsigned)rtos_get_psram_free_heap_size(),
            (unsigned)rtos_get_psram_minimum_free_heap_size());
    BK_LOGD(TAG,
            "TiRtcWhipConnect args mode=ai callback=on_ai_connect generation=%u\n",
            (unsigned)generation);
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_mark(generation, "whip_begin");
#endif
    uint32_t whip_wait_started = rtos_get_time();
    x209_mark(X9_ENTER);
    int rc = TiRtcWhipConnect(peer_id, token, on_ai_connect,
                              (void *)(uintptr_t)generation);
    x209_mark(X9_RETURN);
    BK_LOGI(TAG, "XLC WHIP caller-wait ms=%u rc=%d\n",
            (unsigned)(rtos_get_time() - whip_wait_started), rc);
    BK_LOGD(TAG, "TiRtcWhipConnect returned rc=%d generation=%u\n",
            rc, (unsigned)generation);
    if (rc != 0) {
        atomic_store_explicit(&s_pending_ai_generation, 0,
                              memory_order_release);
        release_outgoing_connect();
    }
    return rc;
}

int xiaotai_tirtc_ai_prepare_media(void)
{
    rtos_lock_mutex(&s_media_lifecycle_mutex);
    tirtc_conn_t connection = (tirtc_conn_t)atomic_load_explicit(
        &s_connection, memory_order_acquire);
    if (connection == NULL ||
        atomic_load_explicit(&s_connection_mode, memory_order_acquire) !=
            CONNECTION_AI) {
        atomic_store(&s_lc_start_gate, 1U);
        rtos_unlock_mutex(&s_media_lifecycle_mutex);
        return TIRTC_E_INVALID_HANDLE;
    }
    xiaotai_audio_set_uplink_enabled(false);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    int rc = xiaotai_audio_start_duplex(XIAOTAI_AUDIO_CODEC_ALAW_16K,
                                        XIAOTAI_AUDIO_CODEC_OPUS_16K,
                                        send_encoded_audio, NULL);
    BK_LOGI(TAG, "AI media prepare audio_start rc=%d\n", rc);
    if (rc == BK_OK) {
        if (!connection_matches(connection) ||
            atomic_load(&s_connection_mode) != CONNECTION_AI ||
            atomic_load(&s_active_disconnect_queued)) {
            atomic_store(&s_lc_start_gate, 1U);
            rc = TIRTC_E_INVALID_HANDLE;
        } else rc = conn_calls_subscribe(connection, AI_AUDIO_ID);
        BK_LOGI(TAG, "AI media prepare downlink_subscribe stream=%u rc=%d\n",
                (unsigned)AI_AUDIO_ID, rc);
    }
    if (rc < 0) {
        (void)xiaotai_audio_stop();
    }
    rtos_unlock_mutex(&s_media_lifecycle_mutex);
    return normalize_tirtc_result(rc);
}


int xiaotai_tirtc_ai_start_media(void)
{
    rtos_lock_mutex(&s_media_lifecycle_mutex);
    tirtc_conn_t connection = (tirtc_conn_t)atomic_load_explicit(&s_connection, memory_order_acquire);
    int rc;
    if (connection == NULL || atomic_load(&s_connection_mode) != CONNECTION_AI) {
        atomic_store(&s_lc_start_gate, 1U);
        rc = TIRTC_E_INVALID_HANDLE;
    } else if (atomic_load(&s_active_disconnect_queued)) {
        atomic_store(&s_lc_start_gate, 2U);
        rc = TIRTC_E_BUSY;
    } else if (!xiaotai_audio_running()) {
        atomic_store(&s_lc_start_gate, 3U);
        rc = BK_ERR_NOT_INIT;
    } else {
        atomic_store(&s_lc_start_gate, 4U);
        rc = normalize_tirtc_result(conn_calls_subscribe(connection, AI_AUDIO_ID));
        if (rc == BK_OK &&
            ((uintptr_t)connection != atomic_load(&s_connection) ||
             atomic_load(&s_connection_mode) != CONNECTION_AI ||
             atomic_load(&s_active_disconnect_queued))) {
            atomic_store(&s_lc_start_gate, 1U);
            rc = TIRTC_E_INVALID_HANDLE;
        }
        if (rc == BK_OK) {
            atomic_store(&s_lc_start_gate, 0U);
            atomic_store_explicit(&s_audio_subscribed, true, memory_order_release);
            xiaotai_audio_set_uplink_enabled(true);
        }
    }
    BK_LOGI(TAG, "XLC start g=%u gate=%u running=%u rc=%d\n",
        (unsigned)atomic_load(&s_active_generation), (unsigned)atomic_load(&s_lc_start_gate),
        xiaotai_audio_running(), rc);
    rtos_unlock_mutex(&s_media_lifecycle_mutex);
    return rc;
}

int xiaotai_tirtc_room_start_media(void)
{
    tirtc_conn_t connection = (tirtc_conn_t)atomic_load_explicit(
        &s_connection, memory_order_acquire);
    if (connection == NULL ||
        atomic_load_explicit(&s_connection_mode, memory_order_acquire) !=
            CONNECTION_ROOM) {
        return TIRTC_E_INVALID_HANDLE;
    }
    xiaotai_audio_set_uplink_enabled(false);
    int rc = xiaotai_audio_start(XIAOTAI_AUDIO_CODEC_ALAW_8K,
                                 send_encoded_audio, NULL);
    if (rc == BK_OK) rc = TiRtcSubscribeAudio(connection, ROOM_AUDIO_ID);
    if (rc < 0) (void)xiaotai_audio_stop();
    return normalize_tirtc_result(rc);
}

int xiaotai_tirtc_send_command(uint32_t command,
                               const void *data, uint32_t length)
{
    tirtc_conn_t connection = (tirtc_conn_t)atomic_load_explicit(
        &s_connection, memory_order_acquire);
    return connection == NULL ? TIRTC_E_INVALID_HANDLE
                              : conn_calls_command(connection, command,
                                                 data, length);
}

int xiaotai_tirtc_disconnect_with_error(int error)
{
    voip_arm(0);
    atomic_store_explicit(&s_pending_ai_generation, 0, memory_order_release);
    atomic_store_explicit(&s_pending_call_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&s_pending_outbound_call_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&s_pending_voip_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&s_pending_room_generation, 0,
                          memory_order_release);
    tirtc_conn_t connection = (tirtc_conn_t)atomic_load_explicit(
        &s_connection, memory_order_acquire);
    if (connection == NULL) return TIRTC_E_INVALID_HANDLE;
    return queue_active_disconnect_once(connection,
                                        xiaotai_tirtc_generation(), error) ?
           BK_OK : TIRTC_E_LACK_OF_RESOURCE;
}

int xiaotai_tirtc_disconnect(void)
{
    return xiaotai_tirtc_disconnect_with_error(0);
}

int xiaotai_tirtc_stop(void)
{
    if (s_state == XIAOTAI_TIRTC_STOPPED) return 0;
    conn_calls_stop_admission();
    tirtc_conn_t active = (tirtc_conn_t)atomic_load(&s_connection);
    if (active) (void)queue_active_disconnect_once(active,
                         (uint32_t)atomic_load(&s_active_generation), 0);
    s_state = XIAOTAI_TIRTC_STOPPING;
    int rc = TiRtcStop();
    if (rc != 0) {
        s_state = XIAOTAI_TIRTC_FAILED;
        return rc;
    }
    return 0;
}

int xiaotai_tirtc_finalize_stop(void)
{
    if (s_state != XIAOTAI_TIRTC_STOPPED) return TIRTC_E_BUSY;
    if (xiaotai_audio_running() || xiaotai_tirtc_connected() ||
        atomic_load(&s_pending_close_state) != 0 || !conn_calls_can_uninit()) {
        BK_LOGW(TAG, "XLC global Uninit blocked by product lifetime; reboot fallback\n");
        return TIRTC_E_BUSY;
    }
    if (s_initialized) {
        TiRtcUninit();
        s_initialized = false;
    }
    conn_calls_after_uninit();
    voip_arm(0);
    atomic_store_explicit(&s_connection, 0, memory_order_release);
    atomic_store_explicit(&s_active_generation, 0, memory_order_release);
    atomic_store_explicit(&s_connection_error, 0, memory_order_release);
    atomic_store_explicit(&s_connection_mode, CONNECTION_NONE,
                          memory_order_release);
    atomic_store_explicit(&s_pending_ai_generation, 0, memory_order_release);
    atomic_store_explicit(&s_pending_call_generation, 0, memory_order_release);
    atomic_store_explicit(&s_pending_outbound_call_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&s_pending_voip_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&s_pending_room_generation, 0,
                          memory_order_release);
    atomic_store_explicit(&s_outgoing_connect_inflight, false,
                          memory_order_release);
    atomic_store_explicit(&s_outgoing_cleanup_connection, 0,
                          memory_order_release);
    atomic_store_explicit(&s_cleanup_probe_active, false,
                          memory_order_release);
    atomic_store_explicit(&s_recovery_required, false,
                          memory_order_release);
    atomic_store_explicit(&s_pending_close_state, 0,
                          memory_order_release);
    atomic_store_explicit(&s_audio_subscribed, false, memory_order_release);
    atomic_store_explicit(&s_video_subscribed, false, memory_order_release);
    return 0;
}

xiaotai_tirtc_state_t xiaotai_tirtc_state(void)
{
    return s_state;
}

bool xiaotai_tirtc_ready(void)
{
    return s_state == XIAOTAI_TIRTC_READY;
}

bool xiaotai_tirtc_connected(void)
{
    return atomic_load_explicit(&s_connection, memory_order_acquire) != 0;
}

bool xiaotai_tirtc_busy(void)
{
    return conn_calls_busy() || xiaotai_tirtc_connected() ||
           atomic_load_explicit(&s_outgoing_connect_inflight,
                                memory_order_acquire) ||
           atomic_load_explicit(&s_pending_close_state,
                                memory_order_acquire) != 0;
}

void xiaotai_tirtc_log_busy_state(void)
{
    BK_LOGI(TAG, "TiRTC busy state connected=%d outgoing=%d pending_close=%d\n",
            xiaotai_tirtc_connected(),
            atomic_load_explicit(&s_outgoing_connect_inflight, memory_order_acquire),
            atomic_load_explicit(&s_pending_close_state, memory_order_acquire));
}

bool xiaotai_tirtc_recovery_required(void)
{
    if (conn_calls_fault() || xiaotai_audio_output_fault()) return true;
    if (atomic_load_explicit(&s_cleanup_probe_active, memory_order_acquire)) {
        uint32_t started = (uint32_t)atomic_load_explicit(
            &s_cleanup_probe_started_ms, memory_order_acquire);
        uint32_t now = rtos_get_time();
        if ((int32_t)(now - (started + OUTGOING_CLEANUP_GRACE_MS)) >= 0) {
            uint32_t baseline = (uint32_t)atomic_load_explicit(
                &s_outgoing_heap_baseline, memory_order_acquire);
            uint32_t free_heap = rtos_get_free_heap_size();
            uint32_t retained = baseline > free_heap ? baseline - free_heap : 0U;
            atomic_store_explicit(&s_cleanup_probe_active, false,
                                  memory_order_release);
            if (xiaotai_tirtc_recovery_heap_leaked(
                    baseline, free_heap, OUTGOING_RETAINED_HEAP_LIMIT)) {
                atomic_store_explicit(&s_recovery_required, true,
                                      memory_order_release);
                BK_LOGE(TAG,
                        "TiRTC null-handle cleanup leaked heap baseline=%u current=%u retained=%u\n",
                        (unsigned)baseline, (unsigned)free_heap,
                        (unsigned)retained);
            } else {
                release_outgoing_connect();
                BK_LOGI(TAG,
                        "TiRTC null-handle cleanup recovered baseline=%u current=%u retained=%u\n",
                        (unsigned)baseline, (unsigned)free_heap,
                        (unsigned)retained);
            }
        }
    }
    return atomic_load_explicit(&s_recovery_required, memory_order_acquire);
}

bool xiaotai_tirtc_recovery_resources_restored(void)
{
    uint32_t baseline = (uint32_t)atomic_load_explicit(
        &s_outgoing_heap_baseline, memory_order_acquire);
    uint32_t free_heap = rtos_get_free_heap_size();
    uint32_t retained = baseline > free_heap ? baseline - free_heap : 0U;
    bool restored = baseline != 0U &&
        !xiaotai_tirtc_recovery_heap_leaked(
            baseline, free_heap, OUTGOING_RETAINED_HEAP_LIMIT);
    if (!restored) {
        BK_LOGE(TAG,
                "TiRTC runtime restart did not restore heap baseline=%u current=%u retained=%u\n",
                (unsigned)baseline, (unsigned)free_heap,
                (unsigned)retained);
    } else {
        BK_LOGI(TAG,
                "TiRTC runtime restart restored heap baseline=%u current=%u retained=%u\n",
                (unsigned)baseline, (unsigned)free_heap,
                (unsigned)retained);
    }
    return restored;
}

void xiaotai_tirtc_log_stream_media_state(void)
{
    connection_mode_t mode = (connection_mode_t)atomic_load_explicit(
        &s_connection_mode, memory_order_acquire);
    BK_LOGI(TAG,
            "STREAM media state connected=%d mode=%d audio-running=%d "
            "audio-uplink-subscribed=%d video-running=%d "
            "video-uplink-subscribed=%d heap=%u psram=%u\n",
            xiaotai_tirtc_connected(), (int)mode, xiaotai_audio_running(),
            atomic_load_explicit(&s_audio_subscribed, memory_order_acquire),
            xiaotai_video_running(),
            atomic_load_explicit(&s_video_subscribed, memory_order_acquire),
            (unsigned)rtos_get_free_heap_size(),
            (unsigned)rtos_get_psram_free_heap_size());
}

uint32_t xiaotai_tirtc_generation(void)
{
    return (uint32_t)atomic_load_explicit(&s_active_generation,
                                          memory_order_acquire);
}

const char *xiaotai_tirtc_version(void)
{
    return TiRtcGetVersion();
}

int xiaotai_tirtc_set_log_level(int level)
{
    if (level < 0 || level > TIRTC_LOG_LEVEL_MAX) return BK_ERR_PARAM;
    TiRtcLogSetLevel(level);
    s_log_level = level;
    return BK_OK;
}

int xiaotai_tirtc_get_log_level(void)
{
    return s_log_level;
}
