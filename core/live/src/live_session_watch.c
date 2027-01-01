// SPDX-License-Identifier: MIT
/* Local listening, scene analysis and speech share the single media
 * controller with calls. The lease stays owned until actual device close,
 * even after a failed prepare, cancellation or a late grant. */
#include "live_session_internal.h"

#if LIVE_WATCH_WORKER
#include "live_local_runtime.h"
#include "xiaotai/port/mem.h"
#include <stdatomic.h>

typedef struct {
    uint64_t gen;
    live_watch_config_t config;
    uint8_t *wav;
    size_t size;
    xiaotai_media_status_t result;
    bool close, playing, prepared, live;
} watch_job_t;

static struct {
    live_lease_t lease;
    uint64_t view;
    bool requested, inbound, busy, returning;
    int64_t retry;
    uint32_t guide_timer;
    xiaotai_err_t error;
    watch_job_t job;
    atomic_bool complete, canceled;
} path;

static xiaotai_err_t media_error(xiaotai_media_status_t status)
{
    switch (status) {
    case XIAOTAI_MEDIA_OK:
        return XIAOTAI_OK;
    case XIAOTAI_MEDIA_UNSUPPORTED:
        return XIAOTAI_ERR_NOT_SUPPORTED;
    case XIAOTAI_MEDIA_BUSY:
        return XIAOTAI_ERR_BUSY;
    case XIAOTAI_MEDIA_NO_MEMORY:
        return XIAOTAI_ERR_NO_MEM;
    case XIAOTAI_MEDIA_TIMEOUT:
        return XIAOTAI_ERR_TIMEOUT;
    default:
        return XIAOTAI_FAIL;
    }
}

static void wipe_clip(watch_job_t *j)
{
    if (!j->wav) return;
    xiaotai_live_wipe(j->wav, j->size);
    xiaotai_mem_free(j->wav);
    j->wav = NULL;
    j->size = 0;
}

static xiaotai_media_status_t open_path(watch_job_t *j)
{
    const live_watch_config_t *p = &j->config;
    const bool mic = p->threshold || p->samples;
    xiaotai_media_config_t config = {.capture = mic,
                                     .decode_audio = j->playing,
                                     .playback = j->playing,
                                     .video = p->camera && !mic ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF};
    if (atomic_load(&path.canceled)) return XIAOTAI_MEDIA_STATE;
    xiaotai_media_status_t rc = xiaotai_media_prepare(j->gen, &config);
    if (rc) return rc;
    j->prepared = true;
    if (mic) {
        const xiaotai_media_local_options_t opts = {.version = XIAOTAI_MEDIA_LOCAL_VERSION,
                                                    .bytes = sizeof(opts),
                                                    .flags = (p->threshold ? XIAOTAI_MEDIA_LOCAL_SCORES : 0) |
                                                             (p->samples ? XIAOTAI_MEDIA_LOCAL_CLIPS : 0),
                                                    .threshold_ppm = p->threshold,
                                                    .max_samples = p->samples,
                                                    .holdoff_ms = p->holdoff};
        rc = xiaotai_media_enable_local(j->gen, &opts);
    }
    if (!rc && p->camera) rc = xiaotai_media_set_inputs(j->gen, false, XIAOTAI_MEDIA_CAMERA_OBSERVE);
    if (atomic_load(&path.canceled)) return XIAOTAI_MEDIA_STATE;
    if (!rc) rc = xiaotai_media_start(j->gen);
#if LIVE_LOCAL_WORKERS
    if (!rc && j->playing) {
        /* Retire this prompt as soon as its first pass has played. Never
         * put decoded audio into a network or microphone pipeline. */
        rc = xiaotai_media_load_prompt(1, j->wav, j->size);
        if (!rc && !atomic_load(&path.canceled)) rc = xiaotai_media_mix_start(j->gen, 1, 1, UINT32_MAX);
    }
#endif
    return rc;
}

static void close_path(watch_job_t *j)
{
    if (!j->prepared) return;
    xiaotai_media_status_t rc = xiaotai_media_stop(j->gen, 0);
    if (rc == XIAOTAI_MEDIA_BUSY) {
        j->result = rc;
        return;
    }
    j->prepared = j->live = false;
    if (!j->result) j->result = rc;
#if LIVE_LOCAL_WORKERS
    if (j->playing) (void)xiaotai_media_load_prompt(0, NULL, 0);
#endif
}

void live_watch_worker(void)
{
    watch_job_t *j = &path.job;
    if (!j->close) {
        j->result = open_path(j);
        wipe_clip(j);
        j->live = !j->result;
    }
    if (j->close || j->result || atomic_load(&path.canceled)) close_path(j);
    atomic_store(&path.complete, true);
#ifdef XT_LIVE_WAKE
    live_wake_worker_done();
#else
    live_local_tick();
#endif
}

