// SPDX-License-Identifier: MIT
/* Pure-value optional 2D hardware acceleration registry bridging L5 hardware
 * preparation and L1 UI renderers via xiaotai_ui_surface_accel_t. */
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/atomic.h"
#include <stddef.h>

static atomic_flag s_accel_lock = ATOMIC_FLAG_INIT;
static xiaotai_ui_surface_accel_t s_accel;
static void *s_accel_ctx;

static void accel_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_accel_lock, memory_order_acquire)) {}
}

static void accel_unlock(void)
{
    atomic_flag_clear_explicit(&s_accel_lock, memory_order_release);
}

xiaotai_err_t xiaotai_live_accel_register(const xiaotai_ui_surface_accel_t *accel, void *ctx)
{
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    accel_lock();
    if (xiaotai_framework_active()) {
        accel_unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (!accel || (!accel->fill && !accel->blit)) {
        s_accel = (xiaotai_ui_surface_accel_t){0};
        s_accel_ctx = NULL;
    } else {
        s_accel = *accel;
        s_accel_ctx = ctx;
    }
    accel_unlock();
    return XIAOTAI_OK;
}

bool xiaotai_live_accel_get(xiaotai_ui_surface_accel_t *out, void **out_ctx)
{
    if (!out) {
        if (out_ctx) *out_ctx = NULL;
        return false;
    }
    accel_lock();
    const xiaotai_ui_surface_accel_t local = s_accel;
    void *const local_ctx = s_accel_ctx;
    accel_unlock();
    if (!local.fill && !local.blit) {
        *out = (xiaotai_ui_surface_accel_t){0};
        if (out_ctx) *out_ctx = NULL;
        return false;
    }
    *out = local;
    if (out_ctx) *out_ctx = local_ctx;
    return true;
}
