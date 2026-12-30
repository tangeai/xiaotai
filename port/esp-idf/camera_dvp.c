// SPDX-License-Identifier: MIT
/* esp32-camera 2.1.7 on the S3 LCD_CAM peripheral. The board owns power
 * and the I2C master. Only the camera's devices and frame pool are ours. */
#include "dvp_internal.h"
#include "bus_internal.h"
#include "xiaotai_dvp_route.h"
#include "xiaotai/port/mem.h"
#include "esp_camera.h"
#include "soc/lcd_cam_struct.h"
#include <limits.h>

static const dvp_route_t route = XIAOTAI_DVP_ROUTE;
static bool claimed, initialized, clock_routed;
static camera_fb_t *held;

static int init_result(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_NOT_FOUND:
    case ESP_ERR_CAMERA_NOT_DETECTED: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_INVALID_RESPONSE:
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_INVALID_RESPONSE;
    case ESP_ERR_NOT_SUPPORTED:
    case ESP_ERR_CAMERA_NOT_SUPPORTED:
    case ESP_ERR_CAMERA_FAILED_TO_SET_FRAME_SIZE:
    case ESP_ERR_CAMERA_FAILED_TO_SET_OUT_FORMAT: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

static int readback(uint32_t *id)
{
    sensor_t *sensor = esp_camera_sensor_get();
    uint32_t pid = sensor ? sensor->id.PID : 0;
    if (!pid || pid > UINT16_MAX) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (sensor->xclk_freq_hz != (int)route.hz || sensor->status.framesize != FRAMESIZE_QVGA ||
        sensor->pixformat != PIXFORMAT_YUV422 || esp_camera_get_psram_mode())
        return XIAOTAI_ERR_NOT_SUPPORTED;
    /* S3 uses the integer LCD_CAM divider, not the LEDC frequency API.
     * Never inspect the internal divider for a board oscillator. */
    if (route.xclk >= 0 && (LCD_CAM.cam_ctrl.cam_clk_sel != 3 || LCD_CAM.cam_ctrl.cam_clkm_div_b ||
        (uint64_t)LCD_CAM.cam_ctrl.cam_clkm_div_num * route.hz != 160000000U))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    /* Both sensor initializers leave page zero selected. Check the wire
     * order there: the generic pixel format alone only says YUV422. */
    if (!sensor->get_reg || (pid != GC2145_PID && pid != GC0308_PID)) return XIAOTAI_ERR_NOT_SUPPORTED;
    int order = pid == GC2145_PID ? sensor->get_reg(sensor, 0x84, 0x1f) : sensor->get_reg(sensor, 0x24, 0x0f);
    if (order < 0) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (order != 2) return XIAOTAI_ERR_NOT_SUPPORTED;
    *id = pid;
    return XIAOTAI_OK;
}

int dvp_device_open(const xiaotai_camera_dvp_options_t *a, uint32_t *id)
{
    int err = dvp_route_claim(&route);
    if (err) return err;
    claimed = true;
    if (a->xclk_hz != route.hz || route.hz > INT_MAX) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* In 2.1.7 cam_config assigns frame_cnt = fb_count, and fails the
     * whole initialization if any of those slots cannot be allocated. */
    const camera_config_t cfg = {
        .pin_pwdn = -1, .pin_reset = -1, .pin_xclk = route.xclk, .xclk_freq_hz = (int)route.hz,
        .ledc_timer = (ledc_timer_t)route.timer, .ledc_channel = (ledc_channel_t)route.channel,
        .pin_sccb_sda = -1, .pin_sccb_scl = -1, .sccb_i2c_port = (int)a->controller,
        .pin_d0 = route.data[0], .pin_d1 = route.data[1], .pin_d2 = route.data[2], .pin_d3 = route.data[3],
        .pin_d4 = route.data[4], .pin_d5 = route.data[5], .pin_d6 = route.data[6], .pin_d7 = route.data[7],
        .pin_vsync = route.vsync, .pin_href = route.href, .pin_pclk = route.pclk,
        .pixel_format = PIXFORMAT_YUV422, .frame_size = FRAMESIZE_QVGA, .jpeg_quality = 12,
        .fb_count = a->buffers, .fb_location = CAMERA_FB_IN_PSRAM, .grab_mode = CAMERA_GRAB_LATEST,
    };
    clock_routed = route.xclk >= 0;
    esp_err_t result = esp_camera_init(&cfg);
    if (result != ESP_OK) return init_result(result); /* SDK rolls back init failures. */
    initialized = true;
    return readback(id);
}

int dvp_device_poll(dvp_frame_t *frame)
{
    if (!esp_camera_available_frames()) return XIAOTAI_ERR_TIMEOUT;
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) return XIAOTAI_ERR_TIMEOUT;
    if (!fb->buf || !xiaotai_mem_is_external(fb->buf)) {
        esp_camera_fb_return(fb);
        return XIAOTAI_FAIL;
    }
    held = fb;
    struct timeval t = fb->timestamp;
    *frame = (dvp_frame_t){
        .data = fb->buf, .bytes = fb->len,
        .timestamp = t.tv_sec < 0 || t.tv_usec < 0 || t.tv_usec >= 1000000 ? 0 :
                     (uint64_t)t.tv_sec * 1000000U + t.tv_usec,
        .valid = fb->width == DVP_WIDTH && fb->height == DVP_HEIGHT && fb->format == PIXFORMAT_YUV422,
    };
    return XIAOTAI_OK;
}

int dvp_device_return(void)
{
    /* The native function returns void and silently ignores a missing
     * singleton. Verify ownership before the only irreversible handoff. */
    if (!held || !esp_camera_sensor_get()) return XIAOTAI_FAIL;
    esp_camera_fb_return(held);
    held = NULL;
    return XIAOTAI_OK;
}

int dvp_device_close(uint32_t ms)
{
    bus_budget budget = budget_start(ms);
    /* The SDK stop is synchronous and has no poll mode. Never enter it
     * on a zero budget. Record completion before any subsequent failure. */
    if (initialized) {
        if (!ms) return XIAOTAI_ERR_TIMEOUT;
        if (esp_camera_deinit() != ESP_OK) return XIAOTAI_FAIL;
        held = NULL;
        initialized = false;
        if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
    }
    /* S3 deinit resets LCD_CAM, but leaves the GPIO matrix connected. */
    if (clock_routed) {
        if (bus_pin_reset((uint32_t)route.xclk)) return XIAOTAI_FAIL;
        clock_routed = false;
        if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
    }
    if (claimed) dvp_route_release(&route);
    claimed = false;
    return XIAOTAI_OK;
}
