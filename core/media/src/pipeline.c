// SPDX-License-Identifier: MIT
#include "pipeline.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/atomic.h"
#include <string.h>

/* The serialized controller initializes the device lock once. Pollers may
 * arrive before prepare or long after teardown. Never destroy their lock. */
static xiaotai_mutex_t lock;
static atomic_bool initialized;
static media_session_t *active;
static uint64_t attempted, stopped;
static unsigned level = 60U;
static bool mute;

void media_lock(void) { (void)xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER); }
void media_unlock(void) { xiaotai_mutex_unlock(&lock); }
void media_pause_locked(void)
{
    media_unlock();
    xiaotai_delay_ms(1);
    media_lock();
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
    const bool camera_bulk = (fn == media_camera_task) && has_ext;
    const xiaotai_task_config_t cfg = {.name = name,
                                       .entry = fn,
                                       .arg = s,
                                       .stack_bytes = camera_bulk ? 9216U : 6144U,
                                       .stack = has_ext ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL,
                                       .priority = 5,
                                       .core = XIAOTAI_CORE_ANY};
    media_lock();
    ++s->workers;
    media_unlock();
    xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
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
    CONTROL();
    if (!g) return leave(XIAOTAI_MEDIA_INVALID);
    if (active || g <= attempted) return leave(XIAOTAI_MEDIA_STATE);
    attempted = g;
    if (!cfg || (unsigned)policy > XIAOTAI_PLAYBACK_BURST || (unsigned)profile > XIAOTAI_H264_VOIP ||
        (policy && !cfg->playback) || (profile && cfg->video != XIAOTAI_VIDEO_H264) ||
        (!cfg->capture && !cfg->decode_audio && !cfg->video && !cfg->down_video) ||
        cfg->down_video > XIAOTAI_VIDEO_MJPEG || (cfg->transmit && !cfg->capture) ||
        (cfg->playback && !cfg->decode_audio) || (unsigned)cfg->video > XIAOTAI_VIDEO_MJPEG)
        return leave(XIAOTAI_MEDIA_INVALID);
    media_unlock();
    media_session_t *s = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *s);
    if (!s) return XIAOTAI_MEDIA_NO_MEMORY;
    s->generation = g;
    s->cfg = *cfg;
    s->policy = policy;
    s->profile = profile;
    s->volume = level;
    s->muted = mute;
    xiaotai_media_status_t result = media_audio_prepare(s);
    if (!result && cfg->down_video) {
        xiaotai_media_video_capabilities_t caps;
        xiaotai_media_get_video_capabilities(&caps);
        unsigned down = cfg->down_video;
        bool supported = cfg->video ? (caps.duplex_mask & (1u << (2 * (cfg->video - 1) + down - 1)))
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
    if (!result && cfg->video) result = media_video_prepare(s);
    if (result) {
        dispose(s);
        return result;
    }
    media_lock();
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
    if ((audio && (!s->cfg.capture || !s->cfg.transmit || !s->cfg.decode_audio)) || (video && !s->cfg.video))
        return leave(XIAOTAI_MEDIA_INVALID);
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
    *out = active->diag;
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_start(uint64_t g)
{
    CONTROL();
    media_session_t *s = active;
    if (!s || s->generation != g || s->phase != PREPARED) return leave(XIAOTAI_MEDIA_STATE);
    s->phase = STARTING;
    s->output_dirty = true;
    s->io = false;
    media_unlock();
    xiaotai_media_status_t result = XIAOTAI_MEDIA_OK;
    if (s->camera) {
        s->video_starting = true;
        result = media_spawn(s, "media_camera", media_camera_task);
        if (!result) {
            media_lock();
            while (s->video_starting) media_pause_locked();
            result = s->video_status;
            media_unlock();
        }
    }
    if (!result) result = media_audio_start(s);
    media_lock();
    if (!result) s->diag = (xiaotai_media_diagnostics_t){.generation = g};
    s->phase = result ? PREPARED : RUNNING;
    if (result) {
        while (s->workers) media_pause_locked();
        media_unlock();
        media_audio_close(s);
        return result;
    }
    return leave(result);
}

xiaotai_media_status_t xiaotai_media_set_capture(uint64_t g, bool transmit)
{
    CONTROL();
    media_session_t *s = active;
    if (!s || g != s->generation || s->phase != RUNNING || !s->mic) return leave(XIAOTAI_MEDIA_STATE);
    if (s->cfg.transmit != transmit) {
        if (transmit) {
            xiaotai_media_status_t result = media_refresh_capture_locked(s);
            if (result) return leave(result);
        }
        ++s->epoch;
        s->cfg.transmit = transmit;
        media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
        lane->ready = false;
        /* Fence publication immediately, but let an admitted device counter
         * sample commit before returning or establishing a fresh baseline. */
        while (lane->busy || s->sampling_overruns) media_pause_locked();
    }
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_flush_playback(uint64_t g)
{
    if (!g) return XIAOTAI_MEDIA_INVALID;
    if (!atomic_load(&initialized)) return XIAOTAI_MEDIA_STATE;
    CONTROL();
    media_session_t *s = active;
    if (!s || g != s->generation || s->phase != RUNNING || !s->cfg.playback) return leave(XIAOTAI_MEDIA_STATE);

    /* Submit copies whole packets under this lock. Keep arrivals after this
     * point, even while the worker is finishing an admitted device write. */
    s->head = s->queued = s->count = 0;
    s->prime_deadline = 0;
    s->flush_pending = true;
    while (s->flush_pending) media_pause_locked();
    return leave(XIAOTAI_MEDIA_OK);
}

xiaotai_media_status_t xiaotai_media_request_key(uint64_t g)
{
    CONTROL();
    if (!active || active->generation != g || active->phase != RUNNING || active->cfg.video != XIAOTAI_VIDEO_H264)
        return leave(XIAOTAI_MEDIA_STATE);
    active->key = true;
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

xiaotai_media_status_t xiaotai_media_play_prompt(uint32_t id)
{
    CONTROL();
    if (!id) return leave(XIAOTAI_MEDIA_INVALID);
    return leave(active ? XIAOTAI_MEDIA_STATE : XIAOTAI_MEDIA_UNSUPPORTED);
}

xiaotai_media_status_t xiaotai_media_stop(uint64_t g, uint32_t ms)
{
    CONTROL();
    media_session_t *s = active;
    if (!s) return leave(g && g == stopped ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_STATE);
    if (g != s->generation || (s->phase != PREPARED && s->phase != RUNNING)) return leave(XIAOTAI_MEDIA_STATE);
    s->phase = STOPPING;
    while (s->lanes[0].busy || s->lanes[1].busy || s->submitting) media_pause_locked();
    s->deadline = ms ? xiaotai_time_us() + (int64_t)ms * 1000 : -1;
    while (s->workers) media_pause_locked();
    active = NULL;
    stopped = g;
    media_unlock();
    media_audio_close(s);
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
    if (!sink || (unsigned)kind > XIAOTAI_FRAME_VIDEO) return XIAOTAI_FRAME_INVALID;
    if (!atomic_load(&initialized)) return XIAOTAI_FRAME_INACTIVE;
    media_lock();
    media_session_t *s = active;
    if (in_sink()) return finish(XIAOTAI_FRAME_AGAIN);
    if (!s || s->generation != g || s->phase != RUNNING ||
        !(kind == XIAOTAI_FRAME_AUDIO ? s->cfg.transmit : s->cfg.video != XIAOTAI_VIDEO_OFF))
        return finish(XIAOTAI_FRAME_INACTIVE);
    media_lane_t *lane = &s->lanes[kind];
    if (!lane->ready || lane->busy) return finish(XIAOTAI_FRAME_AGAIN);
    if (xiaotai_task_borrow_current(&lane->caller)) return finish(XIAOTAI_FRAME_FAILED);
    lane->busy = true;
    lane->ready = false;
    expect_locked(s, kind);
    media_unlock();
    xiaotai_frame_result_t result = sink(g, &lane->frame);
    media_lock();
    if (result != XIAOTAI_FRAME_OK) {
        if (kind == XIAOTAI_FRAME_VIDEO) s->key = true;
        media_add(kind == XIAOTAI_FRAME_VIDEO ? &s->diag.video_drops : &s->diag.audio_drops, 1);
    }
    lane->busy = false;
    return finish(result);
}

xiaotai_frame_result_t xiaotai_media_submit(uint64_t g, const xiaotai_media_frame_t *f)
{
    if (!f || !f->data || !f->size || (unsigned)f->format > XIAOTAI_FRAME_MJPEG) return XIAOTAI_FRAME_INVALID;
    if (!atomic_load(&initialized)) return XIAOTAI_FRAME_INACTIVE;
    media_lock();
    media_session_t *s = active;
    if (in_sink()) return finish(XIAOTAI_FRAME_AGAIN);
    if (!s || g != s->generation || s->phase != RUNNING) return finish(XIAOTAI_FRAME_INACTIVE);
    bool audio = f->format == XIAOTAI_FRAME_PCMA;
    if (!audio) {
        xiaotai_frame_result_t result = media_video_submit_locked(s, f);
        if (result) return finish(result);
    } else {
        if (f->key || f->size > XIAOTAI_PCMA_DOWN_MAX) return finish(XIAOTAI_FRAME_INVALID);
        if (!s->cfg.decode_audio) return finish(XIAOTAI_FRAME_INACTIVE);
        if ((!s->policy && s->count == PLAY_DEPTH) || f->size > s->capacity - s->queued)
            return finish(XIAOTAI_FRAME_AGAIN);
        if (!s->prime_deadline && s->policy == XIAOTAI_PLAYBACK_CONTINUOUS)
            s->prime_deadline = xiaotai_time_us() + 320000;
        unsigned tail = (s->head + s->queued) % s->capacity;
        for (size_t i = 0; i < f->size; i++) {
            s->queue[tail] = f->data[i] | (i + 1 == f->size ? PACKET_END : 0);
            if (++tail == s->capacity) tail = 0;
        }
        s->queued += f->size;
        ++s->count;
    }
    match_locked(s, &s->lanes[audio ? XIAOTAI_FRAME_AUDIO : XIAOTAI_FRAME_VIDEO], f);
    return finish(XIAOTAI_FRAME_OK);
}
