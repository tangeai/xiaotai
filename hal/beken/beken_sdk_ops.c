// SPDX-License-Identifier: MIT
/* Beken BK7258 L5 board_ops adapter (xiaotai_beken_sdk_ops).
 *
 * Strictly pure C11 over L7 unified chip interfaces (xiaotai/port/), L6
 * cross-chip drivers (hal/drivers/st7789, hal/drivers/ft6336), and thin L7
 * hooks (beken_hooks.h). Driven exclusively by generated xiaotai_sdk_managed.h;
 * zero vendor SDK/RTOS headers and zero hardcoded product/interaction names. */
#include "beken_sdk_ops_internal.h"

#include "dual_eye_split.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)
#include "st7789.h"
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
#include "ft6336.h"
#endif

/* Standalone board probes compile this entry alone. Firmware and HAL tests
 * build each adapter as a separate translation unit. */
#ifndef XIAOTAI_BEKEN_SPLIT_OPS
#include "beken_sdk_ops_audio.c"
#include "beken_sdk_ops_camera.c"
#endif

/* ------------------------------------------------------ port cap helpers */

const void *bk_ops_query(uint32_t cap_id, size_t min_size)
{
    const xiaotai_chip_cap_t *cap = xiaotai_beken_chip_query(cap_id);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != cap_id ||
        cap->major != 1U || !cap->ops || cap->ops_size < min_size) {
        return NULL;
    }
    return cap->ops;
}

xiaotai_err_t bk_ops_open_gpio_out(const xiaotai_gpio_ops_t *gpio, int pin, bool high,
                                   xiaotai_gpio_t **out)
{
    if (!gpio || !gpio->open || !out || pin < 0) return XIAOTAI_ERR_INVALID_ARG;
    return gpio->open((uint32_t)pin, XIAOTAI_GPIO_OUTPUT, high ? 1U : 0U, 50U, out);
}

void bk_ops_close_gpio(const xiaotai_gpio_ops_t *gpio, xiaotai_gpio_t **handle)
{
    if (gpio && gpio->close && handle && *handle) {
        (void)gpio->close(*handle);
        *handle = NULL;
    }
}

#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
/* Shared peripheral power rail: opened once and kept asserted so audio, camera,
 * and display never cut power to another active peripheral sharing the rail. */
static struct {
    int pin;
    xiaotai_gpio_t *handle;
    const xiaotai_gpio_ops_t *gpio;
    bool ready;
} s_shared_rail = {.pin = -1};

xiaotai_err_t bk_ops_ensure_shared_rail(int pin)
{
    if (pin < 0) return XIAOTAI_OK;
    if (s_shared_rail.ready && s_shared_rail.pin == pin) {
        return (xiaotai_err_t)s_shared_rail.gpio->write(s_shared_rail.handle, 1U, 50U);
    }
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)bk_ops_query(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!gpio || !gpio->write) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_gpio_t *h = NULL;
    const xiaotai_err_t err = bk_ops_open_gpio_out(gpio, pin, true, &h);
    if (err != XIAOTAI_OK) return err;
    s_shared_rail.pin = pin;
    s_shared_rail.handle = h;
    s_shared_rail.gpio = gpio;
    s_shared_rail.ready = true;
    return XIAOTAI_OK;
}
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
static xiaotai_err_t open_gpio_in(const xiaotai_gpio_ops_t *gpio, int pin,
                                  xiaotai_gpio_t **out)
{
    if (!gpio || !gpio->open || !out || pin < 0) return XIAOTAI_ERR_INVALID_ARG;
    return gpio->open((uint32_t)pin, XIAOTAI_GPIO_INPUT, 0U, 50U, out);
}
#endif

/* ---------------------------------------------------------------- display */

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)

/* Single-panel ST7789 over L6 hal/drivers/st7789 (zero driver duplication). */
static struct {
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_spi_ops_t *spi;
    xiaotai_gpio_t *master_power;
    xiaotai_gpio_t *power;
    xiaotai_gpio_t *dc;
    xiaotai_gpio_t *reset;
    xiaotai_gpio_t *light;
    xiaotai_spi_t *bus;
    st7789_t panel;
    bool open;
} s_disp_st7789;

