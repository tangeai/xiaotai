// SPDX-License-Identifier: MIT
#pragma once
#include "bus_internal.h"
#include <stdatomic.h>

enum { PANEL_PINS = 8 };
struct xiaotai_spi_panel {
    xiaotai_spi_panel_config_t cfg;
    uint32_t pins[PANEL_PINS];
    void *device, *io;
    bool bus_ready;
    enum { PANEL_NEW, PANEL_RESET, PANEL_READY, PANEL_ASLEEP, PANEL_CLOSING } state;
    bool display;
    enum { STRIP_IDLE, STRIP_ACTIVE, STRIP_CANCELLING } job;
    xiaotai_spi_panel_rect_t area;
    const uint8_t *pixels;
    xiaotai_spi_panel_done_t done;
    void *ctx;
    int result;
    xiaotai_signal_t work, collected, irq;
    atomic_bool stopping, stopped;
};

extern const xiaotai_spi_panel_ops_t bus_panel;
int panel_claim(xiaotai_spi_panel_t *p);
void panel_unclaim(xiaotai_spi_panel_t *p);
int panel_open(const xiaotai_spi_panel_config_t *, xiaotai_spi_panel_t **, uint32_t *);
int panel_control(xiaotai_spi_panel_t *, uint32_t, uint32_t, uint32_t);
int panel_init(xiaotai_spi_panel_t *, const xiaotai_spi_panel_cmd_t *, uint32_t, uint32_t);
int panel_binding(xiaotai_spi_panel_t *, void **, void **);
int panel_submit(xiaotai_spi_panel_t *, const xiaotai_spi_panel_rect_t *, const uint8_t *,
                 uint32_t, xiaotai_spi_panel_done_t, void *);
int panel_wait(xiaotai_spi_panel_t *, uint32_t, int *);
int panel_cancel(xiaotai_spi_panel_t *, uint32_t);
int panel_close(xiaotai_spi_panel_t *, uint32_t);

/* Platform operations. draw returns only after all hardware access has ended. */
int panel_hw_check(const xiaotai_spi_panel_t *p);
int panel_hw_open(xiaotai_spi_panel_t *p);
int panel_hw_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, bus_budget b);
int panel_hw_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t count, bus_budget b);
int panel_hw_draw(xiaotai_spi_panel_t *p);
int panel_hw_close(xiaotai_spi_panel_t *p, bus_budget b);
