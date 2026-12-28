// SPDX-License-Identifier: MIT
#include "streams_idf.h"
#include "xiaotai/port/os.h"
#include <stdbool.h>
#include <stddef.h>
#include <sys/time.h>

#if defined(BUS_CAMERA_DVP) && defined(BUS_CAMERA_CSI)
#error "Select only one camera backend: DVP or CSI"
#endif
#ifdef BUS_CAMERA_DVP
#include "esp_camera.h"
#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
#endif
static camera_fb_t *frame;
#else
#include <errno.h>
#include <sys/ioctl.h>
#include "linux/videodev2.h"
#ifdef BUS_CSI_QUEUE
#include "csi_internal.h"
#include "esp_video_ioctl.h"
#endif
static uint32_t index_held;
#endif

/* Assembly owns sensor configuration and streaming. Only the current
 * dequeued frame belongs to the port. Do not copy or repack pixels. */
static bus_camera_route_t route;
static bool active, stopping, held;
static uint32_t image_bytes;

#ifdef BUS_DVP_CAPTURE
bool dvp_base_routed(void) { return route.width != 0; }
#endif
#ifdef BUS_CSI_QUEUE
bool csi_base_routed(void) { return route.width != 0; }
#endif

int bus_route_camera(const bus_camera_route_t *r)
{
#ifdef BUS_DVP_CAPTURE
    if (dvp_bound()) return XIAOTAI_ERR_BUSY;
#endif
#ifdef BUS_CSI_QUEUE
    if (csi_bound()) return XIAOTAI_ERR_BUSY;
#endif
    if (active) return XIAOTAI_ERR_BUSY;
    if (!r) {
        route = (bus_camera_route_t){0};
        image_bytes = 0;
#ifndef BUS_CAMERA_DVP
        index_held = 0;
#endif
        return XIAOTAI_OK;
    }
    if (!r->width || !r->height) return XIAOTAI_ERR_INVALID_ARG;
    uint64_t bytes = (uint64_t)r->stride * r->height;
    if (r->format == XIAOTAI_FORMAT_YUYV) {
        if (r->width % 2 || r->stride < 2ULL * r->width) return XIAOTAI_ERR_INVALID_SIZE;
    } else if (r->format == XIAOTAI_FORMAT_JPEG) {
        if (r->stride) return XIAOTAI_ERR_INVALID_SIZE;
#ifdef BUS_CAMERA_CSI
    } else if (r->format == XIAOTAI_FORMAT_NV12) {
        if ((r->width | r->height) & 1U || r->stride < r->width || bytes > IDF_CAMERA_LIMIT)
            return XIAOTAI_ERR_INVALID_SIZE;
        bytes += bytes / 2;
#endif
    } else {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (bytes > IDF_CAMERA_LIMIT) return XIAOTAI_ERR_INVALID_SIZE;
#ifdef BUS_CAMERA_CSI
    if (r->fd < 0 || !r->count || r->count > 4) return XIAOTAI_ERR_INVALID_ARG;
    if (!r->capacity || r->capacity > IDF_CAMERA_LIMIT || bytes > r->capacity)
        return XIAOTAI_ERR_INVALID_SIZE;
    for (uint32_t i = 0; i < r->count; ++i)
        if (!r->pool[i]) return XIAOTAI_ERR_INVALID_ARG;
#endif
    route = *r;
    image_bytes = (uint32_t)bytes;
    return XIAOTAI_OK;
}

static int camera_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint || !route.width) return XIAOTAI_ERR_NOT_FOUND;
    if (c->rate_hz || c->channels || !c->width || !c->height) return XIAOTAI_ERR_INVALID_ARG;
    if (c->mode != XIAOTAI_CAMERA_CAPTURE || c->format != route.format ||
        c->width != route.width || c->height != route.height) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (active) return XIAOTAI_ERR_BUSY;
    active = true;
    *out = (xiaotai_stream_t *)&route;
    *alignment = 1;
    return XIAOTAI_OK;
}

static uint64_t timestamp_us(struct timeval stamp)
{
    if (stamp.tv_sec < 0 || stamp.tv_usec < 0 || stamp.tv_usec >= 1000000) return 0;
    return (uint64_t)stamp.tv_sec * 1000000 + stamp.tv_usec;
}