static void st7789_release_hw(void)
{
    if (s_disp_st7789.bus && s_disp_st7789.spi && s_disp_st7789.spi->close) {
        (void)s_disp_st7789.spi->close(s_disp_st7789.bus);
        s_disp_st7789.bus = NULL;
    }
    bk_ops_close_gpio(s_disp_st7789.gpio, &s_disp_st7789.light);
    bk_ops_close_gpio(s_disp_st7789.gpio, &s_disp_st7789.reset);
    bk_ops_close_gpio(s_disp_st7789.gpio, &s_disp_st7789.dc);
    bk_ops_close_gpio(s_disp_st7789.gpio, &s_disp_st7789.power);
    bk_ops_close_gpio(s_disp_st7789.gpio, &s_disp_st7789.master_power);
}

static xiaotai_err_t disp_st7789_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self;
    if (handles) memset(handles, 0, sizeof(*handles));
    if (s_disp_st7789.open) return XIAOTAI_OK;

    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)bk_ops_query(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    const xiaotai_spi_ops_t *spi =
        (const xiaotai_spi_ops_t *)bk_ops_query(XIAOTAI_CHIP_SPI, sizeof(*spi));
    if (!gpio || !spi || !spi->open || !spi->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_disp_st7789.gpio = gpio;
    s_disp_st7789.spi = spi;

    xiaotai_err_t err = XIAOTAI_OK;
    const bool bl_off_high = (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0);
#if defined(XIAOTAI_SDK_DISPLAY_MASTER_POWER_PIN)
    err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_MASTER_POWER_PIN, true,
                        &s_disp_st7789.master_power);
#endif
#if defined(XIAOTAI_SDK_DISPLAY_POWER_PIN)
    if (err == XIAOTAI_OK) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_POWER_PIN, true, &s_disp_st7789.power);
    }
#endif
    if (err == XIAOTAI_OK) {
        /* Open SPI controller before DC/RESET pins so controller pin muxing
         * cannot disturb panel control GPIOs. */
        err = spi->open((uint32_t)XIAOTAI_SDK_DISPLAY_SPI_ID,
                        (uint32_t)XIAOTAI_SDK_DISPLAY_CS_PIN,
                        0U, 40000000U, &s_disp_st7789.bus);
    }
    if (err == XIAOTAI_OK) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_BACKLIGHT_PIN, bl_off_high,
                            &s_disp_st7789.light);
    }
    if (err == XIAOTAI_OK) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_DC_PIN, false, &s_disp_st7789.dc);
    }
    if (err == XIAOTAI_OK) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_RESET_PIN, true, &s_disp_st7789.reset);
    }
    if (err == XIAOTAI_OK) {
        const bool swap_xy = (XIAOTAI_SDK_DISPLAY_SWAP_XY != 0);
        const st7789_config_t pcfg = {
            .dc = s_disp_st7789.dc,
            .reset = s_disp_st7789.reset,
            .light = s_disp_st7789.light,
            .pwm = NULL,
            .active_low = bl_off_high,
            .invert = (XIAOTAI_SDK_DISPLAY_INVERT != 0),
            .bgr = false,
            .swap_xy = swap_xy,
            .mirror_x = (XIAOTAI_SDK_DISPLAY_MIRROR_X != 0),
            .mirror_y = (XIAOTAI_SDK_DISPLAY_MIRROR_Y != 0),
            .width = swap_xy ? (uint32_t)XIAOTAI_SDK_DISPLAY_HEIGHT
                             : (uint32_t)XIAOTAI_SDK_DISPLAY_WIDTH,
            .height = swap_xy ? (uint32_t)XIAOTAI_SDK_DISPLAY_WIDTH
                              : (uint32_t)XIAOTAI_SDK_DISPLAY_HEIGHT,
            .col = 0U,
            .row = 0U,
        };
        memset(&s_disp_st7789.panel, 0, sizeof(s_disp_st7789.panel));
        err = (xiaotai_err_t)st7789_driver.open(&s_disp_st7789.panel, xiaotai_beken_chip_query,
                                                s_disp_st7789.bus, &pcfg, 2000U);
    }
    if (err != XIAOTAI_OK) {
        (void)st7789_close(&s_disp_st7789.panel, 500U);
        st7789_release_hw();
        return err;
    }
    s_disp_st7789.open = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_st7789_set_backlight(void *self, uint8_t percent)
{
    (void)self;
    if (!s_disp_st7789.open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100U) return XIAOTAI_ERR_INVALID_ARG;
    const bool bl_off_high = (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0);
    if (percent > 0U) {
        /* st7789_frame_ready() is a one-shot latch that returns early once
         * frame_ready is true; always drive the backlight GPIO explicitly so
         * off -> on transitions reliably re-enable illumination. */
        const xiaotai_err_t err = (xiaotai_err_t)st7789_frame_ready(&s_disp_st7789.panel, 500U);
        if (err != XIAOTAI_OK) return err;
        return (xiaotai_err_t)s_disp_st7789.gpio->write(s_disp_st7789.light,
                                                        bl_off_high ? 0U : 1U, 50U);
    }
    return (xiaotai_err_t)s_disp_st7789.gpio->write(s_disp_st7789.light,
                                                    bl_off_high ? 1U : 0U, 50U);
}

