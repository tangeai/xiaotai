// SPDX-License-Identifier: MIT
#pragma once
#define SOC_I2C_NUM 2
#define GPIO_IS_VALID_GPIO(pin) ((pin) >= 0 && (pin) < 55)
#define GPIO_IS_VALID_OUTPUT_GPIO(pin) ((pin) >= 0 && (pin) < 55)
int gpio_get_level(int pin);
