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
#define LATE_MS 100U  /* an arrival later than this after the previous one, within a stream */
#define STREAM_MS 1000U /* a pause longer than this starts a new stream of speech */

typedef struct {
    /* backend upcalls */
    bool started, stopped;
    xiaotai_rtc_conn_t conn;
    xiaotai_rtc_end_t connect_reason;
    int connect_detail;
    bool connected_seen, ended, closed;
    xiaotai_rtc_end_t end_reason;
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
static xiaotai_signal_t s_request;
static atomic_int s_pending;    /* 0 none, 1 start */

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

static void up_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)conn;
    live_ai_t *ai = ctx;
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

/* ---- playback task ---- */

static void playback(void *arg)
{
    live_ai_t *ai = arg;
    const xiaotai_audio_output_t *speaker = xiaotai_hal_audio_output(0);
    const unsigned channels = speaker->desc.channels;
    static int16_t block[READ_FRAMES * 2U];
    unsigned dry = 0; /* silent blocks since the last played one */
    while (atomic_load(&ai->playing)) {
        const unsigned head = atomic_load(&ai->head);
        unsigned tail = atomic_load(&ai->tail);
        const bool have = head - tail >= READ_FRAMES;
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

    /* 1. The AI token. */
    xiaotai_api_ai_t *credentials = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *credentials);
    if (!credentials) return 1;
    xiaotai_api_result_t result = {0};
    xiaotai_err_t err = xiaotai_api_ai_token(in->api, in->ai_base, in->bearer, credentials, &result);
    printf("live ai %u token: 0x%x, HTTP %d, code %" PRId64 ", %" PRIu32 " ms, role %s\n", round, (unsigned)err,
           result.status, result.has_code ? result.code : (int64_t)0, result.elapsed_ms,
           credentials->role[0] ? "given" : "none");
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(credentials);
        return 1;
    }

    /* 2. TiRTC and the agent. */
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    const xiaotai_rtc_upcalls_t up = {.ctx = ai, .on_system = up_system, .on_connected = up_connected,
                                      .on_ended = up_ended, .on_closed = up_closed, .on_frame = up_frame,
                                      .on_command = up_command};
    const xiaotai_rtc_start_t options = {.device_id = in->device_id, .device_secret = in->device_secret,
                                         .endpoint = in->tirtc_endpoint, .links = 1, .client_id = in->client_id};
    int detail = 0;
    const int64_t began = xiaotai_time_us();
    const xiaotai_err_t start_err = b.ops->start(b.self, &options, &up, &detail);
    err = start_err;
    const bool started = err == XIAOTAI_OK && wait_for(&b, &ai->started, START_TIMEOUT_MS);
    printf("live ai %u tirtc start: 0x%x (detail %d), started %d in %u ms, endpoint %s\n", round, (unsigned)err,
           detail, started ? 1 : 0, (unsigned)((xiaotai_time_us() - began) / 1000),
           in->tirtc_endpoint && in->tirtc_endpoint[0] ? "from the service list" : "built in");
    bool connected = false;
    if (started) {
        const int64_t connecting = xiaotai_time_us();
        err = b.ops->connect_service(b.self, credentials->peer, credentials->token, round, &detail);
        connected = err == XIAOTAI_OK && wait_for(&b, &ai->connected_seen, CONNECT_TIMEOUT_MS) && ai->conn;
        printf("live ai %u connect (whip): 0x%x (detail %d), connected %d in %u ms, reason %d detail %d\n", round,
               (unsigned)err, detail, connected ? 1 : 0, (unsigned)((xiaotai_time_us() - connecting) / 1000),
               (int)ai->connect_reason, ai->connect_detail);
    }
    char role[sizeof credentials->role];
    memcpy(role, credentials->role, sizeof role);
    xiaotai_identity_wipe(credentials, sizeof *credentials);
    xiaotai_mem_free(credentials);

    /* 3. The session. */
    bool accepted = false;
    if (connected) {
        const xiaotai_err_t sub = b.ops->subscribe_audio(b.self, ai->conn, XIAOTAI_AI_WIRE_STREAM, true, &detail);
        snprintf(ai->request_id, sizeof ai->request_id, "%08" PRIx32 "%08" PRIx32, xiaotai_random(),
                 xiaotai_random());
        char request[XIAOTAI_AI_WIRE_REQUEST_MAX];
        size_t length = 0;
        err = xiaotai_ai_wire_start(request, sizeof request, ai->request_id, in->device_id, role, &length);
        if (err == XIAOTAI_OK)
            err = b.ops->command(b.self, ai->conn, XIAOTAI_AI_WIRE_COMMAND, (const uint8_t *)request, length,
                                 &detail);
        const int64_t asking = xiaotai_time_us();
        while (err == XIAOTAI_OK && ai->handshake == XIAOTAI_AI_WIRE_INVALID && !ai->ended &&
               xiaotai_time_us() - asking < (int64_t)HANDSHAKE_TIMEOUT_MS * 1000) {
            (void)b.ops->poll(b.self);
            xiaotai_delay_ms(10);
        }
        accepted = ai->handshake == XIAOTAI_AI_WIRE_ACCEPTED;
        ai->accepted_us = xiaotai_time_us();
        printf("live ai %u session: subscribe 0x%x, start_session 0x%x, reply %s in %u ms\n", round, (unsigned)sub,
               (unsigned)err,
               ai->handshake == XIAOTAI_AI_WIRE_ACCEPTED      ? "accepted (G.711 both ways)"
               : ai->handshake == XIAOTAI_AI_WIRE_REFUSED     ? "refused"
               : ai->handshake == XIAOTAI_AI_WIRE_UNSUPPORTED ? "unsupported"
                                                              : "none",
               (unsigned)((xiaotai_time_us() - asking) / 1000));
    }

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
        listened = chat(0, NULL);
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
        printf("live ai %u echo: canceller 0x%x (%s), chunk %u, reference channel %s\n", round, (unsigned)aec_made,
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
        (void)speaker->set_volume(speaker->self, SPEAKER_VOLUME);
        const xiaotai_err_t mic_open = pcm ? mic->open(mic->self) : XIAOTAI_ERR_NO_MEM;
        const xiaotai_err_t spk_open = speaker->open(speaker->self);
        /* The amplifier is off until asked: without it nothing is heard. */
        const xiaotai_err_t amp = spk_open == XIAOTAI_OK && speaker->set_enabled
                                      ? speaker->set_enabled(speaker->self, true)
                                      : XIAOTAI_ERR_NOT_SUPPORTED;
        atomic_store(&ai->playing, true);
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
               !atomic_load(&s_stop) && xiaotai_time_us() - talking < (int64_t)LIVE_AI_MAX_MS * 1000) {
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
                    const xiaotai_rtc_frame_t f = {.media = XIAOTAI_RTC_MEDIA_AUDIO,
                                                   .stream = XIAOTAI_AI_WIRE_STREAM, .timestamp_ms = timestamp};
                    const xiaotai_err_t sent = b.ops->send(b.self, ai->conn, &f, pcma, out, &detail);
                    if (sent == XIAOTAI_OK) ++ai->frames_up;
                    else if (sent == XIAOTAI_ERR_BUSY) ++ai->send_busy;
                    else ++ai->send_failed;
                }
                timestamp += XIAOTAI_MEDIA_FRAME_MS;
            }
            if (frames) {
                memmove(echo.ready, echo.ready + frames, (echo.clean - frames) * sizeof(int16_t));
                echo.clean -= frames;
            }
            if (atomic_exchange(&s_submit, false)) {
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
        while (atomic_load(&ai->head) - atomic_load(&ai->tail) >= READ_FRAMES &&
               xiaotai_time_us() - draining < 3000000) {
            (void)b.ops->poll(b.self);
            xiaotai_delay_ms(20);
        }
        atomic_store(&ai->playing, false);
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
        printf("live ai %u echo: %u blocks cancelled; all blocks: mic %u reference %u out %u; %u with the speaker "
               "playing (reference RMS >= %d): mic %u reference %u out %u, %.1f dB removed\n",
               round, echo.blocks, rms(echo.all_mic, all_n), rms(echo.all_ref, all_n), rms(echo.all_out, all_n),
               echo.echo_blocks, ECHO_LEVEL, rms(echo.echo_mic, echo_n), rms(echo.echo_ref, echo_n),
               rms(echo.echo_out, echo_n),
               echo.echo_out > 0 && echo.echo_mic > 0 ? 10.0 * log10(echo.echo_mic / echo.echo_out) : 0.0);
        printf("live ai %u echo settled: %u blocks after the first %u: mic %u, out %u, %.1f dB removed\n", round,
               echo.settled_blocks, SETTLE_BLOCKS,
               rms(echo.settled_mic, (uint64_t)echo.settled_blocks * echo.chunk),
               rms(echo.settled_out, (uint64_t)echo.settled_blocks * echo.chunk),
               echo.settled_out > 0 && echo.settled_mic > 0 ? 10.0 * log10(echo.settled_mic / echo.settled_out)
                                                            : 0.0);
        (void)xiaotai_media_bridge_close(&ai->up);
        (void)xiaotai_media_bridge_close(&ai->down);
        printf("live ai %u speaker: amplifier 0x%x, volume %u%%\n", round, (unsigned)amp, SPEAKER_VOLUME);
        printf("live ai %u audio: listen 0x%x, %u s, up %u frames (busy %u, failed %u, rms %u, read errors %u, "
               "overruns %u), down %u frames (refused %u, rms %u), played %u blocks, silent %u, write errors %u, "
               "fifo overflow %u\n",
               round, (unsigned)listened, (unsigned)((xiaotai_time_us() - talking) / 1000000), ai->frames_up,
               ai->send_busy, ai->send_failed, rms(up_energy, up_samples), read_errors, overruns, ai->frames_down,
               ai->down_refused, rms(ai->down_energy, ai->down_samples), atomic_load(&ai->played_blocks),
               atomic_load(&ai->silent_blocks), atomic_load(&ai->write_errors), atomic_load(&ai->fifo_overflow));
        printf("live ai %u timing: first AI audio %d ms after the session, arrivals late (> %u ms) %u, largest gap "
               "%" PRIu32 " ms within a stream; playback gaps (< %u ms dry inside speech) %u\n",
               round, ai->first_down_us ? (int)((ai->first_down_us - ai->accepted_us) / 1000) : -1, LATE_MS, ai->late,
               ai->max_gap_ms, GAP_MS, atomic_load(&ai->gaps));
        xiaotai_ai_chat_status_t chat_status;
        xiaotai_ai_chat_status(&chat_status);
        printf("live ai %u words: %u commands, captions ai %u (final %u) user %u, rounds %u/%u, interrupts %u, "
               "other %u, cut %u; subtitles on screen %u refused %u; chat %s\n",
               round, ai->commands, ai->captions_ai, ai->finals_ai, ai->captions_user, ai->rounds_start,
               ai->rounds_end, ai->interrupts, ai->other, ai->truncated, ai->subtitles_shown, ai->subtitles_refused,
               xiaotai_ai_chat_state_name(chat_status.state));
    }

    /* 5. The end. */
    xiaotai_err_t ended = XIAOTAI_OK, released = XIAOTAI_OK, stopped = XIAOTAI_OK;
    if (connected) {
        static const char END[] = XIAOTAI_AI_WIRE_END_SESSION;
        ended = b.ops->command(b.self, ai->conn, XIAOTAI_AI_WIRE_COMMAND, (const uint8_t *)END, sizeof END - 1U,
                               &detail);
        xiaotai_delay_ms(300);
        (void)b.ops->poll(b.self);
        released = b.ops->disconnect(b.self, ai->conn, &detail);
        (void)wait_for(&b, &ai->closed, STOP_TIMEOUT_MS);
    }
    if (started) {
        stopped = b.ops->stop(b.self, &detail);
        (void)wait_for(&b, &ai->stopped, STOP_TIMEOUT_MS);
    }
    if (start_err == XIAOTAI_OK) b.ops->uninit(b.self);
    (void)chat(3, NULL);
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    xiaotai_delay_ms(500);
    const long all_delta = (long)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (long)all_before;
    const long internal_delta = (long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) - (long)internal_before;
    printf("live ai %u end: end_session 0x%x, disconnect 0x%x, closed %d, stop 0x%x, stopped %d; tirtc audio sent %"
           PRIu32 " received %" PRIu32 " rejected %" PRIu32 ", dropped %" PRIu32 ", commands in %" PRIu32
           " dropped %" PRIu32 " out %" PRIu32 ", jitter %d; heap %+ld bytes (internal %+ld)\n",
           round, (unsigned)ended, (unsigned)released, ai->closed ? 1 : 0, (unsigned)stopped, ai->stopped ? 1 : 0,
           st.audio_sent, st.audio_received, st.audio_rejected, st.dropped, st.commands_received, st.commands_dropped,
           st.commands_sent, (int)st.jitter, all_delta, internal_delta);
    if (!accepted || listened != XIAOTAI_OK || !ai->frames_up || !ai->frames_down || !ai->finals_ai) ++failures;
    if (ai->subtitles_shown == 0 || read_errors || atomic_load(&ai->write_errors)) ++failures;
    if (accepted && amp_result != XIAOTAI_OK) ++failures;
    if (ended != XIAOTAI_OK || released != XIAOTAI_OK || stopped != XIAOTAI_OK || !ai->stopped) ++failures;
    return failures;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        (void)xiaotai_signal_take(&s_request, 1000);
        if (atomic_exchange(&s_pending, 0) != 1) continue;
        atomic_store(&s_stop, false);
        atomic_store(&s_submit, false);
        atomic_store(&s_state, LIVE_AI_CONNECTING);
        const unsigned round = atomic_fetch_add(&s_rounds, 1U) + 1U;
        s_ai->fifo = s_fifo;
        const unsigned f = one_round(round, &s_in);
        atomic_store(&s_round_failures, f);
        printf("live ai round %u: %u failures\n", round, f);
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
    const xiaotai_task_config_t config = {.name = "live_ai", .entry = worker, .stack_bytes = 12288,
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

xiaotai_err_t live_ai_request(live_ai_request_t request)
{
    const int state = atomic_load(&s_state);
    if (state == LIVE_AI_OFF) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool running = state != LIVE_AI_IDLE || atomic_load(&s_pending);
    if (request == LIVE_AI_TOGGLE) request = running ? LIVE_AI_STOP : LIVE_AI_START;
    if (request == LIVE_AI_START) {
        if (running) return XIAOTAI_ERR_BUSY;
        atomic_store(&s_pending, 1);
        xiaotai_signal_give(&s_request);
        return XIAOTAI_OK;
    }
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

#endif
