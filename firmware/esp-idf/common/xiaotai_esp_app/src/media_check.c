// SPDX-License-Identifier: MIT
/* Board check of the call media (core/media through core/call): the real
 * microphone into a talking loopback call. The desk console answers a call
 * (ring, answer), the main task reads microphone 0 and hands each 20 ms board
 * frame (16 kHz mono, the first MIC channel) to the business task, which
 * sends it with xiaotai_call_send_audio(): PCMA 8 kHz out, the loopback
 * returns it, decoded back to 16 kHz into the desk's audio_out. Nothing is
 * played. Then the call hangs up and the bridge must be closed; the internal
 * heap is reported against where it was (other tasks allocate meanwhile). */
#include "media_check.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/intercom.h"
#include "xiaotai/media.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define MEDIA_FRAMES 50U /* one second */
#define READ_FRAMES 160U /* frames per microphone read: half a board frame */

static xiaotai_signal_t s_done;
static int16_t s_frame[XIAOTAI_MEDIA_BOARD_FRAME];
static xiaotai_err_t s_sent;
static xiaotai_call_status_t s_call;
static xiaotai_desk_heard_t s_heard;

static void send_frame(void *ctx)
{
    (void)ctx;
    s_sent = xiaotai_call_send_audio(s_frame, XIAOTAI_MEDIA_BOARD_FRAME);
    xiaotai_signal_give(&s_done);
}

static void read_counters(void *ctx)
{
    (void)ctx;
    xiaotai_call_status(&s_call);
    xiaotai_desk_heard(&s_heard);
    xiaotai_signal_give(&s_done);
}

static bool on_owner(void (*job)(void *))
{
    return xiaotai_run(job, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_done, 2000);
}

