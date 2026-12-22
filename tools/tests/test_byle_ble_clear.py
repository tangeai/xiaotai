"""Replay the JL701N BLE clear command through the product loop and VM adapter."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c

R = ROOT / "platforms/byle/runtime"


class ByleClear(unittest.TestCase):
    def test_ble_clear(self):
        for enabled in (0, 1):
            with self.subTest(diagnostic=enabled):
                self.replay(enabled)

    def replay(self, enabled):
        net = (R / "src/xiaotai_network.c").read_text()
        app = (R / "src/xiaotai_app.c").read_text()
        vm = (R / "src/xiaotai_storage.c").read_text()
        self.assertIn("service_ble_clear();", function(app, "control_task"))
        functions = [
            (vm, "storage_write_begin xt_vm_write xt_vm_delete storage_delete "
                 "xiaotai_storage_clear_device xiaotai_storage_device_cleared"),
            (net, "xiaotai_network_ble_reset xiaotai_network_ble_rx "
                  "xiaotai_network_ble_clear_pending xiaotai_network_ble_clear_reply"),
            (app, "service_ble_clear"),
        ]
        code = "\n".join(function(src, name) for src, names in functions for name in names.split())
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai_network.h"
#define BK_OK 0
#define BK_FAIL (-1)
#define BLE_FRAGMENT_TIMEOUT_MS 2000U
#define XIAOTAI_VM_DEVICE 42
#define CPU_CRITICAL_ENTER() ((void)0)
#define CPU_CRITICAL_EXIT() ((void)0)
#define X202(a,b,c) ((void)(c))
#define X195D(label) ((void)0)
#define XIAOTAI_OWNER_NONE 0
typedef struct { char data[128]; } xiaotai_device_record_t;
static struct { int owner; } s_runtime;
static int s_runtime_mutex, incoming, binding, provisioning;
static int s_storage_reset_pending, s_storage_writers;
static unsigned s_ble_length, s_ble_last_rx_ms;
static unsigned char s_ble_frame[104];
static atomic_bool s_ble_clear_pending;
static int in_rx, writes, reads, acks, resets, waits, mode, status, ai;
static unsigned now, submitted;
static unsigned rtos_get_time(void){return now;}
static void rtos_lock_mutex(int *p){assert(!in_rx);}
static void rtos_unlock_mutex(int *p){}
static int xiaotai_runtime_has_incoming(void *r){return incoming;}
static bool xiaotai_platform_binding_active(void){return binding;}
bool xiaotai_network_provisioning(void){return provisioning;}
static int xiaotai_room_active(void *room){return 0;}
static int s_room;
int xiaotai_network_submit_wifi(const unsigned char *p,unsigned n){assert(n==1 && *p==1);submitted++;return 0;}
static int xiaotai_app_request_ai_start(void){ai++;return 0;}
static int xiaotai_app_request_ai_stop(void){return 0;}
static void byle_log_runtime_memory(const char *p){}
static int syscfg_write(uint16_t id,void *p,uint16_t n){
    assert(!in_rx && id==42 && n==1 && !*(uint8_t *)p);
    writes++;return mode==1?-8:mode==2?0:1;
}
static int syscfg_read(uint16_t id,void *p,uint16_t n){
    assert(!in_rx && id==42 && writes && n>=sizeof(xiaotai_device_record_t));
    reads++;*(uint8_t*)p=mode==3?9:0;
    return mode==4?-3:mode==5?(int)sizeof(xiaotai_device_record_t):1;
}
static int user_ble_tx_data(unsigned char *p,unsigned short n){
    assert(!in_rx && n==7 && p[0]==0xaa && p[1]==0x55 && p[2]==3 && p[3]==0xb0 && p[4]==6);
    assert(((p[2]+p[3]+p[4]+p[5]+p[6])&255)==0);
    acks++;status=p[5];return mode==6?-1:0;
}
static void rtos_delay_milliseconds(unsigned ms){assert(!in_rx && acks && !status && ms>=200);waits++;}
static void bk_reboot(void){assert(!in_rx && waits && reads);resets++;}
''' + code + r'''
static unsigned char frame[]={0xaa,0x55,2,0x30,6,0xc8};
static void send(const unsigned char *p,unsigned n){
    in_rx=1;xiaotai_network_ble_rx(p,n);in_rx=0;
}
int main(void){
    unsigned char bad[]={0xaa,0x55,2,0x30,6,0xc7};
    unsigned char extra[]={0xaa,0x55,3,0x30,6,0,0xc7};
    unsigned char wake[]={0xaa,0x55,2,0x30,7,0xc7};
    unsigned char provision[]={0xaa,0x55,3,0x30,1,1,0xcb};
    send(provision,7);assert(submitted==1);
    send(bad,6);send(extra,7);send(wake,6);
    send(frame,3);now=2100;send(frame+3,3);
#if !XIAOTAI_BLE_BENCH
    send(frame,6);service_ble_clear();
    assert(!ai && !acks && !writes && !resets);
    return 0;
#endif
    service_ble_clear();assert(ai==1 && !acks && !writes && !resets);
    for(int i=0;i<5;i++){
        s_runtime.owner=i==0;incoming=i==1;binding=i==2;provisioning=i==3;s_storage_reset_pending=i==4;
        send(frame,6);service_ble_clear();
        assert(status==(i==4?2:1) && !writes && !resets);
    }
    s_storage_reset_pending=0;
    for(mode=1;mode<=5;mode++){
        send(frame,6);service_ble_clear();
        assert(status==(mode<=2?2:3) && !resets && !waits && !s_storage_writers);
    }
    assert(reads==3 && writes==5);
    for(mode=0;mode<=6;mode+=6){
        int before=acks;
        send(frame,2);send(frame+2,4);send(frame,6);
        assert(acks==before);
        service_ble_clear();service_ble_clear();
        assert(!status && acks==before+1 && resets==mode/6+1 && waits==resets);
    }
    return 0;
}
''', include_dirs=[R / "include"], cflags=[f"-DXIAOTAI_BLE_BENCH={enabled}"])
