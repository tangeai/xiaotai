// SPDX-License-Identifier: MIT
/* xiaotai/port/log.h system threshold on Beken BK7258 (Armino SMP).
 * App/module gates and persistence are provided by port/common/log_gate.c and
 * port/common/log_store.c. */
#include "xiaotai/port/log.h"
#include "bk_internal.h"

#include <components/log.h>
#include <components/system.h>
#include <stdatomic.h>
#include "xiaotai/port/os.h"

#define BK_LOG_SYSTEM_MAX ((uint8_t)XIAOTAI_LOG_LEVEL_DEBUG)

static atomic_uint s_system_level XIAOTAI_BK_SPINLOCK_ATTR = XIAOTAI_LOG_LEVEL_INFO;

uint32_t xiaotai_bk_log_timestamp_ms(void)
{
    return (uint32_t)((uint64_t)xiaotai_time_us() / 1000ULL);
}

static void apply_system_level(uint8_t level)
{
    bk_set_printf_enable(level == XIAOTAI_LOG_LEVEL_OFF ? 0 : 1);
    bk_set_printf_sync(level >= XIAOTAI_LOG_LEVEL_DEBUG ? 1 : 0);
}

xiaotai_err_t xiaotai_log_set_system_level(uint8_t level)
{
    if (level > BK_LOG_SYSTEM_MAX) return XIAOTAI_ERR_INVALID_ARG;
    apply_system_level(level);
    atomic_store_explicit(&s_system_level, (unsigned)level, memory_order_release);
    return XIAOTAI_OK;
}

uint8_t xiaotai_log_system_level(void)
{
    return (uint8_t)atomic_load_explicit(&s_system_level, memory_order_acquire);
}

uint8_t xiaotai_log_system_level_max(void)
{
    return BK_LOG_SYSTEM_MAX;
}

void xiaotai_log_start(void)
{
    apply_system_level(xiaotai_log_system_level());
}

void xiaotai_log_quiet_for_restart(void)
{
    if (xiaotai_log_level() == XIAOTAI_LOG_LEVEL_WARN ||
        xiaotai_log_level() == XIAOTAI_LOG_LEVEL_INFO) {
        (void)xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_ERROR);
    }
    if (xiaotai_log_system_level() <= XIAOTAI_LOG_LEVEL_WARN) {
        bk_set_printf_enable(0);
    }
}
