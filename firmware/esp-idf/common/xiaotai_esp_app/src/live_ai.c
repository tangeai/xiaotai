// SPDX-License-Identifier: MIT
/* The live AI conversations (live_ai.h): real conversations with the
 * service's AI agent over TiRTC, on demand while the device stays online
 * (live_check.c keeps it online). A worker task waits for a request (AT+AI,
 * the main key, the screen's button) and runs one conversation:
 *
 *   1. the AI token under the session token (net/api): agent, token, role;
 *   2. TiRTC started with the stored identity and the service's TiRTC entry
 *      (net/rtc/tirtc), the agent reached by WHIP (connect_service);
 *   3. its audio stream subscribed, start_session sent on the command
 *      channel (core/ai_chat's ai_wire.h) and accepted with G.711 both ways;
 *   4. until it is stopped, the agent ends it or LIVE_AI_MAX_MS: the
 *      microphone, cleaned of the speaker's echo (hal/drivers' echo canceller
 *      on the codec's loopback channel, when the build has one), goes up as
 *      PCMA 8 kHz (core/media's bridge); the agent's PCMA comes down, back to
 *      16 kHz, into a PSRAM FIFO a playback task drains to the speaker;
 *      captions drive the AI chat (core/ai_chat) on the owner task, so the
 *      AI's sentences reach the status screen;
 *   5. end_session, the connection released, TiRTC stopped and released, the
 *      chat back to idle; the heap compared before and after.
 *
 * Only in the TiRTC build (XIAOTAI_ESP_APP_TIRTC); otherwise it says so. The
 * caption text is printed (it is the AI's own words), never a token, an id
 * or an address. */
#include "live_ai.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#if XIAOTAI_ESP_APP_TIRTC
#include <math.h>
#include <stdatomic.h>

#include "esp_heap_caps.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/ai_wire.h"
#include "xiaotai/drivers/echo_canceller.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/identity.h"
#include "xiaotai/json.h"
#include "xiaotai/media.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/rtc_backend.h"
#include "xiaotai/rtc_tirtc.h"

#define LIVE_AI_MAX_MS 120000U      /* a conversation ends by itself after this */
#define START_TIMEOUT_MS 10000U
#define CONNECT_TIMEOUT_MS 20000U
#define HANDSHAKE_TIMEOUT_MS 10000U
#define STOP_TIMEOUT_MS 5000U
#define SPEAKER_VOLUME 65U
#define SETTLE_BLOCKS 16U          /* echo blocks a canceller takes to converge (about 0.5 s) */
#define ECHO_LEVEL 300             /* reference RMS from which a block counts as the speaker playing */
#define FIFO_SAMPLES (16000U * 20U) /* 20 s of 16 kHz mono */
#define READ_FRAMES 320U            /* one 20 ms board frame per read */
#define SUBTITLE_BYTES XIAOTAI_AI_CHAT_SUBTITLE_MAX
#define GAP_MS 500U   /* a shorter silence between played blocks is a gap in the speech */
#define PRIME_BLOCKS 16U /* one receive queue of 20 ms blocks, only on continuous streams */
#define LATE_MS 100U  /* an arrival later than this after the previous one, within a stream */
#define STREAM_MS 1000U /* a pause longer than this starts a new stream of speech */
#define RING_TIMEOUT_MS 45000U  /* an outgoing call rings this long at most */
#define VIEW_WAIT_MS 180000U    /* an open live view waits this long for a viewer */
#define VIEW_MAX_MS 600000U     /* a live view ends by itself after this */
#define ANSWER_WAIT_MS 10000U   /* the callee's answer command after its connection */
#define JOIN_TIMEOUT_MS 10000U  /* the room's join_room reply */

typedef struct {
    /* backend upcalls */
    bool started, stopped;
    xiaotai_rtc_conn_t conn;
    xiaotai_rtc_end_t connect_reason;
    int connect_detail;
    bool connected_seen, ended, closed;
    xiaotai_rtc_end_t end_reason;
    /* the kind of session and its own state */
    live_kind_t kind;
    bool answered;                 /* call: the callee's answer command (outgoing), or sent (incoming) */
    bool joined;                   /* room: join_room answered with a session */
    unsigned room_commands;
    char room_id[64], peer[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 1U], session_id[33];
    int64_t assignment_version, heartbeat_s, kept_us;
    bool ptt_used;
    bool video;                    /* call: this device sends its camera's H.264 */
    unsigned video_frames;
    unsigned presence_sent, presence_failed;
    /* the conversation */
    char request_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX];
    xiaotai_ai_wire_kind_t handshake;
    bool remote_end;
    unsigned commands, captions_ai, captions_user, finals_ai, rounds_start, rounds_end, interrupts, other;
    unsigned truncated, subtitles_shown, subtitles_refused;
    xiaotai_ai_wire_message_t message;
    /* audio */
    xiaotai_media_bridge_t up, down;
    unsigned frames_up, send_busy, send_failed, frames_down, down_refused;
    double down_energy;
    uint64_t down_samples;
    /* playback FIFO: single producer (this task), single consumer (playback) */
    int16_t *fifo;
    atomic_uint head, tail;
    atomic_bool playing;
    atomic_uint played_blocks, silent_blocks, write_errors, fifo_overflow;
    atomic_uint gaps; /* playback ran dry for less than GAP_MS between two played blocks */
    /* arrivals of the agent's audio */
    int64_t accepted_us, first_down_us, last_down_us;
    unsigned late; /* frames that came more than LATE_MS after the one before, within a stream */
    uint32_t max_gap_ms;
    xiaotai_signal_t playback_done;
} live_ai_t;

static live_ai_t *s_ai;
static int16_t *s_fifo;
static live_ai_input_t s_in;
static atomic_bool s_stop;      /* the running conversation is asked to end */
static atomic_bool s_submit;    /* ...to send submit_speech */
static atomic_uint s_submitted;
static atomic_int s_state;      /* live_ai_state_t */
static atomic_uint s_rounds, s_round_failures;
static atomic_bool s_no_memory;
static xiaotai_signal_t s_request;
static atomic_int s_pending;    /* 0 none, 1 start */
static live_kind_t s_next_kind; /* what the pending request runs */
static bool s_next_video;
static char s_next_room[64], s_next_peer[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 1U];
static atomic_bool s_ptt;       /* room: the microphone goes out */
static atomic_bool s_ptt_sent;  /* ...as the agent was last told */
static char s_invite[12]; /* pending room code and password; consumed by prepare */
static atomic_uint s_room_up, s_room_down, s_room_signal;
static atomic_bool s_room_heartbeat;
static atomic_int s_kind;       /* the running session's kind */
static atomic_uint s_volume = SPEAKER_VOLUME; /* the settings page's level, percent */
static atomic_bool s_muted, s_volume_dirty;

static unsigned live_volume_now(void) { return atomic_load(&s_muted) ? 0U : atomic_load(&s_volume); }
/* An incoming call waiting for an answer (from the MQTT signal). */
static struct {
    xiaotai_mutex_t lock;
    bool ready, ringing;
    char room[64], caller[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 1U];
    unsigned rings, cancels, wx_ignored;
    char room_code[8], room_password[8];
} s_ring;

/* Echo cancellation of the uplink, over the round. */
typedef struct {
    xiaotai_echo_canceller_t *aec;
    size_t chunk, fill, clean;
    int16_t *mic, *ref, *out, *ready; /* chunk, chunk, chunk, 2 (chunk + READ_FRAMES) */
    unsigned blocks, echo_blocks;
    double echo_mic, echo_out; /* energies of the blocks where the speaker played */
    double echo_ref, all_mic, all_ref, all_out; /* and the reference there, every block's three */
    unsigned settled_blocks;          /* echo blocks after the first SETTLE_BLOCKS (the canceller converging) */
    double settled_mic, settled_out;
} echo_t;

/* ---- backend upcalls (this task: it polls) ---- */

static void up_system(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    (void)detail;
    live_ai_t *ai = ctx;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) ai->started = true;
    else ai->stopped = true;
}

static void up_connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    (void)request;
    live_ai_t *ai = ctx;
    ai->connected_seen = true;
    ai->conn = conn;
    ai->connect_reason = reason;
    ai->connect_detail = detail;
}

static void up_ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    (void)conn;
    (void)detail;
    live_ai_t *ai = ctx;
    ai->ended = true;
    ai->end_reason = reason;
}

static void up_inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    live_ai_t *ai = ctx;
    if ((ai->kind != LIVE_KIND_CALL_OUT && ai->kind != LIVE_KIND_VIEW) || ai->connected_seen) return;
    ai->connected_seen = true;
    ai->conn = conn;
}

static void up_closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)conn;
    ((live_ai_t *)ctx)->closed = true;
}

static void fifo_push(live_ai_t *ai, const int16_t *pcm, size_t samples)
{
    unsigned head = atomic_load(&ai->head);
    const unsigned tail = atomic_load(&ai->tail);
    for (size_t i = 0; i < samples; ++i) {
        if (head - tail >= FIFO_SAMPLES) {
            atomic_fetch_add(&ai->fifo_overflow, 1U);
            break;
        }
        ai->fifo[head % FIFO_SAMPLES] = pcm[i];
        ++head;
    }
    atomic_store(&ai->head, head);
}

static void up_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame, const uint8_t *data,
                     size_t size)
{
    (void)conn;
    live_ai_t *ai = ctx;
    if (frame->media != XIAOTAI_RTC_MEDIA_AUDIO) return;
    int16_t pcm[XIAOTAI_MEDIA_NET_FRAME_MAX * 2U];
    size_t samples = 0;
    if (xiaotai_media_bridge_downlink(&ai->down, data, size, pcm, sizeof pcm / sizeof pcm[0], &samples) !=
        XIAOTAI_OK) {
        ++ai->down_refused;
        return;
    }
    ++ai->frames_down;
    if (ai->kind == LIVE_KIND_ROOM) {
        atomic_store(&s_room_down, ai->frames_down);
        /* G.711 A-law digital silence decodes to +/-8. Count frames with
         * signal separately from the mixer's continuous silent stream. */
        for (size_t i = 0; i < samples; ++i) {
            if (pcm[i] > 32 || pcm[i] < -32) {
                atomic_fetch_add(&s_room_signal, 1U);
                break;
            }
        }
    }
    const int64_t now = xiaotai_time_us();
    if (!ai->first_down_us) ai->first_down_us = now;
    if (ai->last_down_us) {
        const uint32_t gap = (uint32_t)((now - ai->last_down_us) / 1000);
        if (gap < STREAM_MS) {
            if (gap > ai->max_gap_ms) ai->max_gap_ms = gap;
            if (gap > LATE_MS) ++ai->late;
        }
    }
    ai->last_down_us = now;
    for (size_t i = 0; i < samples; ++i) ai->down_energy += (double)pcm[i] * pcm[i];
    ai->down_samples += samples;
    fifo_push(ai, pcm, samples);
}