static xiaotai_err_t disp_st7789_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    if (!s_disp_st7789.open) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels || area->width == 0U || area->height == 0U ||
        area->x >= (uint16_t)XIAOTAI_SDK_DISPLAY_WIDTH ||
        area->y >= (uint16_t)XIAOTAI_SDK_DISPLAY_HEIGHT ||
        area->width > (uint16_t)XIAOTAI_SDK_DISPLAY_WIDTH - area->x ||
        area->height > (uint16_t)XIAOTAI_SDK_DISPLAY_HEIGHT - area->y) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const size_t bytes = (size_t)area->width * (size_t)area->height * 2U;
    return (xiaotai_err_t)st7789_write(&s_disp_st7789.panel, area->x, area->y,
                                       area->width, area->height,
                                       (const uint8_t *)pixels, bytes, 2000U);
}

static const xiaotai_display_t s_display_part = {
    .desc = {
        .width = XIAOTAI_SDK_DISPLAY_WIDTH,
        .height = XIAOTAI_SDK_DISPLAY_HEIGHT,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .round = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0U,
        .buffers = 0U,
        .buffer_align = 4U,
        .transfer_pixels = (uint32_t)XIAOTAI_SDK_DISPLAY_WIDTH * 24U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES,
    },
    .open = disp_st7789_open,
    .set_backlight = disp_st7789_set_backlight,
    .present = disp_st7789_present,
    .read_touch = NULL,
    .self = &s_disp_st7789,
};

#elif defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS)

/* SDK-managed dual-eye display (FR-HAL-05): single logical (2*panel_w) x panel_h
 * RGB565 surface split transparently across left (endpoint 0) and right (endpoint 1). */
static struct {
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_stream_ops_t *disp;
    xiaotai_gpio_t *backlight;
    xiaotai_stream_t *left;
    xiaotai_stream_t *right;
    bool open;
} s_disp_dual;

