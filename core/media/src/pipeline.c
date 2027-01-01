// SPDX-License-Identifier: MIT
#include "pipeline.h"
#ifdef XT_DEVICE_WAKE
#include "../sense/local.h"
#endif
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
#include "../stream/device_io.h"
#else
#include "xiaotai/port/log.h"
#endif
#include "xiaotai/framework.h"
#include "xiaotai/port/atomic.h"
#include <string.h>

/* The serialized controller initializes the device lock once. Pollers may
 * arrive before prepare or long after teardown. Never destroy their lock. */
static xiaotai_mutex_t lock;
static xiaotai_signal_t wake[MEDIA_WAKES];
static unsigned lane_waiters[MEDIA_WAKES];
static atomic_bool initialized;
static media_session_t *active;
static uint64_t attempted, stopped;
static unsigned level = 60U;
static bool mute;
static bool prompt_reserved;
static bool output_terminal;

/* All opens are serialized by the controller. A half-started output
 * cannot be retried by a different playback path before reboot. */
bool xt_output_terminal(void)
{
    return output_terminal;
}

xiaotai_err_t xt_output_open(const xiaotai_audio_output_t *p)
{
    if (output_terminal) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = p->open(p->self);
    if (err == XIAOTAI_ERR_INVALID_STATE) output_terminal = true;
    return err;
}

void media_prompt_reserve_locked(bool reserved)
{
    prompt_reserved = reserved;
}

bool media_prompt_busy_locked(void)
{
    return prompt_reserved;
}

void media_lock(void) { (void)xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER); }
void media_unlock(void) { xiaotai_mutex_unlock(&lock); }
void media_wake(media_wake_t lane)
{
    xiaotai_signal_give(&wake[lane]);
}

void media_wait_locked(media_wake_t lane, uint32_t ms)
{
    /* State was just checked under lock. Discard any old generation's
     * notification before allowing the controller to change that state. */
    (void)xiaotai_signal_take(&wake[lane], 0);
    media_unlock();
    (void)xiaotai_signal_take(&wake[lane], ms);
    media_lock();
}

void media_pause_locked(void)
{
    media_wait_locked(MEDIA_CONTROL, XIAOTAI_WAIT_FOREVER);
}

/* Shared wait lanes support multiple concurrent waiters on one binary signal
 * by skipping pre-wait drain while another waiter is active and chaining wakes. */
static void wait_shared_locked(media_wake_t lane)
{
    if (!lane_waiters[lane]) (void)xiaotai_signal_take(&wake[lane], 0);
    ++lane_waiters[lane];
    media_unlock();
    (void)xiaotai_signal_take(&wake[lane], XIAOTAI_WAIT_FOREVER);
    media_lock();
    --lane_waiters[lane];
}

static void wake_shared_locked(media_wake_t lane)
{
    if (lane_waiters[lane]) media_wake(lane);
}

static bool in_sink(void)
{
    if (active)
        for (unsigned i = 0; i < 2; i++) {
            media_lane_t *lane = &active->lanes[i];
            if (lane->busy && xiaotai_task_is_current(&lane->caller)) return true;
        }
    return false;
}

static xiaotai_media_status_t enter(void)
{
    if (!atomic_load(&initialized)) {
        if (xiaotai_mutex_init(&lock) != XIAOTAI_OK) return XIAOTAI_MEDIA_NO_MEMORY;
        for (unsigned i = 0; i < MEDIA_WAKES; ++i) {
            if (xiaotai_signal_init(&wake[i])) {
                while (i) xiaotai_signal_deinit(&wake[--i]);
                xiaotai_mutex_deinit(&lock);
                return XIAOTAI_MEDIA_NO_MEMORY;
            }
        }
        atomic_store(&initialized, true);
    }
    media_lock();
    if (in_sink()) {
        media_unlock();
        return XIAOTAI_MEDIA_BUSY;
    }
    return XIAOTAI_MEDIA_OK;
}

#define CONTROL()                                                                                                  \
    do {                                                                                                           \
        xiaotai_media_status_t status = enter();                                                                   \
        if (status) return status;                                                                                 \
    } while (0)

static xiaotai_media_status_t leave(xiaotai_media_status_t result)
{
    media_unlock();
    return result;
}

xiaotai_media_status_t media_error(xiaotai_err_t err)
{
    switch (err) {
    case XIAOTAI_OK:
        return XIAOTAI_MEDIA_OK;
    case XIAOTAI_ERR_NO_MEM:
        return XIAOTAI_MEDIA_NO_MEMORY;
    case XIAOTAI_ERR_BUSY:
        return XIAOTAI_MEDIA_BUSY;
    case XIAOTAI_ERR_NOT_SUPPORTED:
        return XIAOTAI_MEDIA_UNSUPPORTED;
    case XIAOTAI_ERR_TIMEOUT:
        return XIAOTAI_MEDIA_TIMEOUT;
    default:
        return XIAOTAI_MEDIA_IO;
    }
}

