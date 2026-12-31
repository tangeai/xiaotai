// SPDX-License-Identifier: MIT
/* Stream v1 adapter for the integrated driver. Control transitions are
 * serialized by the shared audio group. Each active channel has one worker. */
#include "av_driver.h"
#include "stream_private.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <errno.h>
#include <stdatomic.h>
#include <pthread.h>
#include <math.h>

enum { PCM_MAX = XT_PCM_BYTES / sizeof(int16_t), AVC_MAX = XT_AVC_BYTES, DRIVER_READ_MS = 40 };
_Static_assert(XT_NV12_BYTES <= XT_AVC_BYTES, "camera capability must cover both formats");
static xiaotai_stream_t mic, speaker, camera;
static int16_t samples[PCM_MAX];
static xt_audio_meta_t block;
/* submit borrows one buffer. The playback owner starts hardware I/O in
 * wait so the original remaining budget also bounds the driver call. */
static const int16_t *pending_pcm;
static unsigned pending_frames;
/* Each part has one worker. Only first-open and last-close are shared. */
static pthread_mutex_t pcm_control = PTHREAD_MUTEX_INITIALIZER;
/* Last-close may have stopped PCM but failed to restore a previous owner.
 * Keep its handle until close is retried. Never shut the group down twice. */
static xiaotai_stream_t *detached_pcm;
static uint8_t *image;
static bool frame_key;
static atomic_bool request_key;

static xiaotai_err_t from_driver(int rc)
{
    if (!rc) return XIAOTAI_OK;
    if (rc == -EAGAIN || rc == -ETIMEDOUT) return XIAOTAI_ERR_TIMEOUT;
    if (rc == -ENOMEM) return XIAOTAI_ERR_NO_MEM;
    if (rc == -EINVAL) return XIAOTAI_ERR_INVALID_ARG;
    if (rc == -EBUSY) return XIAOTAI_ERR_BUSY;
    return XIAOTAI_FAIL;
}

static xiaotai_err_t speaker_control(xiaotai_stream_t *s)
{
    if (s != &speaker) return XIAOTAI_ERR_INVALID_ARG;
    return s->config.mode && !s->closing ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

static xiaotai_err_t set_volume(xiaotai_stream_t *s, uint32_t percent)
{
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t error = speaker_control(s);
    return error ? error : from_driver(xt_port_av()->volume((int)percent));
}

static xiaotai_err_t discard(xiaotai_stream_t *s)
{
    xiaotai_err_t error = speaker_control(s);
    return error ? error : from_driver(xt_port_av()->flush());
}

static xiaotai_err_t observe(xiaotai_loan_t *loan, xiaotai_pcm_observation_t *out)
{
    if (!out || loan != &mic.loan) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!loan->live || mic.closing) return XIAOTAI_ERR_INVALID_STATE;
    if (block.event_error == -ENOTSUP) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (block.event_error) return from_driver(block.event_error);
    const double level = (double)block.db * 1000.0;
    if (!isfinite(level) || level < INT32_MIN || level > INT32_MAX)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    *out = (xiaotai_pcm_observation_t){.struct_size = out->struct_size,
        .event = !!block.event, .loud = !!block.loud, .level_mdb = (int32_t)level};
    return XIAOTAI_OK;
}

