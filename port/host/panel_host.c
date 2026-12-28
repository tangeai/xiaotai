// SPDX-License-Identifier: MIT
#include "panel_internal.h"
#include <string.h>

int panel_hw_check(const xiaotai_spi_panel_t *p)
{
    return (uint64_t)p->cfg.width * p->cfg.height * 2u > SIZE_MAX ? XIAOTAI_ERR_NOT_SUPPORTED : 0;
}

int panel_hw_open(xiaotai_spi_panel_t *p)
{
    p->device = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, p->cfg.width * p->cfg.height, 2);
    if (!p->device) return XIAOTAI_ERR_NO_MEM;
    p->io = &p->cfg;
    return 0;
}

int panel_hw_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, bus_budget b)
{
    (void)value;
    (void)b;
    if (op == XIAOTAI_SPI_PANEL_RESET) memset(p->device, 0, (size_t)p->cfg.width * p->cfg.height * 2);
    return 0;
}

int panel_hw_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t count, bus_budget b)
{
    (void)p;
    for (uint32_t i = 0; i < count; ++i) {
        if (cmds[i].delay_ms >= remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        if (cmds[i].delay_ms) xiaotai_delay_ms(cmds[i].delay_ms);
    }
    return 0;
}

int panel_hw_draw(xiaotai_spi_panel_t *p)
{
    const uint32_t w = p->cfg.flags & XIAOTAI_SPI_PANEL_SWAP_XY ? p->cfg.height : p->cfg.width;
    const xiaotai_spi_panel_rect_t r = p->area;
    for (uint32_t row = 0; row < r.height; ++row)
        memcpy((uint8_t *)p->device + ((size_t)(row + r.y) * w + r.x) * 2,
               p->pixels + (size_t)row * r.width * 2, r.width * 2);
    return 0;
}

int panel_hw_close(xiaotai_spi_panel_t *p, bus_budget b)
{
    (void)b;
    xiaotai_mem_free(p->device);
    p->device = p->io = NULL;
    return 0;
}