static xiaotai_err_t disp_dual_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self;
    if (handles) memset(handles, 0, sizeof(*handles));
    if (s_disp_dual.open) return XIAOTAI_OK;

    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)bk_ops_query(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    const xiaotai_stream_ops_t *disp =
        (const xiaotai_stream_ops_t *)bk_ops_query(XIAOTAI_CHIP_DISPLAY, sizeof(*disp));
    if (!gpio || !gpio->write || !disp || !disp->open || !disp->submit || !disp->wait || !disp->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    s_disp_dual.gpio = gpio;
    s_disp_dual.disp = disp;

    xiaotai_err_t err = XIAOTAI_OK;
#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN)
    err = bk_ops_ensure_shared_rail(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN);
#endif
    const bool bl_off_high = (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0);
    if (err == XIAOTAI_OK) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_BACKLIGHT_PIN, bl_off_high,
                            &s_disp_dual.backlight);
    }
    if (err == XIAOTAI_OK) {
        xiaotai_delay_ms(20U);
        err = xiaotai_beken_dual_eye_panel_init(
            (uint32_t)XIAOTAI_SDK_DISPLAY_LEFT_BUS,
            XIAOTAI_SDK_DISPLAY_LEFT_RESET_PIN,
            XIAOTAI_SDK_DISPLAY_LEFT_DC_PIN,
            (uint32_t)XIAOTAI_SDK_DISPLAY_RIGHT_BUS,
            XIAOTAI_SDK_DISPLAY_RIGHT_RESET_PIN,
            XIAOTAI_SDK_DISPLAY_RIGHT_DC_PIN);
    }

    uint32_t align = 0U;
    if (err == XIAOTAI_OK) {
        const xiaotai_stream_config_t lcfg = {
            .struct_size = sizeof(lcfg),
            .endpoint = 0U,
            .mode = XIAOTAI_DISPLAY_REGION,
            .format = XIAOTAI_FORMAT_RGB565LE,
            .width = XIAOTAI_SDK_DISPLAY_PANEL_WIDTH,
            .height = XIAOTAI_SDK_DISPLAY_PANEL_HEIGHT,
        };
        err = disp->open(&lcfg, &s_disp_dual.left, &align);
    }
    if (err == XIAOTAI_OK) {
        const xiaotai_stream_config_t rcfg = {
            .struct_size = sizeof(rcfg),
            .endpoint = 1U,
            .mode = XIAOTAI_DISPLAY_REGION,
            .format = XIAOTAI_FORMAT_RGB565LE,
            .width = XIAOTAI_SDK_DISPLAY_PANEL_WIDTH,
            .height = XIAOTAI_SDK_DISPLAY_PANEL_HEIGHT,
        };
        err = disp->open(&rcfg, &s_disp_dual.right, &align);
    }
    if (err != XIAOTAI_OK) {
        if (s_disp_dual.right) {
            (void)disp->close(s_disp_dual.right, 500U);
            s_disp_dual.right = NULL;
        }
        if (s_disp_dual.left) {
            (void)disp->close(s_disp_dual.left, 500U);
            s_disp_dual.left = NULL;
        }
        bk_ops_close_gpio(gpio, &s_disp_dual.backlight);
        return err;
    }
    s_disp_dual.open = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_dual_set_backlight(void *self, uint8_t percent)
{
    (void)self;
    if (!s_disp_dual.open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100U) return XIAOTAI_ERR_INVALID_ARG;
    const bool on = (percent > 0U);
    const bool high = (on != (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0));
    return (xiaotai_err_t)s_disp_dual.gpio->write(s_disp_dual.backlight, high ? 1U : 0U, 50U);
}

static xiaotai_err_t disp_dual_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    if (!s_disp_dual.open) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels) return XIAOTAI_ERR_INVALID_ARG;

    xiaotai_dual_eye_split_t split;
    const xiaotai_err_t serr = xiaotai_dual_eye_split_rect(
        XIAOTAI_SDK_DISPLAY_PANEL_WIDTH, XIAOTAI_SDK_DISPLAY_PANEL_HEIGHT, area, &split);
    if (serr != XIAOTAI_OK) return serr;

    const uint8_t *base = (const uint8_t *)pixels;
    xiaotai_job_t *ljob = NULL;
    xiaotai_job_t *rjob = NULL;
    xiaotai_err_t lerr = XIAOTAI_OK;
    xiaotai_err_t rerr = XIAOTAI_OK;

    if (split.left.active) {
        const uint32_t lbytes =
            (uint32_t)(split.left.height - 1U) * split.src_stride_bytes +
            (uint32_t)split.left.width * 2U;
        const xiaotai_buffer_t linfo = {
            .struct_size = sizeof(linfo),
            .capacity = lbytes,
            .bytes = lbytes,
            .stride = split.src_stride_bytes,
            .x = split.left.local_x,
            .y = split.left.local_y,
            .width = split.left.width,
            .height = split.left.height,
        };
        lerr = s_disp_dual.disp->submit(s_disp_dual.left,
                                        base + split.left.src_x_offset_px * 2U,
                                        &linfo, NULL, NULL, 0U, &ljob);
    }

    if (split.right.active) {
        const uint32_t rbytes =
            (uint32_t)(split.right.height - 1U) * split.src_stride_bytes +
            (uint32_t)split.right.width * 2U;
        const xiaotai_buffer_t rinfo = {
            .struct_size = sizeof(rinfo),
            .capacity = rbytes,
            .bytes = rbytes,
            .stride = split.src_stride_bytes,
            .x = split.right.local_x,
            .y = split.right.local_y,
            .width = split.right.width,
            .height = split.right.height,
        };
        rerr = s_disp_dual.disp->submit(s_disp_dual.right,
                                        base + split.right.src_x_offset_px * 2U,
                                        &rinfo, NULL, NULL, 0U, &rjob);
    }

    /* Always drain every accepted transfer, even if the sibling panel failed. */
    xiaotai_err_t lw_res = XIAOTAI_OK;
    xiaotai_err_t rw_res = XIAOTAI_OK;
    uint32_t produced = 0U;
    if (ljob) {
        const xiaotai_err_t w = s_disp_dual.disp->wait(ljob, 1000U, &lw_res, &produced);
        if (w != XIAOTAI_OK) lw_res = w;
    }
    if (rjob) {
        const xiaotai_err_t w = s_disp_dual.disp->wait(rjob, 1000U, &rw_res, &produced);
        if (w != XIAOTAI_OK) rw_res = w;
    }

    if (lerr != XIAOTAI_OK) return lerr;
    if (rerr != XIAOTAI_OK) return rerr;
    if (lw_res != XIAOTAI_OK) return lw_res;
    return rw_res;
}

