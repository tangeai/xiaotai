// SPDX-License-Identifier: MIT
/* Public-table replay. One shared controller, one QVGA endpoint and a
 * sensor that can report either board ID. No SDK or platform objects. */
#include "xiaotai/port/camera.h"
#include "chip_suite.h"
#include <stdio.h>
#include <string.h>

#define REQUIRE(expr) do { if (!(expr)) return __LINE__; } while (0)
#define ARG XIAOTAI_ERR_INVALID_ARG
#define SIZE XIAOTAI_ERR_INVALID_SIZE
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUPPORTED XIAOTAI_ERR_NOT_SUPPORTED
#define BUSY XIAOTAI_ERR_BUSY
#define TIMEOUT XIAOTAI_ERR_TIMEOUT

struct xiaotai_stream { int active; };
struct xiaotai_loan { int held; };
static xiaotai_stream_t stream, legacy;
static xiaotai_loan_t frame;
static uint8_t pixels[320 * 240 * 2];
static const xiaotai_stream_config_t config =
    {sizeof(config), 0, XIAOTAI_CAMERA_CAPTURE, XIAOTAI_FORMAT_YUYV, 320, 240, 0, 0};
static const xiaotai_camera_dvp_options_t options = {sizeof(options), 0, 20000000, 0, 0x2145, 0x9b};

static int bus_open, route_ready, bus_borrowed, stopping, ready, drained;
static int cleanup_error, return_error, init_error;
static uint32_t pid = 0x9b, clock_hz = 20000000, slots, length = sizeof(pixels);
static unsigned probes, drains, returns;

static int cleanup(void)
{
    if (cleanup_error) return cleanup_error == BUSY ? XIAOTAI_FAIL : cleanup_error;
    bus_borrowed = 0;
    return XIAOTAI_OK;
}

static int open_dvp(const xiaotai_stream_config_t *c, const xiaotai_camera_dvp_options_t *a,
                    xiaotai_stream_t **out, uint32_t *alignment, uint32_t *sensor_id)
{
    if (!c || !a || !out || !alignment || !sensor_id) return ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return SIZE;
    if (c->mode != XIAOTAI_CAMERA_CAPTURE || c->rate_hz || c->channels ||
        !c->width || (c->width & 1U) || !c->height || !a->xclk_hz || a->buffers > 255 ||
        a->sensor_id > UINT16_MAX || a->alternate_sensor_id > UINT16_MAX) return ARG;
    if (c->width > sizeof(pixels) / 2 / c->height) return SIZE;
    if (c->endpoint || a->controller) return XIAOTAI_ERR_NOT_FOUND;
    if (c->format != XIAOTAI_FORMAT_YUYV) return UNSUPPORTED;
    if (!bus_open || !route_ready) return STATE;
    if (stream.active || legacy.active) return BUSY;
    if (bus_borrowed) {
        const int err = cleanup();
        if (err) return err;
    }

    bus_borrowed = 1;
    ++probes;
    slots = a->buffers ? a->buffers : 2;
    int err = init_error;
    if (!err && (!pid || pid > UINT16_MAX)) err = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!err && (c->width != 320 || c->height != 240 || a->xclk_hz != clock_hz || slots != 2 ||
                 ((a->sensor_id || a->alternate_sensor_id) &&
                  pid != a->sensor_id && pid != a->alternate_sensor_id))) err = UNSUPPORTED;
    if (err) {
        const int rollback = cleanup();
        return rollback ? rollback : err;
    }
    stream.active = 1;
    stopping = drained = 0;
    *out = &stream;
    *alignment = 1;
    *sensor_id = pid;
    return XIAOTAI_OK;
}

