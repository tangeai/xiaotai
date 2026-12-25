// SPDX-License-Identifier: MIT
/* TiRTC backend (xiaotai/rtc_tirtc.h). The only file that includes TiRTC. */
#include "xiaotai/rtc_tirtc.h"

#include <string.h>

#include "tirtc/tiRTC.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

extern size_t TiRtcGetSendBufferUsed(tirtc_conn_t conn);

/* Enables TiRTC's audio jitter buffer. Not every package has it (2.6.3 does
 * not). A build may pin XIAOTAI_TIRTC_HAS_JITTER to 0 (omit any declaration
 * or symbol reference) or 1 (strong reference); otherwise ELF GCC/Clang falls
 * back to a weak reference that resolves to NULL when the archive lacks it. */
#if defined(XIAOTAI_TIRTC_HAS_JITTER)
#if (XIAOTAI_TIRTC_HAS_JITTER == 0)
/* Explicitly absent: declare no symbol and emit no undefined reference. */
#elif (XIAOTAI_TIRTC_HAS_JITTER == 1)
extern int TiRtcEnableAudioJitterBuffer(int enable);
#else
#error "XIAOTAI_TIRTC_HAS_JITTER must be 0 or 1"
#endif
#elif defined(__GNUC__) || defined(__clang__)
extern int TiRtcEnableAudioJitterBuffer(int enable) __attribute__((weak));
#define JITTER_CALL TiRtcEnableAudioJitterBuffer
#else
#define JITTER_CALL ((int (*)(int))0)
#endif

_Static_assert((XIAOTAI_RTC_TIRTC_QUEUE & (XIAOTAI_RTC_TIRTC_QUEUE - 1U)) == 0, "queue is a power of two");
_Static_assert((XIAOTAI_RTC_TIRTC_COMMAND_QUEUE & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U)) == 0,
               "command queue is a power of two");

typedef enum {
    EV_SYSTEM = 0,
    EV_CONNECTED,
    EV_ENDED,
    EV_CLOSED,
    EV_FRAME,
    EV_INBOUND,
    EV_KEY_REQUEST,
    EV_SUBSCRIPTION,
} event_kind_t;

typedef struct {
    event_kind_t kind;
    int event_or_detail;
    uint32_t request;
    uintptr_t conn;
    xiaotai_rtc_frame_t frame;
    uint32_t size;
    uint8_t slot; /* one-based, zero selects inline data */
    uint8_t data[XIAOTAI_RTC_TIRTC_FRAME_MAX];
} event_t;

/* Bounded multi-producer, single-consumer ring: each cell's sequence says
 * whose turn it is; slot reservation and publication run under s.lock while
 * payload copies execute outside the critical section. */
typedef struct {
    unsigned seq;
    event_t event;
} cell_t;

/* Commands ride a ring of their own: they are larger than media frames
 * (XIAOTAI_RTC_TIRTC_COMMAND_MAX), so their bytes live in one buffer taken
 * from the bulk heap at start. */
typedef struct {
    unsigned seq;
    uintptr_t conn;
    uint32_t word;
    uint16_t size;
} command_cell_t;

#if defined(XIAOTAI_TIRTC_HAS_JITTER) && (XIAOTAI_TIRTC_HAS_JITTER == 0)
/* Constrained/mini SDK profile: 256 KiB total send buffer (224 KiB video +
 * 32 KiB audio reserve) keeps H.264 keyframes flowing without heap exhaustion. */
#define TIRTC_EXTERNAL_SEND_BUFFER_BYTES (256U * 1024U)
#else
/* Full external-memory profile: 2 MiB total send buffer (1792 KiB video +
 * 256 KiB audio reserve). */
#define TIRTC_EXTERNAL_SEND_BUFFER_BYTES (2U * 1024U * 1024U)
#endif

enum {
    TIRTC_DEFAULT_SEND_BUFFER_BYTES = 100U * 1024U,
    TIRTC_AUDIO_ALAW_MAX_PACKET = 8192U,
    TIRTC_SDK_LOG_SLICE_MAX = 128U,
};
_Static_assert(XIAOTAI_RTC_TIRTC_FRAME_MAX > 0U &&
               XIAOTAI_RTC_TIRTC_FRAME_MAX <= TIRTC_AUDIO_ALAW_MAX_PACKET,
               "audio chunk limit must be in 1..TIRTC_AUDIO_ALAW_MAX_PACKET");

static struct {
    xiaotai_critical_t lock;
    bool lock_ready;
    xiaotai_rtc_tirtc_config_t config;
    xiaotai_rtc_upcalls_t upcalls;
    unsigned admission; /* GATE_OPEN or GATE_STOPPED, plus producer pins for both rings */
    bool polling;
    unsigned run; /* owner only: a STOPPED upcall may release and restart inline */
    bool inited, started, stopping;
    size_t send_buffer_limit;
    xiaotai_rtc_tirtc_jitter_t jitter;
    int jitter_detail;
    bool held[XIAOTAI_RTC_TIRTC_VIDEO_SLOTS_MAX];
    cell_t cells[XIAOTAI_RTC_TIRTC_QUEUE];
    unsigned head;
    unsigned tail;
    uintptr_t refused[XIAOTAI_RTC_LINKS_MAX]; /* inbound connections released, closes swallowed */
    command_cell_t commands[XIAOTAI_RTC_TIRTC_COMMAND_QUEUE];
    uint8_t *command_bytes; /* XIAOTAI_RTC_TIRTC_COMMAND_QUEUE x XIAOTAI_RTC_TIRTC_COMMAND_MAX, bulk heap */
    unsigned command_head;
    unsigned command_tail;
    unsigned commands_received, commands_dropped;
    uint32_t commands_sent, subscribes;
    unsigned queued, dropped, audio_received, audio_rejected, video_received, video_rejected;
    xiaotai_rtc_conn_t audio_conn;
    uint32_t delivered, audio_sent, video_sent, inbound_refused, key_requests_in, key_requests_out;
} s;