static const xiaotai_display_t s_display_part = {
    .desc = {
        .width = XIAOTAI_SDK_DISPLAY_LOGICAL_WIDTH,
        .height = XIAOTAI_SDK_DISPLAY_LOGICAL_HEIGHT,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .round = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0U,
        .buffers = 0U,
        .buffer_align = 4U,
        .transfer_pixels = (uint32_t)XIAOTAI_SDK_DISPLAY_LOGICAL_WIDTH * 20U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES,
    },
    .open = disp_dual_open,
    .set_backlight = disp_dual_set_backlight,
    .present = disp_dual_present,
    .read_touch = NULL,
    .self = &s_disp_dual,
};

#endif /* display driver */

/* ----------------------------------------------------- independent touch */

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)

/* Independent FT6336 touch over L6 hal/drivers/ft6336 + shared I2C controller. */
static struct {
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_i2c_ops_t *i2c;
    xiaotai_gpio_t *reset;
    xiaotai_gpio_t *irq;
    xiaotai_i2c_t *bus;
    ft6336_t dev;
    bool open;
} s_touch_ft6336;

static uint32_t touch_i2c_controller_id(const char *bus_name)
{
    if (!bus_name) return 2U;
    if (strcmp(bus_name, "i2c0") == 0) return 0U;
    if (strcmp(bus_name, "i2c1") == 0) return 1U;
    return 2U; /* sim_i2c1 / sim_i2c0 default controller index on BK7258 */
}

static void touch_release_hw(void)
{
    if (s_touch_ft6336.bus && s_touch_ft6336.i2c && s_touch_ft6336.i2c->close) {
        (void)s_touch_ft6336.i2c->close(s_touch_ft6336.bus);
        s_touch_ft6336.bus = NULL;
    }
    bk_ops_close_gpio(s_touch_ft6336.gpio, &s_touch_ft6336.irq);
    bk_ops_close_gpio(s_touch_ft6336.gpio, &s_touch_ft6336.reset);
}

static xiaotai_err_t touch_ft6336_open(void *self)
{
    (void)self;
    if (s_touch_ft6336.open) return XIAOTAI_OK;

    const xiaotai_i2c_ops_t *i2c =
        (const xiaotai_i2c_ops_t *)bk_ops_query(XIAOTAI_CHIP_I2C, sizeof(*i2c));
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)bk_ops_query(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!i2c || !i2c->open || !i2c->close || !gpio) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_touch_ft6336.i2c = i2c;
    s_touch_ft6336.gpio = gpio;

    xiaotai_err_t err = XIAOTAI_OK;
#if defined(XIAOTAI_SDK_TOUCH_RESET_PIN)
    if (XIAOTAI_SDK_TOUCH_RESET_PIN >= 0) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_TOUCH_RESET_PIN, true, &s_touch_ft6336.reset);
    }
#endif
#if defined(XIAOTAI_SDK_TOUCH_INT_PIN)
    if (err == XIAOTAI_OK && XIAOTAI_SDK_TOUCH_INT_PIN >= 0) {
        err = open_gpio_in(gpio, XIAOTAI_SDK_TOUCH_INT_PIN, &s_touch_ft6336.irq);
    }
