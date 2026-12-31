// SPDX-License-Identifier: MIT
/* xiaotai/port/sys.h on Beken BK7258 (Armino SMP). */
#include "xiaotai/port/sys.h"
#include "bk_internal.h"

#include <components/system.h>
#include <driver/trng.h>
#include <string.h>
#include "xiaotai/port/log.h"

#ifndef XIAOTAI_FIRMWARE_VERSION
#define XIAOTAI_FIRMWARE_VERSION "3.0.0-dev"
#endif

#ifndef XIAOTAI_BK_PLATFORM_DESC
#define XIAOTAI_BK_PLATFORM_DESC "BK-AVDK SMP release/v3.1.1.10"
#endif

void xiaotai_firmware(xiaotai_firmware_t *info)
{
    if (!info) return;
    memset(info, 0, sizeof(*info));
    info->version = XIAOTAI_FIRMWARE_VERSION;
    info->platform = XIAOTAI_BK_PLATFORM_DESC;
    info->chip = "bk7258";
    info->cores = 2U;
    info->chip_revision = 0U;
}

uint32_t xiaotai_random(void)
{
    return (uint32_t)bk_rand();
}

void xiaotai_restart(void)
{
    /* The CP flash server may itself be stalled. Never take the unbounded
     * EasyFlash semaphore after the framework's bounded settings flush. */
    xiaotai_bk_kv_quiesce(250U);
    xiaotai_log_quiet_for_restart();
    bk_reboot();
    for (;;) {
    }
}
