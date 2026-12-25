// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

uint64_t esp_gpio_reserve(uint64_t gpio_mask);
uint64_t esp_gpio_revoke(uint64_t gpio_mask);
bool esp_gpio_is_reserved(uint64_t gpio_mask);