unsigned media_check(void)
{
    const xiaotai_audio_input_t *mic = xiaotai_hal_audio_input(0);
    if (!mic || xiaotai_signal_init(&s_done) != XIAOTAI_OK) {
        printf("media check: no microphone\n");
        return 1;
    }
    const unsigned channels = mic->desc.channels;
    unsigned slot = channels;
    for (unsigned c = 0; c < channels && c < XIAOTAI_AUDIO_CHANNELS_MAX; ++c)
        if (mic->desc.roles[c] == XIAOTAI_CHANNEL_MIC) {
            slot = c;
            break;
        }
    if (mic->desc.rate_hz != XIAOTAI_MEDIA_BOARD_RATE || slot >= channels) {
        printf("media check: microphone %u Hz x%u has no 16 kHz mic channel\n", (unsigned)mic->desc.rate_hz,
               channels);
        return 1;
    }
    const size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t block_bytes = (size_t)READ_FRAMES * channels * sizeof(int16_t);
    int16_t *pcm = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 4, block_bytes);
    if (!pcm || !on_owner(read_counters)) {
        printf("media check: no memory or counters\n");
        xiaotai_mem_free(pcm);
        return 1;
    }
    const xiaotai_call_status_t call0 = s_call;
    const xiaotai_desk_heard_t heard0 = s_heard;

    /* A call to talk in: during the AI it waits as a notice, answering takes
     * the audio. */
    unsigned failures = 0;
    if (!xiaotai_desk_console_run("ring") || !xiaotai_desk_console_run("answer") || !on_owner(read_counters) ||
        s_call.state != XIAOTAI_CALL_TALKING) {
        printf("media check: no talking call (state %s)\n", xiaotai_call_state_name(s_call.state));
        ++failures;
    }

    unsigned sent = 0, refused = 0, read_errors = 0;
    double in_energy = 0;
    xiaotai_audio_stats_t first = {0}, last = {0};
    const xiaotai_err_t opened = mic->open(mic->self);
    if (opened != XIAOTAI_OK) ++failures;
    const unsigned settle = (mic->info.settle_ms * XIAOTAI_MEDIA_BOARD_RATE / 1000U + READ_FRAMES - 1U) / READ_FRAMES;
    const int64_t began = xiaotai_time_us();
    for (unsigned b = 0, filled = 0; opened == XIAOTAI_OK && !failures && sent + refused < MEDIA_FRAMES; ++b) {
        if (b == settle) mic->stats(mic->self, &first);
        size_t size = 0;
        if (mic->read(mic->self, pcm, block_bytes, &size) != XIAOTAI_OK || size != block_bytes) {
            if (++read_errors > 10U) break;
            continue;
        }
        if (b < settle) continue;
        for (unsigned f = 0; f < READ_FRAMES; ++f) {
            const int16_t v = pcm[f * channels + slot];
            s_frame[filled + f] = v;
            in_energy += (double)v * v;
        }
        filled += READ_FRAMES;
        if (filled < XIAOTAI_MEDIA_BOARD_FRAME) continue;
        filled = 0;
        if (!on_owner(send_frame)) break;
        if (s_sent == XIAOTAI_OK) ++sent;
        else ++refused;
    }
    const unsigned elapsed_ms = (unsigned)((xiaotai_time_us() - began) / 1000);
    mic->stats(mic->self, &last);
    if (opened == XIAOTAI_OK && mic->close(mic->self) != XIAOTAI_OK) ++failures;
    const unsigned overruns = (unsigned)(last.overruns - first.overruns);

    if (!on_owner(read_counters)) ++failures;
    const uint32_t out = s_call.frames_sent - call0.frames_sent;
    const uint32_t back = s_call.frames_received - call0.frames_received;
    const uint32_t dropped = s_call.frames_dropped - call0.frames_dropped;
    const uint32_t heard_frames = s_heard.frames - heard0.frames;
    const uint64_t heard_samples = s_heard.samples - heard0.samples;
    const unsigned out_rms = (unsigned)xiaotai_desk_rms(s_heard.energy - heard0.energy, heard_samples);
    const unsigned in_rms = sent ? (unsigned)sqrt(in_energy / ((double)sent * XIAOTAI_MEDIA_BOARD_FRAME)) : 0U;

    (void)xiaotai_desk_console_run("hangup");
    if (!on_owner(read_counters)) ++failures;
    const bool closed = s_call.state == XIAOTAI_CALL_IDLE && s_call.media_closes == s_call.media_opens &&
                        s_call.media_opens == call0.media_opens + 1U;
    xiaotai_mem_free(pcm);
    const long heap_delta = (long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) - (long)heap_before;

    printf("media check: mic %u Hz channel %u, %u frames in %u ms -> PCMA 8k sent %" PRIu32 " back %" PRIu32
           " (heard %" PRIu32 ", %" PRIu64 " samples), refused %u, dropped %" PRIu32 ", read errors %u, "
           "overruns %u\n",
           (unsigned)mic->desc.rate_hz, slot, sent + refused, elapsed_ms, out, back, heard_frames, heard_samples,
           refused, dropped, read_errors, overruns);
    printf("media check: rms in %u, decoded %u (not played); bridge opens %" PRIu32 " closes %" PRIu32
           ", call %s after hangup, internal heap %+ld bytes\n",
           in_rms, out_rms, s_call.media_opens, s_call.media_closes, xiaotai_call_state_name(s_call.state),
           heap_delta);
    if (sent != MEDIA_FRAMES || refused || out != MEDIA_FRAMES || back != MEDIA_FRAMES || dropped) ++failures;
    if (heard_frames != MEDIA_FRAMES || heard_samples != (uint64_t)MEDIA_FRAMES * XIAOTAI_MEDIA_BOARD_FRAME) ++failures;
    if (read_errors || overruns || in_rms == 0 || out_rms == 0 || !closed) ++failures;
    return failures;
}

/* ------------------------------------------------------------ the room */

static xiaotai_intercom_status_t s_room;

static void room_send(void *ctx)
{
    (void)ctx;
    s_sent = xiaotai_intercom_send_audio(s_frame, XIAOTAI_MEDIA_BOARD_FRAME);
    xiaotai_signal_give(&s_done);
}

static void room_counters(void *ctx)
{
    (void)ctx;
    xiaotai_intercom_status(&s_room);
    xiaotai_call_status(&s_call);
    xiaotai_desk_heard(&s_heard);
    xiaotai_signal_give(&s_done);
}

typedef struct {
    const xiaotai_audio_input_t *mic;
    unsigned slot, channels;
    int16_t *pcm;
    size_t block_bytes;
    unsigned sent, refused, read_errors, overruns;
    double energy;
} mic_run_t;

