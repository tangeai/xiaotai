// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* One sequence for call, intercom and live, retained across business resets.
 * The cloud link worker owns the counter. A nonzero floor is inclusive. */
uint64_t business_generation(uint64_t floor);
