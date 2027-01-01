// SPDX-License-Identifier: MIT
/* Drive the real OLED part with a synchronous I2C recorder. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

#include "xiaotai/drivers/display_ssd1306.h"
#include "xiaotai/hal.h"
#include "xiaotai_mem_host.h"

struct xiaotai_i2c_bus {
    unsigned writes, starts, fail_at;
    uint8_t last_pixel;
};

static xiaotai_i2c_bus_t bus;
static const xiaotai_display_t *display;
static const xiaotai_rect_t area = {0, 0, 1, 1};
static const uint16_t white = 0xffff;
static unsigned binds;
static bool fail_draw, release_handles, borrowed;

xiaotai_err_t xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *b, uint8_t addr, const uint8_t *data, size_t size)
{
    assert(b == &bus && addr == 0x3c && size > 1);
    if (data[0] == 0 && data[1] == 0xae && size > 2) ++b->starts;
    if (++b->writes == b->fail_at) return XIAOTAI_ERR_TIMEOUT;
    if (data[0] == 0x40) b->last_pixel = data[1];
    return XIAOTAI_OK;
}

static xiaotai_err_t bind_frame(void *ctx, const xiaotai_display_handles_t *handles, bool *released)
{
    assert(ctx == &bus && handles && !handles->panel && !handles->panel_io);
    assert(!handles->touch && handles->touch_error == XIAOTAI_OK && released && !*released);
    ++binds;
    void *self = display->self;
    int rc = display->open(self, NULL);
    assert(rc == XIAOTAI_ERR_BUSY);
    rc = display->open_bound(self, bind_frame, ctx);
    assert(rc == XIAOTAI_ERR_BUSY);
    if (!borrowed) {
        rc = display->set_backlight(self, 100);
        assert(rc == XIAOTAI_ERR_INVALID_STATE);
        assert(bus.last_pixel == 0);
    }
    if (fail_draw) bus.fail_at = bus.writes + 2; /* Window accepted, pixel write fails. */
    xiaotai_err_t err = display->present(self, &area, &white);
    if (err != XIAOTAI_OK) *released = release_handles;
    return err;
}

int main(int argc, char **argv)
{
    const xiaotai_display_ssd1306_config_t config = {.bus = &bus, .width = 128, .height = 64};
    int rc = xiaotai_display_ssd1306_create(&config, &display);
    assert(rc == XIAOTAI_OK);
    assert(display && display->open_bound && !display->desc.touch && !bus.writes);
    void *self = display->self;
    const int64_t allocated = xiaotai_mem_host_outstanding();
    rc = display->open_bound(self, NULL, NULL);
    assert(rc == XIAOTAI_ERR_INVALID_ARG && !bus.writes);
    bus.fail_at = 3; /* Built-in clear fails before binding. */
    rc = display->open_bound(self, bind_frame, &bus);
    assert(rc == XIAOTAI_ERR_TIMEOUT && !binds);
    rc = display->present(self, &area, &white);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);

    fail_draw = true;
    release_handles = argc == 1;
    rc = display->open_bound(self, bind_frame, &bus);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(binds == 1 && bus.starts == 2 && xiaotai_mem_host_outstanding() == allocated);
    rc = display->present(self, &area, &white);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    if (!release_handles) {
        assert(argc == 2 && !strcmp(argv[1], "retain"));
        const unsigned before = bus.writes;
        rc = display->open(self, NULL);
        assert(rc == XIAOTAI_ERR_BUSY);
        rc = display->open_bound(self, bind_frame, &bus);
        assert(rc == XIAOTAI_ERR_BUSY);
        assert(binds == 1 && bus.writes == before);
        return 0;
    }

    fail_draw = false;
    rc = display->open_bound(self, bind_frame, &bus);
    assert(rc == XIAOTAI_OK);
    assert(binds == 2 && bus.starts == 3 && bus.last_pixel == 1);
    rc = display->set_backlight(self, 100);
    assert(rc == XIAOTAI_OK);
    borrowed = true;
    fail_draw = true;
    rc = display->open_bound(self, bind_frame, &bus);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    rc = display->open(self, NULL);
    assert(rc == XIAOTAI_OK);
    rc = display->present(self, &area, &white);
    assert(rc == XIAOTAI_OK);
    assert(binds == 3 && bus.starts == 3 && xiaotai_mem_host_outstanding() == allocated);
    return 0;
}
