#define XIAOTAI_WX201 1
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int16_t s16;
#include "../../../platforms/byle/src/xiaotai_phone200.inc"
static unsigned now;
static s16 mic[256],out[256];
static void block(int a,int b,int ref,int missing){
    for(unsigned i=0;i<256;i++){
        mic[i]=(i&1)?a:-a;
        out[i]=(i&1)?b:-b;
    }
    now+=16;
    phone200_input(mic,ref,missing,now);
    phone200_output(out);
}
static void noise(int base){
    for(int i=0;i<48;i++)block(base+i%4*10,35,0,0);
}
int main(void){
    phone200_reset();
    noise(420);
    unsigned n=voice200.count[0][0];
    noise(420);
    assert(n==voice200.count[0][0]);
    block(1700,80,0,0);
    assert(phone200_recent(now) && mic[129]>1700 && out[129]>80);
    block(1800,80,1,0);assert(mic[129]==1800 && out[129]==80);
    for(int i=0;i<24;i++)block(400,12,1,0);
    block(1600,0,1,0);
    assert(!out[129] && mic[129]==1600);
    phone200_reset();noise(35);
    block(200,55,0,0);
    assert(phone200_recent(now) && out[129]>55);
    block(300,90,0,1);assert(mic[129]==300 && out[129]==90);
    noise(25);block(32000,32000,0,0);
    assert(mic[129]==32000 && out[129]==32000);
    phone200_reset();noise(25);voice201.ref=1024*1024;
    for(int i=0;i<16;i++)block(250,190,1,0);
    assert(mic[129]==250 && out[129]==190);
    block(2300,200,1,0);assert(out[129]==200);
    block(2300,200,1,0);assert(out[129]>200 && mic[129]==2300);
    block(2300,0,1,0);assert(!out[129]);
    block(2300,200,1,1);assert(out[129]==200);
    assert(voice201.stats[1][4]==1);
    phone200_reset();now=UINT32_MAX-800;noise(350);block(1800,100,0,0);
    assert(phone200_recent(now+40) && !phone200_recent(now+250));
#ifdef XIAOTAI_WX202
    phone200_reset();noise(35);
    for(unsigned i=0;i<3;i++){
        block(99,50,0,0);
        assert(mic[129]>99 && out[129]>50 && !phone200_recent(now));
    }
    block(750,220,0,0);assert(phone200_recent(now));
    assert(phone202_edge(now) && !phone202_edge(now+60));
    assert(lead202.stats[0][4]==1);
    phone200_reset();noise(35);
    block(100,0,0,0);assert(!out[129]);
    block(100,42,0,1);assert(mic[129]==100 && out[129]==42);
    block(1200,200,0,0);assert(!phone202_edge(now) && mic[129]==1200);
    phone200_reset();noise(35);
    for(int i=0;i<10;i++)block(99,50,0,0);
    assert(lead202.stats[0][1]==3 && out[129]==50);
    phone200_reset();noise(35);voice201.ref=1024*1024;
    for(int i=0;i<16;i++)block(180,190,1,0);
    block(450,140,1,0);assert(out[129]==140);
    block(450,140,1,0);assert(out[129]>140 && mic[129]==450);
    block(450,140,0,0);assert(out[129]==140);
    phone200_reset();noise(420);n=lead202.stats[0][0];noise(420);
    assert(n==lead202.stats[0][0] && !phone202_edge(now));
#endif
    return 0;
}
