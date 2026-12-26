// SPDX-License-Identifier: MIT
/* The pipeline's existing camera task owns both live and local modes.
 * Only numeric observations survive a sample. */
#include "../stream/stream_internal.h"
#include "xiaotai/media_analysis.h"
#include "xiaotai/framework.h"

static const xiaotai_media_analyzer_t *consumer(void)
{
#ifdef XIAOTAI_MEDIA_IMAGE_ANALYSIS
    return &xiaotai_media_image_analyzer;
#else
    return NULL;
#endif
}

_Static_assert(sizeof(xiaotai_media_observation_t) <= XIAOTAI_EVENT_DATA_MAX, "copied media observation");
_Static_assert(XIAOTAI_MEDIA_REGION_MAX == 12 && XIAOTAI_MEDIA_OBSERVATION_VERSION == 1, "observation v1");

enum {
    VISION_CAMERA_WIDTH = 640,
    VISION_CAMERA_HEIGHT = 480,
    SAMPLE_MS = 250,
    FIRST_FRAME_MS = 10000,
    FRAME_GAP_MS = 2500
};
_Static_assert(VISION_CAMERA_WIDTH > 0 && VISION_CAMERA_HEIGHT > 0 &&
               VISION_CAMERA_WIDTH <= SIZE_MAX / VISION_CAMERA_HEIGHT / 3U, "RGB frame size");
#define PIXELS ((size_t)VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT)
static uint64_t now_ms(void)
{
    return (uint64_t)xiaotai_time_us() / 1000;
}

static uint8_t clip_byte(int n)
{
    return n < 0 ? 0 : n > 255 ? 255 : (uint8_t)n;
}

static void nv12_to_rgb(const uint8_t *nv12, uint8_t *rgb)
{
    const uint8_t *chroma = nv12 + VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT;
    for (unsigned y = 0; y < VISION_CAMERA_HEIGHT; y++) {
        const uint8_t *uv = chroma + y / 2 * VISION_CAMERA_WIDTH;
        for (unsigned x = 0; x < VISION_CAMERA_WIDTH; x += 2) {
            int u = (int)uv[x] - 128, v = (int)uv[x + 1] - 128;
            int r = 409 * v + 128, g = -100 * u - 208 * v + 128, b = 516 * u + 128;
            for (unsigned i = 0; i < 2; i++) {
                int y8 = 298 * ((int)*nv12++ - 16);
                *rgb++ = clip_byte((y8 + r) >> 8);
                *rgb++ = clip_byte((y8 + g) >> 8);
                *rgb++ = clip_byte((y8 + b) >> 8);
            }
        }
    }
}

static int read_rgb(CameraLease *lease, uint8_t *rgb)
{
    const xiaotai_camera_t *cam = lease->device;
    xiaotai_camera_frame_t *frame = &lease->frame;
    int rc = cam->borrow(cam->self, frame);
    if (rc) return rc == XIAOTAI_ERR_NOT_FOUND ? -EAGAIN : -EIO;
    lease->borrowed = true;
    if (frame->format != XIAOTAI_CAMERA_NV12 || frame->width != VISION_CAMERA_WIDTH ||
        frame->height != VISION_CAMERA_HEIGHT || frame->rows != VISION_CAMERA_HEIGHT || frame->size != PIXELS * 3 / 2 ||
        !frame->data)
        rc = -EMSGSIZE;
    else
        nv12_to_rgb(frame->data, rgb);
    if (cam->release(cam->self, frame)) return -EIO;
    lease->borrowed = false;
    return rc;
}
bool xt_observer_available(const xiaotai_camera_t *cam)
{
    const xiaotai_media_analyzer_t *component = consumer();
    return component && component->sample && component->close &&
           cam && cam->open && cam->close && cam->set_power && cam->borrow && cam->release &&
           (cam->desc.formats & XIAOTAI_CAMERA_NV12) && cam->desc.max_width >= VISION_CAMERA_WIDTH &&
           cam->desc.max_height >= VISION_CAMERA_HEIGHT && cam->desc.min_width <= VISION_CAMERA_WIDTH &&
           cam->desc.min_height <= VISION_CAMERA_HEIGHT && (!cam->desc.max_fps || cam->desc.max_fps >= 4);
}

static bool current(Stream *io, unsigned gate)
{
    return !atomic_load(&io->stopped) && gate == atomic_load(&io->video_gate);
}

static bool normalized(float v)
{
    return v >= 0 && v <= 1;
}

static bool valid_result(const xiaotai_media_observation_t *v, uint64_t generation, uint64_t seq, uint64_t at)
{
    const uint32_t allowed = XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS | XIAOTAI_MEDIA_OBSERVATION_CHANGED |
                             XIAOTAI_MEDIA_OBSERVATION_PERIODIC | XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY;
    if (v->version != XIAOTAI_MEDIA_OBSERVATION_VERSION || v->bytes != sizeof(*v) || v->reserved ||
        v->generation != generation || v->sequence != seq || v->sampled_ms != at ||
        v->flags & ~allowed || v->count > XIAOTAI_MEDIA_REGION_MAX ||
        (v->count && !(v->flags & XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY)) ||
        !normalized(v->spatial) || !normalized(v->temporal)) return false;
    for (unsigned i = 0; i < XIAOTAI_MEDIA_REGION_MAX; ++i) {
        const xiaotai_media_region_t *r = &v->regions[i];
        if (i >= v->count) {
            if (r->x0 || r->y0 || r->x1 || r->y1 || r->score) return false;
        } else if (!normalized(r->x0) || !normalized(r->x1) || !normalized(r->y0) ||
                   !normalized(r->y1) || !normalized(r->score) || r->x0 > r->x1 || r->y0 > r->y1) {
            return false;
        }
    }
    return true;
}

