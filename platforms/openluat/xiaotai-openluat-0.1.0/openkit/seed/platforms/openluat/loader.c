/* EC718HM XIP loader. No product code and no third-party RTC dependency.
 * An application is a trusted native program, not a sandbox. CRC checks
 * detect incompatible builds and interrupted writes, not malicious inputs. */
#include "xt_internal.h"
#include <stdint.h>
#include <string.h>
#include "mem_map.h"
#include "xt_exports.h"

#define XIP_APP (0x00800000u+0x350000u)
#define SLOT_BYTES (0x4ee000u-0x350000u)
#define RAM_BYTES (256u*1024u)
typedef struct {
    uint32_t magic,header_len,abi,code_bytes;
    uint32_t crc,imports_crc,pc,data_lma;
    uint32_t data_len,bss_offset,bss_len,ram_base;
    uint32_t xip_base,flags,reserved,header_crc;
} header_t;
typedef char xt_header_64[(sizeof(header_t)==64)?1:-1];
#if AP_FLASH_LOAD_ADDR != 0x891000 || AP_FLASH_LOAD_SIZE != 0x2bf000
#error "Unexpected AP layout"
#endif
__attribute__((used,aligned(32),section(".cust_sect_ap_psram_p2_bss.xt_app")))
uint8_t xt_app_ram[RAM_BYTES];

static uint32_t crc32(const void *data, uint32_t count) {
    uint32_t crc=~0u;
    const uint8_t *p=data;
    while (count--) {
        crc^=*p++;
        for (unsigned i=0;i<8;i++) crc=(crc>>1)^((0u-(crc&1)) & 0xedb88320u);
    }
    return ~crc;
}
uint32_t xt_base_crc(void) {
    return crc32(xt_imports,XT_TABLE_BYTES);
}
int xt_launch(void) {
    const header_t *h=(const header_t *)XIP_APP;
    uint32_t imports=xt_base_crc();
    if (h->magic != 0x31505458u || h->header_len!=64 || h->flags || h->reserved) return -1101;
    if (crc32(h,60)!=h->header_crc) return -1102;
    if (h->abi!=XT_ABI_V1 || h->imports_crc!=imports ||
        h->xip_base!=XIP_APP || h->ram_base!=(uintptr_t)xt_app_ram) return -1103;
    if (h->code_bytes<4 || h->code_bytes>SLOT_BYTES-64u ||
        h->pc>=h->code_bytes || (h->pc&1u) || h->pc>=h->data_lma ||
        h->data_lma>h->code_bytes || h->data_len>h->code_bytes-h->data_lma ||
        h->data_len>h->bss_offset || h->bss_offset>RAM_BYTES ||
        h->bss_len>RAM_BYTES-h->bss_offset) return -1104;
    const uint8_t *payload=(const uint8_t *)(XIP_APP+64u);
    if (crc32(payload,h->code_bytes)!=h->crc) return -1105;
    memset(xt_app_ram,0,h->bss_offset+h->bss_len);
    memcpy(xt_app_ram,payload+h->data_lma,h->data_len);
    __asm__ volatile("dsb\nisb" ::: "memory");
    xt_main_t entry=(xt_main_t)((uintptr_t)(payload+h->pc)|1u);
    return entry(&xt_services);
}