static bool queue_io(bool close)
{
    const live_ai_io_op_t op = {.kind = LIVE_LOCAL_MEDIA};
    path.job.close = close;
    path.job.result = XIAOTAI_MEDIA_OK;
    atomic_store(&path.complete, false);
    path.busy = true;
    if (!live_sess_enqueue_ai_io(&op)) return true;
    path.busy = false;
    return false;
}

bool live_watch_owned_locked(void)
{
    return path.lease.active;
}

bool live_watch_defer_locked(uint64_t passive, bool incoming)
{
    if (!path.lease.active) return false;
    /* A connected inbound peer takes precedence over an application request.
     * Do not replay a late event against a different listen session. */
    if (incoming || !path.inbound) {
        path.view = passive;
        path.inbound = incoming;
        path.requested = true;
    }
    live_watch_relinquish_owner();
    return true;
}

void live_watch_relinquish_owner(void)
{
    if (!path.lease.active) return;
    path.returning = true;
    atomic_store(&path.canceled, true);
}

void live_watch_lease_owner(const xiaotai_lease_event_t *ev)
{
    if (path.lease.active && ev->key.id == path.lease.key.id && ev->key.generation == path.lease.key.generation &&
        (ev->change == XIAOTAI_LEASE_RETURN_REQUESTED || ev->change == XIAOTAI_LEASE_RECLAIMED)) {
        live_watch_relinquish_owner();
        live_local_tick();
    }
}

static bool holding(void)
{
    xiaotai_lease_snapshot_t s = {0};
    return !xiaotai_lease_snapshot(path.lease.key, &s) && s.held == path.lease.mask && !s.pending && !s.returning &&
           !s.recovering;
}

uint32_t live_watch_passive_mask_owner(void)
{
    return path.lease.active && !path.job.playing && holding() ? path.lease.mask : 0;
}

static void disarm_guide_retry(void)
{
    if (path.guide_timer) xiaotai_timer_cancel(path.guide_timer);
    path.guide_timer = 0;
}

static void retry_guide(void *ctx)
{
    (void)ctx;
    path.guide_timer = 0;
    live_local_tick();
    /* The owner queue may itself be full. No periodic tick is required. */
    live_lock_acquire();
    const bool retry = g_live.registered && !g_live_variant.local_stopping && !g_live_variant.local_tick_pending;
    live_lock_release();
    if (retry) (void)xiaotai_timer_start(10, retry_guide, NULL, &path.guide_timer);
}

static bool acquire(const live_watch_config_t *cfg, bool playing)
{
    uint32_t resources = playing ? XIAOTAI_RESOURCE_AUDIO_OUT : 0;
    if (cfg->camera) resources |= XIAOTAI_RESOURCE_CAMERA;
    /* Sensor-only video and voice share the same capture engine. Reserve
     * its input slot for arbitration without opening a microphone. */
    if (cfg->threshold || cfg->samples || cfg->camera) resources |= XIAOTAI_RESOURCE_AUDIO_IN;
    if (!resources) return false;
    live_lock_acquire();
    uint64_t gen = 0;
    if (!live_observation_busy_locked()) {
        if (!view_is_standby(g_live.view.role))
            gen = live_alloc_rtc_gen_locked(live_alloc_gen_locked());
        else if (g_live_variant.local_media_next && g_live_variant.local_media_next < g_live.fg_rtc_gen)
            gen = g_live_variant.local_media_next++;
    }
    live_lock_release();
    if (!gen) return false;
    /* Do not schedule open_path or borrow asset 1 until the owner has
     * erased the retired guide. Re-evaluate demand after the handoff. */
    const live_guide_stop_t stop = live_guide_cancel_owner();
    if (stop == GUIDE_PENDING) {
        if (!path.guide_timer) (void)xiaotai_timer_start(10, retry_guide, NULL, &path.guide_timer);
        return false;
    }
    disarm_guide_retry();
    if (stop == GUIDE_RETIRED) {
        retry_guide(NULL);
        return false;
    }
    const xiaotai_lease_request_t request = {.name = "observe",
                                             .generation = gen,
                                             .resources = resources,
                                             .may_preempt = false,
                                             .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US};
    xiaotai_lease_key_t key = {0};
    if (xiaotai_lease_request(&request, &key)) return false;
    /* The reset waiter reads active under this same lock. */
    live_lock_acquire();
    path.lease = (live_lease_t){.key = key, .mask = resources, .active = true};
    live_lock_release();
    path.job = (watch_job_t){.gen = gen, .config = *cfg, .playing = playing};
    path.returning = false;
    atomic_store(&path.canceled, false);
    if (holding() && (!playing || live_sound_take_owner(&path.job.wav, &path.job.size)) && queue_io(false))
        return true;
    wipe_clip(&path.job);
    if (playing) live_sound_done_owner(XIAOTAI_ERR_BUSY);
    live_sess_lease_release_owner(&path.lease);
    return false;
}

