// SPDX-License-Identifier: MIT
/* Camera 1.5 extends the existing table. Only one backend owns endpoint
 * zero, even during rollback and between a failed close and its retry. */
#include "dvp_internal.h"
#include "bus_internal.h"
#ifdef BUS_CSI_QUEUE
#include "csi_internal.h"
#define BASIC bus_camera_csi.base.stream
#define ROUTED csi_bound
#else
#include "streams_idf.h"
#define BASIC bus_camera
#define ROUTED dvp_base_routed
#endif

enum phase { IDLE, ROLLBACK, RUNNING, STOPPING };
static struct {
    enum phase phase;
    uint32_t port;
    xiaotai_stream_t *stream;
    xiaotai_loan_t *loan;
    bool held;
} camera;

bool dvp_bound(void) { return camera.phase != IDLE; }

/* Non-dereferenceable tokens distinguish repeated loans of the same slot
 * and successive opens. The CSI queue uses odd tokens for its loans. */
static uintptr_t next_token(void)
{
    static uintptr_t generation;
    generation += 4;
    return generation | 2U;
}

static int drain_locked(uint32_t ms)
{
    int err = dvp_device_close(ms);
    if (!err) {
        camera.phase = IDLE;
        camera.stream = NULL;
    }
    dvp_bus_end(camera.port, err != 0);
    return err == XIAOTAI_ERR_BUSY ? XIAOTAI_FAIL : err;
}

static int drain(uint32_t ms)
{
    bus_budget budget = budget_start(ms);
    int err = dvp_bus_begin(camera.port, ms);
    if (err) return err == XIAOTAI_ERR_BUSY ? XIAOTAI_FAIL : err;
    return drain_locked(remaining(budget));
}

static int open_dvp(const xiaotai_stream_config_t *c, const xiaotai_camera_dvp_options_t *a,
                    xiaotai_stream_t **out, uint32_t *alignment, uint32_t *sensor_id)
{
    if (!c || !a || !out || !alignment || !sensor_id) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CAMERA_CAPTURE || c->rate_hz || c->channels ||
        !c->width || (c->width & 1U) || !c->height || !a->xclk_hz || a->buffers > UINT8_MAX ||
        a->sensor_id > UINT16_MAX || a->alternate_sensor_id > UINT16_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (c->width > DVP_LIMIT / 2U / c->height) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint || !dvp_controller_exists(a->controller)) return XIAOTAI_ERR_NOT_FOUND;
    if (c->format != XIAOTAI_FORMAT_YUYV) return XIAOTAI_ERR_NOT_SUPPORTED;
    int err = dvp_bus_begin(a->controller, UINT32_MAX);
    if (err) return err;
    if (ROUTED() || camera.phase == RUNNING || camera.phase == STOPPING) {
        dvp_bus_end(a->controller, dvp_bound() && camera.port == a->controller);
        return XIAOTAI_ERR_BUSY;
    }
    if (camera.phase == ROLLBACK) {
        dvp_bus_end(a->controller, camera.port == a->controller);
        err = drain(UINT32_MAX);
        if (err) return err;
        err = dvp_bus_begin(a->controller, UINT32_MAX);
        if (err) return err;
    }
    camera.port = a->controller;
    camera.phase = ROLLBACK;
    xiaotai_camera_dvp_options_t options = *a;
    if (!options.buffers) options.buffers = 2;
    uint32_t pid = 0;
    if (c->width != DVP_WIDTH || c->height != DVP_HEIGHT) err = XIAOTAI_ERR_NOT_SUPPORTED;
    else if (DVP_BYTES > SIZE_MAX / options.buffers) err = XIAOTAI_ERR_INVALID_SIZE;
    else err = dvp_device_open(&options, &pid);
    if (!err && (!pid || pid > UINT16_MAX)) err = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!err && (a->sensor_id || a->alternate_sensor_id) && pid != a->sensor_id &&
        pid != a->alternate_sensor_id) err = XIAOTAI_ERR_NOT_SUPPORTED;
    if (err) {
        int cleanup = drain_locked(UINT32_MAX);
        return cleanup ? cleanup : err;
    }
    camera.phase = RUNNING;
    camera.stream = (xiaotai_stream_t *)next_token();
    dvp_bus_end(camera.port, true);
    *out = camera.stream;
    *alignment = DVP_ALIGNMENT;
    *sensor_id = pid;
    return XIAOTAI_OK;
}