static void lock_ensure(void)
{
    if (!s.lock_ready) {
        xiaotai_critical_init(&s.lock);
        s.lock_ready = true;
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void rtc_tirtc_lock_ctor(void)
{
    lock_ensure();
}
#endif

/* Minimal-stack SDK log sink: prevents the SDK from falling back to raw stdio
 * printf inside vLogf on constrained stacks and forwards bounded slices through
 * xiaotai_log without local stack buffers. */
static void on_sdk_log(const char *log, uint32_t length)
{
    if (!log || length == 0U) return;
    const bool debug_on = xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "tirtc");
    const bool warn_on = !debug_on && xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_WARN, "tirtc");
    if (!debug_on && !warn_on) return;
    while (length > 0U && (log[length - 1U] == '\n' || log[length - 1U] == '\r')) --length;
    if (length == 0U) return;
    while (length > 0U) {
        const uint32_t chunk = length > TIRTC_SDK_LOG_SLICE_MAX ? TIRTC_SDK_LOG_SLICE_MAX : length;
        if (debug_on)
            XIAOTAI_LOGD("tirtc", "%.*s", (int)chunk, log);
        else
            XIAOTAI_LOGW("tirtc", "%.*s", (int)chunk, log);
        log += chunk;
        length -= chunk;
    }
}

/* TiRTC levels: 1=error, 2=warn, 3=ok, 4=info, 5=verbose. Never inherit
 * verbose defaults or >10 transport diagnostic levels. */
static int sdk_log_level(void)
{
    if (xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "tirtc")) return 4;
    if (xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_WARN, "tirtc")) return 2;
    if (xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_ERROR, "tirtc")) return 1;
    return 0;
}

static void install_sdk_log(void)
{
    TiRtcLogSetCallback(on_sdk_log);
    TiRtcLogSetLevel(sdk_log_level());
}

#define TEXT_(x) #x
#define TEXT(x) TEXT_(x)

static const xiaotai_rtc_caps_t caps = {
    .name = "tirtc " TEXT(TIRTC_VERSION_MAJOR) "." TEXT(TIRTC_VERSION_MINOR) "." TEXT(TIRTC_VERSION_PATCH),
    .video = true,
    .cancel_pending = false,
    .key_requests = true,
    .video_codecs = XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_H264) | XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_MJPEG),
    .services = true,
};

static void ring_reset(void)
{
    xiaotai_critical_enter(&s.lock);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE; ++i) s.cells[i].seq = i;
    s.head = 0;
    s.tail = 0;
    xiaotai_critical_exit(&s.lock);
}

/* One locked transition closes both rings and latches STOPPED. A pin covers
 * reservation, publication AND wake_ctx use, even on the stop path. No SDK
 * callback carries a run id: we require TiRtcUninit to join old callbacks
 * and no old callback to first enter after reopening. */
enum { GATE_OPEN = 1U, GATE_STOPPED = 2U, GATE_PIN = 4U };

static bool enter_callback(bool stop)
{
    lock_ensure();
    bool entered = false;
    xiaotai_critical_enter(&s.lock);
    if (s.admission & GATE_OPEN) {
        unsigned next = s.admission + GATE_PIN;
        if (stop) next = (next & ~GATE_OPEN) | GATE_STOPPED;
        s.admission = next;
        entered = true;
    }
    xiaotai_critical_exit(&s.lock);
    return entered;
}

static void wake_owner(void)
{
    if (s.config.wake) s.config.wake(s.config.wake_ctx);
}

static void leave_callback(bool queued)
{
    xiaotai_critical_enter(&s.lock);
    const bool stopped = (s.admission & GATE_STOPPED) != 0U;
    xiaotai_critical_exit(&s.lock);
    if (queued || stopped) wake_owner();
    xiaotai_critical_enter(&s.lock);
    s.admission -= GATE_PIN; /* no further access to this run */
    xiaotai_critical_exit(&s.lock);
}

static unsigned admission_get(void)
{
    xiaotai_critical_enter(&s.lock);
    const unsigned gate = s.admission;
    xiaotai_critical_exit(&s.lock);
    return gate;
}

/* [TiRTC thread] Queues one callback; false (counted) when the ring is full. */
static bool enqueue(const event_t *event, size_t size)
{
    unsigned pos = 0;
    cell_t *cell = NULL;
    xiaotai_critical_enter(&s.lock);
    pos = s.head;
    cell = &s.cells[pos & (XIAOTAI_RTC_TIRTC_QUEUE - 1U)];
    if ((int)(cell->seq - pos) != 0) {
        ++s.dropped;
        xiaotai_critical_exit(&s.lock);
        return false;
    }
    s.head = pos + 1U;
    xiaotai_critical_exit(&s.lock);

    memcpy(&cell->event, event, offsetof(event_t, data) + size);

    xiaotai_critical_enter(&s.lock);
    cell->seq = pos + 1U;
    ++s.queued;
    xiaotai_critical_exit(&s.lock);
    return true;
}

static void push(const event_t *event, size_t size)
{
    if (enter_callback(false)) leave_callback(enqueue(event, size));
}

static uintptr_t *refused(uintptr_t conn);

static void command_ring_reset(void)
{
    xiaotai_critical_enter(&s.lock);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_COMMAND_QUEUE; ++i) s.commands[i].seq = i;
    s.command_head = 0;
    s.command_tail = 0;
    xiaotai_critical_exit(&s.lock);
}

/* [TiRTC thread] Queues one command; dropped (counted) when the ring is full,
 * the command too long or there is no buffer. */
static bool push_command(uintptr_t conn, uint32_t word, const void *data, uint32_t size)
{
    if (!s.command_bytes || size > XIAOTAI_RTC_TIRTC_COMMAND_MAX || (size && !data)) {
        xiaotai_critical_enter(&s.lock);
        ++s.commands_dropped;
        xiaotai_critical_exit(&s.lock);
        return false;
    }
    unsigned pos = 0;
    command_cell_t *cell = NULL;
    xiaotai_critical_enter(&s.lock);
    pos = s.command_head;
    cell = &s.commands[pos & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U)];
    if ((int)(cell->seq - pos) != 0) {
        ++s.commands_dropped;
        xiaotai_critical_exit(&s.lock);
        return false;
    }
    s.command_head = pos + 1U;
    xiaotai_critical_exit(&s.lock);

    const size_t index = pos & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U);
    cell->conn = conn;
    cell->word = word;
    cell->size = (uint16_t)size;
    if (size) memcpy(s.command_bytes + index * XIAOTAI_RTC_TIRTC_COMMAND_MAX, data, size);

    xiaotai_critical_enter(&s.lock);
    cell->seq = pos + 1U;
    ++s.commands_received;
    xiaotai_critical_exit(&s.lock);
    return true;
}

