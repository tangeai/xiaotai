// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef uint32_t gpio_id_t;
typedef void (*gpio_isr_t)(gpio_id_t gpio_id);
typedef enum {
    GPIO_IO_DISABLE = 0,
    GPIO_OUTPUT_ENABLE = 1,
    GPIO_INPUT_ENABLE = 2,
    GPIO_IO_INVALID = 3,
} gpio_io_mode_t;
typedef enum {
    GPIO_PULL_DISABLE = 0,
    GPIO_PULL_DOWN_EN = 1,
    GPIO_PULL_UP_EN = 2,
    GPIO_PULL_INVALID = 3,
} gpio_pull_mode_t;
typedef enum {
    GPIO_SECOND_FUNC_DISABLE = 0,
    GPIO_SECOND_FUNC_ENABLE = 1,
} gpio_func_mode_t;
typedef struct {
    gpio_io_mode_t io_mode;
    gpio_pull_mode_t pull_mode;
    gpio_func_mode_t func_mode;
} gpio_config_t;
typedef enum {
    GPIO_INT_TYPE_RISING_EDGE = 0,
    GPIO_INT_TYPE_FALLING_EDGE = 1,
} gpio_int_type_t;

bk_err_t bk_gpio_enable_output(gpio_id_t id);
bk_err_t bk_gpio_disable_output(gpio_id_t id);
bk_err_t bk_gpio_enable_input(gpio_id_t id);
bk_err_t bk_gpio_disable_pull(gpio_id_t id);
bk_err_t bk_gpio_set_config(gpio_id_t id, const gpio_config_t *config);
bk_err_t bk_gpio_set_output_high(gpio_id_t id);
bk_err_t bk_gpio_set_output_low(gpio_id_t id);
uint32_t bk_gpio_get_input(gpio_id_t id);
bk_err_t bk_gpio_set_interrupt_type(gpio_id_t id, gpio_int_type_t type);
bk_err_t bk_gpio_register_isr(gpio_id_t id, gpio_isr_t isr);
bk_err_t bk_gpio_enable_interrupt(gpio_id_t id);
bk_err_t bk_gpio_disable_interrupt(gpio_id_t id);
