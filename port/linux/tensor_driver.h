// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/tensor.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Private Linux provider. Model slots are bound by the platform target.
 * create unwinds on failure. Execution is synchronous, so destruction of
 * an idle instance always consumes it. Never retain the caller's array. */
typedef struct {
    xiaotai_err_t (*create)(void **ctx, xiaotai_tensor_layout_t *layout);
    xiaotai_err_t (*execute)(void *ctx, const void **outputs);
    void (*destroy)(void *ctx);
} xt_tensor_driver_t;

extern const xt_tensor_driver_t xt_micro_driver;
extern const xt_tensor_driver_t xt_accelerator_driver;
extern const xiaotai_chip_cap_t xt_tensor_cap;

#ifdef __cplusplus
}
#endif
