// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);
// Install on a quiescent controller. Called once per combined transaction.
typedef int (*bus_responder)(uint32_t addr, const uint8_t *, uint32_t, uint8_t *, uint32_t, uint32_t ms);
void bus_host_i2c(uint32_t port, bus_responder fn);
uint32_t bus_host_bytes(uint32_t port);
void bus_host_edge(uint32_t pin, uint32_t level);
uint32_t bus_host_level(uint32_t pin);
uint32_t bus_host_pin_dir(uint32_t pin);
void bus_host_pin_fail(uint32_t pin, xiaotai_err_t error);
