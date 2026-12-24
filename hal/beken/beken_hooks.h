// SPDX-License-Identifier: MIT
#pragma once
/* Internal C11 contract between L5 hal/beken/ adapters and L7 firmware/beken/app/
 * SDK hooks (or host test fakes). Strictly plain C11 and L7 public port headers;
 * zero vendor SDK or RTOS types. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/chip.h"
#include "xiaotai/port/err.h"
#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* L7 chip capability discovery entry point (implemented by port/beken/chip_bk.c
 * on target or a fake in host tests). */
const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id);

/* Configure internal pull-up resistor on an already-opened input GPIO pin. */
xiaotai_err_t xiaotai_beken_gpio_set_pull(uint32_t pin, bool pullup);

/* SDK-managed dual-eye panel controller initialization (FR-HAL-05): initializes
 * both independent QSPI display controllers using the SDK panel registry before
 * opening XIAOTAI_CHIP_DISPLAY endpoints 0 and 1. */
xiaotai_err_t xiaotai_beken_dual_eye_panel_init(uint32_t left_bus, int left_reset, int left_dc,
                                                uint32_t right_bus, int right_reset, int right_dc);

/* Request an immediate H.264 IDR keyframe on an open XIAOTAI_CHIP_CAMERA stream. */
xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *stream);

#ifdef __cplusplus
}
#endif
