// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef uint32_t gpio_id_t;
typedef void (*gpio_isr_t)(gpio_id_t gpio_id);
typedef enum {
    GPIO_INT_TYPE_RISING_EDGE = 0,
    GPIO_INT_TYPE_FALLING_EDGE = 1,
} gpio_int_type_t;

bk_err_t bk_gpio_enable_output(gpio_id_t id);
bk_err_t bk_gpio_disable_output(gpio_id_t id);
bk_err_t bk_gpio_enable_input(gpio_id_t id);
bk_err_t bk_gpio_set_output_high(gpio_id_t id);
bk_err_t bk_gpio_set_output_low(gpio_id_t id);
uint32_t bk_gpio_get_input(gpio_id_t id);
bk_err_t bk_gpio_set_interrupt_type(gpio_id_t id, gpio_int_type_t type);
bk_err_t bk_gpio_register_isr(gpio_id_t id, gpio_isr_t isr);
bk_err_t bk_gpio_enable_interrupt(gpio_id_t id);
bk_err_t bk_gpio_disable_interrupt(gpio_id_t id);