void media_fault(media_session_t *s)
{
    media_lock();
    bool first = !s->io;
    s->io = true;
    media_wake(MEDIA_CONTROL);
    media_unlock();
    if (first) (void)xiaotai_event_emit("media.fault", NULL, &s->generation, sizeof s->generation);
}

xiaotai_media_status_t media_spawn(media_session_t *s, const char *name, xiaotai_task_fn_t fn)
{
    xiaotai_task_t task;
    /* Media worker loops (media_camera, media_input, media_output) never
     * touch Flash/NVS/Wi-Fi write paths or place cross-thread sync primitives
     * on their stacks; on boards with external RAM place their stacks in BULK
     * to preserve internal SRAM, and keep INTERNAL on internal-only boards. */
    const bool has_ext = xiaotai_mem_has_external();
    /* S9: input/output must preempt even a continually ready RTC owner.
     * Separate creation sites keep both priorities visible to the inventory. */
    media_lock();
    ++s->workers;
    media_unlock();
    xiaotai_err_t err;
    if (fn == media_camera_task) {
        const xiaotai_task_config_t camera = {
            .name = name, .entry = media_camera_task, .arg = s, .priority = 5U,
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
            .stack_bytes = 256U * 1024U, .core = XIAOTAI_CORE_ANY,
#else
            .stack_bytes = has_ext ? 9216U : 6144U, .core = 1,
#endif
            .stack = has_ext ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL,
        };
        err = xiaotai_task_create(&camera, &task);
    } else {
        const xiaotai_task_config_t audio = {
            .name = name, .entry = fn, .arg = s, .priority = 7U,
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
            .stack_bytes = 256U * 1024U,
#else
            .stack_bytes = 6144U,
#endif
            .stack = has_ext ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL,
            .core = XIAOTAI_CORE_ANY,
        };
        err = xiaotai_task_create(&audio, &task);
    }
    if (err) {
        media_lock();
        --s->workers;
        media_unlock();
    }
    return media_error(err);
}

void media_finished(media_session_t *s)
{
    media_lock();
    --s->workers;
    media_wake(MEDIA_CONTROL);
    media_unlock();
    xiaotai_task_exit();
}

static void clear_copies(media_lane_t *lane)
{
    while (lane->first) {
        expected_t *node = lane->first;
        lane->first = node->next;
        xiaotai_mem_free(node);
    }
    lane->last = NULL;
    lane->pending_frames = lane->pending_bytes = 0;
}

static void fail_locked(media_lane_t *lane)
{
    *lane->result = XIAOTAI_LOOPBACK_FAIL;
    clear_copies(lane);
}

static xiaotai_err_t dispose(media_session_t *s)
{
    xiaotai_err_t err = s->encoder ? s->ops->close(s->encoder) : XIAOTAI_OK;
    if (s->decoder && s->decoder->close()) err = XIAOTAI_FAIL;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (xt_stream_dispose(s)) err = XIAOTAI_FAIL;
#endif
    for (unsigned i = 0; i < 2; i++) clear_copies(&s->lanes[i]);
    xiaotai_mem_free(s->queue);
    xiaotai_mem_free(s->aec);
    xiaotai_mem_free(s->input);
    xiaotai_mem_free(s->output);
    xiaotai_mem_free(s);
    return err;
}

xiaotai_media_status_t xiaotai_media_prepare(uint64_t g, const xiaotai_media_config_t *cfg)
{
    return xiaotai_media_prepare_profile(g, cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE);
}

xiaotai_media_status_t xiaotai_media_prepare_profile(uint64_t g, const xiaotai_media_config_t *cfg,
                                                     xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile)
{
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    return xiaotai_media_prepare_audio_profile(g, cfg, policy, profile, (xiaotai_media_audio_pair_t){0});
}

