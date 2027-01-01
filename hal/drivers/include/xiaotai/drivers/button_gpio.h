// SPDX-License-Identifier: MIT
#pragma once
/* A key on one chip pin as an input part (xiaotai_input_t, kind BUTTON):
 * debounced PRESSED and RELEASED edges, gestures are the interaction
 * engine's. A key already held when the part opens reports nothing until it
 * has been released once. Plain C, no platform types. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_input;

#define XIAOTAI_BUTTON_GPIO_DEBOUNCE_MS 50U

typedef struct {
    int pin;
    bool active_low;        /* pressed reads 0 */
    bool pullup;            /* enable the internal pull-up */
    const char *role;       /* static string: "main", "volume_up", ... */
    uint16_t debounce_ms;   /* the level must hold this long; 0: XIAOTAI_BUTTON_GPIO_DEBOUNCE_MS */
} xiaotai_button_gpio_config_t;

/* Configures the pin as an input (no other I/O). */
xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *config,
                                         const struct xiaotai_input **input);

/* Level of the key now: true when pressed. */
xiaotai_err_t xiaotai_button_gpio_pressed(const struct xiaotai_input *input, bool *pressed);

/* One line: pin, level now, open state and edge counts. */
void xiaotai_button_gpio_report(const struct xiaotai_input *input,
                                void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
