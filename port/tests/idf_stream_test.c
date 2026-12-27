// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "port_conformance.h"
#include "streams_idf.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>

static bool ready;

#ifdef BUS_I2S
#include "driver/i2s_common.h"
#include "soc/soc_caps.h"

static i2s_chan_info_t rx = {.dir = I2S_DIR_RX, .mode = I2S_COMM_MODE_TDM, .total_dma_buf_size = 64};
static i2s_chan_info_t tx = {.dir = I2S_DIR_TX, .mode = I2S_COMM_MODE_STD, .total_dma_buf_size = 64};
static uint16_t samples[] = {1, 2, 3, 4};
static size_t written;

int i2s_channel_get_info(i2s_chan_handle_t channel, i2s_chan_info_t *info)
{
    *info = *channel;
    return 0;
}

int i2s_channel_enable(i2s_chan_handle_t channel)
{
    assert(!channel->is_enabled);
    channel->is_enabled = true;
    return 0;
}

int i2s_channel_disable(i2s_chan_handle_t channel)
{
    assert(channel->is_enabled);
    channel->is_enabled = false;
    return 0;
}

int i2s_channel_read(i2s_chan_handle_t channel, void *data, size_t size, size_t *done, uint32_t timeout)
{
    assert(channel == &rx && rx.is_enabled && !timeout && size >= sizeof(samples));
    *done = ready ? sizeof(samples) : 0;
    memcpy(data, samples, *done);
    return XIAOTAI_ERR_TIMEOUT; /* partial DMA read */
}

int i2s_channel_write(i2s_chan_handle_t channel, const void *data, size_t size, size_t *done, uint32_t timeout)
{
    assert(channel == &tx && tx.is_enabled && !timeout);
    assert(data == (const uint8_t *)samples + written && size == sizeof(samples) - written);
    *done = ready ? size : (written ? 0 : 4);
    written += *done;
    return ready ? 0 : XIAOTAI_ERR_TIMEOUT;
}