#endif
    if (err == XIAOTAI_OK) {
        err = i2c->open(touch_i2c_controller_id(XIAOTAI_SDK_TOUCH_I2C_BUS),
                        100000U, &s_touch_ft6336.bus);
    }
    if (err == XIAOTAI_OK) {
        const ft6336_config_t tcfg = {
            .reset = s_touch_ft6336.reset,
            .irq = s_touch_ft6336.irq,
            .address = (uint32_t)XIAOTAI_SDK_TOUCH_ADDRESS,
            .left = 0U,
            .top = 0U,
            .span_x = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_WIDTH,
            .span_y = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT,
            .width = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_WIDTH,
            .height = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT,
            .mirror_x = (XIAOTAI_SDK_TOUCH_MIRROR_X != 0),
            .mirror_y = (XIAOTAI_SDK_TOUCH_MIRROR_Y != 0),
            .swap_xy = (XIAOTAI_SDK_TOUCH_SWAP_XY != 0),
        };
        memset(&s_touch_ft6336.dev, 0, sizeof(s_touch_ft6336.dev));
        err = (xiaotai_err_t)ft6336_driver.open(&s_touch_ft6336.dev, xiaotai_beken_chip_query,
                                                s_touch_ft6336.bus, &tcfg, 1000U);
    }
    if (err != XIAOTAI_OK) {
        (void)ft6336_close(&s_touch_ft6336.dev, 500U);
        touch_release_hw();
        return err;
    }
    s_touch_ft6336.open = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t touch_ft6336_read(void *self, xiaotai_touch_point_t *points,
                                       size_t capacity, size_t *count)
{
    (void)self;
    if (!count || (capacity > 0U && !points)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0U;
    if (!s_touch_ft6336.open) return XIAOTAI_ERR_INVALID_STATE;

    ft6336_frame_t frame = {0};
    const xiaotai_err_t err = (xiaotai_err_t)ft6336_read(&s_touch_ft6336.dev, &frame, 100U);
    if (err != XIAOTAI_OK) return err;

    size_t out_n = 0U;
    for (uint32_t i = 0U; i < frame.count && out_n < capacity; ++i) {
        if (frame.points[i].event == FT6336_UP) continue;
        points[out_n++] = (xiaotai_touch_point_t){
            .x = (uint16_t)frame.points[i].x,
            .y = (uint16_t)frame.points[i].y,
        };
    }
    *count = out_n;
    return XIAOTAI_OK;
}

static xiaotai_err_t touch_ft6336_close(void *self)
{
    (void)self;
    if (!s_touch_ft6336.open) return XIAOTAI_OK;
    const xiaotai_err_t err = (xiaotai_err_t)ft6336_close(&s_touch_ft6336.dev, 500U);
    touch_release_hw();
    s_touch_ft6336.open = false;
    return err;
}

static const xiaotai_touch_t s_touch_part = {
    .desc = {
        .width = (XIAOTAI_SDK_TOUCH_SWAP_XY != 0) ? XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT
                                                  : XIAOTAI_SDK_TOUCH_NATIVE_WIDTH,
        .height = (XIAOTAI_SDK_TOUCH_SWAP_XY != 0) ? XIAOTAI_SDK_TOUCH_NATIVE_WIDTH
                                                   : XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT,
        .max_points = 2U,
    },
    .open = touch_ft6336_open,
    .read = touch_ft6336_read,
    .close = touch_ft6336_close,
    .self = &s_touch_ft6336,
};

#endif /* touch */

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID) || \
    (defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS))
static const xiaotai_display_t *sdk_display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_display_part : NULL;
}
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
static const xiaotai_touch_t *sdk_touch(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_touch_part : NULL;
}
#endif

/* ----------------------------------------------------------- indicators */

#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)

static struct {
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *red;
    xiaotai_gpio_t *green;
    bool ready;
} s_indicators;