xiaotai_media_status_t xiaotai_media_prepare_audio_profile(uint64_t g, const xiaotai_media_config_t *cfg,
    xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile, xiaotai_media_audio_pair_t formats)
{
#endif
    CONTROL();
    if (!g) return leave(XIAOTAI_MEDIA_INVALID);
    if (prompt_reserved) return leave(XIAOTAI_MEDIA_BUSY);
    if (active || g <= attempted) return leave(XIAOTAI_MEDIA_STATE);
    attempted = g;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (!cfg || (unsigned)policy > XIAOTAI_PLAYBACK_BURST || !xt_formats_valid(formats, profile) ||
        (!cfg->capture && !cfg->decode_audio &&
         (formats.up != XIAOTAI_AUDIO_UP_PCMA_8K || formats.down != XIAOTAI_AUDIO_DOWN_PCMA_8K)) ||
#else
    if (!cfg || (unsigned)policy > XIAOTAI_PLAYBACK_BURST ||
        ((unsigned)profile > XIAOTAI_H264_VOIP &&
         ((unsigned)profile < XIAOTAI_H264_HD_WIDE || (unsigned)profile > XIAOTAI_H264_HD_PORTRAIT)) ||
#endif
        (policy && !cfg->playback) || (profile && cfg->video != XIAOTAI_VIDEO_H264) ||
        (!cfg->capture && !cfg->decode_audio && !cfg->video && !cfg->down_video) ||
        cfg->down_video > XIAOTAI_VIDEO_H265 || (cfg->transmit && !cfg->capture) ||
        (cfg->playback && !cfg->decode_audio) || (unsigned)cfg->video > XIAOTAI_VIDEO_H265)
        return leave(XIAOTAI_MEDIA_INVALID);
#if !defined(XIAOTAI_MEDIA_STREAM_IO) || !XIAOTAI_MEDIA_STREAM_IO
    if (profile >= XIAOTAI_H264_HD_WIDE) return leave(XIAOTAI_MEDIA_UNSUPPORTED);
#endif
    /* Neither backend has an HEVC path. Reject before opening audio or
     * allowing the legacy missing-decoder fallback to drop this direction. */
    if (cfg->video == XIAOTAI_VIDEO_H265 || cfg->down_video == XIAOTAI_VIDEO_H265)
        return leave(XIAOTAI_MEDIA_UNSUPPORTED);
    media_unlock();
    /* Freeze the uplink budget before any gate change. Eight 20 ms
     * packets bound PTT backlog to 160 ms, including a borrowed head. */
    enum { DUPLEX_SLOTS = 3, PTT_SLOTS = 8 };
    const bool duplex = policy == XIAOTAI_PLAYBACK_CONTINUOUS && cfg->capture && cfg->playback &&
                        !cfg->video && !cfg->down_video;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    const unsigned slots = DUPLEX_SLOTS; /* Stream I/O owns its own queue. */
#else
    const unsigned slots = duplex && !cfg->transmit ? PTT_SLOTS : DUPLEX_SLOTS;
#endif
    media_session_t *s = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *s + slots * sizeof s->capture_frames[0]);
    if (!s) return XIAOTAI_MEDIA_NO_MEMORY;
    s->generation = g;
    s->cfg = *cfg;
    s->policy = policy;
    s->profile = profile;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    s->formats = formats;
#endif
    s->volume = level;
    s->muted = mute;
    xiaotai_media_status_t result = media_audio_prepare(s);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (!result && cfg->down_video) result = xt_stream_decoder_open(s);
#else
    if (!result && cfg->down_video) {
        xiaotai_media_video_capabilities_t caps;
        xiaotai_media_get_video_capabilities(&caps);
        unsigned down = cfg->down_video;
        bool supported = cfg->video ? (caps.duplex_mask & (xiaotai_video_duplex_bit(cfg->video, down)))
                                    : (caps.down_mask & (1u << down));
        const media_decoder_ops_t *d = media_decoder();
        xiaotai_media_status_t dec_res = supported && d ? d->open(down) : XIAOTAI_MEDIA_UNSUPPORTED;
        if (!dec_res) {
            s->decoder = d;
        } else if (cfg->video && dec_res == XIAOTAI_MEDIA_UNSUPPORTED) {
            /* Graceful degradation to uplink-only video when no hardware decoder
             * is available: preserve the call without tearing down the session. */
            s->cfg.down_video = XIAOTAI_VIDEO_OFF;
        } else {
            result = dec_res;
        }
    }
#endif
    if (!result && cfg->video) result = media_video_prepare(s);
    if (result) {
        dispose(s);
        return result;
    }
    const bool preview = cfg->video == XIAOTAI_VIDEO_MJPEG && !s->cfg.down_video && cfg->decode_audio;
    s->capture_limit = preview || duplex ? slots : 1U;
    media_lock();
#ifdef XT_DEVICE_WAKE
    xt_local_prepare(g, cfg);
#endif
    active = s;
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_enable_loopback(uint64_t g, bool audio, bool video)
{
    if (!g || (!audio && !video)) return XIAOTAI_MEDIA_INVALID;
    CONTROL();
    media_session_t *s = active;
    if (!s || s->generation != g || s->phase != PREPARED) return leave(XIAOTAI_MEDIA_STATE);
    media_lane_t *a = &s->lanes[XIAOTAI_FRAME_AUDIO], *v = &s->lanes[XIAOTAI_FRAME_VIDEO];
    if (a->result || v->result)
        return leave((a->result != NULL) == audio && (v->result != NULL) == video ? XIAOTAI_MEDIA_OK
                                                                                  : XIAOTAI_MEDIA_STATE);
#ifdef XT_DEVICE_WAKE
    if (xt_local_enabled(g)) return leave(XIAOTAI_MEDIA_STATE);
#endif
    if ((audio && (!s->cfg.capture || !s->cfg.transmit || !s->cfg.decode_audio)) || (video && !s->cfg.video))
        return leave(XIAOTAI_MEDIA_INVALID);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (xt_local_enabled(g) || xt_stream_observing(s)) return leave(XIAOTAI_MEDIA_STATE);
    if (audio && !xt_formats_symmetric(s->formats)) return leave(XIAOTAI_MEDIA_UNSUPPORTED);
#endif
    if (audio) a->result = &s->diag.audio_loopback;
    if (video) v->result = &s->diag.video_loopback;
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_finalize_loopback(uint64_t g)
{
    if (!g) return XIAOTAI_MEDIA_INVALID;
    CONTROL();
    media_session_t *s = active;
    if (!s || s->generation != g || s->phase != RUNNING || (!s->lanes[0].result && !s->lanes[1].result))
        return leave(XIAOTAI_MEDIA_STATE);
    s->finalized = true;
    for (unsigned i = 0; i < 2; i++) {
        media_lane_t *lane = &s->lanes[i];
        if (lane->result && (lane->copying || lane->first)) fail_locked(lane);
    }
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_get_diagnostics(uint64_t g, xiaotai_media_diagnostics_t *out)
{
    if (!g || !out) return XIAOTAI_MEDIA_INVALID;
    if (!atomic_load(&initialized)) return XIAOTAI_MEDIA_STATE;
    media_lock();
    if (!active || active->generation != g || active->phase != RUNNING) return leave(XIAOTAI_MEDIA_STATE);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    xt_stream_metrics(active);
#endif
    *out = active->diag;
    return leave(XIAOTAI_MEDIA_OK);
}

static xiaotai_media_status_t start_camera(media_session_t *s)
{
    s->video_starting = true;
    xiaotai_media_status_t result = media_spawn(s, "media_camera", media_camera_task);
    if (result) {
        s->video_starting = false;
        return result;
    }
    media_lock();
    while (s->video_starting) media_pause_locked();
    return leave(s->video_status);
}

xiaotai_media_status_t xiaotai_media_start(uint64_t g)
{
    CONTROL();
    media_session_t *s = active;
    if (!s || s->generation != g || s->phase != PREPARED) return leave(XIAOTAI_MEDIA_STATE);
    s->phase = STARTING;
    s->output_dirty = true;
    s->io = false;
    s->inputs_io = false;
    media_unlock();
    xiaotai_media_status_t result = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    result = xt_stream_begin(s);
#endif
    if (!result && s->camera && !s->video_off) result = start_camera(s);
    if (!result) result = media_audio_start(s);
    media_lock();
#ifdef XT_DEVICE_WAKE
    /* Commit only after every device opened, before waking the producer. */
    if (!result) xt_local_start();
#endif
    if (!result) s->diag = (xiaotai_media_diagnostics_t){.generation = g};
    s->phase = result ? PREPARED : RUNNING;
    media_wake(MEDIA_INPUT);
    media_wake(MEDIA_OUTPUT);
    media_wake(MEDIA_CAMERA);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    xt_stream_started(s, result);
#endif
    if (result) {
        while (s->workers) media_pause_locked();
        media_unlock();
        media_audio_close(s);
        return result;
    }
    return leave(result);
}

#if !defined(XIAOTAI_MEDIA_STREAM_IO) || !XIAOTAI_MEDIA_STREAM_IO
static void set_silence_locked(media_session_t *s, bool silence)
{
    if (!silence && !s->silence) return;
    /* A repeated mute can coincide with a borrowed silent frame. The
     * caller must be able to release its transport hold on return. */
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
    while (lane->busy) media_pause_locked();
    if (s->silence == silence) return;
    ++s->epoch;
    media_clear_capture_locked(s);
    /* A read may predate unmute even when it starts after the switch.
     * The controller drains the reader and retires the device backlog and
     * filter handle. A closed capture gate already does this on reopen. */
    if (!silence && s->phase == RUNNING && s->cfg.transmit && media_refresh_capture_locked(s)) {
        s->inputs_io = s->io = true;
        return;
    }
    if (silence || !s->inputs_io) s->silence = silence;
}

xiaotai_media_status_t xiaotai_media_set_inputs(uint64_t g, bool silence, xiaotai_media_camera_gate_t target)
{
    if (!g || (unsigned)target > XIAOTAI_MEDIA_CAMERA_OBSERVE) return XIAOTAI_MEDIA_INVALID;
    CONTROL();
    media_session_t *s = active;
    if (!s || s->generation != g || (s->phase != PREPARED && s->phase != RUNNING) || (silence && !s->mic))
        return leave(XIAOTAI_MEDIA_STATE);
    if (s->inputs_changing || s->capture_changing) return leave(XIAOTAI_MEDIA_BUSY);
    bool off = target == XIAOTAI_MEDIA_CAMERA_OFF;
    if (!off && (!s->cfg.video || (target == XIAOTAI_MEDIA_CAMERA_OBSERVE && s->phase == RUNNING)))
        return leave(XIAOTAI_MEDIA_STATE);
    if (!off && (!s->camera || target != XIAOTAI_MEDIA_CAMERA_LIVE)) return leave(XIAOTAI_MEDIA_UNSUPPORTED);

    /* Fence publication before dropping the lock. The camera owner drains
     * admitted sinks and both loans before acknowledging power-down. */
    s->inputs_changing = true;
    bool resume = s->video_off && !off;
    s->video_off = off || s->inputs_io;
    if (s->video_off) media_wake(MEDIA_CAMERA);
    if (silence) set_silence_locked(s, true);
    if (resume && !s->inputs_io && s->phase == RUNNING) {
        media_unlock();
        xiaotai_media_status_t result = start_camera(s);
        media_lock();
        if (result) {
            s->inputs_io = true;
            s->io = true;
        }
    }
    /* A failed close must not commit a simultaneous unmute. */
    if (off) {
        while (s->camera_worker) media_pause_locked();
    }
    if (!s->inputs_io && !silence) set_silence_locked(s, false);
    if (s->inputs_io) {
        s->video_off = true;
        media_wake(MEDIA_CAMERA);
        while (s->camera_worker) media_pause_locked();
    }
    s->inputs_changing = false;
    wake_shared_locked(MEDIA_SWITCH);
    return leave(s->inputs_io ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK);
}
#endif

xiaotai_media_status_t xiaotai_media_set_capture(uint64_t g, bool transmit)
{
    CONTROL();
    media_session_t *s = active;
    if (!s || g != s->generation || s->phase != RUNNING || !s->mic) return leave(XIAOTAI_MEDIA_STATE);
#ifdef XT_DEVICE_WAKE
    if (transmit && xt_local_enabled(g)) return leave(XIAOTAI_MEDIA_STATE);
#endif
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (transmit && (xt_local_enabled(g) || xt_stream_observing(s))) return leave(XIAOTAI_MEDIA_STATE);
    if (s->cfg.transmit != transmit) {
        if (transmit) {
            xiaotai_media_status_t result = media_refresh_capture_locked(s);
            if (result) return leave(result);
        }
        ++s->epoch;
        s->cfg.transmit = transmit;
        media_wake(MEDIA_INPUT);
        media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
        xt_stream_gate(s, transmit);
        lane->ready = false;
        /* A concurrent input switch can be waiting on the very same loan.
         * Binary control notifications cannot be shared between waiters. */
        while (lane->busy) media_wait_locked(MEDIA_CAPTURE_DRAIN, XIAOTAI_WAIT_FOREVER);
    }
    return leave(XIAOTAI_MEDIA_OK);
#else
    while (s->inputs_changing || s->capture_changing) {
        wait_shared_locked(MEDIA_SWITCH);
        s = active;
        if (!s || g != s->generation || s->phase != RUNNING || !s->mic) {
            wake_shared_locked(MEDIA_SWITCH);
            return leave(XIAOTAI_MEDIA_STATE);
        }
    }
    if (s->cfg.transmit == transmit) {
        wake_shared_locked(MEDIA_SWITCH);
        return leave(XIAOTAI_MEDIA_OK);
    }
    s->capture_changing = true;
    if (transmit) {
        xiaotai_media_status_t result = media_refresh_capture_locked(s);
        if (result) {
            s->capture_changing = false;
            wake_shared_locked(MEDIA_SWITCH);
            return leave(result);
        }
    }
    ++s->epoch;
    s->cfg.transmit = transmit;
    media_wake(MEDIA_INPUT);
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
    media_clear_capture_locked(s);
    /* Fence publication immediately, but let an admitted device counter
     * sample commit before returning or establishing a fresh baseline. */
    while (lane->busy || s->sampling_overruns) media_wait_locked(MEDIA_CAPTURE_DRAIN, XIAOTAI_WAIT_FOREVER);
    if (s->shared_ptt && !transmit) {
        /* Snapshot after the last admitted device counter. Only the
         * controller logs, outside the lock and off the audio path. */
        const media_ptt_t p = s->ptt;
        const uint64_t overruns = s->diag.capture_overruns - p.overrun_base;
        s->capture_changing = false;
        wake_shared_locked(MEDIA_SWITCH);
        media_unlock();
        XIAOTAI_LOGI("media", "gen=%llu ptt attempt=%u request_us=%lld gate_us=%lld sample_us=%lld "
                     "pcma_us=%lld overruns=%llu replaced=%llu pinned=%llu",
                     (unsigned long long)g, p.attempt, (long long)p.request, (long long)p.gate,
                     (long long)p.sample, (long long)p.pcma, (unsigned long long)overruns,
                     (unsigned long long)p.replaced, (unsigned long long)p.pinned);
        return XIAOTAI_MEDIA_OK;
    }
    if (s->shared_ptt) s->ptt.gate = xiaotai_time_us();
    s->capture_changing = false;
    wake_shared_locked(MEDIA_SWITCH);
    return leave(XIAOTAI_MEDIA_OK);
#endif
}

xiaotai_media_status_t xiaotai_media_flush_playback(uint64_t g)
{
    if (!g) return XIAOTAI_MEDIA_INVALID;
    if (!atomic_load(&initialized)) return XIAOTAI_MEDIA_STATE;
    CONTROL();
    media_session_t *s = active;
    if (!s || g != s->generation || s->phase != RUNNING || !s->cfg.playback) return leave(XIAOTAI_MEDIA_STATE);

#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    return leave(xt_stream_flush_locked(s));
#else
    /* Submit copies whole packets under this lock. Keep arrivals after this
     * point, even while the worker is finishing an admitted device write. */
    s->head = s->queued = s->count = 0;
    s->prime_deadline = 0;
    s->flush_pending = true;
    media_wake(MEDIA_OUTPUT);
    while (active == s && s->generation == g && s->phase == RUNNING && s->flush_pending)
        wait_shared_locked(MEDIA_PLAYBACK_FLUSH);
    wake_shared_locked(MEDIA_PLAYBACK_FLUSH);
    if (active != s || s->generation != g || s->phase != RUNNING) return leave(XIAOTAI_MEDIA_STATE);
    return leave(XIAOTAI_MEDIA_OK);
#endif
}

xiaotai_media_status_t xiaotai_media_request_key(uint64_t g)
{
    CONTROL();
    if (!active || active->generation != g || active->phase != RUNNING || active->cfg.video != XIAOTAI_VIDEO_H264)
        return leave(XIAOTAI_MEDIA_STATE);
    active->key = true;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    xt_stream_key(active);
#endif
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_set_output(unsigned percent, bool muted)
{
    CONTROL();
    level = percent > 100 ? 100 : percent;
    mute = muted;
    if (active) {
        active->volume = level;
        active->muted = mute;
        active->output_dirty = true;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
        xt_stream_level(active);
#endif
    }
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_get_output(unsigned *percent, bool *muted)
{
    CONTROL();
    if (!percent || !muted || (void *)percent == (void *)muted) return leave(XIAOTAI_MEDIA_INVALID);
    *percent = level;
    *muted = mute;
    return leave(XIAOTAI_MEDIA_OK);
}

void xt_mix_stop_locked(media_mix_t *io)
{
    io->mixing = false;
    while (active && &active->mix == io && io->mix_busy) wait_shared_locked(MEDIA_MIX_DRAIN);
    wake_shared_locked(MEDIA_MIX_DRAIN);
    if (active && &active->mix == io) io->audio = (RecSpeechAudio){0};
}

/* Pin only one device write at a time. Neither cancellation nor a change
 * of generation may return while a write still refers to this asset. */
bool xt_mix_block(media_mix_t *io, int16_t *pcm, unsigned count)
{
    media_lock();
    bool active = io->mixing;
    if (active) io->mix_busy = true;
    media_unlock();
    if (!active) return false;
    unsigned at = 0;
    int16_t voice[64];
    /* Do not retire samples or silence until the device accepts the block. */
    uint64_t gap = io->gap_left;
    size_t pos = io->position;
    io->wrapped = false;
    while (at < count) {
        if (gap) {
            unsigned n = gap < count - at ? (unsigned)gap : count - at;
            gap -= n;
            at += n;
            continue;
        }
        unsigned room = count - at;
        if (room > sizeof voice / sizeof *voice) room = sizeof voice / sizeof *voice;
        unsigned n = (unsigned)io->read(&io->audio, pos, voice, room);
        if (!n) break;
        for (unsigned i = 0; i < n; i++) pcm[at + i] = (int16_t)(((int)pcm[at + i] + voice[i]) / 2);
        at += n;
        pos += n;
        if (pos == io->audio.output_samples) {
            io->wrapped = true;
            pos = 0;
            gap = 16ull * io->gap_ms;
        }
    }
    io->pending_gap = gap;
    io->pending_position = pos;
    return true;
}

void xt_mix_done(media_mix_t *io, bool ok)
{
    media_lock();
    if (ok) {
        io->position = io->pending_position;
        io->gap_left = io->pending_gap;
        if (io->wrapped) io->completed = io->prompt;
    }
    io->mix_busy = false;
    media_wake(MEDIA_MIX_DRAIN);
    media_unlock();
}

unsigned media_gain_locked(void)
{
    return mute ? 0 : level;
}

xiaotai_media_status_t xiaotai_media_stop(uint64_t g, uint32_t ms)
{
    CONTROL();
    media_session_t *s = active;
    if (!s) return leave(g && g == stopped ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_STATE);
    if (g != s->generation || (s->phase != PREPARED && s->phase != RUNNING)) return leave(XIAOTAI_MEDIA_STATE);
    while (s->inputs_changing || s->capture_changing) {
        wait_shared_locked(MEDIA_SWITCH);
        if (active != s || s->generation != g || s->phase == STOPPING) {
            wake_shared_locked(MEDIA_SWITCH);
            return leave(XIAOTAI_MEDIA_STATE);
        }
    }
    s->phase = STOPPING;
    wake_shared_locked(MEDIA_SWITCH);
    wake_shared_locked(MEDIA_PLAYBACK_FLUSH);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    media_stream_quiesce_locked(s);
#endif
    media_wake(MEDIA_INPUT);
    media_wake(MEDIA_OUTPUT);
    media_wake(MEDIA_CAMERA);
    xt_mix_stop_locked(&s->mix);
    while (s->lanes[0].busy || s->lanes[1].busy || s->submitting) media_pause_locked();
    s->deadline = ms ? xiaotai_time_us() + (int64_t)ms * 1000 : -1;
    media_wake(MEDIA_OUTPUT);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    xt_stream_stop_locked(s);
#endif
    while (s->workers) media_pause_locked();
    active = NULL;
    stopped = g;
    media_unlock();
    media_audio_close(s);
#ifdef XT_DEVICE_WAKE
    if (xt_sense_stop(2000)) s->io = true;
#endif
    xiaotai_media_status_t result = s->io        ? XIAOTAI_MEDIA_IO
                                    : s->timeout ? XIAOTAI_MEDIA_TIMEOUT
                                                 : XIAOTAI_MEDIA_OK;
    return dispose(s) ? XIAOTAI_MEDIA_IO : result;
}

static xiaotai_frame_result_t finish(xiaotai_frame_result_t r)
{
    media_unlock();
    return r;
}

/* The lane pins the producer loan during the copy. Publish the expected
 * bytes before entering the sink: a different task may return them at once. */
static void expect_locked(media_session_t *s, xiaotai_frame_kind_t kind)
{
    media_lane_t *lane = &s->lanes[kind];
    if (!lane->result || *lane->result == XIAOTAI_LOOPBACK_FAIL) return;
    const xiaotai_media_frame_t *f = &lane->frame;
    if (s->finalized || !media_copy_fits(kind, lane->pending_frames, lane->pending_bytes, f->size)) {
        fail_locked(lane);
        return;
    }

    /* busy excludes another take on this lane. While unlocked the pending
     * budget can only shrink. A concurrent failure cancels this copy. */
    size_t size = sizeof(expected_t) + f->size;
    lane->copying = true;
    media_unlock();
    expected_t *node = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size);
    if (node) {
        node->key = f->key;
        node->size = f->size;
        node->next = NULL;
        memcpy(node->bytes, f->data, f->size);
    }
    media_lock();
    lane->copying = false;
    if (!node || *lane->result == XIAOTAI_LOOPBACK_FAIL) {
        if (node) xiaotai_mem_free(node);
        fail_locked(lane);
        return;
    }
    if (lane->last)
        lane->last->next = node;
    else
        lane->first = node;
    lane->last = node;
    ++lane->pending_frames;
    lane->pending_bytes += size;
}

/* Only admitted submissions reach this point. */
static void match_locked(media_session_t *s, media_lane_t *lane, const xiaotai_media_frame_t *f)
{
    if (!lane->result || *lane->result == XIAOTAI_LOOPBACK_FAIL) return;
    expected_t *node = lane->first;
    if (s->finalized || !node || node->key != f->key || node->size != f->size || memcmp(node->bytes, f->data, f->size)) {
        fail_locked(lane);
        return;
    }
    *lane->result = XIAOTAI_LOOPBACK_PASS;
    lane->first = node->next;
    if (!lane->first) lane->last = NULL;
    --lane->pending_frames;
    lane->pending_bytes -= sizeof *node + node->size;
    xiaotai_mem_free(node);
}

xiaotai_frame_result_t xiaotai_media_take(uint64_t g, xiaotai_frame_kind_t kind, xiaotai_frame_sink_t sink)
{
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (!g) return XIAOTAI_FRAME_INVALID;
#endif
    if (!sink || (unsigned)kind > XIAOTAI_FRAME_VIDEO) return XIAOTAI_FRAME_INVALID;
    if (!atomic_load(&initialized)) return XIAOTAI_FRAME_INACTIVE;
    media_lock();
    media_session_t *s = active;
    if (in_sink()) return finish(XIAOTAI_FRAME_AGAIN);
    if (!s || s->generation != g || s->phase != RUNNING ||
        !(kind == XIAOTAI_FRAME_AUDIO ? s->cfg.transmit : s->cfg.video != XIAOTAI_VIDEO_OFF))
        return finish(XIAOTAI_FRAME_INACTIVE);
    media_lane_t *lane = &s->lanes[kind];
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (kind == XIAOTAI_FRAME_VIDEO && !xt_stream_publishing(s)) return finish(XIAOTAI_FRAME_INACTIVE);
    if (!lane->busy && !lane->ready) xt_stream_peek(s, kind);
#else
    /* Refresh drops the lock while joining the reader. Keep the drained
     * audio lane free until the controller retires the old slots. */
    if (kind == XIAOTAI_FRAME_AUDIO && s->park_input) return finish(XIAOTAI_FRAME_AGAIN);
    if (kind == XIAOTAI_FRAME_VIDEO && (s->video_off || s->inputs_changing))
        return finish(XIAOTAI_FRAME_INACTIVE);
#endif
    if (!lane->ready || lane->busy) return finish(XIAOTAI_FRAME_AGAIN);
    if (xiaotai_task_borrow_current(&lane->caller)) return finish(XIAOTAI_FRAME_FAILED);
    lane->busy = true;
    lane->ready = false;
#if !defined(XIAOTAI_MEDIA_STREAM_IO) || !XIAOTAI_MEDIA_STREAM_IO
    /* Only the admitted uplink copy is silenced. Keep capture and AEC live. */
    if (kind == XIAOTAI_FRAME_AUDIO) {
        uint8_t *bytes = s->capture_frames[s->capture_head].bytes;
        if (s->silence) memset(bytes, xiaotai_media_alaw_encode_sample(0), XIAOTAI_PCMA_UP_BYTES);
        lane->frame = (xiaotai_media_frame_t){XIAOTAI_FRAME_PCMA, bytes, XIAOTAI_PCMA_UP_BYTES,
                                              s->capture_frames[s->capture_head].stamp, false};
    }
#endif
    expect_locked(s, kind);
    media_unlock();
    xiaotai_frame_result_t result = sink(g, &lane->frame);
    media_lock();
    if (result != XIAOTAI_FRAME_OK) {
        if (kind == XIAOTAI_FRAME_VIDEO) s->key = true;
        media_add(kind == XIAOTAI_FRAME_VIDEO ? &s->diag.video_drops : &s->diag.audio_drops, 1);
    }
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    xt_stream_retire(s, kind, result);
#else
    if (kind == XIAOTAI_FRAME_AUDIO) {
        media_pop_capture_locked(s);
        lane->ready = s->capture_count != 0;
    }
#endif
    lane->busy = false;
    if (kind == XIAOTAI_FRAME_AUDIO) media_wake(MEDIA_CAPTURE_DRAIN);
    if (kind == XIAOTAI_FRAME_VIDEO) media_wake(MEDIA_CAMERA);
    media_wake(MEDIA_CONTROL);
    return finish(result);
}

xiaotai_frame_result_t xiaotai_media_submit(uint64_t g, const xiaotai_media_frame_t *f)
{
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    if (!g || !f || !f->data || !f->size || (unsigned)f->format > XIAOTAI_FRAME_OPUS_16K)
        return XIAOTAI_FRAME_INVALID;
#else
    if (!f || !f->data || !f->size || (unsigned)f->format > XIAOTAI_FRAME_MJPEG) return XIAOTAI_FRAME_INVALID;
#endif
    if (!atomic_load(&initialized)) return XIAOTAI_FRAME_INACTIVE;
    media_lock();
    media_session_t *s = active;
    if (in_sink()) return finish(XIAOTAI_FRAME_AGAIN);
    if (!s || g != s->generation || s->phase != RUNNING) return finish(XIAOTAI_FRAME_INACTIVE);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    bool audio = f->format != XIAOTAI_FRAME_H264 && f->format != XIAOTAI_FRAME_MJPEG;
    xiaotai_frame_result_t accepted = xt_stream_submit_locked(s, f, audio);
    if (!audio) media_wake(MEDIA_CONTROL);
    if (accepted) return finish(accepted);
#else
    bool audio = f->format == XIAOTAI_FRAME_PCMA;
    if (!audio) {
        xiaotai_frame_result_t result = media_video_submit_locked(s, f);
        if (result) return finish(result);
    } else {
        if (f->key || f->size > XIAOTAI_PCMA_DOWN_MAX) return finish(XIAOTAI_FRAME_INVALID);
        if (!s->cfg.decode_audio) return finish(XIAOTAI_FRAME_INACTIVE);
#if XIAOTAI_DEVICE_PLAYOUT
        if ((!s->policy && s->count == PLAY_DEPTH) || f->size + PACKET_CLOCK_WORDS > s->capacity - s->queued)
#else
        if ((!s->policy && s->count == PLAY_DEPTH) || f->size > s->capacity - s->queued)
#endif
            return finish(XIAOTAI_FRAME_AGAIN);
        if (!s->prime_deadline) {
            if (s->policy == XIAOTAI_PLAYBACK_CONTINUOUS)
                s->prime_deadline = xiaotai_time_us() + 320000;
            else if (s->policy == XIAOTAI_PLAYBACK_BURST)
                s->prime_deadline = xiaotai_time_us() + BURST_PRIME_TIMEOUT_US;
        }
        unsigned tail = (s->head + s->queued) % s->capacity;
#if XIAOTAI_DEVICE_PLAYOUT
        const uint32_t clocks[] = {f->timestamp_ms, (uint32_t)(xiaotai_time_us() / 1000)};
        for (unsigned i = 0; i < PACKET_CLOCK_WORDS; ++i) {
            s->queue[tail] = (uint16_t)(clocks[i / 2] >> (16 * (i % 2)));
            if (++tail == s->capacity) tail = 0;
        }
#endif
        for (size_t i = 0; i < f->size; i++) {
            s->queue[tail] = f->data[i] | (i + 1 == f->size ? PACKET_END : 0);
            if (++tail == s->capacity) tail = 0;
        }
        s->queued += f->size + PACKET_CLOCK_WORDS;
        ++s->count;
        media_wake(MEDIA_OUTPUT);
    }
#endif
    match_locked(s, &s->lanes[audio ? XIAOTAI_FRAME_AUDIO : XIAOTAI_FRAME_VIDEO], f);
    return finish(XIAOTAI_FRAME_OK);
}

/* Same control serialization and in-sink exclusion as all other operations. */
xiaotai_media_status_t xt_stream_lock(media_session_t **session)
{
    CONTROL();
#if !defined(XIAOTAI_MEDIA_STREAM_IO) || !XIAOTAI_MEDIA_STREAM_IO
    /* Local prompt control enters here. A sleeping player rechecks the
     * mix after the caller commits it and releases this same lock. */
    if (active && active->cfg.playback) media_wake(MEDIA_OUTPUT);
#endif
    *session = active;
    return XIAOTAI_MEDIA_OK;
}
