/* Single-SIM Air adapter. The HM runtime holds only a generation,
 * never a pointer into a modem or LVGL object. */
#pragma once
#include "tirtc_network.h"

void air_route_sample(const tirtc_ui_network_t *sample, bool online, bool clock_ok);
void air_route_retrying(void);
