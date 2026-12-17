// SPDX-License-Identifier: MIT
/* Boot contract of an application on ESP32-S31 Mosaico (boot_contract.h). */
#include "boot_contract.h"

#include <stdio.h>

#include "esp_idf_version.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "sdkconfig.h"
#include "xiaotai/port/os.h"

#if CONFIG_IDF_TARGET_ESP32S31 && ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 2, 0)
#include "soc/hp_alive_sys_reg.h"
#include "soc/pmu_reg.h"
#include "soc/soc.h"
/* A bootloader built with ESP-IDF 6.2 powers the BBPLL down and leaves it to
 * the application to power up what it uses. ESP-IDF before 6.2 never powers it
 * up on ESP32-S31 (it is on after a chip reset), so its 80/160/240 MHz clocks
 * stay dead and the first peripheral clocked from them waits forever (UART0's
 * register update, with interrupts masked). Power it up before any of that
 * runs, as ESP-IDF 6.2's clk_ll_bbpll_enable() does; on a BBPLL already
 * running this changes nothing. */
static bool s_bbpll_restored;

__attribute__((constructor)) void boot_contract_power_bbpll(void)
{
    s_bbpll_restored = !(REG_READ(HP_ALIVE_SYS_HP_CLK_CTRL_REG) & HP_ALIVE_SYS_HP_SPLL_480M_CLK_EN) ||
                       !(REG_READ(PMU_HP_ACTIVE_HP_CK_POWER_REG) & PMU_HP_ACTIVE_XPD_BBPLL);
    SET_PERI_REG_MASK(PMU_IMM_HP_CK_POWER_1_REG, PMU_TIE_HIGH_XPD_BBPLL | PMU_TIE_HIGH_XPD_BBPLL_I2C);
    SET_PERI_REG_MASK(PMU_IMM_HP_CK_POWER_1_REG, PMU_TIE_HIGH_GLOBAL_BBPLL_ICG);
    SET_PERI_REG_MASK(HP_ALIVE_SYS_HP_CLK_CTRL_REG, HP_ALIVE_SYS_HP_SPLL_480M_CLK_EN);
    SET_PERI_REG_MASK(PMU_HP_ACTIVE_HP_CK_POWER_REG, PMU_HP_ACTIVE_XPD_BBPLL_I2C | PMU_HP_ACTIVE_XPD_BBPLL);
}
#else
static const bool s_bbpll_restored = false;
#endif

#define CONFIRM_STACK_BYTES 3072U

static xiaotai_task_t s_confirm_task;

bool boot_contract_bbpll_restored(void) { return s_bbpll_restored; }

static const char *state_name(esp_ota_img_states_t state)
{
    switch (state) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending verify";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    default: return "undefined";
    }
}

static bool pending(const esp_partition_t *running)
{
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
}

/* Confirms only an image that still waits for it: the board's system may
 * have decided otherwise meanwhile, and a confirmed image writes nothing. */
static void confirm_main(void *arg)
{
    const esp_partition_t *running = arg;
    xiaotai_delay_ms(BOOT_CONTRACT_CONFIRM_AFTER_MS);
    if (pending(running)) {
        const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        printf("boot contract: ota image confirmed after %u ms: 0x%x\n", (unsigned)BOOT_CONTRACT_CONFIRM_AFTER_MS,
               (unsigned)err);
    }
    xiaotai_task_exit();
}

xiaotai_err_t boot_contract_start(void)
{
    printf("boot contract: bbpll %s\n", s_bbpll_restored ? "powered up at start" : "already running");
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running || running->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MIN ||
        running->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MAX) {
        printf("boot contract: not in an ota slot, nothing to confirm\n");
        return XIAOTAI_OK;
    }
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const esp_err_t read = esp_ota_get_state_partition(running, &state);
    printf("boot contract: ota slot %s, state %s\n", running->label, read == ESP_OK ? state_name(state) : "unknown");
    if (read != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY) return XIAOTAI_OK;
    const xiaotai_task_config_t task = {
        .name = "ota confirm",
        .entry = confirm_main,
        .arg = (void *)running,
        .stack_bytes = CONFIRM_STACK_BYTES,
        .stack = XIAOTAI_MEM_INTERNAL, /* writes flash */
        .priority = 1,
        .core = XIAOTAI_CORE_ANY,
    };
    return xiaotai_task_create(&task, &s_confirm_task);
}
