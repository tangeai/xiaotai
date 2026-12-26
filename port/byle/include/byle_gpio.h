// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"

/* Native number for the SDK pin named PB1. Not a connector position. */
#define BYLE_GPIO_PB1 17U

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);
