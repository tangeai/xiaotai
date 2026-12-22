// SPDX-License-Identifier: MIT
#include "usb_cdc.h"
#include "tinyusb.h"
#include "esp_rom_sys.h"
#include "hal/wdt_hal.h"
#include "soc/cnnt_sys_reg.h"
#include "soc/hp_alive_sys_reg.h"
#include "soc/hp_sys_clkrst_reg.h"
#include "soc/lp_system_reg.h"
#include "soc/reg_base.h"
#include "soc/soc.h"
/* cnnt_sys_reg.h names its base DR_REG_CNNT_BASE, which IDF 6.1 does not define. */
#define USB_OTG20_CTRL_REG (DR_REG_CNNT_SYS_REG_BASE + 0x30)

/* Restarts in the ROM's download mode, which then serves the same USB port.
 * The device detaches; the controller and PHY go back into reset with their
 * power-on settings (the PHY controls are in the always-on domain, which a
 * system reset may leave as the app set them); the download flag is set (an
 * LP bit, kept across a system reset); the system resets by software. No
 * watchdog may be left running: one armed for the reset keeps resetting the
 * ROM, which then never shows up on the bus (seen on ESP-Mosaico). */
void usb_cdc_download(void)
{
    tud_disconnect();
    esp_rom_delay_us(20000);
    wdt_hal_context_t rwdt = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_write_protect_disable(&rwdt);
    wdt_hal_disable(&rwdt);
    wdt_hal_write_protect_enable(&rwdt);
    REG_SET_BIT(USB_OTG20_CTRL_REG,
                CNNT_SYS_USB_OTG20_PHY_RST_EN | CNNT_SYS_USB_OTG20_AHB_RST_EN | CNNT_SYS_USB_OTG20_APB_RST_EN);
    REG_CLR_BIT(USB_OTG20_CTRL_REG, CNNT_SYS_USB_OTG20_ULPI_CLK_EN |
                CNNT_SYS_USB_OTG20_PHYREF_CLK_SRC_SEL_M | CNNT_SYS_USB_OTG20_PHYREF_CLK_EN);
    REG_SET_BIT(USB_OTG20_CTRL_REG, CNNT_SYS_USB_OTG20_UTMIFS_CLK_EN);
    REG_CLR_BIT(HP_SYS_CLKRST_USB_OTGHS_CTRL0_REG,
                HP_SYS_CLKRST_REG_USB_OTGHS_APB_CLK_EN | HP_SYS_CLKRST_REG_USB_OTGHS_SYS_CLK_EN);
    REG_WRITE(HP_ALIVE_SYS_USB_CTRL_REG, REG_READ(HP_ALIVE_SYS_USB_CTRL_REG) & ~0x1FU);     /* pulls, VBUS */
    REG_WRITE(HP_ALIVE_SYS_USB_OTGHS_CTRL_REG, (REG_READ(HP_ALIVE_SYS_USB_OTGHS_CTRL_REG) & ~0xFFFU) |
              HP_ALIVE_SYS_REG_USB_OTGHS_PHY_SUSPENDM_FORCE_EN | HP_ALIVE_SYS_REG_USB_OTGHS_PHY_REFCLK_MODE);
    REG_SET_BIT(LP_SYSTEM_REG_SYS_CTRL_REG, LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);
    esp_rom_software_reset_system();
    for (;;) {}
}
