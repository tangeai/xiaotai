// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_GPIO_API_VERSION_MAJOR 1U
#define XIAOTAI_GPIO_API_VERSION_MINOR 1U
#define XIAOTAI_GPIO_API_VERSION_PATCH 0U

#define XIAOTAI_GPIO_ISR 1U
#define XIAOTAI_GPIO_TASK 2U
#define XIAOTAI_GPIO_VIRTUAL 4U
#define XIAOTAI_GPIO_PULL 8U
#define XIAOTAI_GPIO_RISING 1U
#define XIAOTAI_GPIO_FALLING 2U
#define XIAOTAI_GPIO_INPUT 0U
#define XIAOTAI_GPIO_OUTPUT 1U

/* GPIO >= 1.1 with XIAOTAI_GPIO_PULL only. Pass one direction to open
 * with initial = 0. Configure the native input and its bias together.
 * Unsupported pin/mode or virtual pin: NOT_SUPPORTED, no handle acquired.
 * Plain INPUT retains its original port default. */
#define XIAOTAI_GPIO_INPUT_NO_PULL 2U
#define XIAOTAI_GPIO_INPUT_PULL_UP 3U
#define XIAOTAI_GPIO_INPUT_PULL_DOWN 4U

typedef struct xiaotai_gpio xiaotai_gpio_t;
typedef struct xiaotai_gpio_binding xiaotai_gpio_binding_t;
typedef void (*xiaotai_gpio_irq_t)(void *ctx, uint32_t level, uint64_t timestamp_us);

/* Task-only provider, called without registry locks. Context borrowed until
 * unbind succeeds. Offset is relative to first. */
typedef struct {
    uint32_t struct_size;
    void *ctx;
    xiaotai_err_t (*configure)(void *, uint32_t offset, uint32_t direction,
                               uint32_t initial, uint32_t timeout_ms);
    xiaotai_err_t (*read)(void *, uint32_t offset, uint32_t *level, uint32_t timeout_ms);
    xiaotai_err_t (*write)(void *, uint32_t offset, uint32_t level, uint32_t timeout_ms);
} xiaotai_gpio_provider_t;

typedef struct {
    xiaotai_err_t (*open)(uint32_t pin, uint32_t direction, uint32_t initial,
                          uint32_t timeout_ms, xiaotai_gpio_t **out);
    xiaotai_err_t (*read)(xiaotai_gpio_t *, uint32_t *level, uint32_t timeout_ms);
    xiaotai_err_t (*write)(xiaotai_gpio_t *, uint32_t level, uint32_t timeout_ms);
    xiaotai_err_t (*subscribe)(xiaotai_gpio_t *, uint32_t edges, uint32_t dispatch,
                               xiaotai_gpio_irq_t handler, void *ctx);
    xiaotai_err_t (*unsubscribe)(xiaotai_gpio_t *, uint32_t timeout_ms);
    xiaotai_err_t (*close)(xiaotai_gpio_t *);
    xiaotai_err_t (*bind)(uint32_t first, uint32_t count,
                          const xiaotai_gpio_provider_t *, xiaotai_gpio_binding_t **out);
    xiaotai_err_t (*unbind)(xiaotai_gpio_binding_t *, uint32_t timeout_ms);
} xiaotai_gpio_ops_t;

#ifdef __cplusplus
}
#endif