/* Opens the microphone, lets it settle, hands `frames` board frames to job on
 * the business task (each sends s_frame), closes it. Counts into run. */
static bool talk(mic_run_t *run, unsigned frames, void (*job)(void *))
{
    const xiaotai_audio_input_t *mic = run->mic;
    if (mic->open(mic->self) != XIAOTAI_OK) return false;
    const unsigned settle = (mic->info.settle_ms * XIAOTAI_MEDIA_BOARD_RATE / 1000U + READ_FRAMES - 1U) / READ_FRAMES;
    xiaotai_audio_stats_t first = {0}, last = {0};
    unsigned done = 0, errors = 0;
    for (unsigned b = 0, filled = 0; done < frames; ++b) {
        if (b == settle) mic->stats(mic->self, &first);
        size_t size = 0;
        if (mic->read(mic->self, run->pcm, run->block_bytes, &size) != XIAOTAI_OK || size != run->block_bytes) {
            if (++errors > 10U) break;
            continue;
        }
        if (b < settle) continue;
        for (unsigned f = 0; f < READ_FRAMES; ++f) {
            const int16_t v = run->pcm[f * run->channels + run->slot];
            s_frame[filled + f] = v;
            run->energy += (double)v * v;
        }
        filled += READ_FRAMES;
        if (filled < XIAOTAI_MEDIA_BOARD_FRAME) continue;
        filled = 0;
        if (!on_owner(job)) break;
        ++done;
        if (s_sent == XIAOTAI_OK) ++run->sent;
        else ++run->refused;
    }
    mic->stats(mic->self, &last);
    run->overruns += (unsigned)(last.overruns - first.overruns);
    run->read_errors += errors;
    return mic->close(mic->self) == XIAOTAI_OK && done == frames;
}

static bool console(const char *line)
{
    return xiaotai_desk_console_run(line);
}

#define ROOM_FRAMES 50U /* one second of push to talk */
#define CALL_FRAMES 10U /* the call that cuts in */