static xiaotai_err_t request_keyframe(xiaotai_stream_t *s)
{
    if (s != &camera) return XIAOTAI_ERR_INVALID_ARG;
    if (!s->config.mode || s->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (s->config.format != XIAOTAI_FORMAT_H264) return XIAOTAI_ERR_NOT_SUPPORTED;
    request_key = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t keyframe(xiaotai_loan_t *loan, uint32_t *out)
{
    if (!out || loan != &camera.loan) return XIAOTAI_ERR_INVALID_ARG;
    if (!loan->live || camera.closing) return XIAOTAI_ERR_INVALID_STATE;
    if (camera.config.format != XIAOTAI_FORMAT_H264) return XIAOTAI_ERR_NOT_SUPPORTED;
    *out = frame_key;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_pcm_locked(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                               uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    const bool raw = cfg->mode == XIAOTAI_PCM_CAPTURE_UNPROCESSED;
    if (cfg->endpoint || cfg->format != XIAOTAI_FORMAT_S16LE || cfg->channels != 1 ||
        cfg->rate_hz != 16000 || cfg->width || cfg->height ||
        (!raw && cfg->mode != XIAOTAI_PCM_CAPTURE && cfg->mode != XIAOTAI_PCM_PLAYBACK))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_stream_t *s = cfg->mode == XIAOTAI_PCM_PLAYBACK ? &speaker : &mic;
    /* Changing the signal path requires a full input close. In particular,
     * never let an output owner inherit a capture path without AEC. */
    if ((raw && speaker.config.mode) || mic.config.mode == XIAOTAI_PCM_CAPTURE_UNPROCESSED)
        return XIAOTAI_ERR_BUSY;
    if (s->config.mode || detached_pcm) return XIAOTAI_ERR_BUSY;
    if (!mic.config.mode && !speaker.config.mode) {
        const xt_av_ops_t *av = xt_port_av();
        if (raw && !av->open_unprocessed) return XIAOTAI_ERR_NOT_SUPPORTED;
        int rc = raw ? av->open_unprocessed() : av->open();
        if (rc) return from_driver(rc);
    }
    return xt_start(s, cfg, out, alignment, 2);
}

static xiaotai_err_t open_pcm(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                              uint32_t *alignment)
{
    pthread_mutex_lock(&pcm_control);
    xiaotai_err_t rc = open_pcm_locked(cfg, out, alignment);
    pthread_mutex_unlock(&pcm_control);
    return rc;
}

static xiaotai_err_t open_camera(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                  uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint || cfg->mode != XIAOTAI_CAMERA_CAPTURE || cfg->channels || cfg->rate_hz)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    bool raw = cfg->format == XIAOTAI_FORMAT_NV12;
    if (raw) {
        if (cfg->width != XT_NV12_WIDTH || cfg->height != XT_NV12_HEIGHT)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else {
        if (cfg->format != XIAOTAI_FORMAT_H264) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (cfg->width != 1280 || cfg->height != 720) {
            bool portrait = cfg->width == 720 && cfg->height == 960;
            if (!portrait && (cfg->width != 960 || cfg->height != 720)) return XIAOTAI_ERR_NOT_SUPPORTED;
            const xt_av_ops_t *av = xt_port_av();
            /* Older landscape-only drivers do not advertise exact sizes. */
            if ((av->video_portrait ? av->video_portrait() : 0) != (int)portrait)
                return XIAOTAI_ERR_NOT_SUPPORTED;
        }
    }
    if (camera.config.mode) return XIAOTAI_ERR_BUSY;
    image = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, raw ? XT_NV12_BYTES : AVC_MAX);
    if (!image) return XIAOTAI_ERR_NO_MEM;
    if (!raw) {
        int rc = xt_port_av()->video_open(cfg->width != 1280);
        if (rc) {
            xiaotai_mem_free(image);
            image = NULL;
            return from_driver(rc);
        }
    }
    request_key = true;
    return xt_start(&camera, cfg, out, alignment, 1);
}

/* Keep the hardware wait bounded. Renew a slice only after an explicit
 * not-ready result. A poll always attempts exactly once. NV12 only polls
 * while holding the camera lock, so sleep outside it between attempts. */
static bool retry_io(int rc, int64_t start, uint32_t ms, uint32_t *left)
{
    if (!ms || rc != -EAGAIN) return false;
    int64_t elapsed = xiaotai_time_us() - start;
    if (elapsed < 0 || (ms != UINT32_MAX && elapsed >= (int64_t)ms * 1000)) return false;
    xiaotai_delay_ms(1);
    elapsed = xiaotai_time_us() - start;
    if (elapsed < 0) return false;
    if (ms == UINT32_MAX) return true;
    uint64_t used = ((uint64_t)elapsed + 999u) / 1000u;
    if (used >= ms) return false;
    *left = ms - (uint32_t)used;
    return true;
}

static xiaotai_err_t acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                             xiaotai_buffer_t *info, uint32_t ms)
{
    if ((s != &mic && s != &camera) || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!s->config.mode || s->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (s->loan.live) return XIAOTAI_ERR_BUSY;
    int64_t start = xiaotai_time_us();
    uint32_t left = ms;
    int rc;
    xiaotai_buffer_t b = {.struct_size = info->struct_size, .width = s->config.width,
                           .height = s->config.height};
    if (s == &mic) {
        block = (xt_audio_meta_t){0};
        do {
            int wait_ms = left > DRIVER_READ_MS ? DRIVER_READ_MS : (int)left;
            rc = xt_port_av()->read(samples, PCM_MAX, &block, 1, wait_ms);
        } while (retry_io(rc, start, ms, &left));
        if (rc) return from_driver(rc);
        if (!block.samples || block.samples > PCM_MAX) return XIAOTAI_ERR_INVALID_SIZE;
        b.timestamp_us = block.pts_us;
        b.bytes = block.samples * sizeof(*samples);
        b.capacity = sizeof(samples);
        *data = (const uint8_t *)samples;
    } else if (s->config.format == XIAOTAI_FORMAT_NV12) {
        do {
            rc = xt_port_av()->nv12(image);
        } while (retry_io(rc, start, ms, &left));
        if (rc) return from_driver(rc);
        b.timestamp_us = (uint64_t)xiaotai_time_us();
        b.bytes = b.capacity = XT_NV12_BYTES;
        b.stride = XT_NV12_WIDTH;
        frame_key = false;
        *data = image;
    } else {
        xt_video_meta_t frame = {0};
        bool key = atomic_exchange(&request_key, false);
        do {
            int wait_ms = left > DRIVER_READ_MS ? DRIVER_READ_MS : (int)left;
            rc = xt_port_av()->video(image, AVC_MAX, &frame, key, wait_ms);
        } while (retry_io(rc, start, ms, &left));
        if (rc) {
            /* A timeout cannot acknowledge a request. On a damaged picture
             * restart the reference chain. Never clear a concurrent request. */
            if (key || (rc != -EAGAIN && rc != -ETIMEDOUT)) request_key = true;
            return from_driver(rc);
        }
        if (!frame.size || frame.size > AVC_MAX) {
            request_key = true;
            return XIAOTAI_ERR_INVALID_SIZE;
        }
        b.timestamp_us = frame.pts_us;
        b.bytes = frame.size;
        b.capacity = AVC_MAX;
        frame_key = frame.key;
        *data = image;
    }
    *info = b;
    s->loan.live = true;
    *loan = &s->loan;
    return XIAOTAI_OK;
}

static xiaotai_err_t release(xiaotai_loan_t *loan)
{
    if (loan != &mic.loan && loan != &camera.loan) return XIAOTAI_ERR_INVALID_ARG;
    if (!loan->live) return XIAOTAI_ERR_INVALID_STATE;
    loan->live = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t play(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *info,
    const uint8_t *ref, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    if (s != &speaker || (uintptr_t)input % 2) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xt_submit_check(s, input, info, ref, output, capacity, job);
    if (rc) return rc;
    if (info->height || info->width || info->stride || info->x || info->y)
        return XIAOTAI_ERR_INVALID_ARG;
    if (info->capacity > XT_PCM_BYTES || info->bytes % sizeof(*pending_pcm)) return XIAOTAI_ERR_INVALID_SIZE;
    pending_pcm = (const int16_t *)input;
    pending_frames = info->bytes / sizeof(*pending_pcm);
    return xt_complete(s, job, XIAOTAI_OK);
}

static xiaotai_err_t wait_play(xiaotai_job_t *job, uint32_t ms,
                               xiaotai_err_t *result, uint32_t *produced)
{
    if (job != &speaker.job || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->live) return XIAOTAI_ERR_INVALID_STATE;
    /* Only EAGAIN guarantees that no sample was accepted. Never resubmit a
     * partial or timed-out write. Return its final result separately. */
    int64_t start = xiaotai_time_us();
    uint32_t left = ms;
    int rc;
    do {
        rc = xt_port_av()->write(pending_pcm, pending_frames, 0, left > 100 ? 100 : (int)left);
    } while (retry_io(rc, start, ms, &left));
    job->result = from_driver(rc);
    pending_pcm = NULL;
    pending_frames = 0;
    return xt_wait(job, ms, result, produced);
}

static xiaotai_err_t cancel_play(xiaotai_job_t *job, uint32_t ms)
{
    if (job != &speaker.job) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->live) return XIAOTAI_ERR_INVALID_STATE;
    pending_pcm = NULL;
    pending_frames = 0;
    return xt_cancel(job, ms);
}

static xiaotai_err_t close_stream(xiaotai_stream_t *s, uint32_t ms)
{
    (void)ms;
    if (s != &mic && s != &speaker && s != &camera) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xt_stop(s);
    if (rc) return rc;
    if (s == &camera) {
        if (s->config.format == XIAOTAI_FORMAT_NV12) xt_port_av()->nv12_close();
        else xt_port_av()->video_close();
        xiaotai_mem_free(image);
        image = NULL;
        *s = (xiaotai_stream_t){0};
        return XIAOTAI_OK;
    }
    pthread_mutex_lock(&pcm_control);
    if (detached_pcm == s) {
        detached_pcm = NULL;
    } else if (!(s == &mic ? speaker.config.mode : mic.config.mode)) {
        rc = from_driver(xt_port_av()->close());
        /* Driver close has already released hardware on every return.
         * BUSY is reserved for an actual pending job or loan above. */
        if (rc == XIAOTAI_ERR_BUSY) rc = XIAOTAI_FAIL;
        if (rc) detached_pcm = s;
    }
    if (!rc) *s = (xiaotai_stream_t){0};
    pthread_mutex_unlock(&pcm_control);
    return rc;
}

const xiaotai_pcm_control_ops_t xt_linux_pcm_ops = {
    .stream = {.open = open_pcm, .acquire = acquire, .release = release,
               .submit = play, .wait = wait_play, .cancel = cancel_play, .close = close_stream},
    .set_volume = set_volume, .discard = discard, .observe = observe
};

const xiaotai_camera_control_ops_t xt_linux_camera_ops = {
    .stream = {.open = open_camera, .acquire = acquire, .release = release, .close = close_stream},
    .request_keyframe = request_keyframe, .is_keyframe = keyframe
};