/* [owner] The oldest queued command, handed up; false when there is none. */
static bool deliver_command(void)
{
    const size_t index = s.command_tail & (XIAOTAI_RTC_TIRTC_COMMAND_QUEUE - 1U);
    command_cell_t *cell = &s.commands[index];
    xiaotai_critical_enter(&s.lock);
    const unsigned seq = cell->seq;
    xiaotai_critical_exit(&s.lock);
    if ((int)(seq - (s.command_tail + 1U)) < 0) return false;
    const xiaotai_rtc_upcalls_t *up = &s.upcalls;
    if (up->on_command && !refused(cell->conn))
        up->on_command(up->ctx, cell->conn, cell->word, s.command_bytes + index * XIAOTAI_RTC_TIRTC_COMMAND_MAX,
                       cell->size);
    xiaotai_critical_enter(&s.lock);
    cell->seq = s.command_tail + XIAOTAI_RTC_TIRTC_COMMAND_QUEUE;
    xiaotai_critical_exit(&s.lock);
    ++s.command_tail;
    return true;
}

static bool pop(event_t *out)
{
    cell_t *cell = &s.cells[s.tail & (XIAOTAI_RTC_TIRTC_QUEUE - 1U)];
    xiaotai_critical_enter(&s.lock);
    const unsigned seq = cell->seq;
    xiaotai_critical_exit(&s.lock);
    if ((int)(seq - (s.tail + 1U)) < 0) return false;
    memcpy(out, &cell->event, offsetof(event_t, data) + (cell->event.slot ? 0 : cell->event.size));
    xiaotai_critical_enter(&s.lock);
    cell->seq = s.tail + XIAOTAI_RTC_TIRTC_QUEUE;
    xiaotai_critical_exit(&s.lock);
    ++s.tail;
    return true;
}

xiaotai_err_t xiaotai_rtc_tirtc_err(int code)
{
    if (code >= 0) return XIAOTAI_OK;
    switch (code) {
    case TIRTC_E_INVALID_PARAMETER:
        return XIAOTAI_ERR_INVALID_ARG;
    case TIRTC_E_NOT_INITIALIZED:
    case TIRTC_E_INVALID_HANDLE:
        return XIAOTAI_ERR_INVALID_STATE;
    case TIRTC_E_BUSY:
        return XIAOTAI_ERR_BUSY;
    case TIRTC_E_LACK_OF_RESOURCE:
    case TIRTC_E_HTTP_NOMEM:
        return XIAOTAI_ERR_NO_MEM;
    case TIRTC_E_TIMEOUTED:
    case TIRTC_E_HTTP_TIMEOUT:
        return XIAOTAI_ERR_TIMEOUT;
    case TIRTC_E_INVALID_LICENSE:
    case TIRTC_E_NO_SECRET_KEY:
    case TIRTC_E_CACHE_EXPIRED:
        return XIAOTAI_ERR_NOT_ALLOWED;
    case TIRTC_E_UNEXPECTED_RESPONSE:
        return XIAOTAI_ERR_INVALID_RESPONSE;
    default:
        return XIAOTAI_FAIL;
    }
}

xiaotai_rtc_end_t xiaotai_rtc_tirtc_end(int code)
{
    switch (code) {
    case 0:
        return XIAOTAI_RTC_END_NONE;
    case TIRTC_E_CONN_REMOTECLOSE:
        return XIAOTAI_RTC_END_REMOTE;
    case TIRTC_E_TIMEOUTED:
    case TIRTC_E_CONN_TIMEOUTCLOSE:
    case TIRTC_E_HTTP_TIMEOUT:
        return XIAOTAI_RTC_END_TIMEOUT;
    case TIRTC_E_INVALID_LICENSE:
    case TIRTC_E_NO_SECRET_KEY:
    case TIRTC_E_CACHE_EXPIRED:
    case TIRTC_E_SERVER_ERROR:
        return XIAOTAI_RTC_END_REFUSED;
    default:
        return XIAOTAI_RTC_END_FAILED;
    }
}

/* ---- TiRTC callbacks: any TiRTC thread, queue only ---- */

static void on_event(int event, const void *data, int len)
{
    (void)data;
    (void)len;
    if (event == TIRTC_EVENT_SYS_STOPPED) {
        if (enter_callback(true)) {
            xiaotai_critical_enter(&s.lock);
            ++s.queued;
            xiaotai_critical_exit(&s.lock);
            leave_callback(true);
        }
        return;
    }
    if (event != TIRTC_EVENT_SYS_STARTED) return;
    event_t e = {.kind = EV_SYSTEM, .event_or_detail = event};
    push(&e, 0);
}

static void on_conn_accepted(tirtc_conn_t hconn)
{
    event_t e = {.kind = EV_INBOUND, .conn = (uintptr_t)hconn};
    push(&e, 0);
}

static void on_conn_error(tirtc_conn_t hconn, int error)
{
    event_t e = {.kind = EV_ENDED, .conn = (uintptr_t)hconn, .event_or_detail = error};
    push(&e, 0);
}

static void on_disconnected(tirtc_conn_t hconn)
{
    event_t e = {.kind = EV_CLOSED, .conn = (uintptr_t)hconn};
    push(&e, 0);
}