static xiaotai_err_t indicators_init(void)
{
    if (s_indicators.ready) return XIAOTAI_OK;
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)bk_ops_query(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!gpio || !gpio->open || !gpio->write || !gpio->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool idle_high = (XIAOTAI_SDK_INDICATORS_ACTIVE_LOW != 0);
    xiaotai_err_t err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_INDICATORS_RED_PIN, idle_high, &s_indicators.red);
    if (err == XIAOTAI_OK) {
        err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_INDICATORS_GREEN_PIN, idle_high, &s_indicators.green);
    }
    if (err != XIAOTAI_OK) {
        bk_ops_close_gpio(gpio, &s_indicators.red);
        bk_ops_close_gpio(gpio, &s_indicators.green);
        return err;
    }
    s_indicators.gpio = gpio;
    s_indicators.ready = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t indicators_set(void *self, uint8_t red, uint8_t green, uint8_t blue)
{
    (void)self;
    (void)blue;
    if (!s_indicators.ready) return XIAOTAI_ERR_INVALID_STATE;
    const bool alow = (XIAOTAI_SDK_INDICATORS_ACTIVE_LOW != 0);
    const uint32_t rval = ((red != 0U) != alow) ? 1U : 0U;
    const uint32_t gval = ((green != 0U) != alow) ? 1U : 0U;
    xiaotai_err_t err = (xiaotai_err_t)s_indicators.gpio->write(s_indicators.red, rval, 50U);
    if (err == XIAOTAI_OK) {
        err = (xiaotai_err_t)s_indicators.gpio->write(s_indicators.green, gval, 50U);
    }
    return err;
}

static const xiaotai_output_t s_indicator_part = {
    .desc = {
        .kind = XIAOTAI_OUTPUT_RGB_LIGHT,
        .role = "status",
        .pixels = 1U,
    },
    .set = indicators_set,
    .write = NULL,
    .self = &s_indicators,
};

#endif /* indicators */

/* ----------------------------------------------------- board_ops dispatch */

static xiaotai_err_t sdk_ops_init(void *ctx)
{
    (void)ctx;
    xiaotai_err_t err = bk_ops_amp_init_pins();
    if (err != XIAOTAI_OK) return err;
#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
    err = indicators_init();
    if (err != XIAOTAI_OK) return err;
#endif
    return XIAOTAI_OK;
}

#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
static const xiaotai_output_t *sdk_output(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_indicator_part : NULL;
}
#endif

const xiaotai_board_ops_t xiaotai_beken_sdk_ops = {
    .init = sdk_ops_init,
    .audio_input = bk_ops_audio_input,
    .audio_output = bk_ops_audio_output,
#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID) || \
    (defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS))
    .display = sdk_display,
#endif
#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
    .camera = bk_ops_camera,
#endif
#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
    .output = sdk_output,
#endif
#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
    .touch = sdk_touch,
#endif
};

#ifdef XIAOTAI_BEKEN_HAL_TEST
void xiaotai_beken_sdk_ops_test_reset(void)
{
    bk_ops_audio_reset();

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)
    if (s_disp_st7789.open) {
        (void)st7789_close(&s_disp_st7789.panel, 500U);
        st7789_release_hw();
    }
    memset(&s_disp_st7789, 0, sizeof(s_disp_st7789));
#elif defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS)
    if (s_disp_dual.open) {
        if (s_disp_dual.right) (void)s_disp_dual.disp->close(s_disp_dual.right, 500U);
        if (s_disp_dual.left) (void)s_disp_dual.disp->close(s_disp_dual.left, 500U);
        bk_ops_close_gpio(s_disp_dual.gpio, &s_disp_dual.backlight);
    }
    memset(&s_disp_dual, 0, sizeof(s_disp_dual));
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
    (void)touch_ft6336_close(NULL);
    memset(&s_touch_ft6336, 0, sizeof(s_touch_ft6336));
#endif

    bk_ops_camera_reset();

#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
    bk_ops_close_gpio(s_indicators.gpio, &s_indicators.red);
    bk_ops_close_gpio(s_indicators.gpio, &s_indicators.green);
    memset(&s_indicators, 0, sizeof(s_indicators));
#endif

#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
    bk_ops_close_gpio(s_shared_rail.gpio, &s_shared_rail.handle);
    memset(&s_shared_rail, 0, sizeof(s_shared_rail));
    s_shared_rail.pin = -1;
#endif
}
#endif
