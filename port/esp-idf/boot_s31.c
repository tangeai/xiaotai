// SPDX-License-Identifier: MIT
#include "esp_idf_version.h"

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 2, 0)
#include "soc/hp_alive_sys_reg.h"
#include "soc/pmu_reg.h"
#include "soc/soc.h"

/* A newer bootloader can leave BBPLL powered down. IDF 6.1 assumes the
 * reset state: restore the clock before the first peripheral access. */
__attribute__((constructor)) static void s31_power_bbpll(void)
{
    SET_PERI_REG_MASK(PMU_IMM_HP_CK_POWER_1_REG, PMU_TIE_HIGH_XPD_BBPLL | PMU_TIE_HIGH_XPD_BBPLL_I2C);
    SET_PERI_REG_MASK(PMU_IMM_HP_CK_POWER_1_REG, PMU_TIE_HIGH_GLOBAL_BBPLL_ICG);
    SET_PERI_REG_MASK(HP_ALIVE_SYS_HP_CLK_CTRL_REG, HP_ALIVE_SYS_HP_SPLL_480M_CLK_EN);
    SET_PERI_REG_MASK(PMU_HP_ACTIVE_HP_CK_POWER_REG, PMU_HP_ACTIVE_XPD_BBPLL_I2C | PMU_HP_ACTIVE_XPD_BBPLL);
}
#endif

/* Pull this archive member into the link even with section garbage collection. */
void xiaotai_port_s31_clock_link(void);
void xiaotai_port_s31_clock_link(void) {}