static bool enqueue_frame(tirtc_conn_t hconn, xiaotai_rtc_media_t media, uint8_t codec, const TIRTCFRAMEINFO *fi,
                          const void *data)
{
    if (!fi || (fi->length && !data)) return false;
    const xiaotai_rtc_tirtc_video_pool_t *pool = &s.config.video_pool;
    bool pooled = media == XIAOTAI_RTC_MEDIA_VIDEO && pool->slots;
    if (fi->length > (pooled ? pool->frame_bytes : XIAOTAI_RTC_TIRTC_FRAME_MAX)) {
        xiaotai_critical_enter(&s.lock);
        ++s.dropped;
        xiaotai_critical_exit(&s.lock);
        return false;
    }
    event_t e = {
        .kind = EV_FRAME,
        .conn = (uintptr_t)hconn,
        .frame = {.media = media,
                  .stream = fi->stream_id,
                  .key = TIRTC_IS_KEY_FRAME(fi->flags) != 0,
                  .timestamp_ms = fi->ts,
                  .codec = codec},
        .size = fi->length,
    };
    if (pooled) {
        unsigned slot = pool->slots;
        xiaotai_critical_enter(&s.lock);
        for (unsigned i = 0; i < pool->slots; ++i) {
            if (!s.held[i]) {
                s.held[i] = true;
                slot = i;
                break;
            }
        }
        if (slot == pool->slots) ++s.dropped;
        xiaotai_critical_exit(&s.lock);
        if (slot == pool->slots) return false;
        e.slot = (uint8_t)(slot + 1U);
        if (fi->length) memcpy(pool->storage + slot * pool->frame_bytes, data, fi->length);
        if (enqueue(&e, 0)) return true;
        xiaotai_critical_enter(&s.lock);
        s.held[slot] = false;
        xiaotai_critical_exit(&s.lock);
        return false;
    }
    if (fi->length) memcpy(e.data, data, fi->length);
    return enqueue(&e, fi->length);
}

static void on_audio(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data)
{
    if (!enter_callback(false)) return;
    if (!fi || !data || fi->media != TIRTC_AUDIO_ALAW || fi->flags != TIRTC_AUDIOSAMPLE_8K16B1C ||
        fi->length == 0U || fi->length > (uint32_t)TIRTC_AUDIO_ALAW_MAX_PACKET) {
        xiaotai_critical_enter(&s.lock);
        const unsigned rej = ++s.audio_rejected;
        xiaotai_critical_exit(&s.lock);
        if (rej <= 3U || (rej % 100U) == 0U) {
            XIAOTAI_LOGW("tirtc", "audio rx reject count=%u stream=%u media=%u flags=%u len=%u",
                         rej, fi ? (unsigned)fi->stream_id : 0U, fi ? (unsigned)fi->media : 0U,
                         fi ? (unsigned)fi->flags : 0U, fi ? (unsigned)fi->length : 0U);
        }
        leave_callback(false);
        return;
    }
    xiaotai_critical_enter(&s.lock);
    ++s.audio_received;
    xiaotai_critical_exit(&s.lock);
    /* enqueue_frame() only uses video_pool for XIAOTAI_RTC_MEDIA_VIDEO; audio always rides
     * the inline ring slot bounded by XIAOTAI_RTC_TIRTC_FRAME_MAX (320 B = 40 ms). */
    const uint32_t max_chunk = XIAOTAI_RTC_TIRTC_FRAME_MAX;
    if (fi->length <= max_chunk) {
        leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_AUDIO, XIAOTAI_RTC_VIDEO_NONE, fi, data));
        return;
    }
    /* 8 kHz mono G.711 A-law is stateless (1 byte = 1 sample = 0.125 ms); split oversize
     * browser/H5 packets into bounded chunks and abort on the first enqueue failure so
     * trailing chunks are never delivered out of order. */
    const uint8_t *bytes = (const uint8_t *)data;
    bool any_queued = false;
    for (uint32_t offset = 0U; offset < fi->length;) {
        const uint32_t remain = fi->length - offset;
        const uint32_t chunk = remain > max_chunk ? max_chunk : remain;
        TIRTCFRAMEINFO sub = *fi;
        sub.length = chunk;
        sub.ts = fi->ts + (offset / 8U);
        if (!enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_AUDIO, XIAOTAI_RTC_VIDEO_NONE, &sub, bytes + offset)) {
            break;
        }
        any_queued = true;
        offset += chunk;
    }
    leave_callback(any_queued);
}

/* H.264 and JPEG pictures; what does not fit the ring is dropped (counted). */
static void on_video(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data)
{
    if (!enter_callback(false)) return;
    const uint8_t codec = !fi ? XIAOTAI_RTC_VIDEO_NONE
                          : fi->media == TIRTC_VIDEO_H264 ? XIAOTAI_RTC_VIDEO_H264
                          : fi->media == TIRTC_VIDEO_JPEG ? XIAOTAI_RTC_VIDEO_MJPEG
                                                           : XIAOTAI_RTC_VIDEO_NONE;
    if (codec == XIAOTAI_RTC_VIDEO_NONE) {
        xiaotai_critical_enter(&s.lock);
        ++s.video_rejected;
        xiaotai_critical_exit(&s.lock);
        leave_callback(false);
        return;
    }
    xiaotai_critical_enter(&s.lock);
    ++s.video_received;
    xiaotai_critical_exit(&s.lock);
    leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_VIDEO, codec, fi, data));
}

static void on_message(tirtc_conn_t hconn, const TIRTCFRAMEINFO *fi, void *data)
{
    if (!enter_callback(false)) return;
    leave_callback(enqueue_frame(hconn, XIAOTAI_RTC_MEDIA_DATA, XIAOTAI_RTC_VIDEO_NONE, fi, data));
}

static void on_command(tirtc_conn_t hconn, uint32_t cmdw, const void *data, uint32_t len)
{
    if (enter_callback(false)) leave_callback(push_command((uintptr_t)hconn, cmdw, data, len));
}

/* The peer asks for a key frame on one of our streams. */
static void on_request_key_frame(tirtc_conn_t hconn, uint8_t stream_id)
{
    event_t e = {.kind = EV_KEY_REQUEST, .conn = (uintptr_t)hconn, .frame = {.stream = stream_id}};
    push(&e, 0);
}

static void on_connect_result(int error, tirtc_conn_t hconn, void *user_data)
{
    event_t e = {
        .kind = EV_CONNECTED,
        .request = (uint32_t)(uintptr_t)user_data,
        .conn = error == 0 ? (uintptr_t)hconn : 0U,
        .event_or_detail = error,
    };
    if (error == 0 && !hconn) e.event_or_detail = TIRTC_E_INTERNAL_ERROR;
    push(&e, 0);
}