/* ---- the AI chat on the owner task ---- */

static xiaotai_signal_t s_owner_done;
static struct {
    char text[SUBTITLE_BYTES];
    int op; /* 0 listen, 1 think, 2 say, 3 stop */
    xiaotai_err_t result;
} s_job;

static void owner_job(void *ctx)
{
    (void)ctx;
    xiaotai_ai_chat_status_t status;
    switch (s_job.op) {
    case 0:
        s_job.result = xiaotai_ai_chat_listen();
        break;
    case 1:
        xiaotai_ai_chat_status(&status);
        s_job.result = status.state == XIAOTAI_AI_CHAT_LISTENING ? xiaotai_ai_chat_think() : XIAOTAI_OK;
        break;
    case 2:
        xiaotai_ai_chat_status(&status);
        s_job.result = XIAOTAI_OK;
        if (status.state == XIAOTAI_AI_CHAT_LISTENING) s_job.result = xiaotai_ai_chat_think();
        if (s_job.result == XIAOTAI_OK) s_job.result = xiaotai_ai_chat_say(s_job.text, NULL);
        break;
    default:
        xiaotai_ai_chat_stop();
        s_job.result = XIAOTAI_OK;
        break;
    }
    xiaotai_signal_give(&s_owner_done);
}

static xiaotai_err_t chat(int op, const char *text)
{
    s_job.op = op;
    s_job.text[0] = '\0';
    if (text) {
        size_t n = strlen(text);
        if (n >= sizeof s_job.text) {
            n = sizeof s_job.text - 1U;
            while (n && ((unsigned char)text[n] & 0xc0U) == 0x80U) --n; /* whole characters */
        }
        memcpy(s_job.text, text, n);
        s_job.text[n] = '\0';
    }
    if (xiaotai_run(owner_job, NULL) != XIAOTAI_OK || !xiaotai_signal_take(&s_owner_done, 2000))
        return XIAOTAI_ERR_TIMEOUT;
    return s_job.result;
}

#define CALL_COMMAND_ANSWER 0x2000U
#define CALL_COMMAND_END 0x2001U
#define ROOM_COMMAND 0x2200U
#define CALL_STREAM 10U
#define ROOM_STREAM 1U

/* Only packed words reserve bit zero. Clearing it on raw device commands
 * turns END (0x2001) into ANSWER (0x2000). */
static bool word_is(uint32_t word, uint32_t id) { return (word & 0xffffU) == id || ((word >> 1) & 0x7fffU) == id; }

static void room_command(live_ai_t *ai, const uint8_t *data, size_t size)
{
    ++ai->room_commands;
    xiaotai_json_token_t tokens[96];
    xiaotai_json_doc_t doc;
    size_t count = 0;
    if (xiaotai_json_parse((const char *)data, size, tokens, 96, &count, &doc) != XIAOTAI_OK) return;
    const int result = xiaotai_json_get(&doc, 0, "result");
    const int session = result >= 0 ? xiaotai_json_get(&doc, result, "session_id") : -1;
    if (!ai->joined && session >= 0 && xiaotai_json_get(&doc, 0, "error") < 0) ai->joined = true;
}

static void up_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)conn;
    live_ai_t *ai = ctx;
    if (ai->kind == LIVE_KIND_ROOM) {
        if (word_is(word & ~1U, ROOM_COMMAND)) room_command(ai, data, size);
        return;
    }
    if (ai->kind == LIVE_KIND_CALL_IN || ai->kind == LIVE_KIND_CALL_OUT || ai->kind == LIVE_KIND_VIEW) {
        if (word_is(word, CALL_COMMAND_END)) ai->remote_end = true;
        else if (word_is(word, CALL_COMMAND_ANSWER)) ai->answered = true;
        ++ai->commands;
        return;
    }
    if (!xiaotai_ai_wire_is_command(word)) return;
    ++ai->commands;
    const bool pending = ai->handshake == XIAOTAI_AI_WIRE_INVALID;
    xiaotai_ai_wire_read((const char *)data, size, pending ? ai->request_id : NULL, &ai->message);
    const xiaotai_ai_wire_message_t *m = &ai->message;
    switch (m->kind) {
    case XIAOTAI_AI_WIRE_ACCEPTED:
    case XIAOTAI_AI_WIRE_REFUSED:
    case XIAOTAI_AI_WIRE_UNSUPPORTED:
        if (pending) ai->handshake = m->kind;
        break;
    case XIAOTAI_AI_WIRE_CAPTION:
        if (m->truncated) ++ai->truncated;
        if (!m->from_ai) {
            ++ai->captions_user;
            if (m->final) {
                printf("live ai heard: %s\n", m->text);
                (void)chat(1, NULL);
            }
            break;
        }
        ++ai->captions_ai;
        if (!m->final || !m->text[0]) break;
        ++ai->finals_ai;
        printf("live ai caption %u: %s\n", ai->finals_ai, m->text);
        if (chat(2, m->text) == XIAOTAI_OK) ++ai->subtitles_shown;
        else ++ai->subtitles_refused;
        break;
    case XIAOTAI_AI_WIRE_ROUND_START: ++ai->rounds_start; break;
    case XIAOTAI_AI_WIRE_ROUND_END:
        ++ai->rounds_end;
        (void)chat(0, NULL); /* the turn is over: listen again */
        break;
    case XIAOTAI_AI_WIRE_INTERRUPT: ++ai->interrupts; break;
    case XIAOTAI_AI_WIRE_END: ai->remote_end = true; break;
    default: ++ai->other; break;
    }
}

/* ---- the camera's H.264 for a video call ---- */

#define VIDEO_STREAM 11U
static atomic_bool s_force_key;

typedef struct {
    const xiaotai_rtc_backend_t *b;
    xiaotai_rtc_conn_t conn;
    atomic_bool run;
    xiaotai_signal_t done;
    xiaotai_err_t started;
    unsigned frames, keys, forced, busy, failed, none;
    uint64_t bytes;
    uint32_t largest;
    int64_t first_us, last_us;
} video_up_t;

static void video_task(void *arg)
{
    video_up_t *v = arg;
    const xiaotai_esp_app_board_t *board = esp_app_board();
    while (v->started == XIAOTAI_OK && atomic_load(&v->run)) {
        const bool force = atomic_exchange(&s_force_key, false) || v->frames == 0U;
        xiaotai_esp_app_video_frame_t frame = {0};
        const xiaotai_err_t got = board->video_next(force, &frame);
        if (got == XIAOTAI_ERR_NOT_FOUND) {
            ++v->none;
            continue;
        }
        if (got != XIAOTAI_OK) {
            ++v->failed;
            xiaotai_delay_ms(20);
            continue;
        }
        const xiaotai_rtc_frame_t f = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = VIDEO_STREAM, .key = frame.key,
                                       .timestamp_ms = frame.timestamp_ms, .codec = XIAOTAI_RTC_VIDEO_H264};
        int detail = 0;
        const xiaotai_err_t sent = v->b->ops->send(v->b->self, v->conn, &f, frame.data, frame.size, &detail);
        if (sent == XIAOTAI_OK) {
            const int64_t now = xiaotai_time_us();
            if (!v->first_us) v->first_us = now;
            v->last_us = now;
            ++v->frames;
            v->bytes += frame.size;
            if (frame.size > v->largest) v->largest = (uint32_t)frame.size;
            if (frame.key) ++v->keys;
            if (force && v->frames > 1U) ++v->forced;
        } else if (sent == XIAOTAI_ERR_BUSY) {
            ++v->busy;
        } else {
            ++v->failed;
        }
        board->video_done();
    }
    xiaotai_signal_give(&v->done);
    xiaotai_task_exit();
}

static void up_key_request(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    (void)ctx;
    (void)conn;
    (void)stream;
    atomic_store(&s_force_key, true);
}

/* ---- playback task ---- */

static void playback(void *arg)
{
    live_ai_t *ai = arg;
    const xiaotai_audio_output_t *speaker = xiaotai_hal_audio_output(0);
    const unsigned channels = speaker->desc.channels;
    static int16_t block[READ_FRAMES * 2U];
    unsigned dry = 0; /* silent blocks since the last played one */
    const bool continuous = ai->kind == LIVE_KIND_CALL_IN || ai->kind == LIVE_KIND_CALL_OUT ||
                            ai->kind == LIVE_KIND_ROOM;
    int64_t first_us = 0;
    while (atomic_load(&ai->playing)) {
        const unsigned head = atomic_load(&ai->head);
        unsigned tail = atomic_load(&ai->tail);
        bool have = head - tail >= READ_FRAMES;
        /* Prime continuous device audio once. Bound the wait even if the
         * peer sends only a short burst. Never pause mid-stream to refill. */
        if (continuous && have && !atomic_load(&ai->played_blocks)) {
            if (!first_us) first_us = xiaotai_time_us();
            have = head - tail >= PRIME_BLOCKS * READ_FRAMES ||
                   xiaotai_time_us() - first_us >= PRIME_BLOCKS * 20000;
        }
        for (unsigned i = 0; i < READ_FRAMES; ++i) {
            const int16_t v = have ? ai->fifo[(tail + i) % FIFO_SAMPLES] : 0;
            for (unsigned c = 0; c < channels && c < 2U; ++c) block[i * channels + c] = v;
        }
        if (have) {
            atomic_store(&ai->tail, tail + READ_FRAMES);
            if (dry && dry * 20U < GAP_MS && atomic_load(&ai->played_blocks)) atomic_fetch_add(&ai->gaps, 1U);
            dry = 0;
            atomic_fetch_add(&ai->played_blocks, 1U);
        } else {
            ++dry;
            atomic_fetch_add(&ai->silent_blocks, 1U);
        }
        /* In pieces of at most info.max_write_frames. */
        const unsigned most = speaker->info.max_write_frames ? speaker->info.max_write_frames : READ_FRAMES;
        for (unsigned done = 0; done < READ_FRAMES;) {
            const unsigned n = READ_FRAMES - done < most ? READ_FRAMES - done : most;
            if (speaker->write(speaker->self, block + (size_t)done * channels, (size_t)n * channels * sizeof(int16_t)) !=
                XIAOTAI_OK) {
                atomic_fetch_add(&ai->write_errors, 1U);
                xiaotai_delay_ms(20);
                break;
            }
            done += n;
        }
    }
    xiaotai_signal_give(&ai->playback_done);
    xiaotai_task_exit();
}

