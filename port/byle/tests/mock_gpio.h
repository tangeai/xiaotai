// SPDX-License-Identifier: MIT
#pragma once
#include "mock_time.h"

#define IO_GROUP_NUM 16
#define IO_PORTB_01 (IO_GROUP_NUM + 1)

struct mock_port_b { uint32_t DIR, DIE, PU, PD; };
extern struct mock_port_b mock_b;
#define JL_PORTB (&mock_b)

int gpio_set_direction(uint32_t pin, uint32_t dir);
int gpio_set_die(uint32_t pin, int enabled);
int gpio_set_pull_up(uint32_t pin, int enabled);
int gpio_set_pull_down(uint32_t pin, int enabled);
int gpio_read(uint32_t pin);