/* Once a worker has finished, no more control reads occur until the owner
 * schedules a close. A sensor clip is copied or rejected before that point. */
static void release_path(void)
{
    wipe_clip(&path.job);
    if (path.job.playing) live_sound_done_owner(media_error(path.job.result));
    live_sess_lease_release_owner(&path.lease);
    path.job = (watch_job_t){0};
    path.returning = false;
    live_ring_start_owner(); /* Recheck the current invitation after asynchronous close. */
}

static bool unchanged(const live_watch_config_t *p)
{
    const live_watch_config_t *q = &path.job.config;
    return p->camera == q->camera && p->threshold == q->threshold && p->samples == q->samples &&
           p->holdoff == q->holdoff;
}

static void poll_local(live_watch_status_t *s)
{
    const watch_job_t *j = &path.job;
    s->playing = j->playing;
    s->gen = j->gen;
    s->config = j->config;
#if LIVE_LOCAL_WORKERS
    if (j->playing) {
        bool drained = false;
        uint64_t completed = 0;
        s->error = media_error(xiaotai_media_playback_progress(j->gen, false, &drained, &completed));
        if (completed) live_watch_relinquish_owner();
        return;
    }
#endif
    if (!s->config.samples && !s->config.threshold) return;
    s->error = media_error(xiaotai_media_get_local_status(j->gen, &s->local));
#if LIVE_LOCAL_WORKERS
    if (s->error || !s->local.ready_clips || !s->config.samples) return;
    xiaotai_media_local_clip_t clip = {0};
    xiaotai_media_status_t result = xiaotai_media_take_local_clip(j->gen, &clip);
    if (!result) {
        live_sound_submit_owner(&clip);
        result = xiaotai_media_return_local_clip(j->gen, &clip);
    }
    if (result != XIAOTAI_MEDIA_BUSY) s->error = media_error(result);
#endif
}

static void resume_view(void)
{
    bool inbound = path.inbound;
    path.inbound = path.requested = false;
    live_watch_resume_owner(path.view, inbound);
}

void live_watch_tick_owner(const live_watch_config_t *cfg, live_watch_status_t *s)
{
    const int64_t now = xiaotai_time_us();
    const bool playing = live_sound_playback_owner();
    *s = (live_watch_status_t){.error = now < path.retry ? path.error : XIAOTAI_OK};
    if (path.lease.active) {
        if (!holding()) live_watch_relinquish_owner();
        if (path.busy) {
            if (!atomic_load(&path.complete)) return;
            path.busy = false;
#ifdef XT_LIVE_WAKE
            /* A failed close invalidates a pending voice start. */
            if (path.job.close && path.job.result) s->error = media_error(path.job.result);
#endif
            if (path.job.result && !path.returning) {
                s->error = path.error = media_error(path.job.result);
                path.retry = now + 2000000;
            }
        }
        if (!path.job.prepared) {
            release_path();
        } else {
            if (!path.job.live || (path.job.playing ? !live_sound_valid_owner() : (playing || !unchanged(cfg))))
                live_watch_relinquish_owner();
            if (!path.returning) {
                poll_local(s);
                if (s->error) {
                    path.error = s->error;
                    path.retry = now + 2000000;
                    live_watch_relinquish_owner();
                }
            }
            if (path.returning) (void)queue_io(true);
            return;
        }
    }
    if (path.requested) {
        resume_view();
        return;
    }
    if (now < path.retry) return;
    if (live_sound_playback_owner()) {
        const live_watch_config_t empty = {0};
        (void)acquire(&empty, true);
    } else {
        (void)acquire(cfg, false);
    }
}

/* After admission is sealed on the owner, the framework's stop handler
 * waits for existing workers. A queued job may be discarded on reset. */
void live_watch_reset_owner(void)
{
    disarm_guide_retry();
    path.inbound = path.requested = false;
    live_watch_relinquish_owner();
#if LIVE_LOCAL_WORKERS
    if (!path.busy && path.job.prepared) (void)queue_io(true);
#endif
}

void live_watch_quiesced(void)
{
#ifdef XT_LIVE_WAKE
    /* Reset joins the worker before entering here on the owner. */
    if (xiaotai_framework_active() && !xiaotai_on_owner()) return;
    disarm_guide_retry();
#else
    path.guide_timer = 0;
#endif
    close_path(&path.job);
#ifdef XT_LIVE_WAKE
    if (path.job.prepared) return; /* BUSY: keep the lease for the next fence. */
    live_sess_lease_release_owner(&path.lease);
#endif
    wipe_clip(&path.job);
    path.job = (watch_job_t){0};
#ifndef XT_LIVE_WAKE
    path.lease = (live_lease_t){0};
#endif
    path.busy = path.returning = path.requested = path.inbound = false;
    path.retry = 0;
    path.error = XIAOTAI_OK;
}
#endif
