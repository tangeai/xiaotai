// SPDX-License-Identifier: MIT
/* Shared physical I2C controller mutex and hardware init reference counter for
 * BK7258 (default controller id=2 / SIM_I2C1 on GPIO42/43 shared between
 * FT6336 touch and DVP camera SCCB probe/open/close). */
#include "i2c_lock.h"
#include "bus_bk.h"
#include "bk_internal.h"

#include <driver/i2c.h>
#include <driver/i2c_types.h>
#include <stdatomic.h>
#include "xiaotai/port/os.h"

enum {
    LOCK_EMPTY = 0U,
    LOCK_INIT = 1U,
    LOCK_READY = 2U,
};

typedef struct {
    xiaotai_mutex_t mutex;
    uint32_t bus_refs;
    uint32_t cam_refs;
    uint32_t hz;
} shared_i2c_ctrl_t;

static atomic_uint s_lock_state[BK_I2C_SHARED_CONTROLLERS] XIAOTAI_BK_SPINLOCK_ATTR;
static shared_i2c_ctrl_t s_ctrl[BK_I2C_SHARED_CONTROLLERS];

static uint32_t normalize_baud(uint32_t hz)
{
    if (hz >= I2C_BAUD_RATE_400KHZ) return I2C_BAUD_RATE_400KHZ;
    if (hz >= I2C_BAUD_RATE_200KHZ) return I2C_BAUD_RATE_200KHZ;
    if (hz >= I2C_BAUD_RATE_100KHZ || hz == 0U) return I2C_DEFAULT_BAUD_RATE;
    return I2C_BAUD_RATE_50KHZ;
}

static xiaotai_err_t ensure_mutex(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_NOT_FOUND;
    unsigned state = atomic_load_explicit(&s_lock_state[controller], memory_order_acquire);
    if (state == LOCK_READY) return XIAOTAI_OK;

    unsigned expected = LOCK_EMPTY;
    if (atomic_compare_exchange_strong_explicit(&s_lock_state[controller], &expected, LOCK_INIT,
                                                memory_order_acq_rel, memory_order_acquire)) {
        const xiaotai_err_t err = xiaotai_mutex_init(&s_ctrl[controller].mutex);
        if (err != XIAOTAI_OK) {
            atomic_store_explicit(&s_lock_state[controller], LOCK_EMPTY, memory_order_release);
            return err;
        }
        s_ctrl[controller].bus_refs = 0U;
        s_ctrl[controller].cam_refs = 0U;
        s_ctrl[controller].hz = 0U;
        atomic_store_explicit(&s_lock_state[controller], LOCK_READY, memory_order_release);
        return XIAOTAI_OK;
    }

    /* Another task is currently initializing this mutex; wait briefly until READY. */
    for (unsigned spin = 0U; spin < 100U; ++spin) {
        state = atomic_load_explicit(&s_lock_state[controller], memory_order_acquire);
        if (state == LOCK_READY) return XIAOTAI_OK;
        if (state == LOCK_EMPTY) return XIAOTAI_ERR_BUSY;
        xiaotai_delay_ms(1U);
    }
    return XIAOTAI_ERR_BUSY;
}

xiaotai_err_t bk_i2c_shared_lock(uint32_t controller, uint32_t timeout_ms)
{
    const xiaotai_err_t err = ensure_mutex(controller);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_mutex_lock(&s_ctrl[controller].mutex, timeout_ms) ? XIAOTAI_OK : XIAOTAI_ERR_TIMEOUT;
}

void bk_i2c_shared_unlock(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return;
    if (atomic_load_explicit(&s_lock_state[controller], memory_order_acquire) != LOCK_READY) return;
    xiaotai_mutex_unlock(&s_ctrl[controller].mutex);
}

xiaotai_err_t bus_bk_i2c_shared_lock(uint32_t controller, uint32_t timeout_ms)
{
    return bk_i2c_shared_lock(controller, timeout_ms);
}

void bus_bk_i2c_shared_unlock(uint32_t controller)
{
    bk_i2c_shared_unlock(controller);
}

