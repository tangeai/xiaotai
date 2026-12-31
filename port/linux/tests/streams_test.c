// SPDX-License-Identifier: MIT
/* Real Linux stream tables. Only the physical peripheral calls are fixtures. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "av_driver.h"
#include "panel_driver.h"
#include "chip_suite.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static int opened, closed, recovery, last_wait, written, volume, discards;
static int transient_read, transient_write, transient_nv12, rows, write_error;
static int key_request, picture_error, indication_error, brightness, touch_idle;
static int raw_opens;
static int start(void) { ++opened; return 0; }
static int start_raw(void) { ++raw_opens; return 0; }
static int stop(void) { ++closed; return recovery; }
static int gain(int value) { volume = value; return 0; }
static int discard(void) { ++discards; return 0; }
static int capture(int16_t *pcm, size_t cap, xt_audio_meta_t *info, int detect, int timeout)
{
    assert(cap >= 160 && detect);
    last_wait = timeout;
    if (!timeout) return -EAGAIN;
    pcm[0] = 37;
    *info = (xt_audio_meta_t){.samples=160, .pts_us=1234, .event=1, .loud=0,
                              .db=-21.25f, .event_error=indication_error};
    return 0;
}
static int play(const int16_t *pcm, unsigned count, int boost, int timeout)
{
    assert((count == 160 || count == 4096) && !boost && pcm[0] == 73);
    if (transient_write) { --transient_write; return -EAGAIN; }
    last_wait = timeout;
    ++written;
    if (write_error) return write_error;
    return timeout ? 0 : -EAGAIN;
}
static int start_encoder(int ratio) { assert(ratio); return 0; }
static int picture(uint8_t *out, size_t cap, xt_video_meta_t *frame, int key, int timeout)
{
    assert(cap >= 1);
    key_request = key;
    last_wait = timeout;
    if (picture_error) return picture_error;
    if (transient_read) { --transient_read; return -EAGAIN; }
    *frame = (xt_video_meta_t){.pts_us=5678, .key=key, .size=1};
    out[0] = key ? 0x65 : 0x41;
    return 0;
}
static void end_camera(void) { }
static int planes(uint8_t *out)
{
    if (transient_nv12) { --transient_nv12; return -EAGAIN; }
    out[0] = 19;
    return 0;
}

const xt_av_ops_t *xt_port_av(void)
{
    static const xt_av_ops_t ops = {.open=start, .open_unprocessed=start_raw, .close=stop, .read=capture, .write=play,
        .volume=gain, .flush=discard, .video_open=start_encoder, .video=picture,
        .video_close=end_camera, .nv12=planes, .nv12_close=end_camera};
    return &ops;
}

int xt_panel_open(unsigned w, unsigned h) { assert(w == 32 && h == 24); return 0; }
void xt_panel_close(void) { }
int xt_panel_brightness(int percent) { brightness = percent; return 0; }
int xt_panel_present(unsigned x, unsigned y, unsigned w, unsigned h, const void *data)
{
    assert(x == 31 && w == 1 && h == 1 && data);
    if (rows) {
        assert(y == 21u + (unsigned)rows && *(const uint32_t *)data == (unsigned)rows);
        ++rows;
    } else assert(y == 23);
    return 0;
}
int xt_panel_touch(int *x, int *y, int *pressed, int *more)
{
    if (touch_idle) return -EAGAIN;
    *x = 3; *y = 4; *pressed = 1; *more = 0;
    return 0;
}

static const void *capability(uint32_t id, uint32_t minor)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(id);
    assert(!chip_check_cap(cap, id, minor));
    return cap->ops;
}

static void audio(void)
{
    const xiaotai_pcm_control_ops_t *c = capability(XIAOTAI_CHIP_PCM, XIAOTAI_PCM_API_VERSION_MINOR);
    const xiaotai_pcm_ops_t *io = &c->stream;
    xiaotai_stream_config_t cfg = {.struct_size=sizeof(cfg), .format=XIAOTAI_FORMAT_S16LE,
        .channels=1, .rate_hz=16000, .mode=XIAOTAI_PCM_CAPTURE};
    xiaotai_stream_t *mic = NULL, *out = NULL;
    uint32_t align = 0;
    assert(!io->open(&cfg,&mic,&align) && align == 2 && opened == 1);
    assert(c->discard(mic) == XIAOTAI_ERR_INVALID_ARG);
    assert(c->set_volume(mic, 40) == XIAOTAI_ERR_INVALID_ARG);
    cfg.mode = XIAOTAI_PCM_PLAYBACK;
    assert(!io->open(&cfg,&out,&align) && opened == 1);
    assert(!c->set_volume(out, 0) && volume == 0);
    assert(!c->set_volume(out, 100) && volume == 100);
    assert(c->set_volume(out, 101) == XIAOTAI_ERR_INVALID_ARG && volume == 100);
    assert(!c->discard(out) && discards == 1);

    const uint8_t *p = NULL;
    xiaotai_buffer_t b = {.struct_size=sizeof(b), .bytes=99};
    xiaotai_loan_t *loan = NULL;
    assert(io->acquire(mic,&loan,&p,&b,0) == XIAOTAI_ERR_TIMEOUT && !last_wait);
    assert(!loan && !p && b.bytes == 99);
    assert(!io->acquire(mic,&loan,&p,&b,7) && last_wait == 7);
    assert(b.bytes == 320 && b.timestamp_us == 1234 && ((const int16_t *)p)[0] == 37);
    xiaotai_pcm_observation_t obs = {.struct_size=sizeof(obs)-1, .event=42};
    assert(c->observe(loan,&obs) == XIAOTAI_ERR_INVALID_SIZE && obs.event == 42);
    ++obs.struct_size;
    assert(!c->observe(loan,&obs) && obs.event && !obs.loud && obs.level_mdb == -21250);
    assert(!io->release(loan));
    assert(c->observe(loan,&obs) == XIAOTAI_ERR_INVALID_STATE);
    indication_error = -ENOTSUP;
    assert(!io->acquire(mic,&loan,&p,&b,UINT32_MAX) && last_wait == 40);
    obs.event = 42;
    assert(c->observe(loan,&obs) == XIAOTAI_ERR_NOT_SUPPORTED && obs.event == 42);
    assert(io->close(mic,0) == XIAOTAI_ERR_BUSY);
    assert(!io->release(loan) && !io->close(mic,0) && !closed);

    int16_t pcm[160] = {73};
    b = (xiaotai_buffer_t){.struct_size=sizeof(b), .bytes=sizeof(pcm), .capacity=sizeof(pcm)};
    xiaotai_job_t *job;
    assert(!io->submit(out,(const uint8_t *)pcm,&b,NULL,NULL,0,&job));
    assert(!io->cancel(job,0) && !written);
    xiaotai_err_t result;
    uint32_t produced;
    assert(!io->submit(out,(const uint8_t *)pcm,&b,NULL,NULL,0,&job));
    assert(!io->wait(job,0,&result,&produced) && result == XIAOTAI_ERR_TIMEOUT && !last_wait);
    assert(!io->submit(out,(const uint8_t *)pcm,&b,NULL,NULL,0,&job));
    assert(!io->wait(job,9,&result,&produced) && !result && written == 2 && last_wait == 9);
    int16_t full[4096] = {73};
    b.bytes = b.capacity = sizeof(full);
    assert(xiaotai_chip_query(XIAOTAI_CHIP_PCM)->limit == sizeof(full));
    assert(!io->submit(out,(const uint8_t *)full,&b,NULL,NULL,0,&job));
    transient_write = 1;
    assert(!io->wait(job,200,&result,&produced) && !result && written == 3 && last_wait <= 100);
    write_error = -ETIMEDOUT;
    assert(!io->submit(out,(const uint8_t *)full,&b,NULL,NULL,0,&job));
    assert(!io->wait(job,200,&result,&produced) && result == XIAOTAI_ERR_TIMEOUT && written == 4);
    write_error = 0;
    b.bytes = b.capacity = sizeof(full) + 2;
    assert(io->submit(out,(const uint8_t *)full,&b,NULL,NULL,0,&job) == XIAOTAI_ERR_INVALID_SIZE);
    recovery = -EAGAIN;
    assert(io->close(out,UINT32_MAX) == XIAOTAI_ERR_TIMEOUT && closed == 1);
    assert(io->open(&cfg,&out,&align) == XIAOTAI_ERR_BUSY && opened == 1);
    assert(!io->close(out,0) && closed == 1);
    recovery = 0;
    assert(!io->open(&cfg,&out,&align) && opened == 2);
    assert(!io->close(out,0) && closed == 2);
    for (int pass = 0; pass < 12; ++pass) {
        cfg.mode = XIAOTAI_PCM_CAPTURE_UNPROCESSED;
        assert(!io->open(&cfg,&mic,&align) && raw_opens == pass+1);
        assert(io->open(&cfg,&out,&align) == XIAOTAI_ERR_BUSY);
        cfg.mode = XIAOTAI_PCM_PLAYBACK;
        assert(io->open(&cfg,&out,&align) == XIAOTAI_ERR_BUSY);
        assert(!io->close(mic,0));
        assert(!io->open(&cfg,&out,&align) && opened == pass+3);
        cfg.mode = XIAOTAI_PCM_CAPTURE_UNPROCESSED;
        assert(io->open(&cfg,&mic,&align) == XIAOTAI_ERR_BUSY);
        cfg.mode = XIAOTAI_PCM_CAPTURE;
        assert(!io->open(&cfg,&mic,&align) && opened == pass+3);
        assert(!io->close(out,0) && !io->close(mic,0));
    }
    assert(closed == 26);
}

static void video(void)
{
    const xiaotai_camera_control_ops_t *c = capability(XIAOTAI_CHIP_CAMERA, XIAOTAI_CAMERA_API_VERSION_MINOR);
    const xiaotai_camera_ops_t *io = &c->stream;
    xiaotai_stream_config_t cfg = {.struct_size=sizeof(cfg), .format=XIAOTAI_FORMAT_H264,
        .mode=XIAOTAI_CAMERA_CAPTURE, .width=960, .height=720};
    xiaotai_stream_t *cam = NULL;
    xiaotai_buffer_t b = {.struct_size=sizeof(b)};
    xiaotai_loan_t *loan;
    const uint8_t *p;
    uint32_t align, key = 42;
    assert(!io->open(&cfg,&cam,&align));
    assert(!io->acquire(cam,&loan,&p,&b,0) && !last_wait && key_request);
    assert(b.timestamp_us == 5678 && b.bytes == 1 && *p == 0x65);
    assert(!c->is_keyframe(loan,&key) && key == 1 && !io->release(loan));
    assert(c->is_keyframe(loan,&key) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->acquire(cam,&loan,&p,&b,13) && last_wait == 13 && !key_request);
    assert(!c->is_keyframe(loan,&key) && !key && !io->release(loan));
    assert(!c->request_keyframe(cam));
    picture_error = -EAGAIN;
    assert(io->acquire(cam,&loan,&p,&b,0) == XIAOTAI_ERR_TIMEOUT && key_request && !last_wait);
    picture_error = 0;
    assert(!io->acquire(cam,&loan,&p,&b,0) && key_request && !io->release(loan));
    picture_error = -EPROTO;
    assert(io->acquire(cam,&loan,&p,&b,0) == XIAOTAI_FAIL);
    picture_error = 0;
    transient_read = 1;
    assert(!io->acquire(cam,&loan,&p,&b,120) && key_request && !io->release(loan));
    assert(!c->request_keyframe(cam));
    assert(!io->acquire(cam,&loan,&p,&b,UINT32_MAX) && last_wait == 40 && key_request);
    assert(io->close(cam,0) == XIAOTAI_ERR_BUSY && !io->release(loan) && !io->close(cam,0));
    cfg.format = XIAOTAI_FORMAT_NV12;
    cfg.width = XT_NV12_WIDTH;
    cfg.height = XT_NV12_HEIGHT;
    assert(!io->open(&cfg,&cam,&align));
    assert(c->request_keyframe(cam) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!io->acquire(cam,&loan,&p,&b,0) && b.bytes == XT_NV12_BYTES && p[0] == 19);
    assert(!io->release(loan));
    transient_nv12 = 2;
    assert(io->acquire(cam,&loan,&p,&b,0) == XIAOTAI_ERR_TIMEOUT && transient_nv12 == 1);
    assert(!io->acquire(cam,&loan,&p,&b,20) && !transient_nv12);
    key = 42;
    assert(c->is_keyframe(loan,&key) == XIAOTAI_ERR_NOT_SUPPORTED && key == 42);
    assert(!io->release(loan) && !io->close(cam,0));
}

static void panel(void)
{
    const xiaotai_display_control_ops_t *c = capability(XIAOTAI_CHIP_DISPLAY, XIAOTAI_DISPLAY_API_VERSION_MINOR);
    const xiaotai_display_ops_t *io = &c->stream;
    const xiaotai_touch_ops_t *touch = capability(XIAOTAI_CHIP_TOUCH, XIAOTAI_TOUCH_API_VERSION_MINOR);
    xiaotai_touch_sample_t t = {.struct_size=sizeof(t)};
    assert(touch->poll(1,&t) == XIAOTAI_ERR_NOT_FOUND);
    assert(!touch->poll(0,&t) && t.pressed && t.x == 3 && t.y == 4 && !t.more);
    xiaotai_stream_config_t cfg = {.struct_size=sizeof(cfg), .format=XIAOTAI_FORMAT_XRGB8888,
        .mode=XIAOTAI_DISPLAY_REGION, .width=32, .height=24};
    xiaotai_stream_t *s;
    uint32_t align, px = 0x123456;
    assert(!io->open(&cfg,&s,&align) && align == 4);
    assert(!c->set_backlight(s,100) && brightness == 100);
    assert(c->set_backlight(s,101) == XIAOTAI_ERR_INVALID_ARG && brightness == 100);
    xiaotai_job_t *job;
    xiaotai_buffer_t b = {.struct_size=sizeof(b), .bytes=4, .capacity=4, .stride=4,
        .x=31, .y=23, .width=1, .height=1};
    assert(!io->submit(s,(const uint8_t *)&px,&b,NULL,NULL,0,&job));
    xiaotai_err_t result;
    uint32_t produced;
    assert(!io->wait(job,0,&result,&produced) && !result);
    uint32_t padded[] = {1,0,2,0};
    b.height=2; b.y=22; b.stride=8; b.bytes=b.capacity=sizeof(padded);
    rows=1;
    assert(!io->submit(s,(const uint8_t *)padded,&b,NULL,NULL,0,&job));
    assert(!io->wait(job,0,&result,&produced) && !result && rows==3);
    b.stride=UINT32_MAX-3;
    assert(io->submit(s,(const uint8_t *)padded,&b,NULL,NULL,0,&job) == XIAOTAI_ERR_INVALID_SIZE);
    assert(io->wait((xiaotai_job_t *)s,0,&result,&produced) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->cancel((xiaotai_job_t *)s,0) == XIAOTAI_ERR_INVALID_ARG);
    assert(!c->set_backlight(s,0) && !brightness && !io->close(s,0));
    assert(!touch->poll(0,&t) && t.pressed);
    touch_idle = 1;
    assert(touch->poll(0,&t) == XIAOTAI_ERR_TIMEOUT && t.pressed && t.x == 3 && t.y == 4);
}

int main(void)
{
    assert(!xiaotai_chip_query(UINT32_MAX));
    audio();
    video();
    panel();
    puts("Linux chip: PCM, restore retry, H.264, NV12, XRGB8888 and standalone touch passed");
    return 0;
}