static int subscription(tirtc_conn_t c, uint8_t stream, xiaotai_rtc_media_t media, bool on)
{
    if (!enter_callback(false)) return TIRTC_E_BUSY;
    event_t e = {.kind = EV_SUBSCRIPTION,
                 .conn = (uintptr_t)c,
                 .event_or_detail = on,
                 .frame = {.media = media, .stream = stream}};
    bool queued = enqueue(&e, 0);
    leave_callback(queued);
    return queued ? 0 : TIRTC_E_BUSY;
}
static int sub_video(tirtc_conn_t c, uint8_t id) { return subscription(c, id, XIAOTAI_RTC_MEDIA_VIDEO, true); }
static int sub_audio(tirtc_conn_t c, uint8_t id) { return subscription(c, id, XIAOTAI_RTC_MEDIA_AUDIO, true); }
static void unsub_video(tirtc_conn_t c, uint8_t id) { subscription(c, id, XIAOTAI_RTC_MEDIA_VIDEO, false); }
static void unsub_audio(tirtc_conn_t c, uint8_t id) { subscription(c, id, XIAOTAI_RTC_MEDIA_AUDIO, false); }

/* Must outlive the SDK run: TiRtcStart() keeps the pointer. */
static const TIRTCCALLBACKS callbacks = {
    .on_event = on_event,
    .on_conn_accepted = on_conn_accepted,
    .on_conn_error = on_conn_error,
    .on_disconnected = on_disconnected,
    .on_audio = on_audio,
    .on_video = on_video,
    .on_message = on_message,
    .on_command = on_command,
    .on_subscribe_video = sub_video,
    .on_unsubscribe_video = unsub_video,
    .on_subscribe_audio = sub_audio,
    .on_unsubscribe_audio = unsub_audio,
    .on_request_key_frame = on_request_key_frame,
};

/* ---- owner side ---- */

/* The slot of a refused inbound connection, or NULL: the core never saw it,
 * so its error and its close stay here. */
static uintptr_t *refused(uintptr_t conn)
{
    for (unsigned i = 0; i < XIAOTAI_RTC_LINKS_MAX; ++i) {
        if (s.refused[i] == conn) return &s.refused[i];
    }
    return NULL;
}