xiaotai_err_t bk_i2c_shared_acquire_hw(uint32_t controller, uint32_t hz)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_NOT_FOUND;
    shared_i2c_ctrl_t *c = &s_ctrl[controller];
    const uint32_t rate = normalize_baud(hz);
    if (c->bus_refs == 0U && c->cam_refs == 0U) {
        const i2c_config_t cfg = {
            .baud_rate = rate,
            .addr_mode = I2C_ADDR_MODE_7BIT,
            .slave_addr = 0U,
        };
        const bk_err_t rc = bk_i2c_init((i2c_id_t)controller, &cfg);
        if (rc != BK_OK) return bk_err_to_xiaotai(rc);
    }
    if (c->bus_refs == 0U) c->hz = rate;
    ++c->bus_refs;
    return XIAOTAI_OK;
}

xiaotai_err_t bk_i2c_shared_release_hw(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_NOT_FOUND;
    shared_i2c_ctrl_t *c = &s_ctrl[controller];
    if (c->bus_refs == 0U) return XIAOTAI_ERR_INVALID_STATE;
    if (c->bus_refs == 1U && c->cam_refs == 0U) {
        const bk_err_t rc = bk_i2c_deinit((i2c_id_t)controller);
        if (rc != BK_OK) return bk_err_to_xiaotai(rc);
        c->bus_refs = 0U;
        c->hz = 0U;
        return XIAOTAI_OK;
    }
    --c->bus_refs;
    if (c->bus_refs == 0U) c->hz = 0U;
    return XIAOTAI_OK;
}

xiaotai_err_t bk_i2c_shared_camera_acquired(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_NOT_FOUND;
    ++s_ctrl[controller].cam_refs;
    return XIAOTAI_OK;
}

xiaotai_err_t bk_i2c_shared_restore_hw(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_NOT_FOUND;
    shared_i2c_ctrl_t *c = &s_ctrl[controller];
    if (c->bus_refs == 0U) return XIAOTAI_OK;
    const i2c_config_t cfg = {
        .baud_rate = normalize_baud(c->hz),
        .addr_mode = I2C_ADDR_MODE_7BIT,
        .slave_addr = 0U,
    };
    const bk_err_t rc = bk_i2c_init((i2c_id_t)controller, &cfg);
    return bk_err_to_xiaotai(rc);
}

xiaotai_err_t bk_i2c_shared_camera_released(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_NOT_FOUND;
    shared_i2c_ctrl_t *c = &s_ctrl[controller];
    if (c->cam_refs == 0U) return XIAOTAI_ERR_INVALID_STATE;
    /* Real Armino bk_dvp.c:379 unconditionally calls bk_i2c_deinit() inside
     * bk_camera_close(). If any I2C bus client (e.g. touch) is still open,
     * restore bk_i2c_init() BEFORE dropping cam_refs so retry on failure works. */
    if (c->cam_refs == 1U && c->bus_refs > 0U) {
        const xiaotai_err_t err = bk_i2c_shared_restore_hw(controller);
        if (err != XIAOTAI_OK) return err;
    }
    --c->cam_refs;
    return XIAOTAI_OK;
}

uint32_t bk_i2c_shared_hw_refs(uint32_t controller)
{
    if (controller >= BK_I2C_SHARED_CONTROLLERS) return 0U;
    return s_ctrl[controller].bus_refs + s_ctrl[controller].cam_refs;
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
void bk_i2c_shared_test_reset(void)
{
    for (uint32_t i = 0U; i < BK_I2C_SHARED_CONTROLLERS; ++i) {
        if (atomic_load_explicit(&s_lock_state[i], memory_order_acquire) == LOCK_READY) {
            xiaotai_mutex_deinit(&s_ctrl[i].mutex);
        }
        s_ctrl[i].bus_refs = 0U;
        s_ctrl[i].cam_refs = 0U;
        s_ctrl[i].hz = 0U;
        atomic_store_explicit(&s_lock_state[i], LOCK_EMPTY, memory_order_release);
    }
}
#endif