unsigned room_media_check(void)
{
    const xiaotai_audio_input_t *mic = xiaotai_hal_audio_input(0);
    if (!mic || xiaotai_signal_init(&s_done) != XIAOTAI_OK) {
        printf("room media: no microphone\n");
        return 1;
    }
    mic_run_t room = {.mic = mic, .channels = mic->desc.channels, .slot = mic->desc.channels};
    for (unsigned c = 0; c < room.channels && c < XIAOTAI_AUDIO_CHANNELS_MAX; ++c)
        if (mic->desc.roles[c] == XIAOTAI_CHANNEL_MIC) {
            room.slot = c;
            break;
        }
    if (mic->desc.rate_hz != XIAOTAI_MEDIA_BOARD_RATE || room.slot >= room.channels) {
        printf("room media: no 16 kHz mic channel\n");
        return 1;
    }
    const size_t all_before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    const size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    room.block_bytes = (size_t)READ_FRAMES * room.channels * sizeof(int16_t);
    room.pcm = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 4, room.block_bytes);
    if (!room.pcm || !on_owner(room_counters)) {
        printf("room media: no memory or counters\n");
        xiaotai_mem_free(room.pcm);
        return 1;
    }
    const xiaotai_intercom_status_t room0 = s_room;
    const xiaotai_call_status_t call0 = s_call;
    const xiaotai_desk_heard_t heard0 = s_heard;
    unsigned failures = 0;

    /* Join (the link comes up), push to talk: the microphone goes out as PCMA. */
    if (!console("room join lab") || !console("ptt") || !on_owner(room_counters) ||
        s_room.state != XIAOTAI_INTERCOM_TALKING || !s_room.linked) {
        printf("room media: not talking in a linked room (%s, linked %d)\n",
               xiaotai_intercom_state_name(s_room.state), (int)s_room.linked);
        ++failures;
    }
    if (!failures && !talk(&room, ROOM_FRAMES, room_send)) ++failures;
    /* Release: the microphone stops, a late frame is refused. */
    (void)console("unptt");
    if (!on_owner(room_send) || s_sent != XIAOTAI_ERR_INVALID_STATE) ++failures;
    const xiaotai_err_t after_release = s_sent;

    /* Talking again, a call comes and is answered: the room is suspended, its
     * frames are refused, the call takes the microphone. */
    mic_run_t call = room;
    call.sent = call.refused = call.read_errors = call.overruns = 0;
    call.energy = 0;
    (void)console("ptt");
    (void)console("ring");
    (void)console("answer");
    if (!on_owner(room_counters) || s_room.state != XIAOTAI_INTERCOM_SUSPENDED || s_call.state != XIAOTAI_CALL_TALKING)
        ++failures;
    const xiaotai_intercom_state_t during_call = s_room.state;
    if (!on_owner(room_send) || s_sent != XIAOTAI_ERR_INVALID_STATE) ++failures;
    const xiaotai_err_t room_in_call = s_sent;
    if (!failures && !talk(&call, CALL_FRAMES, send_frame)) ++failures;
    (void)console("hangup");
    if (!on_owner(room_counters) || s_room.state != XIAOTAI_INTERCOM_LISTENING) ++failures;
    const xiaotai_intercom_state_t after_call = s_room.state;
    (void)console("room leave");
    if (!on_owner(room_counters)) ++failures;
    xiaotai_mem_free(room.pcm);
    const long all_delta = (long)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (long)all_before;
    const long internal_delta = (long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) - (long)internal_before;

    const uint32_t out = s_room.frames_sent - room0.frames_sent, back = s_room.frames_received - room0.frames_received;
    const uint32_t dropped = s_room.frames_dropped - room0.frames_dropped;
    const uint32_t heard = s_heard.room_frames - heard0.room_frames;
    const uint64_t heard_samples = s_heard.room_samples - heard0.room_samples;
    const unsigned in_rms = room.sent ? (unsigned)sqrt(room.energy / ((double)room.sent * XIAOTAI_MEDIA_BOARD_FRAME)) : 0U;
    const unsigned out_rms = (unsigned)xiaotai_desk_rms(s_heard.room_energy - heard0.room_energy, heard_samples);
    const uint32_t call_out = s_call.frames_sent - call0.frames_sent, call_back = s_call.frames_received - call0.frames_received;
    printf("room media: push to talk %u frames -> PCMA 8k sent %" PRIu32 " back %" PRIu32 " (heard %" PRIu32
           ", %" PRIu64 " samples), refused %u, dropped %" PRIu32 ", read errors %u, overruns %u, rms in %u decoded %u\n",
           room.sent + room.refused, out, back, heard, heard_samples, room.refused, dropped, room.read_errors,
           room.overruns, in_rms, out_rms);
    printf("room media: after release 0x%x; call cut in: room %s, room frame 0x%x, call sent %" PRIu32 " back %" PRIu32
           " (read errors %u, overruns %u); after hangup %s; left: linked %d, bridge %" PRIu32 "/%" PRIu32
           ", links %" PRIu32 " failures %" PRIu32 "; heap %+ld bytes (internal %+ld)\n",
           (unsigned)after_release, xiaotai_intercom_state_name(during_call), (unsigned)room_in_call, call_out,
           call_back, call.read_errors, call.overruns, xiaotai_intercom_state_name(after_call), (int)s_room.linked,
           s_room.media_opens, s_room.media_closes, s_room.links - room0.links,
           s_room.link_failures - room0.link_failures, all_delta, internal_delta);
    if (room.sent != ROOM_FRAMES || room.refused || out != ROOM_FRAMES || back != ROOM_FRAMES || dropped) ++failures;
    if (heard != ROOM_FRAMES || heard_samples != (uint64_t)ROOM_FRAMES * XIAOTAI_MEDIA_BOARD_FRAME) ++failures;
    if (room.read_errors || room.overruns || call.read_errors || call.overruns || in_rms == 0 || out_rms == 0) ++failures;
    if (call.sent != CALL_FRAMES || call_out != CALL_FRAMES || call_back != CALL_FRAMES) ++failures;
    if (s_room.linked || s_room.media_opens != s_room.media_closes || s_room.links != room0.links + 1U ||
        s_room.link_failures != room0.link_failures || s_room.state != XIAOTAI_INTERCOM_IDLE)
        ++failures;
    /* Only less free memory is a leak: another task may free a block of its
     * own while the check runs, which shows as a little more. */
    if (all_delta < 0 || internal_delta < 0) ++failures;
    return failures;
}