/* ---- one round ---- */

static bool wait_for(const xiaotai_rtc_backend_t *b, const bool *flag, uint32_t timeout_ms)
{
    const int64_t until = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    while (!*flag) {
        if (xiaotai_time_us() >= until) return false;
        if (b->ops->poll) (void)b->ops->poll(b->self);
        xiaotai_delay_ms(10);
    }
    return true;
}

static unsigned rms(double energy, uint64_t samples) { return samples ? (unsigned)sqrt(energy / (double)samples) : 0U; }


/* ---- the sessions' own steps ---- */

static const char *kind_name(live_kind_t kind)
{
    switch (kind) {
    case LIVE_KIND_ROOM: return "room";
    case LIVE_KIND_CALL_IN: return "call-in";
    case LIVE_KIND_CALL_OUT: return "call-out";
    case LIVE_KIND_CALL_REJECT: return "call-reject";
    case LIVE_KIND_VIEW: return "view";
    default: return "ai";
    }
}

static uint8_t stream_of(live_kind_t kind)
{
    return kind == LIVE_KIND_CALL_IN || kind == LIVE_KIND_CALL_OUT || kind == LIVE_KIND_VIEW ? CALL_STREAM : kind == LIVE_KIND_ROOM ? ROOM_STREAM
                                                                                                           : XIAOTAI_AI_WIRE_STREAM;
}

#define SESSION_TOKENS 160U

/* A request of the call service under the session token; *doc reads its
 * envelope (tokens has SESSION_TOKENS cells). json NULL: a GET. */
static xiaotai_err_t service(const live_ai_input_t *in, const char *path, const char *json, xiaotai_json_doc_t *doc,
                             xiaotai_json_token_t *tokens, const char *what, unsigned round, live_kind_t kind)
{
    xiaotai_api_result_t r = {0};
    size_t size = 0;
    xiaotai_err_t err = in->call_base ? xiaotai_api_session(in->api, in->call_base, path, in->bearer, json,
                                                              json ? strlen(json) : 0U, &size, &r)
                                      : XIAOTAI_ERR_NOT_FOUND;
    size_t count = 0;
    if (err == XIAOTAI_OK &&
        (xiaotai_json_parse(in->api->body, size, tokens, SESSION_TOKENS, &count, doc) != XIAOTAI_OK ||
         doc->tokens[0].type != XIAOTAI_JSON_OBJECT))
        err = XIAOTAI_ERR_INVALID_RESPONSE;
    printf("live %s %u %s: 0x%x, HTTP %d, code %s%" PRId64 ", %" PRIu32 " ms\n", kind_name(kind), round, what,
           (unsigned)err, r.status, r.has_code ? "" : "none ", r.has_code ? r.code : (int64_t)0, r.elapsed_ms);
    return err;
}