static int basic(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *alignment)
{
    if (!c || !s || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (dvp_bound()) return XIAOTAI_ERR_BUSY;
    return BASIC.open(c, s, alignment);
}

static int give(void)
{
    if (dvp_device_return()) return XIAOTAI_FAIL;
    camera.held = false;
    camera.loan = NULL;
    return XIAOTAI_OK;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *b, uint32_t ms)
{
    if (!s || !loan || !data || !b) return XIAOTAI_ERR_INVALID_ARG;
    if (b->struct_size < sizeof(*b)) return XIAOTAI_ERR_INVALID_SIZE;
    if (ROUTED()) return BASIC.acquire(s, loan, data, b, ms);
    if (s != camera.stream || camera.phase != RUNNING) return XIAOTAI_ERR_INVALID_STATE;
    if (camera.loan) return XIAOTAI_ERR_BUSY;
    bus_budget budget = budget_start(ms);
    dvp_frame_t f = {0};
    for (;;) {
        int err = dvp_device_poll(&f);
        if (!err) break;
        if (err != XIAOTAI_ERR_TIMEOUT) {
            camera.phase = STOPPING;
            return XIAOTAI_FAIL;
        }
        if (!remaining(budget)) return err;
        xiaotai_delay_ms(1);
        if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
    }
    camera.held = true;
    if (!f.data || (uintptr_t)f.data % DVP_ALIGNMENT || !f.valid || f.bytes != DVP_BYTES) {
        if (!give()) return XIAOTAI_ERR_INVALID_RESPONSE;
        camera.phase = STOPPING;
        return XIAOTAI_FAIL;
    }
    camera.loan = (xiaotai_loan_t *)next_token();
    *b = (xiaotai_buffer_t){b->struct_size, DVP_BYTES, f.timestamp, DVP_BYTES,
                            DVP_WIDTH * 2U, 0, 0, DVP_WIDTH, DVP_HEIGHT};
    *loan = camera.loan;
    *data = f.data;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *loan)
{
    if (!loan) return XIAOTAI_ERR_INVALID_ARG;
    if (ROUTED()) return BASIC.release(loan);
    if (loan != camera.loan) return XIAOTAI_ERR_INVALID_STATE;
    return give();
}

static int stop(xiaotai_stream_t *s, uint32_t ms)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (ROUTED()) return BASIC.close(s, ms);
    if (s != camera.stream) return XIAOTAI_ERR_INVALID_STATE;
    camera.phase = STOPPING;
    if (camera.loan) return XIAOTAI_ERR_BUSY;
    bus_budget budget = budget_start(ms);
    if (camera.held && give()) return XIAOTAI_FAIL;
    if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
    return drain(remaining(budget));
}

#ifdef BUS_CSI_QUEUE
static int prepare(uint32_t endpoint, uint32_t port, uint32_t hz)
{
    if (dvp_bound()) return XIAOTAI_ERR_BUSY;
    return bus_camera_csi.prepare_csi(endpoint, port, hz);
}

static int open_csi(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                    xiaotai_stream_t **out, uint32_t *alignment)
{
    return bus_camera_csi.open_csi(c, a, out, alignment);
}

static int start_csi(xiaotai_stream_t *s) { return bus_camera_csi.start_csi(s); }
static int info(xiaotai_loan_t *l, xiaotai_camera_csi_info_t *b) { return bus_camera_csi.csi_info(l, b); }
#endif

const xiaotai_camera_dvp_ops_t bus_camera_dvp = {
    .base = {
        .base.stream = {.open = basic, .acquire = acquire, .release = release, .close = stop},
#ifdef BUS_CSI_QUEUE
        .prepare_csi = prepare, .open_csi = open_csi, .start_csi = start_csi, .csi_info = info,
#endif
    },
    .open_dvp = open_dvp,
};
