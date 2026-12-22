import unittest
from pathlib import Path
from test_s3_product_regressions import ROOT, function, run_c

SRC = ROOT / "platforms/byle/src"
APP = (SRC.parent / "runtime/src/xiaotai_app.c").read_text()


class WeChat203(unittest.TestCase):
    def test_handoff(self):
        run_c('''
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
''' + function(APP, "handoff_decision") + '''
int main(void) {
    // 0 wait, -1 discard, 1 consume
    assert(handoff_decision(4,4,7,7,1,0,99,100)==0);
    assert(handoff_decision(4,4,7,7,0,1,99,100)==0);
    assert(handoff_decision(4,4,7,7,0,0,99,100)==1);
    assert(handoff_decision(4,4,7,8,0,0,99,100)==-1);
    assert(handoff_decision(4,4,7,0,0,0,99,100)==-1);
    assert(handoff_decision(4,4,0,7,0,0,99,100)==-1);
    assert(handoff_decision(4,5,0,0,0,0,99,100)==-1);
    assert(handoff_decision(4,4,0,0,0,0,100,100)==-1);
    assert(handoff_decision(4,4,0,0,0,0,UINT32_MAX,10)==1);
}
''')
        self.assertIn('X202("pre_dial"', function(APP, 'handle_intent'))
        self.assertIn('service_handoff();', function(APP, 'control_maintenance'))

    def test_levels(self):
        fixtures = ROOT / 'tools/tests/fixtures'
        run_c("""
#define XIAOTAI_WX202 1
#define XIAOTAI_WX203 1
#define main test_previous
#include "byle_phone201.c"
#undef main
int main(void){
    phone200_reset();noise(25);block(1400,150,0,0);
    assert(mic[129]>1400 && mic[129]<1850);
    assert(out[129]>150 && out[129]<215);
    for(int i=0;i<8;i++)block(25,10,0,0);
    block(1400,150,0,0);
    assert(mic[129]==1400 && out[129]==150 && level203.stats[3]==1);
    for(int i=0;i<10;i++)block(25,10,0,0);
    block(1400,150,0,0);
    assert(mic[129]>1400 && out[129]>150);
    block(1400,0,1,0);assert(mic[129]==1400 && out[129]==0);
    phone200_reset();assert(!level203.stats[3]);
    return 0;
}
""", include_dirs=[fixtures], cflags=['-Wno-return-type'])

    def test_transport(self):
        import os
        tg = Path(os.environ.get('BYLE_TGSYSADPT_DIR', ROOT.parent/'TgSysAdpt')) / 'src'
        nano = Path(os.environ.get('BYLE_NANO_DIR', ROOT.parent/'tirtc-nano')) / 'TiCommon/jl701n'
        if not tg.parent.is_dir() or not nano.parents[1].is_dir():
            self.skipTest('JL701N transport checkouts unavailable')
        includes = [tg, nano, ROOT/'tools/tests/fixtures']
        run_c('#include "byle_tx197.c"', include_dirs=includes, cflags=['-Wno-return-type'])
        run_c("""
#define XIAOTAI_WX202 1
#define XIAOTAI_WX203 1
#define main test_previous
#include "byle_tx197.c"
#undef main
int main(void){
    reset197();tick=2000;near201=1;
    for(unsigned i=0;i<72;i++){
        br28_admit198(i,tick);fresh200(i);send203(i,0,0);tick+=20;
    }
    assert(!br28_copy200_allow(71));
    repeat201=tick;
    br28_peer199(0,1,40,150000,1);
    assert(!br28_idle201_allow(71));
    br28_peer199(0,1,40,150000,0);
    assert(br28_idle201_allow(71) && credit200==64);
    br28_copy200_done(71,0);
    tick+=2;send203(71,1,0);
    assert(tx203[0][5]==1 && tx203[2][6]==1);
    unsigned char a[]={0xaa,0x55,0,1,0xa1,0,0};
    unsigned c=crc203(0,0xa1);a[5]=c>>8;a[6]=c;
    in197=1;attempt197=0;id199=71;
    br28_stamp203(161,c);
    br28_wire203(a,3,0,1);br28_wire203(a+3,4,0,1);
    assert(tx203[3][1]==1 && tx203[4][7]==0);
    after203(71,0);
    assert(tx203[5][0]==1 && tx203[7][0]==1);
    attempt197=1;br28_stamp203(161,c);tick+=2;
    br28_wire203(a,7,0,1);after203(71,1);
    assert(tx203[5][4]==1 && tx203[7][5]==1 && tx203[4][7]==2);
    br28_stamp203(161,c);br28_stamp203(161,c);br28_wire203(a,7,0,1);
    assert(tx203[5][6]==1);
    a[6]^=1;br28_wire203(a,7,0,1);
    assert(tx203[3][3]==1);
    br28_wire203(a,7,0,0);assert(tx203[3][7]==1);
    reset197();assert(tx203[0][5]==0 && tx203[3][3]==0);
    return 0;
}
""", include_dirs=includes, cflags=['-Wno-return-type'])

    def test_control_handoff(self):
        run_c("""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define X202(a,b,c) ((void)0)
#define XIAOTAI_OWNER_NONE 0
#define rtos_lock_mutex(x) ((void)0)
#define rtos_unlock_mutex(x) ((void)0)
typedef struct {int id;} xiaotai_contact_t;
static xiaotai_contact_t s_pending_contact;
static unsigned s_accept_pending_after_media,s_pending_dial_generation;
static unsigned s_handoff_generation=4,s_handoff_deadline=500,now=100;
static struct {unsigned generation,pending_generation,owner;} s_runtime={4,0,1};
static unsigned busy,dials,answers;
static bool xiaotai_tirtc_busy(void){return busy;}
static unsigned rtos_get_time(void){return now;}
#define xiaotai_runtime_has_incoming(x) (s_runtime.pending_generation!=0)
static void dial_contact(xiaotai_contact_t *c){assert(c->id==17);++dials;}
static void accept_pending_call(unsigned expected){assert(expected==3);++answers;}
""" + function(APP,'handoff_decision') + function(APP,'service_handoff') + """
int main(void){
    s_pending_contact.id=17;s_pending_dial_generation=4;
    service_handoff();assert(!dials);
    s_runtime.owner=0;busy=1;service_handoff();assert(!dials);
    busy=0;service_handoff();service_handoff();assert(dials==1);
    s_pending_dial_generation=4;s_runtime.pending_generation=3;
    service_handoff();assert(dials==1 && !s_pending_dial_generation);
    s_accept_pending_after_media=3;service_handoff();assert(answers==1);
    s_accept_pending_after_media=3;s_runtime.pending_generation=4;
    service_handoff();assert(answers==1 && !s_accept_pending_after_media);
    s_runtime.pending_generation=0;now=501;s_pending_dial_generation=4;
    service_handoff();assert(dials==1 && !s_pending_dial_generation);
}
""")


    def test_uart(self):
        run_c('''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "xiaotai_wire203.inc"
int main(void) {
    wire203_t w = {0};
    unsigned char a[]={0xaa,0x55,0,3,0xa1,1,2,0,0};
    unsigned crc = 0;
    for(int i=0;i<9;i++)crc=crc203(crc,"123456789"[i]);
    assert(crc==0x31c3);
    crc=0;
    for(int i=4;i<7;i++)crc=crc203(crc,a[i]);
    a[7]=crc>>8;a[8]=crc;
    for(int k=0;k<3;k++){
        if(k==1)a[5]^=1;
        if(k==2)a[5]^=1;
        for(int i=0;i<9;i++)assert(byte203(&w,a[i])==(i!=8?0:k==1?-1:0xa1));
    }
}
''', include_dirs=[SRC])


if __name__ == "__main__":
    unittest.main()
