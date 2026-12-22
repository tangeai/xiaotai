"""Host replay of the AI-only, 16 ms residual gate."""
import os
import subprocess
import sys
import unittest
from test_s3_product_regressions import ROOT, run_c

SRC = ROOT / 'platforms/byle/src'


class Echo208(unittest.TestCase):

    def test_wechat_to_ai(self):
        run_c(r'''
#include <assert.h>
#include <stdio.h>
#include "xiaotai_echo208.h"
#define MODE_PHONE_CALL 1
#define AEC_MODE_ASR 0
#define XIAOTAI_ECHO208 1
#define XIAOTAI_WX201 1
#define XIAOTAI_WX202 1
#define XIAOTAI_WX203 1
#define XIAOTAI_VOICE204 1
typedef int16_t s16;
typedef unsigned long long q195_energy;
static echo208_t echo208;
static unsigned last_pass208,last194;
static struct {unsigned mode,checks,mismatch;int prior,start,finish;} q195d;
static struct {unsigned round,ref,hot;} wx196;
static struct {unsigned seq,restored,runs,status;} a194;
static int mode,writes;
static int UalSspGet(int opt,int *value){
    assert(opt==536936451); *value=mode; return mode<0;
}
static void set_ansA_aec_mode(int value){writes++; mode=value;}
static unsigned x194_finished(void){return 1;}
static unsigned jiffies_msec(void){return 123;}
#include "xiaotai_phone199.inc"
#include "xiaotai_phone200.inc"
#include "xiaotai_ssp208.inc"
static void gain(int wechat){
    s16 samples[256];
    for(int i=0;i<256;i++)samples[i]=200;
    phone200_reset();voice201.near_run=2;
    phone200_output(samples);
    assert(voice201.stats[1][4]==wechat);
    assert(echo208.blocked_gain==!wechat);
    assert(wechat?samples[64]>200:samples[64]==200);
}
int main(void){
    wx196.round=4;q195d.mode=7;
    phone199_open();ssp208_open();
    assert(!echo208.enabled && mode==1 && writes==1); gain(1);
    phone199_close();ssp208_close();last_aec208=1;
    assert(mode==0 && writes==2);
    wx196.round=0;q195d.mode=3;
    phone199_open();ssp208_open();
    assert(ssp208.previous==7 && ssp208.prev_mode==0 && ssp208.prev_aec==1);
    assert(mode==0 && echo208.enabled);gain(0);
    phone199_close();ssp208_close();assert(writes==2);
    mode=1;last_pass208=99;echo208.keep=5;
    ssp208_open();assert(!last_pass208 && !echo208.keep && mode==0);
    ssp208_close();assert(mode==1 && writes==4 && ssp208.finish==0);
    mode=-1;ssp208_open();ssp208_close();
    assert(writes==4 && ssp208.active==-1);
    char line[180];a194.seq=1;
    assert(x208_format(line,sizeof line,123,1,0)>0);
    assert(!x208_format(line,sizeof line,123,2,1));
}
''',include_dirs=[SRC])

    def test_playback(self):
        run_c(r'''
#include <assert.h>
#include "xiaotai_echo208.h"
static echo208_t s;
static int16_t ref[256],mic[256],out[256],hist[2048];
static unsigned rng=17,pos,now=1000;
static int noise(void) {
    rng=rng*1664525u+1013904223u;
    return (int)(rng>>18)-8192;
}
static int frame(int delay,int near,int playing,int missing,int scale){
    now+=16;
    for(int i=0;i<256;i++){
        hist[pos%2048]=playing?noise():0;
        ref[i]=missing?0:hist[pos%2048];
        mic[i]=hist[(pos+2048-delay)%2048]*scale/8+(near?noise():0);
        out[i]=mic[i]/2;
        pos++;
    }
    echo208_input(&s,mic,ref,now,playing,missing,16384);
    int pass=echo208_output(&s,out);
    for(int i=0;i<256;i++)assert(out[i]==(pass?mic[i]/2:0));
    return pass;
}
int main(void){
    for(int delay=0;delay<=736;delay+=37){
        memset(hist,0,sizeof hist);
        echo208_reset(&s,1);
        assert(frame(delay,1,0,0,0)); /* quiet side passes unchanged */
        for(int i=0;i<120;i++)assert(!frame(delay,0,1,0,3));
        for(int i=0;i<6;i++)assert(!frame(delay,0,1,1,3));
        for(int i=0;i<12;i++)assert(!frame(delay,0,1,0,3));
        int n=0;
        for(int i=0;i<24;i++)n+=frame(delay,1,1,0,3);
        assert(n>=21); /* sustained independent near-end speech */
        for(int i=0;i<24;i++)if(i>=8){assert(!frame(delay,0,1,0,3));}
            else frame(delay,0,1,0,3);
        for(int i=0;i<10;i++)assert(!frame(delay,0,0,0,3));
        for(int i=0;i<4;i++)frame(delay,0,0,0,0);
        assert(frame(delay,1,0,0,0));
    }
    echo208_reset(&s,0);
    for(int i=0;i<32;i++)assert(frame(64,0,1,0,4)); /* WeChat */
    echo208_reset(&s,1);
    now=UINT32_MAX-32;
    assert(!frame(0,0,1,0,4));
    for(int i=0;i<10;i++)assert(!frame(0,0,0,0,4));
    echo208_reset(&s,1);
    assert(frame(0,1,0,0,0)); /* no tail leaking into next session */
}
''',include_dirs=[SRC],cflags=['-fsanitize=undefined','-fno-sanitize-recover=all'])


if __name__ == '__main__':
    unittest.main()
