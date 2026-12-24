// SPDX-License-Identifier: MIT
#pragma once
/* Thin L7 SDK boot and hardware-routing hooks for firmware/beken/app.
 * Strictly plain C11 + L7 public port headers; zero L5/L6/L1/L2 includes. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/chip.h"
#include "xiaotai/port/err.h"
#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

void xiaotai_beken_pre_assembly_boot(void);
const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id);
xiaotai_err_t xiaotai_beken_gpio_set_pull(uint32_t pin, bool pullup);
xiaotai_err_t xiaotai_beken_dual_eye_panel_init(uint32_t left_bus, int left_reset, int left_dc,
                                                uint32_t right_bus, int right_reset, int right_dc);
xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *stream);

#ifdef __cplusplus
}
#endif