/* A failed sensor is reopened at most once. A discontinuity breaks temporal
 * evidence. The consumer runs only after returning the camera loan. */
static xiaotai_media_status_t sample(Stream *io, unsigned gate, uint8_t *rgb, bool *can_retry,
                                      CameraLease *lease)
{
    const xiaotai_camera_t *cam = io->owner->camera;
    const xiaotai_camera_mode_t mode = {
        .format = XIAOTAI_CAMERA_NV12, .width = VISION_CAMERA_WIDTH, .height = VISION_CAMERA_HEIGHT, .fps = 4};
    xiaotai_err_t rc = cam->set_power(cam->self, true);
    if (rc) return media_error(rc);
    lease->powered = true;
    if (current(io, gate)) {
        rc = cam->open(cam->self, &mode);
        lease->close_needed = rc != XIAOTAI_ERR_INVALID_STATE;
    }
    if (rc || !current(io, gate)) {
        if (!xt_camera_close(lease)) {
            *can_retry = false;
            return XIAOTAI_MEDIA_IO;
        }
        return media_error(rc);
    }

    const xiaotai_media_analyzer_t *component = consumer();
    lease->retire = component->close;
    xiaotai_media_status_t status = XIAOTAI_MEDIA_OK;
    xt_camera_ack(io, gate);
    uint64_t deadline = now_ms() + FIRST_FRAME_MS;
    while (current(io, gate)) {
        uint64_t start = now_ms();
        int fetched = read_rgb(lease, rgb);
        if (fetched == -EAGAIN && now_ms() < deadline) {
            (void)xiaotai_signal_take(&io->camera_work, 35);
            continue;
        }
        if (fetched) {
            if (lease->borrowed) *can_retry = false;
            status = XIAOTAI_MEDIA_IO;
            break;
        }
        if (!current(io, gate)) break;
        uint64_t now = now_ms();
        deadline = now + FRAME_GAP_MS;
        /* The sole camera worker lends only its conversion buffer.
         * Gate changes wait for this worker. Stale queued events are
         * rejected by the owner using the capture generation. */
        if (io->sequence == UINT64_MAX) {
            *can_retry = false;
            status = XIAOTAI_MEDIA_IO;
            break;
        }
        xiaotai_media_observation_t result = {
            .version = XIAOTAI_MEDIA_OBSERVATION_VERSION, .bytes = sizeof(result),
            .generation = io->owner->generation, .sequence = ++io->sequence, .sampled_ms = now
        };
        xiaotai_media_status_t rc_sample = component->sample(
            &lease->analysis, rgb, PIXELS * 3U, VISION_CAMERA_WIDTH, VISION_CAMERA_HEIGHT, &result);
        if (rc_sample) {
            *can_retry = false;
            status = rc_sample;
            break;
        }
        if (!current(io, gate)) break;
        if (!valid_result(&result, io->owner->generation, io->sequence, now)) {
            *can_retry = false;
            status = XIAOTAI_MEDIA_INVALID;
            break;
        }
        (void)xiaotai_event_emit(XIAOTAI_EVENT_MEDIA_OBSERVATION, NULL, &result, sizeof(result));
        if (!current(io, gate)) break;
        uint64_t elapsed = now_ms() - start;
        (void)xiaotai_signal_take(&io->camera_work, elapsed < SAMPLE_MS ? SAMPLE_MS - (unsigned)elapsed : 1);
    }

    if (!xt_camera_close(lease)) {
        *can_retry = false;
        status = XIAOTAI_MEDIA_IO;
    }
    return status;
}

xiaotai_media_status_t xt_observe(Stream *io, unsigned gate, CameraLease *lease)
{
    if (!xt_observer_available(lease->device)) return XIAOTAI_MEDIA_UNSUPPORTED;
    uint8_t *rgb = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, PIXELS * 3);
    if (!rgb) return XIAOTAI_MEDIA_NO_MEMORY;
    bool retry = true;
    xiaotai_media_status_t status = sample(io, gate, rgb, &retry, lease);
    if (status && retry && current(io, gate)) {
        /* Signal a gap even if the reopen finishes within one sampling interval. */
        if (io->sequence != UINT64_MAX) ++io->sequence;
        (void)xiaotai_signal_take(&io->camera_work, SAMPLE_MS);
        if (current(io, gate)) status = sample(io, gate, rgb, &retry, lease);
    }
    xiaotai_mem_free(rgb);
    return retry && !current(io, gate) ? XIAOTAI_MEDIA_OK : status;
}