#ifndef BUS_CAMERA_DVP
static int camera_ioctl(unsigned long request, struct v4l2_buffer *b)
{
    /* Bound retries so repeated signals cannot stall a nonblocking poll. */
    int rc;
    unsigned attempts = 4;
    do {
        rc = ioctl(route.fd, request, b);
    } while (rc < 0 && errno == EINTR && --attempts);
    return rc;
}
#endif

static int put_frame(void)
{
#ifdef BUS_CAMERA_DVP
    esp_camera_fb_return(frame);
    frame = NULL;
#else
    struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR,
                            .index = index_held, .length = route.capacity,
                            .m.userptr = (unsigned long)(uintptr_t)route.pool[index_held]};
    if (camera_ioctl(VIDIOC_QBUF, &b)) return XIAOTAI_FAIL;
#endif
    held = false;
    return XIAOTAI_OK;
}

static int poll_frame(const uint8_t **data, xiaotai_buffer_t *info)
{
#ifdef BUS_CAMERA_DVP
    if (!esp_camera_available_frames()) return XIAOTAI_ERR_TIMEOUT;
    frame = esp_camera_fb_get();
    if (!frame) return XIAOTAI_ERR_TIMEOUT;
    held = true;
    if (!frame->buf || frame->width != route.width || frame->height != route.height ||
        frame->format != (route.format == XIAOTAI_FORMAT_JPEG ? PIXFORMAT_JPEG : PIXFORMAT_YUV422) ||
        !frame->len || frame->len > IDF_CAMERA_LIMIT || (image_bytes && frame->len != image_bytes))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    info->capacity = info->bytes = frame->len;
    info->timestamp_us = timestamp_us(frame->timestamp);
    *data = frame->buf;
#else
    struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR};
    if (camera_ioctl(VIDIOC_DQBUF, &b))
        return errno == EAGAIN || errno == ETIMEDOUT ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL;
    if (b.index >= route.count) return XIAOTAI_ERR_INVALID_RESPONSE;
    held = true;
    index_held = b.index;
    info->bytes = b.bytesused ? b.bytesused : image_bytes;
    if ((b.flags & V4L2_BUF_FLAG_ERROR) || !info->bytes || info->bytes > route.capacity ||
        (image_bytes && info->bytes != image_bytes)) return XIAOTAI_ERR_INVALID_RESPONSE;
    info->capacity = route.capacity;
    info->timestamp_us = timestamp_us(b.timestamp);
    *data = route.pool[b.index];
#endif
    return XIAOTAI_OK;
}

static bool loaned;

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *info, uint32_t timeout)
{
    if (s != (xiaotai_stream_t *)&route || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!active || stopping) return XIAOTAI_ERR_INVALID_STATE;
    if (loaned) return XIAOTAI_ERR_BUSY;
    if (held && put_frame()) return XIAOTAI_FAIL;
    xiaotai_buffer_t b = {.struct_size = info->struct_size, .width = route.width,
                          .height = route.height, .stride = route.stride};
    const int64_t start = xiaotai_time_us();
    for (;;) {
        int err = poll_frame(data, &b);
        if (!err) break;
        if (held && put_frame()) return XIAOTAI_FAIL;
        if (err != XIAOTAI_ERR_TIMEOUT ||
            (timeout != UINT32_MAX && xiaotai_time_us() - start >= (int64_t)timeout * 1000))
            return err;
        xiaotai_delay_ms(1);
    }
    loaned = true;
    *loan = (xiaotai_loan_t *)&route;
    *info = b;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *loan)
{
    if (loan != (xiaotai_loan_t *)&route) return XIAOTAI_ERR_INVALID_ARG;
    if (!loaned) return XIAOTAI_ERR_INVALID_STATE;
    int err = put_frame();
    if (!err) loaned = false;
    return err;
}

static int camera_close(xiaotai_stream_t *s, uint32_t timeout)
{
    (void)timeout;
    if (s != (xiaotai_stream_t *)&route) return XIAOTAI_ERR_INVALID_ARG;
    if (!active) return XIAOTAI_ERR_INVALID_STATE;
    stopping = true;
    if (loaned) return XIAOTAI_ERR_BUSY;
    if (held && put_frame()) return XIAOTAI_FAIL;
    stopping = active = false;
    return XIAOTAI_OK;
}

const xiaotai_camera_ops_t bus_camera = {
    .open = camera_open, .acquire = acquire, .release = release, .close = camera_close,
};
