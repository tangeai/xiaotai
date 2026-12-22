"""Replay BR28 volume commands and wake measurements against the production code."""
import os
from pathlib import Path
import unittest
from test_s3_product_regressions import ROOT, run_c

R = ROOT/'platforms/byle/runtime'


class Wake209(unittest.TestCase):
    @unittest.skipUnless(os.getenv('BYLE_CJSON_DIR'), 'requires SDK cJSON')
    def test_rpc(self):
        sdk=Path(os.environ['BYLE_CJSON_DIR'])
        run_c(r'''
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "cJSON.h"
#define XIAOTAI_AI_COMMAND 0x2100
#define X202(a,b,c) ((void)(c))
static struct {unsigned volume,speaker_muted;} s_settings={7,0};
static unsigned updates,saves,s_settings_save_failed;
static void save_settings(void){saves++;}
static void xiaotai_audio_set_volume(unsigned v){assert(v==s_settings.volume);updates++;}
static char reply[512];
static int xiaotai_tirtc_send_command(unsigned cmd,const char *s,unsigned n){
    assert(n<sizeof reply && cmd==0x2100 && n==strlen(s));strcpy(reply,s);return n;
}
#include "xiaotai_volume209.inc"
static void check(unsigned generation,unsigned id,const char *params,int level,int ok){
    char q[512];
    snprintf(q,sizeof q,"{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"device_action\",\"params\":%s}",id,params);
    reply[0]=0;
    assert(v209_handle(q,generation));
    cJSON *root=cJSON_Parse(reply);
    assert(root && cJSON_GetObjectItem(root,"id")->valueint==id);
    cJSON *result=cJSON_GetObjectItem(root,ok?"result":"error");assert(result);
    if(ok)assert(cJSON_GetObjectItem(result,"volume")->valueint==level*10);
    assert(s_settings.volume==level && saves==updates);
    cJSON_Delete(root);
}
int main(void){
    check(1,1,"{\"action\":\"get_device_status\"}",7,1);
    assert(!saves);
    check(1,2,"{\"action\":\"set_volume\",\"data\":{\"value\":50}}",5,1);
    const char *up="{\"name\":\"set_volume\",\"data\":{\"direction\":\"up\"}}";
    check(1,3,up,6,1);check(1,3,up,6,1);
    assert(saves==2);
    check(2,3,up,7,1);
    check(2,4,"{\"action\":\"set_volume\",\"data\":{\"delta\":-20}}",5,1);
    check(2,5,"{\"action\":\"set_volume\",\"arguments\":{\"value\":\"55%\"}}",6,1);
    check(2,6,"{\"action\":\"set_volume\",\"value\":101}",6,0);
    check(2,7,"{\"action\":\"set_volume\",\"value\":false}",6,0);
    check(2,8,"{\"action\":\"set_volume\",\"data\":{}}",6,0);
    check(2,9,"{\"action\":\"set_volume\",\"value\":0}",0,1);
    check(2,10,"{\"action\":\"set_volume\",\"value\":100}",10,1);
    check(2,11,up,10,1);
    assert(!v209_handle("{\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\"}}",2));
    assert(!v209_handle("{\"method\":\"call_intent\",\"params\":{\"action\":\"set_volume\"}}",2));
    assert(v209_handle("{\"method\":\"device_action\",\"params\":{\"action\":\"set_volume\",\"value\":0}}",2));
    assert(s_settings.volume==10);
    assert(v209_handle("{\"method\":\"device_action\",\"id\":\"x-1\",\"params\":{\"name\":\"GET_DEVICE_STATUS\"}}",2));
    assert(strstr(reply,"\"id\":\"x-1\""));
}
''', include_dirs=[sdk,R/'src'],sources=[sdk/'cJSON.c'],libraries=['m'],
        cflags=['-fsanitize=undefined','-fno-sanitize-recover=all'])


    def test_trace(self):
        run_c(r'''
#include <stdio.h>
#include <assert.h>
#include <string.h>
#define XIAOTAI_START209 1
#include "xiaotai_start209.h"
static unsigned tick;
static const char *task="main";
const char *os_current_task(void){return task;}
static unsigned rtos_get_time(void){return tick;}
#include "xiaotai_start209.inc"
int main(void){
    char row[200];
    int pcb;
    x209_uart(X9_WAIT,1);
    tick=0xfffffff0U;
    x209_begin(42);
    x209_http(X9_REQ);
    task="other"; x209_http(X9_LOCK);task="main";
    tick+=3;x209_http(X9_LOCK);
    br28_209_tcp(0,&pcb,1234);
    unsigned char pkt[61]={0xaa,0x55,0,55,0xa1};
    pkt[17]=8;
    unsigned char *ip=pkt+19;
    ip[0]=0x45;ip[3]=40;ip[9]=6;ip[20]=4;ip[21]=210;ip[32]=0x50;ip[33]=2;
    unsigned crc=0;
    for(unsigned i=4;i<59;i++)crc=crc203(crc,pkt[i]);
    pkt[59]=crc>>8;pkt[60]=crc;
    x209_wire(pkt,24,0,1);x209_wire(pkt+24,37,0,1);
    pkt[60]^=1;x209_wire(pkt,61,0,1);
    ip[22]=4;ip[23]=210;ip[33]=18;
    x209_ip(ip,33,1);x209_ip(ip,40,1);
    tick+=3000;br28_209_tcp(1,&pcb,0);
    tick+=40;br28_209_tcp(2,&pcb,0);
    br28_209_tcp(3,&pcb,-1);br28_209_tcp(3,&pcb,0);
    x209_uart(X9_TX,1);x209_mark(X9_WHIP);
    br28_209_tcp(0,&pcb,0);br28_209_tcp(2,&pcb,0);
    tick+=3000;br28_209_tcp(1,&pcb,0);
    x209_uart(X9_CRC,1);x209_done(43);assert(!x209_pending());
    x209_mark(X9_DAC);x209_uart(X9_CRC,1);
    const char *want[]={"http=0:3:-1", "http=-1:-1:-1:-1:-1 repeat=-1","media=-1:-1:-1:-1:-1:6043",
        "tx=1:0:0:0","rx=0:0:0:1","conn=3:3043 rto=1:0:3003:3003 fast=1",
        "conn=3043:3043 rto=0:1:6043:6043 fast=0",
        "uart=3:1:-1:0:0 ip=3:1:-1:0:0","uart=-1:0:-1:0:0 ip=-1:0:-1:0:0"};
    for(unsigned i=0;i<9;i++){
        assert(x209_pending());
        int n=x209_pop(row,sizeof row);
        assert(n>0 && n<200 && strstr(row,want[i]));
    }
    assert(!x209_pending());
    x209_begin(43);x209_done(43);
    assert(x209_pop(row,sizeof row) && strstr(row,"g=43") && strstr(row,"http=-1:-1"));
}
''',include_dirs=[R/'include',R/'src'],cflags=['-fsanitize=undefined','-fno-sanitize-recover=all'])


if __name__ == '__main__':
    unittest.main()
