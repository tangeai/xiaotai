// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/preferences.h"

/* Private compatibility mapping for the settings of deployed companions.
 * A stored opt-in is scoped to one identity, never to just a board. */
typedef struct {
    uint8_t volume, brightness, level, sensitivity;
    uint16_t cooldown;
    bool monitor, speech, muted;
} live_choices_t;

xiaotai_err_t live_choices_configure(void);
void live_choices_read(live_choices_t *out);
xiaotai_err_t live_choices_write(const live_choices_t *choice, uint32_t identity_generation);
