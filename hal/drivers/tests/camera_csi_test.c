// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include "camera_query.h"
#include "xiaotai/drivers/camera_csi.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"

static int wire, handle, token;
static uint8_t pixels[48];
static unsigned step, opens, prepares, delays, busy_count;
static int open_error;
static int64_t now_us, open_us, oversleep_us;
static int tx_error, start_error, poll_error, info_error, release_error, close_error;

int64_t xiaotai_time_us(void) { return now_us; }

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms == 10 && step == 1);
    ++delays;
    now_us += ms * 1000 + oversleep_us;
}

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus)
{
    assert(bus == (const void *)&wire);
    return 1;
}

static int bus_open(uint32_t port, uint32_t hz, xiaotai_i2c_t **out)
{
    ++opens;
    assert(port == 1 && hz == 100000 && step == 1);
    now_us += open_us;
    *out = (void *)&token; /* Failed opens must not publish this handle. */
    if (opens <= busy_count) return XIAOTAI_ERR_BUSY;
    if (open_error) return open_error;
    *out = (void *)&wire;
    return 0;
}

static int transfer(xiaotai_i2c_t *bus, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t m, uint32_t timeout)
{
    assert(bus == (void *)&wire && addr == 0x36 && timeout == 20 && tx[0] == 0x30);
    switch (step++) {
    case 1: case 2:
        assert(n == 2 && m == 1 && tx[1] == step + 8);
        *rx = step == 2 ? 0x56 : 0x47;
        break;
    case 4:
        assert(n == 2 && m == 1 && tx[1] == 20);
        *rx = 0xa5;
        break;
    case 5:
        assert(n == 3 && !m && tx[1] == 20 && tx[2] == 0xa3);
        break;
    case 6:
        assert(n == 3 && !m && tx[1] == 21 && tx[2] == 0x55);
        break;
    default: assert(0);
    }
    return tx_error;
}

static int prepare(uint32_t endpoint, uint32_t port, uint32_t hz)
{
    assert(!endpoint && port == 1 && (hz == 0 || hz == 100000));
    ++prepares;
    step = 1;
    return 0;
}

static int open_csi(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                    xiaotai_stream_t **out, uint32_t *alignment)
{
    assert(step == 3 && c->struct_size == sizeof(*c) && a->struct_size == sizeof(*a));
    ++step;
    assert(c->width == 8 && c->height == 4 && c->format == XIAOTAI_FORMAT_YUV420_PAIRED);
    assert(c->mode == XIAOTAI_CAMERA_CAPTURE && a->fps == 45 && a->buffers == 2);
    *out = (void *)&handle;
    *alignment = 64;
    return 0;
}

static int start(xiaotai_stream_t *s)
{
    assert(s == (void *)&handle && step == 7);
    ++step;
    return start_error;
}

static int base_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    (void)c; (void)s; (void)align;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *b, uint32_t ms)
{
    assert(s == (void *)&handle && !ms && step == 8 && b->struct_size == sizeof(*b));
    if (poll_error) return poll_error;
    *loan = (void *)&token;
    *data = pixels;
    *b = (xiaotai_buffer_t){sizeof(*b), 64, 123, 48, 12, 0, 0, 8, 4};
    return 0;
}

static int info(xiaotai_loan_t *loan, xiaotai_camera_csi_info_t *out)
{
    assert(loan == (void *)&token && out->struct_size == sizeof(*out));
    if (info_error) return info_error;
    *out = (xiaotai_camera_csi_info_t){sizeof(*out), 9, 2, 1, 2};
    return 0;
}

static int release(xiaotai_loan_t *loan)
{
    assert(loan == (void *)&token);
    return release_error;
}

static int stop(xiaotai_stream_t *s, uint32_t ms)
{
    assert(s == (void *)&handle && ms == UINT32_MAX);
    if (!close_error) step = 3;
    return close_error;
}

static const xiaotai_camera_csi_ops_t ops = {
    .base.stream = {.open = base_open, .acquire = acquire, .release = release, .close = stop},
    .prepare_csi = prepare, .open_csi = open_csi, .start_csi = start, .csi_info = info};
static xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_CAMERA, 1, 4, 0,
    XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_CSI_QUEUE, 4096, sizeof(ops), &ops};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_i2c_ops_t bus = {.open = bus_open, .transfer = transfer};
    static const xiaotai_chip_cap_t i2c = {sizeof(i2c), XIAOTAI_CHIP_I2C, 1, 0, 0, 0, 64, sizeof(bus), &bus};
    static const xiaotai_chip_cap_t api = {sizeof(api), XIAOTAI_CHIP_DISCOVERY, 1, 8, 0, 0, 0, 0, NULL};
    if (id == XIAOTAI_CHIP_DISCOVERY) return &api;
    return id == XIAOTAI_CHIP_CAMERA ? &cap : &i2c;
}
const xiaotai_chip_query_t xiaotai_camera_query = query;