static bool take(const xiaotai_json_doc_t *doc, const char *path, char *out, size_t capacity)
{
    size_t n = 0;
    const int at = xiaotai_json_find(doc, 0, path);
    if (at < 0 || doc->tokens[at].type != XIAOTAI_JSON_STRING ||
        xiaotai_json_string(doc, at, out, capacity, &n) != XIAOTAI_OK || !n) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool take_int(const xiaotai_json_doc_t *doc, const char *path, int64_t *out)
{
    return xiaotai_json_int(doc, xiaotai_json_find(doc, 0, path), out) == XIAOTAI_OK;
}

static xiaotai_err_t presence(live_ai_t *ai, unsigned round, const live_ai_input_t *in, const char *state)
{
    char body[256];
    snprintf(body, sizeof body,
             "{\"room_id\":\"%s\",\"assignment_version\":%" PRId64 ",\"session_id\":\"%s\",\"state\":\"%s\"}",
             ai->room_id, ai->assignment_version, ai->session_id, state);
    xiaotai_json_token_t tokens[SESSION_TOKENS];
    xiaotai_json_doc_t doc;
    const xiaotai_err_t err = service(in, "/v1/call/group/device/presence", body, &doc, tokens, state, round,
                                      LIVE_KIND_ROOM);
    if (err == XIAOTAI_OK) ++ai->presence_sent;
    else ++ai->presence_failed;
    return err;
}

/* Step 1 of each kind; fills credentials (peer and token) for those that
 * connect. */
static xiaotai_err_t prepare(live_ai_t *ai, unsigned round, const live_ai_input_t *in, xiaotai_api_ai_t *credentials)
{
    xiaotai_json_token_t tokens[SESSION_TOKENS];
    xiaotai_json_doc_t doc;
    char body[256];
    xiaotai_err_t err;
    switch (ai->kind) {
    case LIVE_KIND_AI: {
        xiaotai_api_result_t result = {0};
        err = xiaotai_api_ai_token(in->api, in->ai_base, in->bearer, credentials, &result);
        printf("live ai %u token: 0x%x, HTTP %d, code %" PRId64 ", %" PRIu32 " ms, role %s\n", round, (unsigned)err,
               result.status, result.has_code ? result.code : (int64_t)0, result.elapsed_ms,
               credentials->role[0] ? "given" : "none");
        return err;
    }
    case LIVE_KIND_ROOM: {
        /* The room this device is assigned to; a new one when it has none. */
        const bool joining = s_invite[0] != 0;
        char requested[8] = "";
        if (joining) {
            memcpy(requested, s_invite, 6);
            snprintf(body, sizeof body, "{\"room_code\":\"%s\",\"password\":\"%s\"}", requested, s_invite + 7);
            xiaotai_identity_wipe(s_invite, sizeof s_invite);
            err = service(in, "/v1/call/group/device/join", body, &doc, tokens, "join request", round, ai->kind);
            xiaotai_identity_wipe(body, sizeof body);
            if (err != XIAOTAI_OK) return err;
        }
        err = service(in, "/v1/call/group/device/assignment", NULL, &doc, tokens, "assignment", round, ai->kind);
        char password[8] = "";
        if (err == XIAOTAI_OK && !take(&doc, "data.room_id", ai->room_id, sizeof ai->room_id)) {
            if (joining) return XIAOTAI_ERR_NOT_FOUND;
            /* A room password is exactly four digits. */
            snprintf(password, sizeof password, "%04" PRIu32, xiaotai_random() % 10000U);
            snprintf(body, sizeof body, "{\"password\":\"%s\"}", password);
            err = service(in, "/v1/call/group/device/create", body, &doc, tokens, "create", round, ai->kind);
            if (err == XIAOTAI_OK)
                err = service(in, "/v1/call/group/device/assignment", NULL, &doc, tokens, "assignment", round,
                              ai->kind);
            if (err == XIAOTAI_OK && !take(&doc, "data.room_id", ai->room_id, sizeof ai->room_id))
                err = XIAOTAI_ERR_NOT_FOUND;
        }
        if (err != XIAOTAI_OK) return err;
        char assigned[8] = "";
        (void)take(&doc, "data.room_code", assigned, sizeof assigned);
        if (joining && strcmp(assigned, requested)) return XIAOTAI_ERR_INVALID_RESPONSE;
        ai->assignment_version = 0;
        (void)take_int(&doc, "data.assignment_version", &ai->assignment_version);
        /* The code and the password another device joins with (shown on this
         * device's console only). */
        (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
        memcpy(s_ring.room_code, assigned, sizeof assigned);
        memcpy(s_ring.room_password, password, sizeof password);
        xiaotai_mutex_unlock(&s_ring.lock);
        for (unsigned i = 0; i < 4U; ++i)
            snprintf(ai->session_id + 8U * i, 9U, "%08" PRIx32, xiaotai_random());
        printf("live room %u assignment: room of %u characters, version %" PRId64 "\n", round,
               (unsigned)strlen(ai->room_id), ai->assignment_version);
        snprintf(body, sizeof body, "{\"room_id\":\"%s\",\"assignment_version\":%" PRId64 ",\"session_id\":\"%s\"}",
                 ai->room_id, ai->assignment_version, ai->session_id);
        err = service(in, "/v1/call/group/device/connect-token", body, &doc, tokens, "connect token", round, ai->kind);
        if (err != XIAOTAI_OK) return err;
        ai->heartbeat_s = 30;
        (void)take_int(&doc, "data.heartbeat_seconds", &ai->heartbeat_s);
        if (ai->heartbeat_s < 1 || ai->heartbeat_s > 300) ai->heartbeat_s = 30;
        if (!take(&doc, "data.peer_id", credentials->peer, sizeof credentials->peer) ||
            !take(&doc, "data.token", credentials->token, sizeof credentials->token))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        return XIAOTAI_OK;
    }
    case LIVE_KIND_CALL_IN:
        snprintf(body, sizeof body, "{\"device_id\":\"%s\",\"room_id\":\"%s\",\"purpose\":\"call\"}", ai->peer,
                 ai->room_id);
        err = service(in, "/v1/call/device/info", body, &doc, tokens, "caller's token", round, ai->kind);
        if (err != XIAOTAI_OK) return err;
        char who[sizeof ai->peer];
        if (!take(&doc, "data.device_id", who, sizeof who) || strcmp(who, ai->peer) ||
            !take(&doc, "data.token", credentials->token, sizeof credentials->token))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        snprintf(credentials->peer, sizeof credentials->peer, "%s", ai->peer);
        return XIAOTAI_OK;
    case LIVE_KIND_CALL_OUT:
        snprintf(body, sizeof body, "{\"targets\":[\"%s\"],\"call_type\":\"%s\"}", ai->peer,
                 ai->video ? "video" : "audio");
        err = service(in, "/v1/call/request", body, &doc, tokens, "call request", round, ai->kind);
        if (err == XIAOTAI_OK && !take(&doc, "data.room_id", ai->room_id, sizeof ai->room_id))
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        return err;
    case LIVE_KIND_CALL_REJECT:
        snprintf(body, sizeof body, "{\"room_id\":\"%s\",\"reason\":\"decline\"}", ai->room_id);
        return service(in, "/v1/call/reject", body, &doc, tokens, "reject", round, ai->kind);
    case LIVE_KIND_VIEW:
        /* The viewer dials this device with its own token; nothing to ask. */
        printf("live view %u: open, waiting for a viewer (video %s)\n", round, ai->video ? "on" : "off");
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t room_mic(live_ai_t *ai, const xiaotai_rtc_backend_t *b, bool speaking)
{
    char text[128];
    const int n = snprintf(text, sizeof text,
                           "{\"jsonrpc\":\"2.0\",\"method\":\"set_mic_state\",\"params\":{\"mic_state\":\"%s\"}}",
                           speaking ? "speaking" : "off");
    int detail = 0;
    return b->ops->command(b->self, ai->conn, ROOM_COMMAND, (const uint8_t *)text, (size_t)n, &detail);
}

/* Step 3 of each kind. */
static bool open_session(live_ai_t *ai, unsigned round, const live_ai_input_t *in, const xiaotai_rtc_backend_t *b,
                         const char *role)
{
    int detail = 0;
    const uint8_t stream = stream_of(ai->kind);
    const xiaotai_err_t sub = b->ops->subscribe_audio(b->self, ai->conn, stream, true, &detail);
    const int64_t asking = xiaotai_time_us();
    if (ai->kind == LIVE_KIND_CALL_IN) {
        char text[96];
        const int n = snprintf(text, sizeof text, "{\"room_id\":\"%s\"}", ai->room_id);
        const xiaotai_err_t sent = b->ops->command(b->self, ai->conn, CALL_COMMAND_ANSWER, (const uint8_t *)text,
                                                   (size_t)n, &detail);
        ai->answered = sent == XIAOTAI_OK;
        printf("live call-in %u answer: subscribe 0x%x, answer command 0x%x\n", round, (unsigned)sub, (unsigned)sent);
        ai->accepted_us = xiaotai_time_us();
        return ai->answered;
    }
    if (ai->kind == LIVE_KIND_VIEW) {
        /* The viewer opened the connection: the picture and the voice go up. */
        printf("live view %u viewer in: subscribe 0x%x\n", round, (unsigned)sub);
        ai->accepted_us = xiaotai_time_us();
        return !ai->ended;
    }
    if (ai->kind == LIVE_KIND_CALL_OUT) {
        while (!ai->answered && !ai->ended && xiaotai_time_us() - asking < (int64_t)ANSWER_WAIT_MS * 1000) {
            (void)b->ops->poll(b->self);
            xiaotai_delay_ms(10);
        }
        printf("live call-out %u answered: subscribe 0x%x, answer command %s in %u ms\n", round, (unsigned)sub,
               ai->answered ? "came" : "did not come", (unsigned)((xiaotai_time_us() - asking) / 1000));
        ai->accepted_us = xiaotai_time_us();
        return !ai->ended;
    }
    if (ai->kind == LIVE_KIND_ROOM) {
        char text[384];
        const int n = snprintf(text, sizeof text,
                               "{\"jsonrpc\":\"2.0\",\"method\":\"join_room\",\"id\":%u,\"params\":{\"room_id\":\"%s\","
                               "\"device_id\":\"%s\",\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,"
                               "\"channels\":1},\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,"
                               "\"channels\":1}}}",
                               round, ai->room_id, in->device_id);
        xiaotai_err_t err = b->ops->command(b->self, ai->conn, ROOM_COMMAND, (const uint8_t *)text, (size_t)n, &detail);
        while (err == XIAOTAI_OK && !ai->joined && !ai->ended &&
               xiaotai_time_us() - asking < (int64_t)JOIN_TIMEOUT_MS * 1000) {
            (void)b->ops->poll(b->self);
            xiaotai_delay_ms(10);
        }
        const xiaotai_err_t mic = ai->joined ? room_mic(ai, b, false) : XIAOTAI_ERR_INVALID_STATE;
        atomic_store(&s_ptt, false);
        atomic_store(&s_ptt_sent, false);
        const xiaotai_err_t joined = ai->joined ? presence(ai, round, in, "joined") : XIAOTAI_ERR_INVALID_STATE;
        ai->kept_us = xiaotai_time_us();
        printf("live room %u join: subscribe 0x%x, join_room 0x%x %s in %u ms, mic off 0x%x, presence 0x%x\n", round,
               (unsigned)sub, (unsigned)err, ai->joined ? "answered" : "not answered",
               (unsigned)((xiaotai_time_us() - asking) / 1000), (unsigned)mic, (unsigned)joined);
        ai->accepted_us = xiaotai_time_us();
        return ai->joined;
    }
    /* The AI. */
    snprintf(ai->request_id, sizeof ai->request_id, "%08" PRIx32 "%08" PRIx32, xiaotai_random(), xiaotai_random());
    char request[XIAOTAI_AI_WIRE_REQUEST_MAX];
    size_t length = 0;
    xiaotai_err_t err = xiaotai_ai_wire_start(request, sizeof request, ai->request_id, in->device_id, role, &length);
    if (err == XIAOTAI_OK)
        err = b->ops->command(b->self, ai->conn, XIAOTAI_AI_WIRE_COMMAND, (const uint8_t *)request, length, &detail);
    while (err == XIAOTAI_OK && ai->handshake == XIAOTAI_AI_WIRE_INVALID && !ai->ended &&
           xiaotai_time_us() - asking < (int64_t)HANDSHAKE_TIMEOUT_MS * 1000) {
        (void)b->ops->poll(b->self);
        xiaotai_delay_ms(10);
    }
    ai->accepted_us = xiaotai_time_us();
    printf("live ai %u session: subscribe 0x%x, start_session 0x%x, reply %s in %u ms\n", round, (unsigned)sub,
           (unsigned)err,
           ai->handshake == XIAOTAI_AI_WIRE_ACCEPTED      ? "accepted (G.711 both ways)"
           : ai->handshake == XIAOTAI_AI_WIRE_REFUSED     ? "refused"
           : ai->handshake == XIAOTAI_AI_WIRE_UNSUPPORTED ? "unsupported"
                                                          : "none",
           (unsigned)((ai->accepted_us - asking) / 1000));
    return ai->handshake == XIAOTAI_AI_WIRE_ACCEPTED;
}

/* An HTTP heartbeat can take hundreds of milliseconds. Keep it off the
 * 20 ms capture loop. The session worker waits for it before reusing the
 * shared HTTP response buffer for the leave request. */
static void room_heartbeat(void *arg)
{
    (void)presence(arg, atomic_load(&s_rounds), &s_in, "joined");
    atomic_store(&s_room_heartbeat, false);
    xiaotai_task_exit();
}

static void room_keep(live_ai_t *ai, unsigned round, const xiaotai_rtc_backend_t *b)
{
    const bool ptt = atomic_load(&s_ptt);
    if (ptt != atomic_load(&s_ptt_sent)) {
        const xiaotai_err_t err = room_mic(ai, b, ptt);
        if (err == XIAOTAI_OK) {
            atomic_store(&s_ptt_sent, ptt);
            if (ptt) ai->ptt_used = true;
        } else {
            atomic_store(&s_ptt, false);
            atomic_store(&s_stop, true);
            ++ai->send_failed;
        }
        printf("live room %u talk %s: 0x%x (frames up so far %u, down %u)\n", round, ptt ? "on" : "off",
               (unsigned)err, ai->frames_up, ai->frames_down);
    }
    if (!atomic_load(&s_room_heartbeat) && xiaotai_time_us() - ai->kept_us >= ai->heartbeat_s * 1000000) {
        ai->kept_us = xiaotai_time_us();
        const xiaotai_task_config_t cfg = {.name = "room_keep", .entry = room_heartbeat, .arg = ai,
            .stack_bytes = 20480, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4, .core = XIAOTAI_CORE_ANY};
        xiaotai_task_t task;
        atomic_store(&s_room_heartbeat, true);
        if (xiaotai_task_create(&cfg, &task) != XIAOTAI_OK) {
            atomic_store(&s_room_heartbeat, false);
            ++ai->presence_failed;
        }
    }
}

/* Step 5's words of each kind, before the connection goes. */
static xiaotai_err_t close_session(live_ai_t *ai, unsigned round, const live_ai_input_t *in,
                                   const xiaotai_rtc_backend_t *b, bool connected)
{
    int detail = 0;
    xiaotai_json_token_t tokens[SESSION_TOKENS];
    xiaotai_json_doc_t doc;
    char body[256];
    switch (ai->kind) {
    case LIVE_KIND_AI: {
        if (!connected) return XIAOTAI_OK;
        /* The agent can finish the conversation itself. Don't send another
         * end request on a link the peer has already released. */
        if (ai->remote_end || (ai->ended && ai->end_reason == XIAOTAI_RTC_END_REMOTE)) {
            printf("live ai %u: peer ended session (command %d, reason %d)\n", round,
                   ai->remote_end, (int)ai->end_reason);
            return XIAOTAI_OK;
        }
        static const char END[] = XIAOTAI_AI_WIRE_END_SESSION;
        return b->ops->command(b->self, ai->conn, XIAOTAI_AI_WIRE_COMMAND, (const uint8_t *)END, sizeof END - 1U,
                               &detail);
    }
    case LIVE_KIND_ROOM: {
        if (connected && ai->joined) (void)room_mic(ai, b, false);
        while (atomic_load(&s_room_heartbeat)) {
            (void)b->ops->poll(b->self);
            xiaotai_delay_ms(20);
        }
        const xiaotai_err_t left = ai->joined ? presence(ai, round, in, "left") : XIAOTAI_OK;
        snprintf(body, sizeof body, "{\"room_id\":\"%s\",\"assignment_version\":%" PRId64 "}", ai->room_id,
                 ai->assignment_version);
        const xiaotai_err_t gone = service(in, "/v1/call/group/device/leave", body, &doc, tokens, "leave", round,
                                           ai->kind);
        return left != XIAOTAI_OK ? left : gone;
    }
    default: {
        /* The peer first, on the connection (it ends as hung up by the other
         * side), then the service; the connection stays until both are told. */
        if (connected && ai->remote_end) {
            printf("live %s %u: received peer end\n", kind_name(ai->kind), round);
            return XIAOTAI_OK;
        }
        xiaotai_err_t told = XIAOTAI_OK, sent = XIAOTAI_FAIL;
        if (connected) {
            static const char END[] = "{}";
            sent = b->ops->command(b->self, ai->conn, CALL_COMMAND_END, (const uint8_t *)END, sizeof END - 1U,
                                   &detail);
            printf("live %s %u end command: 0x%x\n", kind_name(ai->kind), round, (unsigned)sent);
            for (unsigned i = 0; i < 20U; ++i) {
                (void)b->ops->poll(b->self);
                xiaotai_delay_ms(25);
            }
        }
        const bool cancel = ai->kind == LIVE_KIND_CALL_OUT && !connected;
        if (ai->room_id[0]) {
            if (cancel) snprintf(body, sizeof body, "{\"room_id\":\"%s\"}", ai->room_id);
            else snprintf(body, sizeof body, "{\"room_id\":\"%s\",\"reason\":\"hangup\"}", ai->room_id);
            const char *path = cancel ? "/v1/call/cancel" : "/v1/call/hangup";
            told = service(in, path, body, &doc, tokens, cancel ? "cancel" : "hangup", round, ai->kind);
            if (told != XIAOTAI_OK) {
                xiaotai_delay_ms(300);
                told = service(in, path, body, &doc, tokens, cancel ? "cancel again" : "hangup again", round,
                               ai->kind);
            }
        }
        if (told != XIAOTAI_OK && sent == XIAOTAI_OK) {
            /* The peer ended the call on our word already: the service has no
             * room left to hang up. */
            printf("live %s %u hangup: the peer ended it first\n", kind_name(ai->kind), round);
            told = XIAOTAI_OK;
        }
        for (unsigned i = 0; connected && i < 40U; ++i) {
            (void)b->ops->poll(b->self);
            xiaotai_delay_ms(25);
        }
        return told;
    }
    }
}

static unsigned one_round(unsigned round, const live_ai_input_t *in)
{
    live_ai_t *ai = s_ai;
    int16_t *fifo = ai->fifo;
    memset(ai, 0, sizeof *ai);
    ai->fifo = fifo;
    (void)xiaotai_signal_init(&ai->playback_done);
    xiaotai_media_bridge_init(&ai->up);
    xiaotai_media_bridge_init(&ai->down);
    unsigned failures = 0;
    const size_t all_before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    const size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    /* The largest internal block along the session: the encoder's reference
     * rows need one piece (about 92 KB at 1280 wide). */
    size_t largest[5] = {heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)};

    /* 1. Credentials: the AI token, the room's connect token, the caller's
     * token, or a call placed. */
    ai->kind = s_next_kind;
    ai->video = s_next_video;
    snprintf(ai->room_id, sizeof ai->room_id, "%s", s_next_room);
    snprintf(ai->peer, sizeof ai->peer, "%s", s_next_peer);
    xiaotai_api_ai_t *credentials = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *credentials);
    if (!credentials) {
        atomic_store(&s_no_memory, true);
        return 1;
    }
    xiaotai_err_t err = prepare(ai, round, in, credentials);
    if (err != XIAOTAI_OK || ai->kind == LIVE_KIND_CALL_REJECT) {
        if (err == XIAOTAI_ERR_NO_MEM) atomic_store(&s_no_memory, true);
        xiaotai_identity_wipe(credentials, sizeof *credentials);
        xiaotai_mem_free(credentials);
        return err == XIAOTAI_OK ? 0U : 1U;
    }

    /* A video call opens the camera and the encoder before TiRTC: the
     * encoder wants large internal blocks that TiRTC's buffers would split. */
    static video_up_t video;
    memset(&video, 0, sizeof video);
    video.started = XIAOTAI_ERR_NOT_SUPPORTED;
    if (ai->video && (ai->kind == LIVE_KIND_CALL_OUT || ai->kind == LIVE_KIND_VIEW) && esp_app_board() &&
        esp_app_board()->video_start)
        video.started = esp_app_board()->video_start();
    if (ai->kind == LIVE_KIND_VIEW && ai->video) {
        /* Verify the first key frame locally even if no viewer arrives. The
         * sender requests a fresh key frame when the viewer connects. */
        const xiaotai_esp_app_board_t *board = esp_app_board();
        err = video.started;
        if (err == XIAOTAI_OK) {
            xiaotai_esp_app_video_frame_t first = {0};
            err = board->video_next(true, &first);
            if (err == XIAOTAI_OK) {
                if (!first.key || !first.size) err = XIAOTAI_FAIL;
                board->video_done();
            }
            printf("live view %u local key frame: 0x%x, %u bytes\n", round, (unsigned)err, (unsigned)first.size);
            if (err != XIAOTAI_OK) board->video_stop();
        }
        if (err != XIAOTAI_OK) {
            if (err == XIAOTAI_ERR_NO_MEM) atomic_store(&s_no_memory, true);
            xiaotai_identity_wipe(credentials, sizeof *credentials);
            xiaotai_mem_free(credentials);
            return 1;
        }
    }
    largest[1] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    /* 2. TiRTC and the peer: the agent or the room by WHIP, the caller over
     * P2P, or the callee's connection to this device. */
    const xiaotai_rtc_tirtc_config_t backend_config = {.accept_inbound = ai->kind == LIVE_KIND_CALL_OUT ||
                                                                   ai->kind == LIVE_KIND_VIEW};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&backend_config);
    const xiaotai_rtc_upcalls_t up = {.ctx = ai, .on_system = up_system, .on_connected = up_connected,
                                      .on_ended = up_ended, .on_closed = up_closed, .on_frame = up_frame,
                                      .on_command = up_command, .on_inbound = up_inbound,
                                      .on_key_request = up_key_request};
    const xiaotai_rtc_start_t options = {.device_id = in->device_id, .device_secret = in->device_secret,
                                         .endpoint = in->tirtc_endpoint, .links = 1, .client_id = in->client_id};
    int detail = 0;
    const int64_t began = xiaotai_time_us();
    const xiaotai_err_t start_err = b.ops->start(b.self, &options, &up, &detail);
    err = start_err;
    const bool started = err == XIAOTAI_OK && wait_for(&b, &ai->started, START_TIMEOUT_MS);
    largest[2] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    printf("live %s %u tirtc start: 0x%x (detail %d), started %d in %u ms, endpoint %s\n", kind_name(ai->kind), round,
           (unsigned)err, detail, started ? 1 : 0, (unsigned)((xiaotai_time_us() - began) / 1000),
           in->tirtc_endpoint && in->tirtc_endpoint[0] ? "from the service list" : "built in");
    bool connected = false;
    if (started) {
        const int64_t connecting = xiaotai_time_us();
        if (ai->kind == LIVE_KIND_CALL_OUT || ai->kind == LIVE_KIND_VIEW) {
            /* The callee connects to this device once it answers; a viewer
             * whenever it opens the view. */
            err = XIAOTAI_OK;
            const uint32_t wait_ms = ai->kind == LIVE_KIND_VIEW ? VIEW_WAIT_MS : RING_TIMEOUT_MS;
            while (!ai->connected_seen && !atomic_load(&s_stop) && !ai->remote_end &&
                   xiaotai_time_us() - connecting < (int64_t)wait_ms * 1000) {
                (void)b.ops->poll(b.self);
                xiaotai_delay_ms(20);
            }
            connected = ai->connected_seen && ai->conn;
        } else {
            err = ai->kind == LIVE_KIND_CALL_IN
                      ? b.ops->connect(b.self, credentials->peer, credentials->token, round, &detail)
                      : b.ops->connect_service(b.self, credentials->peer, credentials->token, round, &detail);
            connected = err == XIAOTAI_OK && wait_for(&b, &ai->connected_seen, CONNECT_TIMEOUT_MS) && ai->conn;
        }
        printf("live %s %u connect (%s): 0x%x (detail %d), connected %d in %u ms, reason %d detail %d\n",
               kind_name(ai->kind), round,
               ai->kind == LIVE_KIND_CALL_IN    ? "p2p to the caller"
               : ai->kind == LIVE_KIND_CALL_OUT ? "the callee to this device"
               : ai->kind == LIVE_KIND_VIEW     ? "a viewer to this device"
                                                : "whip",
               (unsigned)err, detail, connected ? 1 : 0, (unsigned)((xiaotai_time_us() - connecting) / 1000),
               (int)ai->connect_reason, ai->connect_detail);
    }
    if (!connected && (err == XIAOTAI_ERR_NO_MEM ||
                       xiaotai_rtc_tirtc_err(ai->connect_detail) == XIAOTAI_ERR_NO_MEM)) {
        atomic_store(&s_no_memory, true);
        printf("live %s %u: insufficient memory to connect\n", kind_name(ai->kind), round);
    }
    char role[sizeof credentials->role];
    memcpy(role, credentials->role, sizeof role);
    xiaotai_identity_wipe(credentials, sizeof *credentials);
    xiaotai_mem_free(credentials);

    /* 3. The session on the connection. */
    bool accepted = false;
    if (connected) accepted = open_session(ai, round, in, &b, role);

    /* 4. The conversation. */
    const xiaotai_audio_input_t *mic = xiaotai_hal_audio_input(0);
    const xiaotai_audio_output_t *speaker = xiaotai_hal_audio_output(0);
    unsigned read_errors = 0, overruns = 0;
    double up_energy = 0;
    echo_t echo = {0};
    uint64_t up_samples = 0;
    xiaotai_err_t listened = XIAOTAI_FAIL;
    xiaotai_err_t amp_result = XIAOTAI_ERR_NOT_SUPPORTED;
    if (accepted && mic && speaker) {
        listened = ai->kind == LIVE_KIND_AI ? chat(0, NULL) : XIAOTAI_OK;
        const unsigned channels = mic->desc.channels;
        unsigned slot = 0;
        for (unsigned c = 0; c < channels && c < XIAOTAI_AUDIO_CHANNELS_MAX; ++c)
            if (mic->desc.roles[c] == XIAOTAI_CHANNEL_MIC) {
                slot = c;
                break;
            }
        unsigned ref_slot = channels;
        for (unsigned c = 0; c < channels && c < XIAOTAI_AUDIO_CHANNELS_MAX; ++c)
            if (mic->desc.roles[c] == XIAOTAI_CHANNEL_REFERENCE) {
                ref_slot = c;
                break;
            }
        const xiaotai_echo_canceller_config_t aec_config = {.rate_hz = 16000, .filter_length = 4,
                                                            .high_performance = true, .suppression = 1};
        const xiaotai_err_t aec_made =
            ref_slot < channels ? xiaotai_echo_canceller_create(&aec_config, &echo.aec) : XIAOTAI_ERR_NOT_FOUND;
        echo.chunk = echo.aec ? xiaotai_echo_canceller_chunk(echo.aec) : 0U;
        const size_t chunk = echo.chunk ? echo.chunk : READ_FRAMES;
        echo.mic = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, chunk * sizeof(int16_t));
        echo.ref = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, chunk * sizeof(int16_t));
        echo.out = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, chunk * sizeof(int16_t));
        /* What waits to go up: less than a frame, plus what one read may complete. */
        echo.ready = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, 2U * (chunk + READ_FRAMES) * sizeof(int16_t));
        printf("live %s %u echo: canceller 0x%x (%s), chunk %u, reference channel %s\n", kind_name(ai->kind), round, (unsigned)aec_made,
               aec_config.high_performance ? "high performance" : "low cost",
               (unsigned)echo.chunk, ref_slot < channels ? "present" : "absent");
        const size_t block_bytes = (size_t)READ_FRAMES * channels * sizeof(int16_t);
        int16_t *pcm = echo.mic && echo.ref && echo.out && echo.ready
                           ? xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 4, block_bytes)
                           : NULL;
        int16_t frame[XIAOTAI_MEDIA_BOARD_FRAME];
        uint8_t pcma[XIAOTAI_MEDIA_NET_FRAME];
        xiaotai_audio_stats_t first = {0}, last = {0};
        (void)xiaotai_media_bridge_open(&ai->up);
        (void)xiaotai_media_bridge_open(&ai->down);
        (void)speaker->set_volume(speaker->self, live_volume_now());
        atomic_store(&s_volume_dirty, false);
        const xiaotai_err_t mic_open = pcm ? mic->open(mic->self) : XIAOTAI_ERR_NO_MEM;
        const xiaotai_err_t spk_open = speaker->open(speaker->self);
        /* The amplifier is off until asked: without it nothing is heard. */
        const xiaotai_err_t amp = spk_open == XIAOTAI_OK && speaker->set_enabled
                                      ? speaker->set_enabled(speaker->self, true)
                                      : XIAOTAI_ERR_NOT_SUPPORTED;
        atomic_store(&ai->playing, true);
        /* A video call: the camera's H.264 goes up beside the voice. */
        bool video_running = false;
        if (video.started == XIAOTAI_OK) {
            video.b = &b;
            video.conn = ai->conn;
            atomic_store(&video.run, true);
            atomic_store(&s_force_key, false);
            (void)xiaotai_signal_init(&video.done);
            xiaotai_task_t video_task_id;
            const xiaotai_task_config_t vconfig = {.name = "live_video", .entry = video_task, .arg = &video,
                                                   .stack_bytes = 6144, .stack = XIAOTAI_MEM_INTERNAL,
                                                   .priority = 5, .core = XIAOTAI_CORE_ANY};
            video_running = xiaotai_task_create(&vconfig, &video_task_id) == XIAOTAI_OK;
        }
        xiaotai_task_t task;
        const xiaotai_task_config_t config = {.name = "live_ai_play", .entry = playback, .arg = ai,
                                              .stack_bytes = 4096, .stack = XIAOTAI_MEM_INTERNAL, .priority = 6,
                                              .core = XIAOTAI_CORE_ANY};
        const xiaotai_err_t spawned = xiaotai_task_create(&config, &task);
        mic->stats(mic->self, &first);
        const int64_t talking = xiaotai_time_us();
        uint32_t timestamp = 0;
        atomic_store(&s_state, LIVE_AI_TALKING);
        while (mic_open == XIAOTAI_OK && spawned == XIAOTAI_OK && !ai->ended && !ai->remote_end &&
               !atomic_load(&s_stop) &&
               xiaotai_time_us() - talking <
                   (int64_t)(ai->kind == LIVE_KIND_VIEW ? VIEW_MAX_MS : LIVE_AI_MAX_MS) * 1000) {
            /* A volume or mute change from the settings page, applied by the
             * task that owns the speaker. */
            if (atomic_exchange(&s_volume_dirty, false)) (void)speaker->set_volume(speaker->self, live_volume_now());
            size_t size = 0;
            if (mic->read(mic->self, pcm, block_bytes, &size) != XIAOTAI_OK || size != block_bytes) {
                ++read_errors;
                continue;
            }
            /* Without a canceller (or a reference) the microphone goes up as it is. */
            size_t frames = 0;
            if (echo.aec && ref_slot < channels) {
                for (unsigned i = 0; i < READ_FRAMES; ++i) {
                    echo.mic[echo.fill] = pcm[i * channels + slot];
                    echo.ref[echo.fill] = pcm[i * channels + ref_slot];
                    if (++echo.fill < echo.chunk) continue;
                    echo.fill = 0;
                    (void)xiaotai_echo_canceller_process(echo.aec, echo.mic, echo.ref, echo.out);
                    double e_ref = 0, e_mic = 0, e_out = 0;
                    for (size_t k = 0; k < echo.chunk; ++k) {
                        e_ref += (double)echo.ref[k] * echo.ref[k];
                        e_mic += (double)echo.mic[k] * echo.mic[k];
                        e_out += (double)echo.out[k] * echo.out[k];
                    }
                    ++echo.blocks;
                    echo.all_mic += e_mic;
                    echo.all_ref += e_ref;
                    echo.all_out += e_out;
                    if (e_ref >= (double)ECHO_LEVEL * ECHO_LEVEL * (double)echo.chunk) {
                        ++echo.echo_blocks;
                        echo.echo_mic += e_mic;
                        echo.echo_out += e_out;
                        echo.echo_ref += e_ref;
                        if (echo.echo_blocks > SETTLE_BLOCKS) {
                            ++echo.settled_blocks;
                            echo.settled_mic += e_mic;
                            echo.settled_out += e_out;
                        }
                    }
                    memcpy(echo.ready + echo.clean, echo.out, echo.chunk * sizeof(int16_t));
                    echo.clean += echo.chunk;
                }
            } else {
                for (unsigned i = 0; i < READ_FRAMES; ++i) echo.ready[i] = pcm[i * channels + slot];
                echo.clean = READ_FRAMES;
            }
            while (echo.clean - frames >= XIAOTAI_MEDIA_BOARD_FRAME) {
                memcpy(frame, echo.ready + frames, sizeof frame);
                frames += XIAOTAI_MEDIA_BOARD_FRAME;
                for (unsigned i = 0; i < XIAOTAI_MEDIA_BOARD_FRAME; ++i) up_energy += (double)frame[i] * frame[i];
                up_samples += XIAOTAI_MEDIA_BOARD_FRAME;
                size_t out = 0;
                if (xiaotai_media_bridge_uplink(&ai->up, frame, XIAOTAI_MEDIA_BOARD_FRAME, pcma, sizeof pcma, &out) ==
                    XIAOTAI_OK) {
                    const xiaotai_rtc_frame_t f = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = stream_of(ai->kind),
                                                   .timestamp_ms = timestamp};
                    /* A room hears this device only while it holds the talk button. */
                    if (ai->kind != LIVE_KIND_ROOM || (atomic_load(&s_ptt) && atomic_load(&s_ptt_sent))) {
                        const xiaotai_err_t sent = b.ops->send(b.self, ai->conn, &f, pcma, out, &detail);
                        if (sent == XIAOTAI_OK) {
                            ++ai->frames_up;
                            if (ai->kind == LIVE_KIND_ROOM) atomic_store(&s_room_up, ai->frames_up);
                        }
                        else if (sent == XIAOTAI_ERR_BUSY) ++ai->send_busy;
                        else ++ai->send_failed;
                    }
                }
                timestamp += XIAOTAI_MEDIA_FRAME_MS;
            }
            if (frames) {
                memmove(echo.ready, echo.ready + frames, (echo.clean - frames) * sizeof(int16_t));
                echo.clean -= frames;
            }
            if (ai->kind == LIVE_KIND_ROOM) room_keep(ai, round, &b);
            if (atomic_exchange(&s_submit, false) && ai->kind == LIVE_KIND_AI) {
                static const char SUBMIT[] = XIAOTAI_AI_WIRE_SUBMIT;
                const xiaotai_err_t sent = b.ops->command(b.self, ai->conn, XIAOTAI_AI_WIRE_COMMAND,
                                                          (const uint8_t *)SUBMIT, sizeof SUBMIT - 1U, &detail);
                atomic_fetch_add(&s_submitted, 1U);
                printf("live ai %u submit_speech: 0x%x\n", round, (unsigned)sent);
            }
            (void)b.ops->poll(b.self);
        }
        atomic_store(&s_state, LIVE_AI_ENDING);
        mic->stats(mic->self, &last);
        overruns = (unsigned)(last.overruns - first.overruns);
        /* Let what already came play out, then stop playing. */
        const int64_t draining = xiaotai_time_us();
        const unsigned drain_to = atomic_load(&ai->head);
        while ((ai->kind == LIVE_KIND_AI || atomic_load(&ai->tail) < drain_to) &&
               atomic_load(&ai->head) - atomic_load(&ai->tail) >= READ_FRAMES &&
               xiaotai_time_us() - draining < 3000000) {
            (void)b.ops->poll(b.self);
            xiaotai_delay_ms(20);
        }
        atomic_store(&ai->playing, false);
        if (video_running) {
            atomic_store(&video.run, false);
            (void)xiaotai_signal_take(&video.done, 5000);
            const double seconds = video.last_us > video.first_us ? (double)(video.last_us - video.first_us) / 1e6 : 0;
            printf("live %s %u video: start 0x%x, %u H.264 frames (%u key, %u forced by the peer), %" PRIu64
                   " bytes, largest %" PRIu32 ", %.1f fps over %.1f s, busy %u, failed %u, empty waits %u; "
                   "internal free %u\n",
                   kind_name(ai->kind), round, (unsigned)video.started, video.frames, video.keys, video.forced,
                   video.bytes, video.largest, seconds > 0 ? (video.frames - 1U) / seconds : 0.0, seconds, video.busy,
                   video.failed, video.none, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            ai->video_frames = video.frames;
        }
        if (spawned == XIAOTAI_OK) (void)xiaotai_signal_take(&ai->playback_done, 2000);
        if (mic_open == XIAOTAI_OK) (void)mic->close(mic->self);
        amp_result = amp;
        if (amp == XIAOTAI_OK) (void)speaker->set_enabled(speaker->self, false);
        if (spk_open == XIAOTAI_OK) (void)speaker->close(speaker->self);
        xiaotai_mem_free(pcm);
        xiaotai_echo_canceller_destroy(echo.aec);
        xiaotai_mem_free(echo.mic);
        xiaotai_mem_free(echo.ref);
        xiaotai_mem_free(echo.out);
        xiaotai_mem_free(echo.ready);
        const uint64_t all_n = (uint64_t)echo.blocks * echo.chunk, echo_n = (uint64_t)echo.echo_blocks * echo.chunk;
        printf("live %s %u echo: %u blocks cancelled; all blocks: mic %u reference %u out %u; %u with the speaker "
               "playing (reference RMS >= %d): mic %u reference %u out %u, %.1f dB removed\n",
               kind_name(ai->kind), round, echo.blocks, rms(echo.all_mic, all_n), rms(echo.all_ref, all_n), rms(echo.all_out, all_n),
               echo.echo_blocks, ECHO_LEVEL, rms(echo.echo_mic, echo_n), rms(echo.echo_ref, echo_n),
               rms(echo.echo_out, echo_n),
               echo.echo_out > 0 && echo.echo_mic > 0 ? 10.0 * log10(echo.echo_mic / echo.echo_out) : 0.0);
        printf("live %s %u echo settled: %u blocks after the first %u: mic %u, out %u, %.1f dB removed\n", kind_name(ai->kind), round,
               echo.settled_blocks, SETTLE_BLOCKS,
               rms(echo.settled_mic, (uint64_t)echo.settled_blocks * echo.chunk),
               rms(echo.settled_out, (uint64_t)echo.settled_blocks * echo.chunk),
               echo.settled_out > 0 && echo.settled_mic > 0 ? 10.0 * log10(echo.settled_mic / echo.settled_out)
                                                            : 0.0);
        (void)xiaotai_media_bridge_close(&ai->up);
        (void)xiaotai_media_bridge_close(&ai->down);
        printf("live %s %u speaker: amplifier 0x%x, volume %u%%\n", kind_name(ai->kind), round, (unsigned)amp,
               live_volume_now());
        printf("live %s %u audio: listen 0x%x, %u s, up %u frames (busy %u, failed %u, rms %u, read errors %u, "
               "overruns %u), down %u frames (refused %u, rms %u), played %u blocks, silent %u, write errors %u, "
               "fifo overflow %u\n",
               kind_name(ai->kind), round, (unsigned)listened, (unsigned)((xiaotai_time_us() - talking) / 1000000), ai->frames_up,
               ai->send_busy, ai->send_failed, rms(up_energy, up_samples), read_errors, overruns, ai->frames_down,
               ai->down_refused, rms(ai->down_energy, ai->down_samples), atomic_load(&ai->played_blocks),
               atomic_load(&ai->silent_blocks), atomic_load(&ai->write_errors), atomic_load(&ai->fifo_overflow));
        printf("live %s %u timing: first AI audio %d ms after the session, arrivals late (> %u ms) %u, largest gap "
               "%" PRIu32 " ms within a stream; playback gaps (< %u ms dry inside speech) %u\n",
               kind_name(ai->kind), round, ai->first_down_us ? (int)((ai->first_down_us - ai->accepted_us) / 1000) : -1, LATE_MS, ai->late,
               ai->max_gap_ms, GAP_MS, atomic_load(&ai->gaps));
        xiaotai_ai_chat_status_t chat_status;
        xiaotai_ai_chat_status(&chat_status);
        printf("live %s %u words: %u commands, captions ai %u (final %u) user %u, rounds %u/%u, interrupts %u, "
               "other %u, cut %u; subtitles on screen %u refused %u; chat %s\n",
               kind_name(ai->kind), round, ai->commands, ai->captions_ai, ai->finals_ai, ai->captions_user, ai->rounds_start,
               ai->rounds_end, ai->interrupts, ai->other, ai->truncated, ai->subtitles_shown, ai->subtitles_refused,
               xiaotai_ai_chat_state_name(chat_status.state));
    }

    if (video.started == XIAOTAI_OK) esp_app_board()->video_stop();
    else if (ai->video) printf("live %s %u video: camera or encoder 0x%x\n", kind_name(ai->kind), round,
                               (unsigned)video.started);
    largest[3] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    /* 5. The end. */
    xiaotai_err_t ended = XIAOTAI_OK, released = XIAOTAI_OK, stopped = XIAOTAI_OK;
    ended = close_session(ai, round, in, &b, connected);
    if (connected) {
        /* Let the peer read the last words before the connection goes. */
        for (unsigned i = 0; i < 40U; ++i) {
            (void)b.ops->poll(b.self);
            xiaotai_delay_ms(25);
        }
        (void)b.ops->poll(b.self);
        if (!ai->closed) {
            released = b.ops->disconnect(b.self, ai->conn, &detail);
            (void)wait_for(&b, &ai->closed, STOP_TIMEOUT_MS);
        }
        printf("live %s %u: connection closed %d\n", kind_name(ai->kind), round, ai->closed);
    }
    if (started) {
        stopped = b.ops->stop(b.self, &detail);
        (void)wait_for(&b, &ai->stopped, STOP_TIMEOUT_MS);
    }
    if (start_err == XIAOTAI_OK) {
        /* A stop event can arrive before the SDK worker has returned. Keep
         * the backend and its callback context alive during the settle time. */
        printf("live %s %u: stopped %d before release\n", kind_name(ai->kind), round, ai->stopped);
        xiaotai_delay_ms(500);
        b.ops->uninit(b.self);
    }
    if (ai->kind == LIVE_KIND_AI) (void)chat(3, NULL);
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    largest[4] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    printf("live %s %u internal largest block: start %u, camera+encoder %u, tirtc up %u, video off %u, end %u\n",
           kind_name(ai->kind), round, (unsigned)largest[0], (unsigned)largest[1], (unsigned)largest[2],
           (unsigned)largest[3], (unsigned)largest[4]);
    const long all_delta = (long)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (long)all_before;
    const long internal_delta = (long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) - (long)internal_before;
    printf("live %s %u end: closing 0x%x, disconnect 0x%x, closed %d, stop 0x%x, stopped %d; tirtc audio sent %"
           PRIu32 " received %" PRIu32 " rejected %" PRIu32 ", dropped %" PRIu32 ", commands in %" PRIu32
           " dropped %" PRIu32 " out %" PRIu32 ", jitter %d; heap %+ld bytes (internal %+ld)\n",
           kind_name(ai->kind), round, (unsigned)ended, (unsigned)released, ai->closed ? 1 : 0, (unsigned)stopped,
           ai->stopped ? 1 : 0,
           st.audio_sent, st.audio_received, st.audio_rejected, st.dropped, st.commands_received, st.commands_dropped,
           st.commands_sent, (int)st.jitter, all_delta, internal_delta);
    if (ai->kind == LIVE_KIND_AI) {
        if (!accepted || listened != XIAOTAI_OK || !ai->frames_up || !ai->frames_down || !ai->finals_ai) ++failures;
        if (ai->subtitles_shown == 0) ++failures;
    } else if (ai->kind == LIVE_KIND_ROOM) {
        if (!accepted || (ai->ptt_used && !ai->frames_up) || ai->send_failed || ai->presence_failed) ++failures;
    } else if ((ai->kind == LIVE_KIND_CALL_OUT && !connected && atomic_load(&s_stop)) ||
               (ai->kind == LIVE_KIND_VIEW && !connected)) {
        /* Cancelled before an answer, or a view nobody opened: the clean
         * close is what counts. */
        if (!started || ended != XIAOTAI_OK) ++failures;
    } else if (ai->kind == LIVE_KIND_VIEW) {
        /* A viewer may stay silent: only what goes up counts. */
        if (!accepted || !ai->frames_up) ++failures;
        if (ai->video && accepted && !ai->video_frames) ++failures;
    } else {
        if (!accepted || !ai->frames_up || !ai->frames_down) ++failures;
        if (ai->video && accepted && !ai->video_frames) ++failures;
    }
    if (read_errors || atomic_load(&ai->write_errors)) ++failures;
    if (accepted && amp_result != XIAOTAI_OK) ++failures;
    if (ended != XIAOTAI_OK || released != XIAOTAI_OK || stopped != XIAOTAI_OK || !ai->stopped) ++failures;
    return failures;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        (void)xiaotai_signal_take(&s_request, 1000);
        if (atomic_load(&s_pending) != 1) continue;
        atomic_store(&s_submit, false);
        atomic_store(&s_state, LIVE_AI_CONNECTING);
        atomic_store(&s_no_memory, false);
        atomic_store(&s_pending, 0);
        const unsigned round = atomic_fetch_add(&s_rounds, 1U) + 1U;
        s_ai->fifo = s_fifo;
        const unsigned f = one_round(round, &s_in);
        if (s_next_kind == LIVE_KIND_ROOM) {
            xiaotai_identity_wipe(s_invite, sizeof s_invite);
            (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
            memset(s_ring.room_code, 0, sizeof s_ring.room_code);
            xiaotai_identity_wipe(s_ring.room_password, sizeof s_ring.room_password);
            xiaotai_mutex_unlock(&s_ring.lock);
        }
        atomic_store(&s_round_failures, f);
        printf("live %s round %u: %u failures\n", kind_name(s_next_kind), round, f);
        atomic_store(&s_state, LIVE_AI_IDLE);
    }
}

