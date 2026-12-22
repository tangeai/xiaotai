"""Replay the JL701N network prompt lifecycle with a simulated SDK decoder."""
import unittest
from test_s3_product_regressions import ROOT, run_c

R = ROOT / "platforms/byle"


class NetTone(unittest.TestCase):
    def test_bound_live_audio_no_restart(self):
        run_c("""
#include <assert.h>
#include "xiaotai_kws_health.h"
int main(void){
    struct kws209_health s={0};
    struct kws209_counts c={.adc=1146,.feed=1146,.run=1143};
    assert(!kws209_step(&s,22354,0,1,c));
    c.adc+=170; c.gate+=170;
    assert(!kws209_step(&s,25054,1,1,c));
    c.adc+=75; c.feed+=75; c.run+=75;
    assert(kws209_step(&s,26254,1,1,c)==KWS209_LIVE);
    assert(!s.used);
    return 0;
}
""", include_dirs=[R/"runtime/include"])

    def test_network_tone(self):
        run_c("""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#define XIAOTAI_204D1 1
#define XIAOTAI_203D1 1
#include "xiaotai_net_prompt.h"
#include "xiaotai_wake.h"
volatile struct kws209_counts xiaotai_kws_counts;
enum {TONE_STOP=0, IDEX_TONE_WIFI_SET=31, IDEX_TONE_NET_DCONN,
      IDEX_TONE_NET_BUSY, IDEX_TONE_NET_CONN, IDEX_TONE_WIFI_FAIL, IDEX_TONE_NONE};
static struct {int started,dac_open;} s_audio;
static unsigned now,active,dec,stops,fail,kind;
static void (*cb)(void*,int);
static void *cookie;
static int tone_get_status(void){return active;}
static int tone_get_dec_status(void){return dec;}
static uint32_t rtos_get_time(void){return now;}
#define X202(e,g,v) ((void)(g),(void)(v))
static int tone_play_index_with_callback(unsigned id,unsigned mode,void (*f)(void*,int),void *p){
    assert(!mode && f && !active); cb=f; cookie=p; kind=id;active=1;return 0;
}
static int tone_play_stop_by_index(unsigned id){
    assert(id==kind && active);stops++;
    if(fail)return -1;
    active=0;cb(cookie,1);return 0;
}
#include "xiaotai_net_tone209.inc"
int main(void) {
    now=UINT32_MAX-499;
    assert(!xiaotai_board_net_prompt(NET204_UP));
    void *old=cookie;
    now+=1500; dec=1; xiaotai_board_net_watch(now); assert(!stops);
    active=0;cb(old,0);xiaotai_board_net_watch(now);
    active=1;now+=9000;xiaotai_board_net_watch(now);assert(!stops);
    active=0;now=UINT32_MAX-900;
    assert(!xiaotai_board_net_prompt(NET204_UP));cb(old,1);
    now+=2000;dec=0;xiaotai_kws_counts.adc=xiaotai_kws_counts.gate=125;
    xiaotai_board_net_watch(now);assert(!stops);
    now+=600;xiaotai_board_net_watch(now);assert(stops==1 && !active);
    assert(!xiaotai_board_net_prompt(NET204_UP));
    dec=1;now+=3400;xiaotai_board_net_watch(now);assert(stops==2 && !active);
    assert(!xiaotai_board_net_prompt(NET204_FAIL));
    now+=6100;xiaotai_board_net_watch(now);assert(stops==2);
    active=0;xiaotai_board_net_watch(now); /* callback lost */
    active=1;now+=8000;xiaotai_board_net_watch(now);assert(stops==2);
    active=0;assert(!xiaotai_board_net_prompt(NET204_DOWN));
    fail=1;
    for(int i=0;i<50;i++){now+=500;xiaotai_board_net_watch(now);}
    assert(stops==4);
    fail=0;xiaotai_board_net_stop();assert(!active && stops==5);
    return 0;
}
""", include_dirs=[R/"runtime/include", R/"src"])
