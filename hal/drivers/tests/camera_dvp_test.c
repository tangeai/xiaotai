// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include "camera_query.h"
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/os.h"

static int token, powered, delay, error, returned, opens;
static const uint8_t pixels[320 * 240 * 2];
static xiaotai_stream_t *stream = (void *)&token;
static xiaotai_loan_t *frame = (void *)pixels;

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus) { assert(bus == (void *)&token); return 1; }
void xiaotai_delay_ms(uint32_t ms) { assert(powered); delay += ms; }
static int power(void *ctx, bool on) { assert(ctx == &token); powered = on; return 0; }

static int basic(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *alignment)
{
    (void)c; (void)s; (void)alignment;
    assert(0);
    return -1;
}

static int start(const xiaotai_stream_config_t *c, const xiaotai_camera_dvp_options_t *a,
                 xiaotai_stream_t **s, uint32_t *alignment, uint32_t *pid)
{
    assert(powered && delay == 10 && !c->endpoint && c->struct_size == sizeof(*c));
    assert(c->mode == XIAOTAI_CAMERA_CAPTURE && c->format == XIAOTAI_FORMAT_YUYV);
    assert(c->width == 320 && c->height == 240 && !c->rate_hz && !c->channels);
    assert(a->struct_size == sizeof(*a) && a->controller == 1 && a->xclk_hz == 20000000);
    assert(a->sensor_id == 0x2145 && a->alternate_sensor_id == 0x9b && a->buffers == 3);
    ++opens;
    if (error) return error;
    *s = stream; *alignment = 1; *pid = 0x9b;
    return 0;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data, xiaotai_buffer_t *b, uint32_t ms)
{
    assert(s == stream && !ms && b->struct_size == sizeof(*b));
    if (error) return error;
    *loan = frame; *data = pixels;
    *b = (xiaotai_buffer_t){sizeof(*b), sizeof(pixels), 1234567, sizeof(pixels), 640, 0, 0, 320, 240};
    return 0;
}

static int release(xiaotai_loan_t *loan)
{
    assert(loan == frame);
    if (!error) ++returned;
    return error;
}

static int stop(xiaotai_stream_t *s, uint32_t ms) { assert(s == stream && ms == UINT32_MAX); return error; }

static xiaotai_camera_dvp_ops_t ops = {
    .base.base.stream = {.open = basic, .acquire = acquire, .release = release, .close = stop},
    .open_dvp = start};
static xiaotai_chip_cap_t api = {.struct_size = sizeof(api), .major = 1, .minor = 8};
static xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_CAMERA, 1, 5, 0,
    XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_DVP_CAPTURE, sizeof(pixels), sizeof(ops), &ops};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_DISCOVERY || id == XIAOTAI_CHIP_CAMERA);
    return id == XIAOTAI_CHIP_DISCOVERY ? &api : &cap;
}
const xiaotai_chip_query_t xiaotai_camera_query = query;

int main(void)
{
    xiaotai_camera_dvp_config_t config = {.sccb = (void *)&token, .xclk_hz = 20000000,
        .width = 320, .height = 240, .buffers = 3, .sensor_id = 0x2145, .alternate_sensor_id = 0x9b,
        .power = power, .power_ctx = &token, .power_settle_ms = 10, .rotation = 2};
    const xiaotai_camera_t *cam = NULL;
#define CREATE() xiaotai_camera_dvp_create(&config, &cam)
    api.major = 2;
    int rc = CREATE();
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    api.major = 1;
    cap.features = XIAOTAI_CAMERA_CAPTURE;
    cap.ops_size = sizeof(xiaotai_camera_ops_t);
    rc = CREATE();
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_CAMERA_DVP_CAPTURE;
    rc = CREATE();
    assert(rc == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size = sizeof(ops);
    ops.open_dvp = NULL;
    rc = CREATE();
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open_dvp = start;
    rc = CREATE();
    assert(!rc && cam && cam->desc.rotation == 2);
    config.buffers = 4;
    void *d = cam->self;
    xiaotai_camera_mode_t mode = {.width = 320, .height = 240, .format = XIAOTAI_CAMERA_YUV422};
    rc = cam->open(d, &mode);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    rc = cam->set_power(d, true);
    assert(!rc);
    error = XIAOTAI_ERR_NOT_FOUND;
    rc = cam->open(d, &mode);
    assert(rc == error);
    rc = cam->close(d);
    assert(!rc);
    error = 0;
    rc = cam->open(d, &mode);
    assert(!rc && opens == 2);
    xiaotai_camera_frame_t f = {0};
    error = XIAOTAI_ERR_TIMEOUT;
    rc = cam->borrow(d, &f);
    assert(rc == XIAOTAI_ERR_NOT_FOUND && !f.data);
    error = 0;
    rc = cam->borrow(d, &f);
    assert(!rc && f.data == pixels && f.size == sizeof(pixels));
    assert(f.sequence == 1 && f.captured_us == 1234567 && f.rows == 240);
    xiaotai_camera_frame_t copy = f;
    rc = cam->release(d, &copy);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    rc = cam->close(d);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    error = XIAOTAI_FAIL;
    rc = cam->release(d, &f);
    assert(rc == error && f.data == pixels && !returned);
    error = 0;
    rc = cam->release(d, &f);
    assert(!rc && returned == 1);
    rc = cam->release(d, &f);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    error = XIAOTAI_FAIL;
    rc = cam->close(d);
    assert(rc == error);
    rc = cam->set_power(d, false);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    rc = cam->borrow(d, &f);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    error = 0;
    rc = cam->close(d);
    assert(!rc);
    rc = cam->set_power(d, false);
    assert(!rc && !powered);
    return 0;
}
