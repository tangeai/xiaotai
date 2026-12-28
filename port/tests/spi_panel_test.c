// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdatomic.h>
#include "bus_host.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"

static atomic_uint calls;
static void done(void *ctx)
{
    assert(ctx == &calls && !xiaotai_in_isr());
    ++calls;
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_SPI);
    assert(cap && cap->minor >= 1 && cap->features & XIAOTAI_SPI_PANEL);
    const xiaotai_spi_panel_ops_t *o = cap->ops;
    assert(cap->ops_size >= sizeof(*o) && cap->limit == 4092);
    _Alignas(xiaotai_spi_panel_t *) xiaotai_spi_panel_config_t c = {
        .struct_size = sizeof(c), .controller = 1, .hz = 40000000, .sclk = 1,
        .data = {2, UINT32_MAX, UINT32_MAX, UINT32_MAX}, .cs = 3, .dc = 4,
        .reset = UINT32_MAX, .width = 6, .height = 4, .flags = XIAOTAI_SPI_PANEL_SWAP_XY,
        .max_bytes = 8,
    };
    xiaotai_spi_panel_t *p = NULL;
    xiaotai_spi_t *bus = NULL;
    uint32_t align = 17;
    c.struct_size = 0;
    assert(o->open_panel(&c, (void *)&c, &align) == XIAOTAI_ERR_INVALID_ARG);
    assert(o->open_panel(&c, &p, &c.struct_size) == XIAOTAI_ERR_INVALID_ARG);
    assert(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!p && align == 17 && !c.struct_size);
    c.struct_size = sizeof(c) - 1;
    assert(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_INVALID_SIZE);
    c.struct_size++;
    c.gap_x = 65533;
    assert(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_INVALID_ARG);
    c.gap_x--;
    c.dc = 2;
    assert(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_INVALID_ARG);
    c.dc = 4;
    c.max_bytes = 7;
    assert(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_INVALID_SIZE);
    c.max_bytes++;
    assert(!o->base.open(1, 9, 0, c.hz, &bus));
    assert(o->open_panel(&c, &p, &align) == XIAOTAI_ERR_BUSY && !p && align == 17);
    assert(!o->base.close(bus));
    const xiaotai_gpio_ops_t *g = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    xiaotai_gpio_t *pin;
    const uint8_t px[8] = {0xaa, 0x55};
    xiaotai_spi_panel_rect_t r = {2, 4, 2, 2};
    for (unsigned i = 0; i < 100; ++i) {
        assert(!o->open_panel(&c, &p, &align) && p && align == 1);
        assert(o->base.open(1, 9, 0, c.hz, &bus) == XIAOTAI_ERR_BUSY);
        assert(g->open(4, XIAOTAI_GPIO_OUTPUT, 0, 0, &pin) == XIAOTAI_ERR_BUSY);
        assert(o->init(p, NULL, 0, 100) == XIAOTAI_ERR_INVALID_ARG);
        xiaotai_spi_panel_cmd_t cmds[] = {{0x11, 0, 0, NULL}, {0x3a, 1, 0, NULL}};
        assert(!o->control(p, XIAOTAI_SPI_PANEL_RESET, 0, 100));
        assert(o->init(p, cmds, 65536, 100) == XIAOTAI_ERR_INVALID_SIZE);
        assert(o->init(p, cmds, 2, 100) == XIAOTAI_ERR_INVALID_ARG);
        cmds[1].params = px + 1;
        assert(!o->init(p, cmds, 2, 100));
        assert(o->init(p, cmds, 2, 100) == XIAOTAI_ERR_INVALID_STATE);
        assert(o->control(p, XIAOTAI_SPI_PANEL_BRIGHTNESS, 2, 100) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(!o->control(p, XIAOTAI_SPI_PANEL_SLEEP, 1, 100));
        assert(o->submit(p, &r, px, 8, done, &calls) == XIAOTAI_ERR_INVALID_STATE);
        assert(!o->control(p, XIAOTAI_SPI_PANEL_SLEEP, 0, 100));
        void *dev, *io;
        assert(o->binding(p, &dev, &dev) == XIAOTAI_ERR_INVALID_ARG);
        assert(!o->binding(p, &dev, &io) && dev && io);
        r.x = UINT32_MAX;
        assert(o->submit(p, &r, px, 8, done, &calls) == XIAOTAI_ERR_INVALID_ARG);
        r.x = 2;
        assert(o->submit(p, &r, px, 7, done, &calls) == XIAOTAI_ERR_INVALID_SIZE);
        assert(!o->submit(p, &r, px, 8, done, &calls));
        assert(o->submit(p, &r, px, 8, done, &calls) == XIAOTAI_ERR_BUSY);
        assert(o->binding(p, &dev, &io) == XIAOTAI_ERR_BUSY);
        assert(o->close_panel(p, 0) == XIAOTAI_ERR_BUSY);
        assert(o->submit(p, &r, px, 8, done, &calls) == XIAOTAI_ERR_INVALID_STATE);
        int result = 17;
        if (i % 2) assert(!o->cancel(p, 500));
        else assert(!o->wait(p, 500, &result) && !result);
        assert(calls == i + 1 && o->cancel(p, 0) == XIAOTAI_ERR_INVALID_STATE);
        assert(!o->close_panel(p, 500));
    }
    assert(!g->open(4, XIAOTAI_GPIO_OUTPUT, 0, 100, &pin));
    assert(!g->close(pin));
    return 0;
}