static void deliver(const event_t *e)
{
    const xiaotai_rtc_upcalls_t *up = &s.upcalls;
    switch (e->kind) {
    case EV_SYSTEM:
        if (up->on_system) up->on_system(up->ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
        break;
    case EV_CONNECTED:
        if (up->on_connected) {
            const int detail = e->event_or_detail;
            up->on_connected(up->ctx, e->request, e->conn,
                             e->conn ? XIAOTAI_RTC_END_NONE : xiaotai_rtc_tirtc_end(detail), detail);
        }
        break;
    case EV_ENDED:
        if (refused(e->conn)) break; /* its close follows */
        if (up->on_ended) up->on_ended(up->ctx, e->conn, xiaotai_rtc_tirtc_end(e->event_or_detail),
                                       e->event_or_detail);
        break;
    case EV_CLOSED: {
        uintptr_t *slot = refused(e->conn);
        if (slot) {
            *slot = 0;
            break;
        }
        if (up->on_closed) up->on_closed(up->ctx, e->conn);
        break;
    }
    case EV_FRAME: {
        const xiaotai_rtc_tirtc_video_pool_t *p = &s.config.video_pool;
        const uint8_t *bytes = e->slot ? p->storage + (e->slot - 1) * p->frame_bytes : e->data;
        if (up->on_frame) up->on_frame(up->ctx, e->conn, &e->frame, bytes, e->size);
        if (e->slot) {
            xiaotai_critical_enter(&s.lock);
            s.held[e->slot - 1U] = false;
            xiaotai_critical_exit(&s.lock);
        }
        break;
    }
    case EV_SUBSCRIPTION:
        if (up->on_subscription && !refused(e->conn))
            up->on_subscription(up->ctx, e->conn, e->frame.media, e->frame.stream, true, e->event_or_detail);
        break;
    case EV_KEY_REQUEST:
        if (refused(e->conn)) break;
        ++s.key_requests_in;
        if (up->on_key_request) up->on_key_request(up->ctx, e->conn, e->frame.stream);
        break;
    case EV_INBOUND: {
        if (s.config.accept_inbound && up->on_inbound) {
            up->on_inbound(up->ctx, e->conn);
            break;
        }
        uintptr_t *slot = refused(0);
        if (slot) *slot = e->conn; /* else its close reaches the core, which ignores an unknown one */
        ++s.inbound_refused;
        (void)TiRtcDisconnect((tirtc_conn_t)e->conn);
        break;
    }
    }
}

unsigned xiaotai_rtc_tirtc_poll(void)
{
    lock_ensure();
    if (!s.inited || s.polling) return 0;
    s.polling = true;
    unsigned n = 0;
    event_t e;
    for (;;) {
        while (pop(&e)) {
            deliver(&e);
            ++s.delivered;
            ++n;
        }
        while (deliver_command()) ++n;

        xiaotai_critical_enter(&s.lock);
        const unsigned gate = s.admission;
        const unsigned head = s.head;
        const unsigned cmd_head = s.command_head;
        xiaotai_critical_exit(&s.lock);
        if (!(gate & GATE_STOPPED)) break;
        if (gate != GATE_STOPPED) {
            /* Poll may have consumed the last wake just before its producer
             * unpins. Re-arm the owner instead of touching wake_ctx after
             * unpinning, or waiting here for a preempted producer. */
            wake_owner();
            break;
        }
        /* A reserved slot could have been published after the empty check.
         * Both heads are now final and both rings must be drained. */
        if (s.tail != head || s.command_tail != cmd_head) continue;
        xiaotai_critical_enter(&s.lock);
        s.admission = 0;
        xiaotai_critical_exit(&s.lock);
        s.started = s.stopping = s.polling = false;
        ++s.delivered;
        /* Last operation: the session may synchronously uninit here. */
        if (s.upcalls.on_system) s.upcalls.on_system(s.upcalls.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
        return n + 1U;
    }
    s.polling = false;
    return n;
}

static const xiaotai_rtc_caps_t *op_caps(void *self)
{
    (void)self;
    return &caps;
}

static void enable_jitter(void)
{
#if defined(XIAOTAI_TIRTC_HAS_JITTER)
#if (XIAOTAI_TIRTC_HAS_JITTER == 0)
    s.jitter = XIAOTAI_RTC_TIRTC_JITTER_ABSENT;
    s.jitter_detail = 0;
#elif (XIAOTAI_TIRTC_HAS_JITTER == 1)
    s.jitter_detail = TiRtcEnableAudioJitterBuffer(1);
    s.jitter = s.jitter_detail == 0 ? XIAOTAI_RTC_TIRTC_JITTER_ON : XIAOTAI_RTC_TIRTC_JITTER_FAILED;
#endif
#else
    int (*const call)(int) = JITTER_CALL;
    if (!call) {
        s.jitter = XIAOTAI_RTC_TIRTC_JITTER_ABSENT;
        s.jitter_detail = 0;
        return;
    }
    s.jitter_detail = call(1);
    s.jitter = s.jitter_detail == 0 ? XIAOTAI_RTC_TIRTC_JITTER_ON : XIAOTAI_RTC_TIRTC_JITTER_FAILED;
#endif
}

/* Pass exact byte length without trailing NUL: TiRTC retains string options
 * (endpoint, secret key, client id) as length-delimited strings. */
static int set_text(TIRTCOPTION option, const char *text)
{
    if (!text || !text[0]) return 0;
    return TiRtcSetOption(option, text, (uint32_t)strlen(text));
}

static xiaotai_err_t op_start(void *self, const xiaotai_rtc_start_t *options, const xiaotai_rtc_upcalls_t *upcalls,
                              int *detail)
{
    (void)self;
    lock_ensure();
    *detail = 0;
    const xiaotai_rtc_tirtc_video_pool_t p = s.config.video_pool;
    if ((p.storage || p.slots || p.frame_bytes) &&
        (!p.storage || !p.slots || !p.frame_bytes || p.slots > XIAOTAI_RTC_TIRTC_VIDEO_SLOTS_MAX ||
         p.frame_bytes > XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX))
        return XIAOTAI_ERR_INVALID_ARG;
    if (!s.inited && p.slots) {
        xiaotai_critical_enter(&s.lock);
        for (unsigned i = 0; i < p.slots; i++)
            s.held[i] = false;
        xiaotai_critical_exit(&s.lock);
    }
    if (!options || !upcalls || !options->device_id || !options->device_id[0] || !options->device_secret ||
        !options->device_secret[0] || options->links < 1 || options->links > XIAOTAI_RTC_LINKS_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    if (s.inited) return XIAOTAI_ERR_INVALID_STATE;
    /* Install the minimal-stack SDK log callback and level before any SDK
     * option or TiRtcInit() call so vLogf never falls back to raw stdio. */
    install_sdk_log();
    /* Connection count and send buffer cap before TiRtcInit(); endpoint,
     * secret key and client id after it. */
    const int links = options->links;
    int code = TiRtcSetOption(TIRTC_OPT_MAX_CONNECTIONS, &links, sizeof links);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    size_t send_limit = TIRTC_DEFAULT_SEND_BUFFER_BYTES;
    if (xiaotai_mem_has_external()) {
        const uint32_t max_send = TIRTC_EXTERNAL_SEND_BUFFER_BYTES;
        code = TiRtcSetOption(TIRTC_OPT_MAX_SEND_BUFFER, &max_send, sizeof max_send);
        if (code < 0) {
            *detail = code;
            return xiaotai_rtc_tirtc_err(code);
        }
        send_limit = max_send;
    }
    code = TiRtcInit();
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    enable_jitter();
    if (s.jitter != XIAOTAI_RTC_TIRTC_JITTER_ON && (s.config.require_jitter_buffer ||
                                                    s.jitter == XIAOTAI_RTC_TIRTC_JITTER_FAILED)) {
        *detail = s.jitter_detail;
        TiRtcUninit();
        return s.jitter == XIAOTAI_RTC_TIRTC_JITTER_ABSENT ? XIAOTAI_ERR_NOT_SUPPORTED
                                                           : xiaotai_rtc_tirtc_err(s.jitter_detail);
    }
    if (options->endpoint && options->endpoint[0]) code = set_text(TIRTC_OPT_SERVICE_ENDPOINT, options->endpoint);
    if (code >= 0) code = set_text(TIRTC_OPT_DEVICE_SECRET_KEY, options->device_secret);
    if (code >= 0 && options->client_id && options->client_id[0])
        code = set_text(TIRTC_OPT_CLIENT_ID, options->client_id);
    if (code < 0) {
        *detail = code;
        TiRtcUninit();
        return xiaotai_rtc_tirtc_err(code);
    }
    ++s.run;
    s.upcalls = *upcalls;
    memset(s.refused, 0, sizeof s.refused);
    ring_reset();
    command_ring_reset();
    if (!s.command_bytes)
        s.command_bytes = xiaotai_mem_alloc(XIAOTAI_MEM_BULK,
                                            (size_t)XIAOTAI_RTC_TIRTC_COMMAND_QUEUE * XIAOTAI_RTC_TIRTC_COMMAND_MAX);
    xiaotai_critical_enter(&s.lock);
    s.admission = GATE_OPEN;
    xiaotai_critical_exit(&s.lock);
    s.inited = true;
    s.send_buffer_limit = send_limit;
    s.audio_conn = 0;
    s.started = true;
    code = TiRtcStart(options->device_id, &callbacks);
    if (code < 0) {
        xiaotai_critical_enter(&s.lock);
        s.admission &= ~(GATE_OPEN | GATE_STOPPED);
        xiaotai_critical_exit(&s.lock);
        TiRtcUninit(); /* join producers before dropping unpublished slots and storage */
        s.inited = false;
        s.started = false;
        s.send_buffer_limit = 0;
        s.upcalls = (xiaotai_rtc_upcalls_t){0};
        xiaotai_mem_free(s.command_bytes);
        s.command_bytes = NULL;
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t op_stop(void *self, int *detail)
{
    (void)self;
    *detail = 0;
    if (!s.started || s.stopping || !(admission_get() & GATE_OPEN)) return XIAOTAI_ERR_INVALID_STATE;
    s.stopping = true;
    const int code = TiRtcStop();
    if (code < 0) {
        s.stopping = false;
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    return XIAOTAI_OK;
}

static void op_uninit(void *self)
{
    if (!s.inited || s.polling) return;
    /* Normally the owner has already delivered STOPPED. A polling-only
     * owner can instead reach release after its last timed poll, including
     * when start was accepted but STARTED never arrived. Keep that task and
     * its context here until confirmation. A wake-driven owner keeps its
     * asynchronous drain and must not block a producer inside wake(). */
    if (s.started && s.config.wake) return;
    const unsigned run = s.run;
    while (s.started) {
        (void)xiaotai_rtc_tirtc_poll();
        if (!s.inited || s.run != run) return; /* released inside STOPPED */
        if (!s.started) break;
        int detail;
        if (!s.stopping && (admission_get() & GATE_OPEN)) {
            /* Retry only rejected requests. An accepted stop is never
             * resubmitted, even if the SDK takes arbitrarily long. */
            if (op_stop(self, &detail) != XIAOTAI_OK) {
                xiaotai_delay_ms(250);
                continue;
            }
        }
        xiaotai_delay_ms(10);
    }
    TiRtcUninit();
    xiaotai_mem_free(s.command_bytes);
    s.command_bytes = NULL;
    s.inited = false;
    s.started = false;
    s.stopping = false;
    s.send_buffer_limit = 0;
    s.upcalls = (xiaotai_rtc_upcalls_t){0};
}

static xiaotai_err_t op_connect(void *self, const char *peer, const char *token, uint32_t request, int *detail)
{
    (void)self;
    *detail = 0;
    if (!peer || !peer[0] || !request) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started || s.stopping || !(admission_get() & GATE_OPEN)) return XIAOTAI_ERR_INVALID_STATE;
    const int code = TiRtcConnect(peer, token && token[0] ? token : NULL, on_connect_result,
                                  (void *)(uintptr_t)request);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    return XIAOTAI_OK;
}

static void on_service_connected(int error, tirtc_conn_t hconn, void *user_data)
{
    on_connect_result(error, hconn, user_data);
}

static xiaotai_err_t op_connect_service(void *self, const char *service, const char *token, uint32_t request,
                                        int *detail)
{
    (void)self;
    *detail = 0;
    if (!service || !service[0] || !token || !token[0] || !request) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started || s.stopping || !(admission_get() & GATE_OPEN)) return XIAOTAI_ERR_INVALID_STATE;
    const int code = TiRtcWhipConnect(service, token, on_service_connected, (void *)(uintptr_t)request);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t op_command(void *self, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size,
                                int *detail)
{
    (void)self;
    *detail = 0;
    if (!conn || (size && !data) || size > UINT32_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started) return XIAOTAI_ERR_INVALID_STATE;
    const int code = TiRtcSendCommand((tirtc_conn_t)conn, word, data, (uint32_t)size);
    if (code <= 0) {
        *detail = code;
        return code ? xiaotai_rtc_tirtc_err(code) : XIAOTAI_FAIL;
    }
    ++s.commands_sent;
    return XIAOTAI_OK;
}

static xiaotai_err_t op_subscribe_audio(void *self, xiaotai_rtc_conn_t conn, uint8_t stream, bool on, int *detail)
{
    (void)self;
    *detail = 0;
    if (!conn) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started) return XIAOTAI_ERR_INVALID_STATE;
    const int code = on ? TiRtcSubscribeAudio((tirtc_conn_t)conn, stream)
                        : TiRtcUnsubscribeAudio((tirtc_conn_t)conn, stream);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    if (on) s.audio_conn = conn;
    else if (s.audio_conn == conn) s.audio_conn = 0;
    if (s.upcalls.on_subscription)
        s.upcalls.on_subscription(s.upcalls.ctx, conn, XIAOTAI_RTC_MEDIA_AUDIO, stream, false, on);
    ++s.subscribes;
    return XIAOTAI_OK;
}

static xiaotai_err_t op_subscribe_video(void *self, xiaotai_rtc_conn_t conn, uint8_t stream, bool on, int *detail)
{
    (void)self;
    *detail = 0;
    if (!conn) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started) return XIAOTAI_ERR_INVALID_STATE;
    int code = on ? TiRtcSubscribeVideo((tirtc_conn_t)conn, stream) : TiRtcUnsubscribeVideo((tirtc_conn_t)conn, stream);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    if (s.upcalls.on_subscription)
        s.upcalls.on_subscription(s.upcalls.ctx, conn, XIAOTAI_RTC_MEDIA_VIDEO, stream, false, on);
    return XIAOTAI_OK;
}

static void ignored_reply(const char *body, void *ctx)
{
    (void)body;
    (void)ctx;
}

/* The service layer supplies the complete escaped rejection object. */
static xiaotai_err_t op_reject(void *self, const char *service, const char *token, uint8_t reason, int *detail)
{
    (void)self;
    *detail = 0;
    if (!service || !*service || !token || !*token || !reason) return XIAOTAI_ERR_INVALID_ARG;
    /* Device authentication is implicit. Never send the WHIP token to the service endpoint. */
    int code = TiRtcServiceRequest("/v1/wxvoip/reject", service, NULL, ignored_reply, NULL);
    if (code > 0) return XIAOTAI_FAIL;
    if (code < 0) *detail = code;
    return xiaotai_rtc_tirtc_err(code);
}

static xiaotai_err_t op_disconnect(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    (void)self;
    *detail = 0;
    if (!conn) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.inited) return XIAOTAI_ERR_INVALID_STATE;
    const int code = TiRtcDisconnect((tirtc_conn_t)conn);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t op_send(void *self, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                             const uint8_t *data, size_t size, int *detail)
{
    (void)self;
    *detail = 0;
    if (!conn || !frame || (size && !data) || size > UINT32_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started) return XIAOTAI_ERR_INVALID_STATE;
    TIRTCFRAMEINFO fi = {.stream_id = frame->stream, .ts = frame->timestamp_ms, .length = (uint32_t)size};
    int code;
    switch (frame->media) {
    case XIAOTAI_RTC_MEDIA_AUDIO:
        fi.media = TIRTC_AUDIO_ALAW;
        fi.flags = TIRTC_AUDIOSAMPLE_8K16B1C;
        s.audio_conn = conn;
        code = TiRtcSendAudioStream((tirtc_conn_t)conn, &fi, data);
        if (code >= 0) ++s.audio_sent;
        break;
    case XIAOTAI_RTC_MEDIA_VIDEO:
        if (frame->codec == XIAOTAI_RTC_VIDEO_H264) fi.media = TIRTC_VIDEO_H264;
        else if (frame->codec == XIAOTAI_RTC_VIDEO_MJPEG) fi.media = TIRTC_VIDEO_JPEG;
        else return XIAOTAI_ERR_NOT_SUPPORTED;
        fi.flags = frame->key ? TIRTC_FRAME_FLAG_KEY_FRAME : 0U;
        if (s.audio_conn == conn) {
            /* Reserve 1/8 of the active send buffer limit for audio
             * (256 KiB of 2 MiB on full external-RAM profile, 32 KiB of 256 KiB
             * on constrained/mini profile, 12.5 KiB of 100 KiB otherwise). */
            const size_t limit = s.send_buffer_limit ? s.send_buffer_limit : TIRTC_DEFAULT_SEND_BUFFER_BYTES;
            const size_t budget = (limit / 8U) * 7U;
            const size_t used = TiRtcGetSendBufferUsed((tirtc_conn_t)conn);
            if (used >= budget || size > budget - used) return XIAOTAI_ERR_BUSY;
        }
        code = TiRtcSendVideoStream((tirtc_conn_t)conn, &fi, data);
        *detail = code;
        if (code == TIRTC_E_CONN_REMOTECLOSE || code == TIRTC_E_CONN_TIMEOUTCLOSE ||
            code == TIRTC_E_CONN_OTHER_ERROR) return XIAOTAI_ERR_INVALID_STATE;
        if (code >= 0) ++s.video_sent;
        break;
    case XIAOTAI_RTC_MEDIA_DATA:
        fi.media = TIRTC_MEDIA_MESSAGE;
        code = TiRtcSendMessageStream((tirtc_conn_t)conn, &fi, data);
        break;
    default:
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t op_request_key(void *self, xiaotai_rtc_conn_t conn, uint8_t stream, int *detail)
{
    (void)self;
    *detail = 0;
    if (!conn) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.started) return XIAOTAI_ERR_INVALID_STATE;
    const int code = TiRtcRequestKeyFrame((tirtc_conn_t)conn, stream);
    if (code < 0) {
        *detail = code;
        return xiaotai_rtc_tirtc_err(code);
    }
    ++s.key_requests_out;
    return XIAOTAI_OK;
}

static unsigned op_poll(void *self)
{
    (void)self;
    return xiaotai_rtc_tirtc_poll();
}

static const xiaotai_rtc_backend_ops_t ops = {
    .caps = op_caps,
    .start = op_start,
    .stop = op_stop,
    .uninit = op_uninit,
    .connect = op_connect,
    .cancel = NULL,
    .disconnect = op_disconnect,
    .send = op_send,
    .poll = op_poll,
    .request_key = op_request_key,
    .connect_service = op_connect_service,
    .command = op_command,
    .subscribe_audio = op_subscribe_audio,
    .subscribe_video = op_subscribe_video,
    .reject_service = op_reject,
};

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *config)
{
    lock_ensure();
    if (!s.inited) s.config = config ? *config : (xiaotai_rtc_tirtc_config_t){0};
    return (xiaotai_rtc_backend_t){.ops = &ops, .self = &s};
}

void xiaotai_rtc_tirtc_stats(xiaotai_rtc_tirtc_stats_t *out)
{
    if (!out) return;
    lock_ensure();
    xiaotai_critical_enter(&s.lock);
    const unsigned queued = s.queued;
    const unsigned dropped = s.dropped;
    const unsigned audio_received = s.audio_received;
    const unsigned audio_rejected = s.audio_rejected;
    const unsigned video_received = s.video_received;
    const unsigned video_rejected = s.video_rejected;
    const unsigned commands_received = s.commands_received;
    const unsigned commands_dropped = s.commands_dropped;
    xiaotai_critical_exit(&s.lock);
    *out = (xiaotai_rtc_tirtc_stats_t){
        .inited = s.inited,
        .started = s.started,
        .jitter = s.jitter,
        .jitter_detail = s.jitter_detail,
        .queued = queued,
        .delivered = s.delivered,
        .dropped = dropped,
        .audio_sent = s.audio_sent,
        .audio_received = audio_received,
        .audio_rejected = audio_rejected,
        .video_sent = s.video_sent,
        .video_received = video_received,
        .video_rejected = video_rejected,
        .inbound_refused = s.inbound_refused,
        .key_requests_in = s.key_requests_in,
        .key_requests_out = s.key_requests_out,
        .commands_received = commands_received,
        .commands_dropped = commands_dropped,
        .commands_sent = s.commands_sent,
        .subscribes = s.subscribes,
    };
}

xiaotai_err_t xiaotai_rtc_tirtc_probe(xiaotai_rtc_tirtc_probe_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    lock_ensure();
    *out = (xiaotai_rtc_tirtc_probe_t){.version = TiRtcGetVersion()};
    if (s.inited) return XIAOTAI_ERR_INVALID_STATE;
    install_sdk_log();
    out->init_detail = TiRtcInit();
    if (out->init_detail < 0) return xiaotai_rtc_tirtc_err(out->init_detail);
    enable_jitter();
    out->jitter = s.jitter;
    out->jitter_detail = s.jitter_detail;
    TiRtcUninit();
    return XIAOTAI_OK;
}
