"""Exercise the BK install handoff with a two-sector flash and injected faults."""
import unittest
from pathlib import Path
from test_s3_product_regressions import run_c

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / 'platforms/beken/runtime'


class BekenWorker(unittest.TestCase):
    def test_staging_and_commit(self):
        worker = (RUNTIME / 'src/xiaotai_bk_ota.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai_ota_offer.h"
#include "xiaotai_bk_ota.h"
#define XIAOTAI_FIRMWARE_VERSION "2.0.0"
#define XIAOTAI_BUILD_ID "1"
#define BK_LOGI(...) ((void)0)
#define BK_LOGW(...) ((void)0)
#define BK_OK 0
#define psram_malloc malloc
#define psram_free free
typedef struct {unsigned partition_start_addr,partition_length;} bk_logic_partition_t;
static bk_logic_partition_t fake_part={0x59c000,2424*1024};
#define bk_flash_partition_get_info(id) (&fake_part)
static unsigned char image[5008], flash[8192];
enum fault { GOOD, WRONG_DIGEST, CONNECTION_LOST, BUSY, DAMAGED_FLASH, WRITE_ERROR,
             BAD_ALGO, CANCEL_BEFORE_COMMIT };
static enum fault fault;
static unsigned rebooted, now, pos, hashed, closed, notices, erased;
static bool reenter;
static const char *status_after_cancel;
static const char *status_during_parse;
static void write32(unsigned off,unsigned v) {memcpy(image+off,&v,4);}
static unsigned ef_calc_crc32(unsigned old,const unsigned char *b,unsigned n){return 17;}
static int bk_flash_erase_sector(unsigned addr) {
    unsigned off=addr-fake_part.partition_start_addr;
    assert(off==0 || off==4096); erased++;memset(flash+off,255,4096);return 0;
}
static int bk_flash_write_bytes(unsigned addr,const void *p,unsigned n) {
    unsigned off=addr-fake_part.partition_start_addr;assert(off+n<=sizeof(flash));
    if(off==0) assert(notices && hashed==sizeof(image));
    if(fault==WRITE_ERROR)return -1;
    memcpy(flash+off,p,n);return 0;
}
static int bk_flash_read_bytes(unsigned addr, unsigned char *p,unsigned n) {
    unsigned off=addr-fake_part.partition_start_addr;assert(off+n<=sizeof(flash));
    memcpy(p,flash+off,n);if(fault==DAMAGED_FLASH && off==4096)p[0]^=1;return 0;
}
struct webclient_session {int unused;};
static struct webclient_session session;
#define webclient_session_create(n) (&session)
#define webclient_set_timeout(s,t) ((void)0)
#define webclient_get(s,url) 200
#define webclient_content_length_get(s) ((int)sizeof(image))
#define webclient_close(s) (++closed)
static int webclient_read(struct webclient_session *s,unsigned char *p,size_t n) {
    if(pos>=4096 && fault==CONNECTION_LOST)return -1;
    if(reenter && pos>=4096) {
        reenter=false;
        xiaotai_bk_ota_offer("no-update");
        xiaotai_bk_ota_service(false,true);
        status_after_cancel=xiaotai_bk_ota_status();
    }
    if(pos>=4096 && fault==BUSY)xiaotai_bk_ota_service(false,true);
    if(n>sizeof(image)-pos)n=sizeof(image)-pos;
    memcpy(p,image+pos,n);pos+=n;return n;
}
typedef int psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT 0
#define PSA_SUCCESS 0
#define psa_crypto_init() 0
#define psa_hash_setup(h,a) 0
#define psa_hash_abort(h) ((void)0)
static int psa_hash_update(int *h,unsigned char *p,size_t n){
    if(memcmp(image+hashed,p,n))*h=1;
    hashed+=n; return 0;
}
static int psa_hash_finish(int *h,unsigned char *p,size_t n,size_t *used){
    memset(p,*h || fault==WRONG_DIGEST,n);*used=n;return 0;
}
#define rtos_get_time() now
#define xiaotai_ui_show_status(s) (++notices)
static void rtos_delay_milliseconds(unsigned n){
    now+=n;assert(now<10000);assert(flash[0]==255);
    xiaotai_bk_ota_service(fault!=CANCEL_BEFORE_COMMIT,true);
}
#define bk_reboot() (++rebooted)
int xiaotai_ota_parse_offer(const char *s,const char *v,uint32_t b,size_t cap,xiaotai_ota_offer_t *o){
    memset(o,0,sizeof(*o));
    if(!strcmp(s,"no-update"))return 0;
    if(!strcmp(s,"check-with-reentry")){
        xiaotai_bk_ota_offer("no-update");
        status_during_parse=xiaotai_bk_ota_status();
        return 0;
    }
    if(!strcmp(s,"invalid"))return -1;
    o->size=!strcmp(s,"header-only")?96U:!strcmp(s,"short")?95U:sizeof(image);
    o->build=2;return 1;
}
''' + worker[worker.index('#define TAG'):] + r'''
int main(void){
    xiaotai_bk_ota_service(true,true);
    xiaotai_bk_ota_offer("header-only");
    assert(!strcmp(xiaotai_bk_ota_status(),"invalid_offer") && !erased && !rebooted);
    xiaotai_bk_ota_offer("short");
    assert(!strcmp(xiaotai_bk_ota_status(),"invalid_offer") && !erased && !rebooted);
    xiaotai_bk_ota_offer("check-with-reentry");
    assert(status_during_parse && !strcmp(status_during_parse,"invalid_offer"));
    assert(!strcmp(xiaotai_bk_ota_status(),"up_to_date") && !erased && !rebooted);
    for(fault=GOOD;fault<=CANCEL_BEFORE_COMMIT;fault++){
        memset(flash,255,sizeof(flash));memset(image,0,sizeof(image));
        memcpy(image,"RBL",4);memcpy(image+12,"app",4);image[4]=2;image[5]=1;
        if(fault==BAD_ALGO)image[5]=0;
        write32(84,16384);write32(88,sizeof(image)-96);write32(92,17);
        pos=now=rebooted=hashed=closed=notices=0;
        xiaotai_bk_ota_service(true,true);xiaotai_bk_ota_offer("{}");
        assert(closed==1 && rebooted==(fault==GOOD));
        if(fault==GOOD)assert(memcmp(image,flash,sizeof(image))==0);
        else assert(flash[0]==255);
    }
    fault=GOOD;
    image[5]=1;
    pos=now=rebooted=hashed=closed=notices=erased=0;
    xiaotai_bk_ota_service(true,true);
    xiaotai_bk_ota_offer("invalid");
    reenter=true;
    xiaotai_bk_ota_offer("{}");
    assert(status_after_cancel && !strcmp(status_after_cancel,"invalid_offer"));
    assert(!strcmp(xiaotai_bk_ota_status(),"interrupted"));
    assert(closed==1 && !rebooted && erased==1 && flash[0]==255);
}
''', include_dirs=[ROOT/'product/include', RUNTIME/'include'])

    def test_worker_budget(self):
        client = (RUNTIME/'src/xiaotai_platform_client.c').read_text()
        self.assertIn('#define OTA_WORKER_STACK_BYTES 8192U', client)
        self.assertIn('#define OTA_WORKER_PRIORITY BEKEN_APPLICATION_PRIORITY', client)


if __name__ == '__main__':
    unittest.main()