static int open_basic(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return ARG;
    if (stream.active || bus_borrowed || legacy.active) return BUSY;
    legacy.active = 1;
    *out = &legacy;
    *alignment = 1;
    return XIAOTAI_OK;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *info, uint32_t timeout_ms)
{
    (void)timeout_ms; /* A deterministic empty queue consumes the entire budget. */
    if (!s || !loan || !data || !info) return ARG;
    if (info->struct_size < sizeof(*info)) return SIZE;
    if (s == &legacy && legacy.active) return TIMEOUT;
    if (s != &stream || !s->active || stopping) return STATE;
    if (frame.held) return BUSY;
    if (!ready) return TIMEOUT;
    ready = 0;
    if (length != sizeof(pixels)) {
        if (return_error) {
            stopping = 1;
            return XIAOTAI_FAIL;
        }
        ++returns;
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    frame.held = 1;
    const xiaotai_buffer_t b = {info->struct_size, length, 1234567, length, 640, 0, 0, 320, 240};
    *info = b;
    *loan = &frame;
    *data = pixels;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *loan)
{
    if (!loan) return ARG;
    if (loan != &frame || !frame.held) return STATE;
    if (return_error) return return_error;
    frame.held = 0;
    ++returns;
    return XIAOTAI_OK;
}

static int close_stream(xiaotai_stream_t *s, uint32_t timeout_ms)
{
    if (!s) return ARG;
    if (s == &legacy && legacy.active) {
        legacy.active = 0;
        return XIAOTAI_OK;
    }
    if (s != &stream || !s->active) return STATE;
    stopping = 1;
    if (frame.held) return BUSY;
    if (!drained) {
        if (!timeout_ms) return TIMEOUT;
        ++drains;
        drained = 1;
    }
    const int err = cleanup();
    if (err) return err;
    ready = stream.active = 0;
    return XIAOTAI_OK;
}

static const xiaotai_camera_ops_t io = {open_basic, acquire, release, NULL, NULL, NULL, close_stream};
static const xiaotai_camera_dvp_ops_t ops =
    {{{io, NULL, NULL}, NULL, NULL, NULL, NULL}, open_dvp};

static int discovery(void)
{
    const uint32_t id = XIAOTAI_CHIP_CAMERA;
    const uint32_t bits = XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_DVP_CAPTURE;
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 5, 0, XIAOTAI_CAMERA_CAPTURE,
                              sizeof(pixels), sizeof(io), &io};
    REQUIRE(chip_check_cap(&cap, id, 5) == XIAOTAI_OK);
    cap.features = bits;
    REQUIRE(chip_check_cap(&cap, id, 0) == SIZE);
    const xiaotai_camera_csi_ops_t old = ops.base;
    cap.ops = &old;
    cap.ops_size = sizeof(old);
    cap.minor = 4;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    cap.minor = 5;
    REQUIRE(chip_check_cap(&cap, id, 0) == SIZE);
    xiaotai_camera_dvp_ops_t table = ops;
    cap.ops = &table;
    cap.ops_size = sizeof(table) - 1;
    REQUIRE(chip_check_cap(&cap, id, 0) == SIZE);
    ++cap.ops_size;
    REQUIRE(chip_check_cap(&cap, id, 5) == XIAOTAI_OK);
    cap.features = XIAOTAI_CAMERA_DVP_CAPTURE;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    cap.features = bits | XIAOTAI_CAMERA_CSI_QUEUE;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    cap.features = bits | XIAOTAI_CAMERA_KEYFRAME;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    cap.features = bits;
    for (int i = 0; i < 5; ++i) {
        table = ops;
        if (i == 0) table.base.base.stream.open = NULL;
        if (i == 1) table.base.base.stream.acquire = NULL;
        if (i == 2) table.base.base.stream.release = NULL;
        if (i == 3) table.base.base.stream.close = NULL;
        if (i == 4) table.open_dvp = NULL;
        REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    }
    table = ops;
    cap.struct_size--;
    REQUIRE(chip_check_cap(&cap, id, 0) == SIZE);
    cap.struct_size++;
    cap.major = 2;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    cap.major = 1;
    REQUIRE(chip_check_cap(&cap, XIAOTAI_CHIP_DISPLAY, 0) == UNSUPPORTED);
    cap.limit = 0;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    cap.limit = sizeof(pixels);
    cap.ops = NULL;
    REQUIRE(chip_check_cap(&cap, id, 0) == UNSUPPORTED);
    return 0;
}

