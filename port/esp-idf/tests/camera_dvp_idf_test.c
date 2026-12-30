// SPDX-License-Identifier: MIT
/* Real discovery, stream state, controller and pin reservations. Only SDK,
 * GPIO/PWM hardware and time are simulated. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "bus_idf.h"
#include "bus_internal.h"
#include "dvp_internal.h"
#include "streams_idf.h"
#include "driver/i2c_master.h"
#include "esp_camera.h"
#include "soc/lcd_cam_struct.h"
#include "xiaotai/port/mem.h"

#ifdef EXTERNAL_XCLK
#define HZ 24000000
#else
#define HZ 20000000
#endif
static bool master, ready, missing, fail_lock, external = true, direct_dma;
static int init_error, deinit_error, order = 2, reads, inits, stops, fb_gets, returns;
static int64_t now, deinit_us;
static int reset_error;
static xiaotai_mutex_t *locked;
_Alignas(16) static uint8_t pixels[153600];
static camera_fb_t fb = {pixels, sizeof(pixels), 320, 240, PIXFORMAT_YUV422, {1, 234567}};
lcd_cam_dev_t LCD_CAM = {{8, 0, 0, 3}};

static int format(sensor_t *s, int reg, int mask)
{
    assert(locked);
    if (s->id.PID == GC2145_PID) assert(reg == 0x84 && mask == 31);
    else assert(s->id.PID == GC0308_PID && reg == 0x24 && mask == 15);
    ++reads;
    return order;
}
static sensor_t sensor = {{GC2145_PID}, {FRAMESIZE_QVGA}, HZ, PIXFORMAT_YUV422, format};
esp_err_t esp_camera_init(const camera_config_t *c)
{
    assert(locked && master && c->pin_sccb_sda == -1 && c->pin_sccb_scl == -1 && c->sccb_i2c_port == 1);
    assert(c->pin_pwdn == -1 && c->pin_reset == -1 && c->xclk_freq_hz == HZ);
#ifdef EXTERNAL_XCLK
    assert(c->pin_xclk == -1 && c->pin_d0 == 39 && c->pin_d7 == 47 && c->pin_pclk == 45);
    assert(c->pin_vsync == 46 && c->pin_href == 38);
#else
    assert(c->pin_xclk == 5 && c->ledc_timer == 1 && c->ledc_channel == 1);
    assert(c->pin_d0 == 16 && c->pin_d1 == 18 && c->pin_d2 == 8 && c->pin_d3 == 17);
    assert(c->pin_d4 == 15 && c->pin_d5 == 6 && c->pin_d6 == 4 && c->pin_d7 == 9);
    assert(c->pin_vsync == 3 && c->pin_href == 46 && c->pin_pclk == 7);
#endif
    assert(c->pixel_format == PIXFORMAT_YUV422 && c->frame_size == FRAMESIZE_QVGA && c->jpeg_quality == 12);
    assert(c->fb_count == 2 && c->fb_location == CAMERA_FB_IN_PSRAM && c->grab_mode == CAMERA_GRAB_LATEST);
    ++inits;
    return init_error;
}
sensor_t *esp_camera_sensor_get(void) { return missing ? NULL : &sensor; }
bool esp_camera_get_psram_mode(void) { assert(locked); return direct_dma; }
esp_err_t esp_camera_deinit(void) { assert(locked); ++stops; now += deinit_us; return deinit_error; }
bool esp_camera_available_frames(void) { assert(!locked); return ready; }
camera_fb_t *esp_camera_fb_get(void) { assert(!locked && ready); ready = false; ++fb_gets; return &fb; }
void esp_camera_fb_return(camera_fb_t *f) { assert(!locked && f == &fb); ++returns; }
bool xiaotai_mem_is_external(const void *ptr) { return external && ptr == pixels; }
int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += ms * 1000; }
int xiaotai_mutex_init(xiaotai_mutex_t *m) { (void)m; return 0; }
bool xiaotai_mutex_lock(xiaotai_mutex_t *m, uint32_t ms)
{
    (void)ms;
    if (fail_lock || locked) return false;
    locked = m;
    return true;
}
void xiaotai_mutex_unlock(xiaotai_mutex_t *m) { assert(locked == m); locked = NULL; }
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c, i2c_master_bus_handle_t *o)
{
    assert(locked && !master && c->i2c_port == 1);
    master = true;
    *o = (void *)&master;
    return ESP_OK;
}
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t h)
{
    assert(locked && master && h == (void *)&master);
    master = false;
    return ESP_OK;
}
int gpio_get_level(int pin) { (void)pin; return 1; }
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t bus) { (void)bus; abort(); }
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t h, const i2c_device_config_t *c,
                                    i2c_master_dev_handle_t *d) { (void)h; (void)c; (void)d; abort(); }
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d) { (void)d; abort(); }
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *t, size_t n,
                                      uint8_t *r, size_t m, int ms)
{ (void)d; (void)t; (void)n; (void)r; (void)m; (void)ms; abort(); }
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *t, size_t n, int ms)
{ (void)d; (void)t; (void)n; (void)ms; abort(); }
esp_err_t i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *r, size_t n, int ms)
{ (void)d; (void)r; (void)n; (void)ms; abort(); }
esp_err_t i2c_master_probe(i2c_master_bus_handle_t h, uint16_t a, int ms)
{ (void)h; (void)a; (void)ms; abort(); }
int bus_registry_lock(void) { return 0; }
void bus_registry_unlock(void) {}
int bus_pin_setup(uint32_t p, uint32_t d, uint32_t v) { (void)p; (void)d; (void)v; return 0; }
int bus_pin_write(uint32_t p, uint32_t v) { (void)p; (void)v; abort(); }
int bus_pin_reset(uint32_t p)
{
    assert(HZ == 20000000 && p == 5 && locked);
    return reset_error;
}
int bus_pin_read(uint32_t p, uint32_t *v) { (void)p; (void)v; abort(); }
int bus_watch(uint32_t p, uint32_t e, xiaotai_gpio_irq_t f, void *c)
{ (void)p; (void)e; (void)f; (void)c; abort(); }
int bus_unwatch(uint32_t p, bus_budget b) { (void)p; (void)b; abort(); }
const bus_wave_limits_t bus_wave_limits = {.timers = 4, .channels = 8, .max_bits = 14};
int bus_wave_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *f, uint32_t *ppm)
{ (void)d; (void)hz; (void)duty; (void)f; (void)ppm; abort(); }
int bus_wave_stop(xiaotai_pwm_t *d) { (void)d; return 0; }
const xiaotai_kv_ro_ops_t bus_kv_ro = {0};

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    assert(cap && cap->ops_size >= sizeof(xiaotai_camera_dvp_ops_t));
    assert(cap->features == (XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_DVP_CAPTURE));
    const xiaotai_camera_dvp_ops_t *ops = cap->ops;
    const xiaotai_stream_ops_t *io = &ops->base.base.stream;
    xiaotai_stream_config_t c = {sizeof(c), 0, XIAOTAI_CAMERA_CAPTURE, XIAOTAI_FORMAT_YUYV, 320, 240, 0, 0};
    xiaotai_camera_dvp_options_t a = {sizeof(a), 1, HZ, 0, GC2145_PID, GC0308_PID};
    xiaotai_stream_t *s = (void *)&a;
    uint32_t align = 77, pid = 88;
#define OPEN() ops->open_dvp(&c, &a, &s, &align, &pid)
    CHECK(OPEN() == XIAOTAI_ERR_INVALID_STATE && !locked);
    const xiaotai_i2c_shared_ops_t *shared = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_i2c_t *wire = NULL;
    const xiaotai_i2c_config_t cfg = {sizeof(cfg), 1, 1, 2, 100000, 1};
    CHECK(!shared->open_config(&cfg, &wire));
    fail_lock = true;
    CHECK(OPEN() == XIAOTAI_ERR_TIMEOUT && !inits);
    fail_lock = false;
    a.xclk_hz--;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED && !inits);
    a.xclk_hz++;
    const int native[] = {ESP_ERR_NO_MEM, ESP_ERR_CAMERA_NOT_DETECTED, ESP_ERR_INVALID_RESPONSE,
                          ESP_ERR_CAMERA_FAILED_TO_SET_FRAME_SIZE, ESP_FAIL};
    const int expected[] = {XIAOTAI_ERR_NO_MEM, XIAOTAI_ERR_NOT_FOUND, XIAOTAI_ERR_INVALID_RESPONSE,
                            XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_FAIL};
    for (unsigned i = 0; i < sizeof(native)/sizeof(native[0]); ++i) {
        init_error = native[i];
        CHECK(OPEN() == expected[i] && !locked && !stops);
    }
    init_error = 0;
    missing = true;
    CHECK(OPEN() == XIAOTAI_ERR_INVALID_RESPONSE && stops == 1);
    missing = false;
    sensor.id.PID = 0;
    sensor.status.framesize = 0;
    CHECK(OPEN() == XIAOTAI_ERR_INVALID_RESPONSE);
    sensor.id.PID = 65536;
    CHECK(OPEN() == XIAOTAI_ERR_INVALID_RESPONSE);
    sensor.id.PID = GC2145_PID;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED && !reads);
    sensor.status.framesize = FRAMESIZE_QVGA;
    sensor.xclk_freq_hz++;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED && !reads);
    sensor.xclk_freq_hz--;
    sensor.pixformat = PIXFORMAT_JPEG;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED && !reads);
    sensor.pixformat = PIXFORMAT_YUV422;
#ifndef EXTERNAL_XCLK
    LCD_CAM.cam_ctrl.cam_clkm_div_num = 7;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED && !reads);
    LCD_CAM.cam_ctrl.cam_clkm_div_num = 8;
#endif
    order = -1;
    CHECK(OPEN() == XIAOTAI_ERR_INVALID_RESPONSE);
    order = 3;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    order = 2;
    direct_dma = true;
    CHECK(OPEN() == XIAOTAI_ERR_NOT_SUPPORTED);
    direct_dma = false;
    a.sensor_id = 1;
    deinit_error = ESP_ERR_INVALID_STATE;
    CHECK(OPEN() == XIAOTAI_FAIL && !locked);
    int probes = inits;
    CHECK(OPEN() == XIAOTAI_FAIL && inits == probes && !locked);
    assert(s == (void *)&a && align == 77 && pid == 88);
    CHECK(shared->base.close(wire) == XIAOTAI_ERR_BUSY);
    deinit_error = 0;
    a.sensor_id = GC2145_PID;
    CHECK(!OPEN() && pid == GC2145_PID && !locked);
    CHECK(!io->close(s, UINT32_MAX));
    xiaotai_pwm_config_t pwm = {.explicit_route = 1};
    xiaotai_pwm_t *wave;
#ifndef EXTERNAL_XCLK
    pwm.timer = pwm.channel = 1;
#endif
    CHECK(!bus_pwm.open_config(30, &pwm, &wave));
    sensor.id.PID = GC0308_PID;
#ifndef EXTERNAL_XCLK
    CHECK(OPEN() == XIAOTAI_ERR_BUSY);
    CHECK(!bus_pwm.base.close(wave));
#endif
    CHECK(!OPEN() && pid == GC0308_PID && !locked);
    const xiaotai_i2c_config_t conflict = {sizeof(conflict), 0, 46, 10, 100000, 1};
    xiaotai_i2c_t *other = NULL;
    CHECK(shared->open_config(&conflict, &other) == XIAOTAI_ERR_BUSY && !other);
    CHECK(bus_route_camera(NULL) == XIAOTAI_ERR_BUSY && shared->base.close(wire) == XIAOTAI_ERR_BUSY);
    xiaotai_buffer_t b = {.struct_size = sizeof(b)};
    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
#define POLL() io->acquire(s, &loan, &data, &b, 0)
    CHECK(POLL() == XIAOTAI_ERR_TIMEOUT && !fb_gets);
    CHECK(io->acquire(s, &loan, &data, &b, 2) == XIAOTAI_ERR_TIMEOUT && now == 2000);
    fb.len--;
    ready = true;
    CHECK(POLL() == XIAOTAI_ERR_INVALID_RESPONSE && returns == 1 && !loan && !data);
    fb.len++;
    ready = true;
    CHECK(!POLL() && data == pixels && b.timestamp_us == 1234567 && b.bytes == sizeof(pixels));
    CHECK(io->close(s, 0) == XIAOTAI_ERR_BUSY);
    missing = true;
    CHECK(io->release(loan) == XIAOTAI_FAIL && returns == 1);
    missing = false;
    CHECK(!io->release(loan) && returns == 2 && io->release(loan) == XIAOTAI_ERR_INVALID_STATE);
    fail_lock = true;
    CHECK(io->close(s, 0) == XIAOTAI_ERR_TIMEOUT);
    fail_lock = false;
    deinit_error = ESP_FAIL;
    CHECK(io->close(s, UINT32_MAX) == XIAOTAI_FAIL && !locked);
    CHECK(POLL() == XIAOTAI_ERR_INVALID_STATE && OPEN() == XIAOTAI_ERR_BUSY);
    deinit_error = 0;
    int before = stops;
    CHECK(io->close(s, 0) == XIAOTAI_ERR_TIMEOUT && stops == before);
    deinit_us = 2000;
    CHECK(io->close(s, 1) == XIAOTAI_ERR_TIMEOUT && stops == before + 1);
    CHECK(shared->base.close(wire) == XIAOTAI_ERR_BUSY && POLL() == XIAOTAI_ERR_INVALID_STATE);
#ifndef EXTERNAL_XCLK
    reset_error = ESP_FAIL;
    CHECK(io->close(s, UINT32_MAX) == XIAOTAI_FAIL && stops == before + 1);
    CHECK(bus_pwm.open_config(30, &pwm, &wave) == XIAOTAI_ERR_BUSY);
    reset_error = 0;
#endif
    CHECK(!io->close(s, UINT32_MAX) && stops == before + 1 && !shared->base.close(wire));
    CHECK(!shared->open_config(&cfg, &wire));
    deinit_us = 0;
    CHECK(!OPEN());
    fb.width--;
    missing = ready = true;
    CHECK(POLL() == XIAOTAI_FAIL && POLL() == XIAOTAI_ERR_INVALID_STATE);
    missing = false;
    CHECK(!io->close(s, UINT32_MAX) && returns == 3);
    fb.width++;
    CHECK(!OPEN());
    external = false;
    ready = true;
    CHECK(POLL() == XIAOTAI_FAIL && returns == 4);
    CHECK(POLL() == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!io->close(s, UINT32_MAX) && returns == 4);
    external = true;
    CHECK(!OPEN());
    fb.buf = NULL;
    ready = true;
    CHECK(POLL() == XIAOTAI_FAIL && returns == 5);
    CHECK(POLL() == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!io->close(s, UINT32_MAX) && returns == 5);
    fb.buf = pixels;
    /* Bypass the stream's normal loan guard to exercise native teardown. */
    CHECK(!OPEN());
    dvp_frame_t frame;
    ready = true;
    CHECK(!dvp_device_poll(&frame));
    CHECK(!io->close(s, UINT32_MAX));
    CHECK(dvp_device_return() == XIAOTAI_FAIL && returns == 5);
#ifdef EXTERNAL_XCLK
    CHECK(!bus_pwm.base.close(wave));
#endif
    bus_camera_route_t r = {.format = XIAOTAI_FORMAT_YUYV, .width = 320, .height = 240, .stride = 640};
    CHECK(!bus_route_camera(&r) && !io->open(&c, &s, &align));
    CHECK(OPEN() == XIAOTAI_ERR_BUSY && !io->close(s, 0) && !bus_route_camera(NULL));
    CHECK(!shared->base.close(wire) && !master);
    return 0;
}
