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

enum { PCM_MAX = 4096, AVC_MAX = 2 * 1024 * 1024, DRIVER_READ_MS = 40 };
static xiaotai_stream_t mic, speaker, camera;
static int16_t samples[PCM_MAX];
static xt_audio_meta_t block;
static atomic_int detect;
static atomic_uint output_mode;
/* Each part has one worker. Only first-open and last-close are shared. */
static pthread_mutex_t pcm_control = PTHREAD_MUTEX_INITIALIZER;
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

int xt_av_recover(void) { return xt_port_av()->recover(); }
int xt_av_volume(void) { return xt_port_av()->get_volume(); }
xiaotai_err_t xt_av_set_volume(unsigned percent)
{
    return percent > 100 ? XIAOTAI_ERR_INVALID_ARG : from_driver(xt_port_av()->volume(percent));
}
void xt_av_flush(void) { (void)xt_port_av()->flush(); }
void xt_pcm_output_mode(int boost, unsigned ms)
{
    atomic_store(&output_mode, (boost ? 256u : 0u) | (ms > 100 ? 100u : ms));
}
void xt_pcm_detect(int enabled) { detect = enabled; }
void xt_pcm_capture_info(xt_audio_meta_t *meta) { if (meta) *meta = block; }
int xt_camera_portrait(void)
{
    const xt_av_ops_t *d = xt_port_av();
    return d->video_portrait && d->video_portrait() > 0;
}
void xt_camera_request_key(void) { request_key = true; }
int xt_camera_frame_key(void) { return frame_key; }

static xiaotai_err_t open_pcm_locked(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                               uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint || cfg->format != XIAOTAI_FORMAT_S16LE || cfg->channels != 1 ||
        cfg->rate_hz != 16000 || cfg->width || cfg->height ||
        (cfg->mode != XIAOTAI_PCM_CAPTURE && cfg->mode != XIAOTAI_PCM_PLAYBACK))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_stream_t *s = cfg->mode == XIAOTAI_PCM_CAPTURE ? &mic : &speaker;
    if (s->config.mode) return XIAOTAI_ERR_BUSY;
    if (!mic.config.mode && !speaker.config.mode) {
        int rc = xt_port_av()->open();
        if (rc) return from_driver(rc);
        xt_pcm_output_mode(0, 100);
        detect = 0;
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
    bool raw = cfg->format == XT_FORMAT_NV12;
    if (raw) {
        if (cfg->width != XT_NV12_WIDTH || cfg->height != XT_NV12_HEIGHT)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else if (cfg->format != XIAOTAI_FORMAT_H264 || cfg->height != 720 ||
               (cfg->width != 960 && cfg->width != 1280)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (camera.config.mode) return XIAOTAI_ERR_BUSY;
    image = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, raw ? XT_NV12_BYTES : AVC_MAX);
    if (!image) return XIAOTAI_ERR_NO_MEM;
    if (!raw) {
        int rc = xt_port_av()->video_open(cfg->width == 960);
        if (rc) {
            xiaotai_mem_free(image);
            image = NULL;
            return from_driver(rc);
        }
    }
    request_key = true;
    return xt_start(&camera, cfg, out, alignment, 1);
}

static xiaotai_err_t acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                             xiaotai_buffer_t *info, uint32_t ms)
{
    if ((s != &mic && s != &camera) || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!s->config.mode || s->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (s->loan.live) return XIAOTAI_ERR_BUSY;
    /* The driver ABI polls NV12. Its other reads have a fixed budget. */
    if (s->config.format != XT_FORMAT_NV12 && ms < DRIVER_READ_MS) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_buffer_t b = {.struct_size = info->struct_size, .width = s->config.width,
                           .height = s->config.height};
    if (s == &mic) {
        block = (xt_audio_meta_t){0};
        int rc = xt_port_av()->read(samples, PCM_MAX, &block, detect);
        if (rc) return from_driver(rc);
        if (!block.samples || block.samples > PCM_MAX) return XIAOTAI_ERR_INVALID_SIZE;
        b.timestamp_us = block.pts_us;
        b.bytes = block.samples * sizeof(*samples);
        b.capacity = sizeof(samples);
        *data = (const uint8_t *)samples;
    } else if (s->config.format == XT_FORMAT_NV12) {
        int rc = xt_port_av()->nv12(image);
        if (rc) return from_driver(rc);
        b.timestamp_us = (uint64_t)xiaotai_time_us();
        b.bytes = b.capacity = XT_NV12_BYTES;
        b.stride = XT_NV12_WIDTH;
        frame_key = false;
        *data = image;
    } else {
        xt_video_meta_t frame = {0};
        int rc = xt_port_av()->video(image, AVC_MAX, &frame, atomic_exchange(&request_key, false));
        if (rc) return from_driver(rc);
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
    if (info->bytes > 3840 || info->bytes % 2) return XIAOTAI_ERR_INVALID_SIZE;
    unsigned mode = atomic_load(&output_mode);
    int result = xt_port_av()->write((const int16_t *)input, info->bytes / 2, mode >> 8, mode & 255u);
    return xt_complete(s, job, from_driver(result));
}

static xiaotai_err_t close_stream(xiaotai_stream_t *s, uint32_t ms)
{
    (void)ms;
    if (s != &mic && s != &speaker && s != &camera) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xt_stop(s);
    if (rc) return rc;
    if (s == &camera) {
        if (s->config.format == XT_FORMAT_NV12) xt_port_av()->nv12_close();
        else xt_port_av()->video_close();
        xiaotai_mem_free(image);
        image = NULL;
        *s = (xiaotai_stream_t){0};
        return XIAOTAI_OK;
    }
    /* BUSY above means the caller must return a loan/job and retry. Below
     * the driver has detached PCM even if the OEM service failed to resume.
     * A restore error must neither retain the slot nor look like a live loan. */
    pthread_mutex_lock(&pcm_control);
    if (!(s == &mic ? speaker.config.mode : mic.config.mode)) {
        rc = from_driver(xt_port_av()->close());
        if (rc == XIAOTAI_ERR_BUSY) rc = XIAOTAI_FAIL;
    }
    *s = (xiaotai_stream_t){0};
    pthread_mutex_unlock(&pcm_control);
    return rc;
}

const xiaotai_pcm_ops_t *xiaotai_port_pcm(void)
{
    static const xiaotai_pcm_ops_t ops = {.open = open_pcm, .acquire = acquire, .release = release,
        .submit = play, .wait = xt_wait, .cancel = xt_cancel, .close = close_stream};
    return &ops;
}

const xiaotai_camera_ops_t *xiaotai_port_camera(void)
{
    static const xiaotai_camera_ops_t ops = {.open = open_camera, .acquire = acquire,
        .release = release, .close = close_stream};
    return &ops;
}
