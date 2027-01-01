// SPDX-License-Identifier: MIT
#ifndef BEKEN_SDK_OPS_INTERNAL_H
#define BEKEN_SDK_OPS_INTERNAL_H

#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "beken_hooks.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"
#include "xiaotai_sdk_managed.h"

/* Private linkage between the board dispatch and its peripheral adapters. */
#if defined(__GNUC__)
#pragma GCC visibility push(hidden)
#endif

const void *bk_ops_query(uint32_t cap_id, size_t min_size);
xiaotai_err_t bk_ops_open_gpio_out(const xiaotai_gpio_ops_t *gpio, int pin, bool high,
                                   xiaotai_gpio_t **out);
void bk_ops_close_gpio(const xiaotai_gpio_ops_t *gpio, xiaotai_gpio_t **handle);
#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
xiaotai_err_t bk_ops_ensure_shared_rail(int pin);
#endif

xiaotai_err_t bk_ops_amp_init_pins(void);
const xiaotai_audio_input_t *bk_ops_audio_input(void *ctx, size_t index);
const xiaotai_audio_output_t *bk_ops_audio_output(void *ctx, size_t index);
#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
const xiaotai_camera_t *bk_ops_camera(void *ctx, size_t index);
#endif

#ifdef XIAOTAI_BEKEN_HAL_TEST
void bk_ops_audio_reset(void);
void bk_ops_camera_reset(void);
#endif

#if defined(__GNUC__)
#pragma GCC visibility pop
#endif
#endif