static int opening(void)
{
    xiaotai_stream_config_t c = config;
    xiaotai_camera_dvp_options_t a = options;
    xiaotai_stream_t *s = &legacy;
    uint32_t align = 13, id = 37;
#define REJECT(code) do { \
    REQUIRE(ops.open_dvp(&c, &a, &s, &align, &id) == (code)); \
    REQUIRE(s == &legacy && align == 13 && id == 37); \
} while (0)
    REQUIRE(ops.open_dvp(NULL, &a, &s, &align, &id) == ARG);
    REQUIRE(ops.open_dvp(&c, NULL, &s, &align, &id) == ARG);
    REQUIRE(ops.open_dvp(&c, &a, NULL, &align, &id) == ARG);
    REQUIRE(ops.open_dvp(&c, &a, &s, NULL, &id) == ARG);
    REQUIRE(ops.open_dvp(&c, &a, &s, &align, NULL) == ARG);
    REQUIRE(s == &legacy && align == 13 && id == 37);
    --c.struct_size;
    REJECT(SIZE);
    c = config;
    --a.struct_size;
    REJECT(SIZE);
    a = options;
    c.mode |= XIAOTAI_CAMERA_DVP_CAPTURE;
    REJECT(ARG);
    c = config;
    c.rate_hz = 1;
    REJECT(ARG);
    c = config;
    c.channels = 1;
    REJECT(ARG);
    c = config;
    c.width = 0;
    REJECT(ARG);
    c.width = 319;
    REJECT(ARG);
    c.width = UINT32_MAX - 1;
    REJECT(SIZE);
    c = config;
    c.height = 0;
    REJECT(ARG);
    c.height = 241;
    REJECT(SIZE);
    c = config;
    a.xclk_hz = 0;
    REJECT(ARG);
    a = options;
    a.buffers = 256;
    REJECT(ARG);
    a = options;
    a.sensor_id = 65536;
    REJECT(ARG);
    a = options;
    a.alternate_sensor_id = 65536;
    REJECT(ARG);
    a = options;
    a.controller = 1;
    REJECT(XIAOTAI_ERR_NOT_FOUND);
    a = options;
    c.endpoint = 1;
    REJECT(XIAOTAI_ERR_NOT_FOUND);
    c = config;
    c.format = XIAOTAI_FORMAT_JPEG;
    REJECT(UNSUPPORTED);
    c = config;
    c.width = 160; /* Valid shape, unsupported by the sensor. */
    REJECT(STATE);
    REQUIRE(!probes);
    bus_open = 1;
    REJECT(STATE);
    route_ready = 1;
    xiaotai_stream_t *basic = NULL;
    uint32_t basic_align = 0;
    REQUIRE(!io.open(&config, &basic, &basic_align));
    REJECT(BUSY);
    REQUIRE(!probes && !io.close(basic, 1));
    cleanup_error = BUSY;
    REJECT(XIAOTAI_FAIL);
    REQUIRE(probes == 1 && bus_borrowed);
    cleanup_error = TIMEOUT;
    a.xclk_hz = 0;
    REJECT(ARG);
    a = options;
    REJECT(TIMEOUT);
    REQUIRE(probes == 1 && bus_borrowed);
    cleanup_error = 0;
    REJECT(UNSUPPORTED);
    REQUIRE(probes == 2 && !bus_borrowed);
    c = config;
    a.xclk_hz = 24000000;
    REJECT(UNSUPPORTED);
    a = options;
    a.buffers = 1;
    REJECT(UNSUPPORTED);
    a = options;
    a.alternate_sensor_id = 0;
    REJECT(UNSUPPORTED);
    a.sensor_id = 0;
    pid = 0;
    REJECT(XIAOTAI_ERR_INVALID_RESPONSE);
    pid = 65536;
    REJECT(XIAOTAI_ERR_INVALID_RESPONSE);
    pid = 0x2145;
    init_error = XIAOTAI_ERR_NO_MEM;
    REJECT(XIAOTAI_ERR_NO_MEM);
    init_error = XIAOTAI_ERR_NOT_FOUND;
    REJECT(XIAOTAI_ERR_NOT_FOUND);
    REQUIRE(!bus_borrowed);
    init_error = 0;
    clock_hz = a.xclk_hz = 24000000; /* Board-supplied clock. */
    REQUIRE(!ops.open_dvp(&c, &a, &s, &align, &id) && id == pid && slots == 2);
    REQUIRE(!io.close(s, 1) && !bus_borrowed);
    clock_hz = options.xclk_hz;
    REQUIRE(!ops.open_dvp(&c, &options, &s, &align, &id) && id == pid);
    REQUIRE(!io.close(s, 1));
    pid = options.alternate_sensor_id;
#undef REJECT
    return 0;
}