static int test_pcm(void)
{
    const xiaotai_stream_ops_t *ops = xiaotai_chip_query(XIAOTAI_CHIP_PCM)->ops;
    xiaotai_stream_config_t c = {.struct_size = sizeof(c), .mode = XIAOTAI_PCM_CAPTURE,
                                .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 16000, .channels = 4};
    xiaotai_stream_t *in = NULL, *out = NULL;
    uint32_t align = 99;
    assert(ops->open(&c, &in, &align) == XIAOTAI_ERR_NOT_FOUND && !in && align == 99);
#if !SOC_I2S_SUPPORTS_TDM
    assert(bus_route_pcm(c.mode, &rx, c.rate_hz, 4) == XIAOTAI_ERR_NOT_SUPPORTED);
    rx.mode = I2S_COMM_MODE_STD;
    c.channels = 2;
#endif
    assert(!bus_route_pcm(c.mode, &rx, c.rate_hz, c.channels));
    assert(!ops->open(&c, &in, &align) && align == 2);
    assert(ops->open(&c, &out, &align) == XIAOTAI_ERR_BUSY && !out);
    assert(bus_route_pcm(c.mode, NULL, 0, 0) == XIAOTAI_ERR_BUSY);
    c.mode = XIAOTAI_PCM_PLAYBACK;
    c.channels = 2;
    assert(!bus_route_pcm(c.mode, &tx, c.rate_hz, 2));
    assert(!ops->open(&c, &out, &align));

    xiaotai_buffer_t info = {.struct_size = sizeof(info), .bytes = 77};
    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
    assert(ops->acquire(in, &loan, &data, &info, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(!data && !loan && info.bytes == 77);
    ready = true;
    assert(!ops->acquire(in, &loan, &data, &info, 1));
    assert(info.bytes == sizeof(samples) && !memcmp(data, samples, info.bytes));
    assert(ops->acquire(in, &loan, &data, &info, 0) == XIAOTAI_ERR_BUSY);
    assert(ops->close(in, 0) == XIAOTAI_ERR_BUSY);
    assert(!ops->release(loan));
    assert(ops->acquire(in, &loan, &data, &info, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!ops->close(in, 0) && !rx.is_enabled);

    ready = false;
    xiaotai_job_t *job = NULL;
    const uint8_t *src = (const uint8_t *)samples;
    info.capacity = sizeof(samples);
    info.bytes = 6;
    assert(ops->submit(out, src, &info, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_SIZE && !job);
    info.bytes = sizeof(samples);
    assert(!ops->submit(out, src, &info, NULL, NULL, 0, &job));
    assert(ops->submit(out, src, &info, NULL, NULL, 0, &job) == XIAOTAI_ERR_BUSY);
    assert(!ops->cancel(job, 0) && written == 4);
    written = 0;
    assert(!ops->submit(out, src, &info, NULL, NULL, 0, &job));
    info.bytes = 0;
    int result = -1;
    uint32_t produced = 1;
    assert(ops->wait(job, 0, &result, &produced) == XIAOTAI_ERR_TIMEOUT);
    assert(result == -1 && produced == 1 && written == 4);
    assert(ops->close(out, 0) == XIAOTAI_ERR_BUSY);
    ready = true;
    assert(!ops->wait(job, 10, &result, &produced) && !result && !produced && written == sizeof(samples));
    assert(!ops->close(out, 0) && !tx.is_enabled);
    return 0;
}

#endif

#if defined(BUS_CAMERA_CSI) || defined(BUS_CAMERA_DVP)
static uint8_t pixels[8];
static uint32_t returns;
static bool bad;
static int seconds, micros = 123;
#ifdef BUS_CAMERA_DVP
#include "esp_camera.h"
static camera_fb_t fb = {.buf = pixels, .width = 2, .height = 2, .format = PIXFORMAT_YUV422};
bool esp_camera_available_frames(void) { return ready; }
camera_fb_t *esp_camera_fb_get(void)
{
    fb.len = bad ? 7 : 8;
    fb.timestamp.tv_sec = seconds;
    fb.timestamp.tv_usec = micros;
    return &fb;
}
void esp_camera_fb_return(camera_fb_t *f) { assert(f == &fb); ++returns; }
#else
#include "linux/videodev2.h"
#include <errno.h>
static bool fail_return, interrupt_get, interrupt_put;
int mock_camera_ioctl(int fd, int request, struct v4l2_buffer *b)
{
    assert(fd == 3 && b->memory == V4L2_MEMORY_USERPTR && b->type == V4L2_BUF_TYPE_VIDEO_CAPTURE);
    if (request == VIDIOC_QBUF) {
        assert(!b->index && b->m.userptr == (uintptr_t)pixels && b->length == sizeof(pixels));
        if (interrupt_put) { interrupt_put = false; errno = EINTR; return -1; }
        if (fail_return) { errno = EIO; return -1; }
        ++returns;
        return 0;
    }
    assert(request == VIDIOC_DQBUF);
    if (interrupt_get) { interrupt_get = false; errno = EINTR; return -1; }
    if (!ready) { errno = EAGAIN; return -1; }
    b->bytesused = bad ? 7 : 8;
    b->timestamp.tv_sec = seconds;
    b->timestamp.tv_usec = micros;
    return 0;
}
#endif

static uint32_t returned(void *ctx) { (void)ctx; return returns; }

static int test_camera(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    const xiaotai_stream_ops_t *ops = cap->ops;
    bus_camera_route_t route = {.format = XIAOTAI_FORMAT_YUYV, .width = 2, .height = 2, .stride = 4,
                                .fd = 3, .count = 1, .pool = {pixels}, .capacity = sizeof(pixels)};
    assert(!bus_route_camera(&route));
    chip_stream_fixture_t fixture = {
        .config = {.struct_size = sizeof(xiaotai_stream_config_t), .mode = XIAOTAI_CAMERA_CAPTURE,
                   .format = route.format, .width = 2, .height = 2},
        .returns = returned,
    };
    ready = true;
    assert(!chip_check_stream(cap, XIAOTAI_CHIP_CAMERA, &fixture, 0));
    xiaotai_stream_t *s = NULL;
    uint32_t alignment = 0;
    fixture.config.format = XIAOTAI_FORMAT_H264;
    assert(ops->open(&fixture.config, &s, &alignment) == XIAOTAI_ERR_NOT_SUPPORTED && !s);
    fixture.config.format = route.format;
    assert(!ops->open(&fixture.config, &s, &alignment));
    ready = false;
    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
    xiaotai_buffer_t b = {.struct_size = sizeof(b)};
    assert(ops->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_TIMEOUT);
    ready = bad = true;
    assert(ops->acquire(s, &loan, &data, &b, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!loan && !data && !b.bytes && returns == 2);
    bad = false;
    assert(!ops->acquire(s, &loan, &data, &b, 0) && data == pixels);
    assert(b.width == 2 && b.height == 2 && b.stride == 4 && b.bytes == 8 && b.timestamp_us == 123);
    assert(ops->close(s, 0) == XIAOTAI_ERR_BUSY);
#ifdef BUS_CAMERA_CSI
    fail_return = true;
    assert(ops->release(loan) == XIAOTAI_FAIL && returns == 2);
    assert(ops->close(s, 0) == XIAOTAI_ERR_BUSY);
    fail_return = false;
#endif
    assert(!ops->release(loan) && returns == 3);
    assert(!ops->close(s, 0));
    assert(!bus_route_camera(NULL));
    s = NULL;
    assert(ops->open(&fixture.config, &s, &alignment) == XIAOTAI_ERR_NOT_FOUND && !s);
    assert(!bus_route_camera(&route));
    assert(!ops->open(&fixture.config, &s, &alignment));
#ifdef BUS_CAMERA_CSI
    interrupt_get = interrupt_put = true;
#endif
    seconds = -1;
    assert(!ops->acquire(s, &loan, &data, &b, 0) && b.timestamp_us == 0);
    assert(!ops->release(loan) && returns == 4);
    seconds = 1;
    micros = -1;
    assert(!ops->acquire(s, &loan, &data, &b, 0) && b.timestamp_us == 0);
    assert(!ops->release(loan) && returns == 5);
    assert(!ops->close(s, 0));
    assert(!bus_route_camera(NULL));
    return 0;
}
#endif

int main(void)
{
    const port_requirement_t required[] = {
#ifdef BUS_I2S
        {XIAOTAI_CHIP_PCM, 0, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK, test_pcm},
#endif
#if defined(BUS_CAMERA_CSI) || defined(BUS_CAMERA_DVP)
        {XIAOTAI_CHIP_CAMERA, 0, XIAOTAI_CAMERA_CAPTURE, test_camera},
#endif
    };
#ifndef BUS_I2S
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_PCM));
#endif
#if !defined(BUS_CAMERA_CSI) && !defined(BUS_CAMERA_DVP)
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_CAMERA));
#endif
    return port_conformance(xiaotai_chip_query, required, sizeof(required) / sizeof(*required));
}
