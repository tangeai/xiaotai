#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int16_t s16;
#include "../../../platforms/byle/src/xiaotai_phone200.inc"

static s16 mic[256],out[256];
static unsigned now;
static void block(int amplitude,int processed,int ref,int missing){
    for(unsigned i=0;i<256;i++){
        mic[i]=(i&1)?amplitude:-amplitude;
        out[i]=(i&1)?processed:-processed;
    }
    now+=16;
    phone200_input(mic,ref,missing,now);
    phone200_output(out);
}
static void pause200(void){for(int i=0;i<32;i++)block(30,11,0,0);}
int main(void){
    phone200_reset();pause200();
    block(600,80,0,0);
    assert(mic[129]>600 && out[129]>80 && out[128]<-80);
    assert(phone200_recent(now) && !phone200_recent(now+240));
    block(700,85,1,0);
    assert(mic[129]==700 && out[129]==85);
    for(int i=0;i<9;i++)block(30,17,0,0);
    block(700,85,0,0);
    assert(mic[129]==700 && out[129]==85);
    pause200();block(700,85,0,1);
    assert(mic[129]==700 && out[129]==85);
    pause200();block(32000,32000,0,0);
    assert(mic[129]==32000 && out[129]==32000);
    for(int i=0;i<18;i++)block(600,80,0,0);
    assert(mic[129]==600 && out[129]==80);
    phone200_reset();assert(!phone200_recent(now));
    now=UINT32_MAX-530;pause200();block(600,0,0,0);assert(!out[129]);
    assert(phone200_recent(now+40));
    return 0;
}
