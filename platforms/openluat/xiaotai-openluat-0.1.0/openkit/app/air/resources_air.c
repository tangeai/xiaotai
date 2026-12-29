/* Read-only memory/Flash accounting. The cellular worker samples the
 * existing LittleFS service. No direct address access or raw writes. */
#include "air_port.h"
#include "liot_os.h"
#include "tirtc_network.h"
#include "tirtc_resources.h"
#include "xt_system.h"

static uint32_t total,available;
static int storage_rc=-1;
static bool sampled;

void air_storage_poll(void){
    uint32_t cap=0,freebytes=0;
    int rc=xt_store_info(&cap,&freebytes);
    liot_rtos_enter_critical();
    total=cap;available=freebytes;storage_rc=rc;sampled=true;
    liot_rtos_exit_critical();
    xt->report("live.store.rc",rc);xt->report("live.store.free",freebytes);
}
int tirtc_resources_start(void){return tirtc_network_start();}
void tirtc_resources_read_storage(tirtc_ui_resources_t *r){
    liot_rtos_enter_critical();
    r->filesystem_valid=sampled&&!storage_rc;r->filesystem_pending=!sampled;
    r->filesystem_total_bytes=total;r->filesystem_free_bytes=available;
    r->filesystem_error=sampled?storage_rc:0;
    liot_rtos_exit_critical();
}
void tirtc_resources_read_layout(tirtc_ui_resources_t *r){
    extern const uint8_t __data_load[],__data_begin[],__data_end[],__bss_end[];
    r->flash_used_bytes=(uintptr_t)__data_load-0xb50000u+(uintptr_t)__data_end-(uintptr_t)__data_begin;
    r->flash_total_bytes=0x4ee000u-0x350000u;
    r->static_ram_used_bytes=(uintptr_t)__bss_end-(uintptr_t)__data_begin;
    r->static_ram_total_bytes=2u*1024u*1024u;
    r->flash_valid=r->static_ram_valid=true;
}