static int ownership(void)
{
    xiaotai_stream_t *s = NULL, *other = &legacy;
    xiaotai_loan_t foreign = {1}, *loan = &foreign;
    const uint8_t *data = pixels + 1;
    uint32_t align = 0, id = 0;
    struct { xiaotai_camera_dvp_options_t a; uint32_t tail; } extended = {options, 99};
    extended.a.struct_size = sizeof(extended);
    extended.a.buffers = 2;
    REQUIRE(!ops.open_dvp(&config, &extended.a, &s, &align, &id));
    REQUIRE(s && id == 0x9b && align == 1 && bus_borrowed && extended.tail == 99);
    extended.a.buffers = 1;
    const unsigned before = probes;
    REQUIRE(ops.open_dvp(&config, &extended.a, &other, &align, &id) == BUSY);
    REQUIRE(io.open(&config, &other, &align) == BUSY);
    REQUIRE(other == &legacy && align == 1 && id == 0x9b && probes == before);
    struct { xiaotai_buffer_t b; uint32_t tail; } info =
        {{sizeof(info), 1, 2, 3, 4, 5, 6, 7, 8}, 11};
    xiaotai_buffer_t *b = &info.b;
    const xiaotai_buffer_t sentinel = *b;
    REQUIRE(io.acquire(NULL, &loan, &data, b, 0) == ARG);
    REQUIRE(io.acquire(s, NULL, &data, b, 0) == ARG);
    REQUIRE(io.acquire(s, &loan, NULL, b, 0) == ARG);
    REQUIRE(io.acquire(s, &loan, &data, NULL, 0) == ARG);
    REQUIRE(io.release(NULL) == ARG && io.close(NULL, 0) == ARG);
    REQUIRE(io.release(&foreign) == STATE && io.close(other, 0) == STATE);
    b->struct_size = sizeof(*b) - 1;
    REQUIRE(io.acquire(other, &loan, &data, b, 0) == SIZE);
    b->struct_size = sizeof(info);
    REQUIRE(io.acquire(other, &loan, &data, b, 0) == STATE);
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == TIMEOUT);
    REQUIRE(io.acquire(s, &loan, &data, b, 10) == TIMEOUT);
    length--;
    ready = 1;
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == XIAOTAI_ERR_INVALID_RESPONSE && returns == 1);
    REQUIRE(loan == &foreign && data == pixels + 1 && !memcmp(b, &sentinel, sizeof(*b)));
    length++;
    ready = 1;
    REQUIRE(!io.acquire(s, &loan, &data, b, 0) && loan == &frame && data == pixels);
    REQUIRE(b->struct_size == sizeof(info) && info.tail == 11 && b->timestamp_us == 1234567 &&
            b->capacity == length && b->bytes == length && b->stride == 640 &&
            !b->x && !b->y && b->width == 320 && b->height == 240);
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == BUSY);
    REQUIRE(io.release(&foreign) == STATE && foreign.held && frame.held);
    return_error = XIAOTAI_FAIL;
    ready = 1;
    REQUIRE(io.release(loan) == XIAOTAI_FAIL && frame.held && returns == 1);
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == BUSY && ready);
    return_error = 0;
    REQUIRE(!io.release(loan) && returns == 2);
    REQUIRE(io.release(loan) == STATE && returns == 2);
    REQUIRE(!io.acquire(s, &loan, &data, b, 0) && !ready && frame.held);
    REQUIRE(io.close(s, 0) == BUSY && bus_borrowed);
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == STATE);
    return_error = XIAOTAI_FAIL;
    REQUIRE(io.release(loan) == XIAOTAI_FAIL && frame.held && returns == 2 && data == pixels);
    REQUIRE(io.close(s, 5) == BUSY);
    return_error = 0;
    REQUIRE(!io.release(loan) && !frame.held && returns == 3);
    REQUIRE(io.release(loan) == STATE && returns == 3);
    REQUIRE(io.close(s, 0) == TIMEOUT && bus_borrowed);
    const unsigned count = drains;
    cleanup_error = BUSY;
    REQUIRE(io.close(s, 5) == XIAOTAI_FAIL && drains == count + 1 && bus_borrowed);
    REQUIRE(ops.open_dvp(&config, &options, &other, &align, &id) == BUSY && probes == before);
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == STATE);
    cleanup_error = 0;
    REQUIRE(!io.close(s, UINT32_MAX) && drains == count + 1 && !bus_borrowed);
    REQUIRE(io.close(s, 5) == STATE && io.acquire(s, &loan, &data, b, 0) == STATE);
    REQUIRE(!ops.open_dvp(&config, &options, &s, &align, &id));
    length = 0;
    ready = 1;
    return_error = XIAOTAI_FAIL;
    loan = &foreign;
    data = pixels + 1;
    *b = sentinel;
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == XIAOTAI_FAIL);
    REQUIRE(loan == &foreign && data == pixels + 1 && !memcmp(b, &sentinel, sizeof(*b)));
    REQUIRE(io.acquire(s, &loan, &data, b, 0) == STATE && !frame.held && returns == 3);
    REQUIRE(!io.close(s, 5) && !bus_borrowed);
    return 0;
}

int main(void)
{
    int err = discovery();
    if (!err) err = opening();
    if (!err) err = ownership();
    if (err) fprintf(stderr, "DVP contract failure at line %d\n", err);
    return err != 0;
}
