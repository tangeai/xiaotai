// SPDX-License-Identifier: MIT
#pragma once
/* Applied to both the SDK objects and its preprocessed linker inputs. */
#include "app_config.h"

#undef TCFG_UART0_BAUDRATE
#define TCFG_UART0_BAUDRATE 115200
#undef TCFG_LOWPOWER_LOWPOWER_SEL
#define TCFG_LOWPOWER_LOWPOWER_SEL 0
#undef TCFG_HW_SPI2_ENABLE

/* Keep the internal sdfile filesystem for the factory initcalls. */
#undef CONFIG_FATFS_ENABLE
#undef TCFG_NORFLASH_SFC_DEV_ENABLE
#undef TCFG_NORFLASH_DEV_ENABLE
#undef TCFG_VIRFAT_INSERT_FLASH_ENABLE
#undef TCFG_VIRFAT_FLASH_ENABLE
#undef TCFG_NANDFLASH_DEV_ENABLE

/* Do not pull the demo's codecs or DAC into sdk_used_list.c. */
#define TCFG_DEC_SBC_CLOSE
#define TCFG_DEC_MSBC_CLOSE
#define TCFG_DEC_SBC_HWACCEL_CLOSE
#define TCFG_DEC_CVSD_CLOSE
#define TCFG_DEC_PCM_CLOSE
#undef TCFG_DEC_MP3_ENABLE
#undef TCFG_DEC_G729_ENABLE
#undef TCFG_DEC_SPEEX_ENABLE
#undef TCFG_DEC_OPUS_ENABLE
#undef TCFG_DEC_WTGV2_ENABLE
#undef TCFG_ENC_OPUS_ENABLE
#undef TCFG_ENC_SPEEX_ENABLE
#undef AUDIO_OUT_WAY_TYPE

#undef TCFG_UPDATE_ENABLE
#undef CONFIG_OTA_UPDATA_ENABLE
#undef CONFIG_UPDATA_ENABLE
#undef TCFG_USER_TWS_ENABLE
#undef TCFG_USER_BT_CLASSIC_ENABLE
#undef TCFG_USER_BLE_ENABLE
#undef TCFG_APP_BT_EN
#undef CONFIG_SUPPORT_WIFI_DETECT