xiaotai_err_t live_ai_serve(const live_ai_input_t *in)
{
    if (atomic_load(&s_state) != LIVE_AI_OFF) return XIAOTAI_ERR_INVALID_STATE;
    if (!in || !in->ai_base) {
        printf("live ai: no AI service in the list\n");
        return XIAOTAI_ERR_NOT_FOUND;
    }
    s_in = *in;
    if (xiaotai_signal_init(&s_owner_done) != XIAOTAI_OK || xiaotai_signal_init(&s_request) != XIAOTAI_OK)
        return XIAOTAI_ERR_NO_MEM;
    s_ai = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *s_ai);
    s_fifo = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, FIFO_SAMPLES * sizeof(int16_t));
    xiaotai_task_t task;
    if (xiaotai_mutex_init(&s_ring.lock) != XIAOTAI_OK) return XIAOTAI_ERR_NO_MEM;
    s_ring.ready = true;
    const xiaotai_task_config_t config = {.name = "live_ai", .entry = worker, .stack_bytes = 20480,
                                          .stack = XIAOTAI_MEM_INTERNAL, .priority = 5, .core = XIAOTAI_CORE_ANY};
    if (!s_ai || !s_fifo || xiaotai_task_create(&config, &task) != XIAOTAI_OK) {
        xiaotai_mem_free(s_ai);
        xiaotai_mem_free(s_fifo);
        s_ai = NULL;
        s_fifo = NULL;
        printf("live ai: no memory\n");
        return XIAOTAI_ERR_NO_MEM;
    }
    atomic_store(&s_state, LIVE_AI_IDLE);
    printf("live ai: ready on demand (AT+AI START / STOP, the main key, the screen's button)\n");
    return XIAOTAI_OK;
}