int main(void)
{
    const xiaotai_camera_csi_reg_t setup[] = {{0x3014, 3, 15}, {0x3015, 0x55, 255}};
    const xiaotai_camera_csi_config_t cfg = {.sccb = (void *)&wire, .sensor_address = 0x36,
        .sensor_id_reg = 0x300a, .sensor_id = 0x5647, .width = 8, .height = 4, .fps = 45,
        .buffers = 2, .setup = setup, .setup_count = 2};
    const xiaotai_camera_t *cam = NULL;
    int rc = xiaotai_camera_csi_create(&cfg, &cam);
    assert(!rc);
    void *self = cam->self;
    const xiaotai_camera_mode_t mode = {8, 4, XIAOTAI_CAMERA_YUV420_PAIRED, 15};
    cap.ops_size--;
    rc = cam->set_power(self, true);
    assert(rc == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops_size++;
    cap.minor--;
    rc = cam->set_power(self, true);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor++;
    busy_count = 11;
    rc = cam->set_power(self, true);
    assert(rc == XIAOTAI_ERR_BUSY && opens == 10 && delays == 9);
    assert(prepares == 1 && step == 1);

    opens = delays = busy_count = 0;
    open_error = XIAOTAI_ERR_TIMEOUT;
    rc = cam->set_power(self, true);
    assert(rc == open_error && opens == 1 && !delays && prepares == 2 && step == 1);

    opens = open_error = 0;
    busy_count = 2;
    open_us = 91000;
    rc = cam->set_power(self, true);
    assert(rc == XIAOTAI_ERR_BUSY && opens == 1 && !delays && prepares == 3 && step == 1);

    opens = open_us = 0;
    oversleep_us = 90000;
    rc = cam->set_power(self, true);
    assert(rc == XIAOTAI_ERR_BUSY && opens == 1 && delays == 1 && prepares == 4 && step == 1);

    opens = delays = 0;
    oversleep_us = 0;
    rc = cam->set_power(self, true);
    assert(!rc && opens == 3 && delays == 2 && prepares == 5 && step == 3);
    tx_error = XIAOTAI_FAIL;
    close_error = XIAOTAI_ERR_TIMEOUT;
    rc = cam->open(self, &mode);
    assert(rc == close_error);
    rc = cam->set_power(self, false);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    close_error = tx_error = 0;
    rc = cam->close(self);
    assert(!rc);
    start_error = XIAOTAI_FAIL;
    rc = cam->open(self, &mode);
    assert(rc == start_error && step == 3);
    start_error = 0;
    rc = cam->open(self, &mode);
    assert(!rc);
    xiaotai_camera_frame_t f = {.sequence = 42};
    poll_error = XIAOTAI_ERR_TIMEOUT;
    rc = cam->borrow(self, &f);
    assert(rc == XIAOTAI_ERR_NOT_FOUND && f.sequence == 42);
    poll_error = 0;
    info_error = XIAOTAI_FAIL;
    release_error = XIAOTAI_ERR_BUSY;
    rc = cam->borrow(self, &f);
    assert(rc == release_error && f.sequence == 42);
    rc = cam->close(self);
    assert(rc == release_error);
    release_error = info_error = 0;
    rc = cam->close(self);
    assert(!rc);
    for (unsigned i = 0; i < 100; ++i) {
        rc = cam->set_power(self, true);
        assert(!rc && prepares == 6 + i && step == 3);
        rc = cam->open(self, &mode);
        assert(!rc);
        rc = cam->borrow(self, &f);
        assert(!rc && f.data == pixels && f.size == 48);
        assert(f.captured_us == 123 && f.sequence == 9 && f.skipped == 2);
        xiaotai_camera_frame_t copy = f;
        rc = cam->release(self, &copy);
        assert(rc == XIAOTAI_ERR_INVALID_ARG);
        rc = cam->close(self);
        assert(rc == XIAOTAI_ERR_INVALID_STATE);
        release_error = XIAOTAI_FAIL;
        rc = cam->release(self, &f);
        assert(rc == release_error && f.data == pixels);
        release_error = 0;
        rc = cam->release(self, &f);
        assert(!rc && !f.data);
        close_error = XIAOTAI_ERR_TIMEOUT;
        rc = cam->close(self);
        assert(rc == close_error);
        rc = cam->borrow(self, &f);
        assert(rc == XIAOTAI_ERR_INVALID_STATE);
        close_error = 0;
        rc = cam->close(self);
        assert(!rc);
        rc = cam->set_power(self, false);
        assert(!rc);
    }
    assert(opens == 3 && delays == 2);
    return 0;
}
