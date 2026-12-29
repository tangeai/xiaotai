/* Air780EHV A11, factory V2028 14. Standard CP ends at 0x91000, independent app starts at 0x350000. Preserve
 * the existing 512 KiB LuaDB starting at 0x4ee000 and the 1 MiB LittleFS. */
#ifndef AIR_MAP_718HM_H
#define AIR_MAP_718HM_H
#if defined(FEATURE_AMR_CP_ENABLE) || defined(FEATURE_VEM_CP_ENABLE)
#error "Use the V2028 14 standard CP profile with this partition map"
#endif
#define AP_FLASH_LOAD_SIZE     (0x2BF000)
#define AP_PKGIMG_LIMIT_SIZE   (0x2BF000)
/* Defining __USER_MAP_CONF_FILE__ also disables the SDK's entire region table.
 * Set all offsets using the board's actual stock mem_map.txt. */
#define FULL_OTA_SAVE_ADDR          (0x0)
#define AP_FLASH_LOAD_UNZIP_SIZE    (0x6D6000)
#define FLASH_FOTA_REGION_START     (0x5CE000)
#define FLASH_FOTA_REGION_LEN       (0x106000)
#define FLASH_FOTA_REGION_END       (0x6D4000)
#define FLASH_HIB_BACKUP_EXIST      (1)
#define FLASH_MEM_BACKUP_ADDR       (AP_FLASH_XIP_ADDR+FLASH_MEM_BACKUP_NONXIP_ADDR)
#define FLASH_MEM_BACKUP_NONXIP_ADDR (FLASH_FOTA_REGION_END-FLASH_MEM_BACKUP_SIZE)
#define FLASH_MEM_BACKUP_SIZE       (0x18000)
#define FLASH_MEM_BLOCK_SIZE        (0x6000)
#define FLASH_MEM_BLOCK_CNT         (4)
#define FLASH_FS_REGION_START       (0x6D4000)
#define FLASH_FS_REGION_SIZE        (FLASH_FS_REGION_END-FLASH_FS_REGION_START)
#define FLASH_FS_REGION_END         (0x7D4000)
#define FLASH_FDB_REGION_START      (0x7D4000)
#define FLASH_FDB_REGION_END        (0x7E4000)
#endif