static bool running_now(void) { return atomic_load(&s_pending) || atomic_load(&s_state) != LIVE_AI_IDLE; }

/* Queues one session of kind for the worker. */
static xiaotai_err_t begin(live_kind_t kind, const char *room, const char *peer, bool video)
{
    if (atomic_load(&s_state) == LIVE_AI_OFF) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* Serialize touch and console writers. Publish the whole request before
     * pickup and keep the slot busy until the worker switches to CONNECTING. */
    (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
    if (running_now()) {
        xiaotai_mutex_unlock(&s_ring.lock);
        return XIAOTAI_ERR_BUSY;
    }
    s_next_video = video;
    atomic_store(&s_stop, false);
    atomic_store(&s_kind, kind);
    s_next_kind = kind;
    if (kind == LIVE_KIND_ROOM) {
        snprintf(s_invite, sizeof s_invite, "%s", room ? room : "");
        room = NULL;
        atomic_store(&s_room_up, 0);
        atomic_store(&s_room_down, 0);
        atomic_store(&s_room_signal, 0);
    }
    snprintf(s_next_room, sizeof s_next_room, "%s", room ? room : "");
    snprintf(s_next_peer, sizeof s_next_peer, "%s", peer ? peer : "");
    atomic_store(&s_pending, 1);
    xiaotai_mutex_unlock(&s_ring.lock);
    xiaotai_signal_give(&s_request);
    return XIAOTAI_OK;
}

xiaotai_err_t live_ai_request(live_ai_request_t request)
{
    const int state = atomic_load(&s_state);
    if (state == LIVE_AI_OFF) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool running = running_now();
    if (request == LIVE_AI_TOGGLE) request = running ? LIVE_AI_STOP : LIVE_AI_START;
    if (request == LIVE_AI_START) return begin(LIVE_KIND_AI, NULL, NULL, false);
    if (!running) return XIAOTAI_ERR_INVALID_STATE;
    if (request == LIVE_AI_SUBMIT) atomic_store(&s_submit, true);
    else atomic_store(&s_stop, true);
    return XIAOTAI_OK;
}

live_ai_state_t live_ai_state(unsigned *rounds, unsigned *last_failures)
{
    if (rounds) *rounds = atomic_load(&s_rounds);
    if (last_failures) *last_failures = atomic_load(&s_round_failures);
    if (atomic_load(&s_pending) && atomic_load(&s_state) == LIVE_AI_IDLE) return LIVE_AI_CONNECTING;
    return (live_ai_state_t)atomic_load(&s_state);
}

live_kind_t live_session_kind(void) { return (live_kind_t)atomic_load(&s_kind); }

xiaotai_err_t live_room_join(const char *invite)
{
    if (!invite || strlen(invite) != 11 || invite[6] != ',' ||
        strspn(invite, "0123456789") != 6 || strspn(invite + 7, "0123456789") != 4)
        return XIAOTAI_ERR_INVALID_ARG;
    return begin(LIVE_KIND_ROOM, invite, NULL, false);
}

xiaotai_err_t live_room_request(live_room_op_t op)
{
    if (atomic_load(&s_state) == LIVE_AI_OFF) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool in_room = running_now() && atomic_load(&s_kind) == LIVE_KIND_ROOM;
    switch (op) {
    case LIVE_ROOM_START: return begin(LIVE_KIND_ROOM, NULL, NULL, false);
    case LIVE_ROOM_TALK:
    case LIVE_ROOM_LISTEN:
        if (!in_room) return XIAOTAI_ERR_INVALID_STATE;
        atomic_store(&s_ptt, op == LIVE_ROOM_TALK);
        return XIAOTAI_OK;
    default:
        if (!in_room) return XIAOTAI_ERR_INVALID_STATE;
        atomic_store(&s_ptt, false);
        atomic_store(&s_stop, true);
        return XIAOTAI_OK;
    }
}

xiaotai_err_t live_call_request(live_call_op_t op, const char *peer)
{
    if (atomic_load(&s_state) == LIVE_AI_OFF || !s_ring.ready) return XIAOTAI_ERR_NOT_SUPPORTED;
    const live_kind_t kind = (live_kind_t)atomic_load(&s_kind);
    const bool in_call = running_now() && (kind == LIVE_KIND_CALL_IN || kind == LIVE_KIND_CALL_OUT);
    char room[sizeof s_ring.room], caller[sizeof s_ring.caller];
    bool ringing = false;
    (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
    ringing = s_ring.ringing;
    memcpy(room, s_ring.room, sizeof room);
    memcpy(caller, s_ring.caller, sizeof caller);
    if ((op == LIVE_CALL_ANSWER || op == LIVE_CALL_REJECT) && ringing) s_ring.ringing = false;
    xiaotai_mutex_unlock(&s_ring.lock);
    switch (op) {
    case LIVE_CALL_DIAL:
    case LIVE_CALL_VIDEO: {
        if (!peer || !peer[0]) return XIAOTAI_ERR_INVALID_ARG;
        const xiaotai_esp_app_board_t *board = esp_app_board();
        if (op == LIVE_CALL_VIDEO && (!board || !board->video_start)) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (running_now()) return XIAOTAI_ERR_BUSY;
        return begin(LIVE_KIND_CALL_OUT, NULL, peer, op == LIVE_CALL_VIDEO);
    }
    case LIVE_CALL_ANSWER:
        return ringing ? begin(LIVE_KIND_CALL_IN, room, caller, false) : XIAOTAI_ERR_INVALID_STATE;
    case LIVE_CALL_REJECT:
        return ringing ? begin(LIVE_KIND_CALL_REJECT, room, caller, false) : XIAOTAI_ERR_INVALID_STATE;
    default:
        if (!in_call) return XIAOTAI_ERR_INVALID_STATE;
        atomic_store(&s_stop, true);
        return XIAOTAI_OK;
    }
}

void live_call_signal(const char *type, const char *room, const char *caller)
{
    if (!s_ring.ready || !type || !room) return;
    (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
    if (!strcmp(type, "call_incoming") && caller && caller[0]) {
        s_ring.ringing = true;
        ++s_ring.rings;
        snprintf(s_ring.room, sizeof s_ring.room, "%s", room);
        snprintf(s_ring.caller, sizeof s_ring.caller, "%s", caller);
    } else if (!strcmp(room, s_ring.room) || !strcmp(room, s_next_room)) {
        /* The other side ended it: a ring that waits, or the call itself. */
        if (strcmp(type, "callee_answered")) {
            s_ring.ringing = false;
            ++s_ring.cancels;
            const live_kind_t kind = (live_kind_t)atomic_load(&s_kind);
            if (running_now() && (kind == LIVE_KIND_CALL_IN || kind == LIVE_KIND_CALL_OUT)) atomic_store(&s_stop, true);
        }
    }
    xiaotai_mutex_unlock(&s_ring.lock);
}

void live_session_info(live_session_info_t *out)
{
    *out = (live_session_info_t){.kind = (live_kind_t)atomic_load(&s_kind), .state = live_ai_state(NULL, NULL)};
    out->no_memory = out->state == LIVE_AI_IDLE && atomic_load(&s_no_memory);
    if (out->state == LIVE_AI_IDLE || out->state == LIVE_AI_OFF) return;
    snprintf(out->peer, sizeof out->peer, "%s", s_next_peer);
    out->video = s_next_video;
    out->talking_s = s_ai && s_ai->accepted_us && out->state == LIVE_AI_TALKING
                         ? (uint32_t)((xiaotai_time_us() - s_ai->accepted_us) / 1000000)
                         : 0U;
    out->ptt = atomic_load(&s_ptt);
}

xiaotai_err_t live_call_reject_now(void)
{
    char room[sizeof s_ring.room] = "";
    (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
    if (s_ring.ringing) {
        memcpy(room, s_ring.room, sizeof room);
        s_ring.ringing = false;
    }
    xiaotai_mutex_unlock(&s_ring.lock);
    if (!room[0]) return XIAOTAI_ERR_INVALID_STATE;
    /* Its own reply buffer: the session task may be using the shared one. */
    static char body[2048];
    const xiaotai_api_t api = {.transport = xiaotai_api_http_transport, .body = body, .capacity = sizeof body};
    char json[128];
    const int n = snprintf(json, sizeof json, "{\"room_id\":\"%s\",\"reason\":\"decline\"}", room);
    size_t size = 0;
    xiaotai_api_result_t r = {0};
    const xiaotai_err_t err = xiaotai_api_session(&api, s_in.call_base, "/v1/call/reject", s_in.bearer, json,
                                                  (size_t)n, &size, &r);
    printf("live call reject (while busy): 0x%x, HTTP %d\n", (unsigned)err, r.status);
    return err;
}

void live_call_status(live_call_status_t *out)
{
    *out = (live_call_status_t){0};
    if (!s_ring.ready) return;
    (void)xiaotai_mutex_lock(&s_ring.lock, XIAOTAI_WAIT_FOREVER);
    out->ringing = s_ring.ringing;
    out->rings = s_ring.rings;
    out->cancels = s_ring.cancels;
    memcpy(out->room_code, s_ring.room_code, sizeof out->room_code);
    memcpy(out->room_password, s_ring.room_password, sizeof out->room_password);
    out->room_up = atomic_load(&s_room_up);
    out->room_down = atomic_load(&s_room_down);
    out->room_signal = atomic_load(&s_room_signal);
    xiaotai_mutex_unlock(&s_ring.lock);
}

void live_volume_set(unsigned percent, bool muted)
{
    atomic_store(&s_volume, percent > 100U ? 100U : percent);
    atomic_store(&s_muted, muted);
    atomic_store(&s_volume_dirty, true);
}

void live_volume_get(unsigned *percent, bool *muted)
{
    *percent = atomic_load(&s_volume);
    *muted = atomic_load(&s_muted);
}

xiaotai_err_t live_view_request(bool open)
{
    if (atomic_load(&s_state) == LIVE_AI_OFF) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!open) {
        if (!running_now() || atomic_load(&s_kind) != LIVE_KIND_VIEW) return XIAOTAI_ERR_INVALID_STATE;
        atomic_store(&s_stop, true);
        return XIAOTAI_OK;
    }
    if (running_now()) return XIAOTAI_ERR_BUSY;
    const xiaotai_esp_app_board_t *board = esp_app_board();
    return begin(LIVE_KIND_VIEW, NULL, NULL, board && board->video_start);
}

#else

xiaotai_err_t live_ai_serve(const live_ai_input_t *in)
{
    (void)in;
    printf("live ai: off, this build has no TiRTC\n");
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t live_ai_request(live_ai_request_t request)
{
    (void)request;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

live_ai_state_t live_ai_state(unsigned *rounds, unsigned *last_failures)
{
    if (rounds) *rounds = 0;
    if (last_failures) *last_failures = 0;
    return LIVE_AI_OFF;
}

live_kind_t live_session_kind(void) { return LIVE_KIND_AI; }

void live_session_info(live_session_info_t *out) { *out = (live_session_info_t){0}; }

xiaotai_err_t live_room_join(const char *invite)
{
    (void)invite;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t live_call_reject_now(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }

xiaotai_err_t live_room_request(live_room_op_t op)
{
    (void)op;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t live_call_request(live_call_op_t op, const char *peer)
{
    (void)op;
    (void)peer;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void live_call_signal(const char *type, const char *room, const char *caller)
{
    (void)type;
    (void)room;
    (void)caller;
}

void live_call_status(live_call_status_t *out) { *out = (live_call_status_t){0}; }

void live_volume_set(unsigned percent, bool muted)
{
    (void)percent;
    (void)muted;
}

void live_volume_get(unsigned *percent, bool *muted)
{
    *percent = 0;
    *muted = false;
}

xiaotai_err_t live_view_request(bool open)
{
    (void)open;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

#endif
