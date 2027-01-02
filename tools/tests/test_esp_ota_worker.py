"""Drive the real download and confirmation workers with offline SDK boundaries."""
from pathlib import Path
import re
import unittest
from test_s3_product_regressions import function, run_c

ROOT = Path(__file__).resolve().parents[2]
OTA = ROOT / 'platforms/esp-idf/components/starter_ota/starter_ota.c'
IDF = ROOT / 'firmware/esp-idf'


def project_name(directory):
    """The name ESP-IDF writes into the image: project(<name>) of that build."""
    return re.search(r'^project\((\w+)\)', (IDF / directory / 'CMakeLists.txt').read_text(encoding='utf-8'), re.M)[1]


class Worker(unittest.TestCase):
    def test_bad_digest_interruption_and_confirm(self):
        worker = OTA.read_text().split('#define OTA_READ_BYTES', 1)[1]
        installed = 'lckfb_esp32s3_xiaotai'  # Project name embedded in deployed 2.x images.
        shared = project_name('app')
        self.assertNotEqual(installed, shared)
        self.assertLess(max(len(installed), len(shared)), 32)
        run_c(f'#define INSTALLED "{installed}"\n#define SHARED "{shared}"\n' + r'''
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai_ota_offer.h"
#include "starter_ota.h"
typedef int esp_err_t, esp_ota_handle_t, psa_hash_operation_t, esp_ota_img_states_t;
typedef void *esp_http_client_handle_t;
typedef struct {const char *label; unsigned size;} esp_partition_t;
typedef struct {char version[32], project_name[32];} esp_app_desc_t;
typedef struct {const char *url; void *crt_bundle_attach; int timeout_ms; bool disable_auto_redirect;} esp_http_client_config_t;
static esp_partition_t fake_slot={"ota_1",4096};
static esp_app_desc_t app={"2.0.0+build.2",INSTALLED},image={"2.0.0+build.2",INSTALLED};
static int scenario, reads, aborts, switches, confirms, restarts, closes;
static int64_t clock_us=1;
static void (*task)(void*);
static void *task_arg;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_VERSION -2
#define ESP_ERR_NOT_FOUND -3
#define ESP_OTA_IMG_PENDING_VERIFY 1
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define PSA_HASH_OPERATION_INIT 0
#define PSA_SUCCESS 0
#define psa_crypto_init() 0
#define psa_hash_setup(h,a) 0
#define psa_hash_update(h,b,n) 0
#define psa_hash_abort(h) ((void)(h))
static int psa_hash_finish(int *h,uint8_t *d,size_t n,size_t *used){
    memset(d,scenario==1?1:0,n); *used=n;return 0;
}
#define heap_caps_malloc(n,flags) malloc(n)
#define esp_crt_bundle_attach NULL
#define esp_http_client_init(cfg) ((void*)(cfg))
#define esp_http_client_open(h,n) 0
#define esp_http_client_fetch_headers(h) 16
#define esp_http_client_get_status_code(h) 200
#define esp_http_client_is_complete_data_received(h) true
#define esp_http_client_cleanup(h) (++closes)
static int esp_http_client_read(void *http,char *p,int n){
    if(scenario==2) starter_ota_service(false,false);
    if(reads++) return 0;
    memset(p,0,16);return 16;
}
#define esp_ota_begin(slot,sz,h) (*(h)=1,0)
#define esp_ota_write(h,b,n) 0
#define esp_ota_end(h) 0
#define esp_ota_abort(h) (++aborts)
#define esp_ota_get_partition_description(slot,d) (*(d)=image,0)
#define esp_app_get_description() (&app)
#define esp_ota_get_next_update_partition(p) (&fake_slot)
#define esp_ota_set_boot_partition(p) (++switches,0)
#define esp_restart() (++restarts)
#define esp_timer_get_time() clock_us
#define vTaskDelay(ticks) do {clock_us+=2000000; starter_ota_service(true,false);} while(0)
#define vTaskDelete(task) ((void)0)
#define esp_ota_get_running_partition() (&fake_slot)
#define esp_ota_get_state_partition(p,s) ((void)(p),*(s)=ESP_OTA_IMG_PENDING_VERIFY,0)
#define esp_ota_mark_app_valid_cancel_rollback() (++confirms,0)
#define esp_ota_get_last_invalid_partition() NULL
#define pdPASS 1
#define xTaskCreate(fn,name,stack,arg,prio,out) (task=(fn),task_arg=(arg),pdPASS)
int xiaotai_ota_parse_offer(const char *j,const char *v,uint32_t b,size_t cap,xiaotai_ota_offer_t *o){
    o->size=16;o->build=2;strcpy(o->version,"2.0.0");return 1;
}
''' + '#define OTA_READ_BYTES' + worker + r'''
int main(void){
    for(scenario=1;scenario<=3;scenario++){
        reads=0;starter_ota_service(true,false);starter_ota_offer("","2.0.0",1);
        assert(task && !strcmp(starter_ota_status(),"downloading"));
        task(task_arg);assert(closes==scenario && confirms==0);
        assert(switches==(scenario==3) && restarts==switches);
    }
    assert(aborts==2);
    /* The 3.0 application is another project with another partition table: even
     * with the right size, digest and version it is never made bootable. */
    strcpy(image.project_name,SHARED);
    reads=0;starter_ota_service(true,false);starter_ota_offer("","2.0.0",1);
    assert(!strcmp(starter_ota_status(),"downloading"));
    task(task_arg);assert(closes==4 && !strcmp(starter_ota_status(),"failed"));
    assert(switches==1 && restarts==1 && confirms==0);
    /* The refusal is not sticky: this device's own build still installs. */
    strcpy(image.project_name,INSTALLED);
    reads=0;starter_ota_service(true,false);starter_ota_offer("","2.0.0",1);
    task(task_arg);assert(closes==5 && switches==2 && restarts==2);
    starter_ota_profile_accepted();task(task_arg);
    assert(confirms==1);
}
''', include_dirs=[ROOT/'product/include', OTA.parent/'include'])
        runtime = (ROOT/'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c').read_text()
        success = function(runtime, 'handle_voip_profile').split('if (response_ok(root)) {')[1]
        self.assertIn('starter_ota_profile_accepted();', success.split('return;')[0])
        self.assertEqual(runtime.count('starter_ota_profile_accepted();'), 1)


if __name__ == '__main__':
    unittest.main()
