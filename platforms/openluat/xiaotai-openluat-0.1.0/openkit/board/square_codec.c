/* Optional fixed-version EC718HM board port, linked only with the
 * application. No HAL image, import table or SDK sources are changed.
 * The six native calls are absent from the generic runtime API. Bind only
 * after checking the specific SDK binary, ABI and Thumb entry signatures. */
#include "air_port.h"
#include "square_codec.h"
#include "square_abi.h"
#include <string.h>
#include <stdint.h>
_Static_assert(XT_IMPORT_CRC==SQUARE_RUNTIME_CRC,"Unsupported Air runtime");
enum { SIDE=192, PIXEL_BYTES=SIDE*SIDE*2, CAPACITY=PIXEL_BYTES+4096, GUARD=64 };
/* The QVGA native surface is idle. Display transfers always use the
 * independent GUI mailbox. These two regions belong only to this worker. */
_Static_assert(31+PIXEL_BYTES+2*GUARD+CAPACITY<=320*240*2,"codec workspace");
enum { YUYV=1 };
typedef struct { uint32_t format,width,height,quality; } parameter_t;
typedef struct { uint32_t format,width,height; uint8_t *plane[3]; } image_t;
_Static_assert(sizeof(image_t)==24 && sizeof(parameter_t)==16,"EC718HM JPEG ABI");
typedef int (*acquire_t)(const uint8_t **,uint32_t *,int);
typedef void (*release_t)(void);
typedef void *(*create_t)(void);
typedef void (*destroy_t)(void *);
typedef int (*setup_t)(void *,parameter_t *,unsigned *);
typedef int (*encode_t)(void *,image_t *,uint8_t *,unsigned *);
static struct {
    void *handle;
    uint8_t *yuv,*bits;
    uint32_t frames,changed,crop_us,max_us,failed;
    bool ready;
} sp;

typedef uint32_t word_t __attribute__((may_alias));
/* Walk complete Y0 U Y1 V pairs backwards. Swap the two luma samples
 * in each pair. Chroma remains in U,V order. Top=24, left=64. */
__attribute__((noinline,optimize("O3")))
int air_square_pack(void *dst,const void *src){
    if(!dst||!src||dst==src||(((uintptr_t)dst|(uintptr_t)src)&3u))return -1;
    word_t *restrict out=dst;
    const word_t *restrict raw=src;
    for(unsigned y=0;y<SIDE;y++){
        const word_t *end=raw+(215u-y)*160u+128u;
#pragma GCC unroll 8
        for(unsigned x=0;x<96;x++){
            uint32_t v=*--end;
            *out++=(v&0xff00ff00u)|(((v>>16)|(v<<16))&0x00ff00ffu);
        }
    }
    return 0;
}
static uint32_t sample(const uint8_t *raw){
    const volatile word_t *p=(const volatile word_t *)(const void *)raw;
    uint32_t v=0x73415245u;
    for(unsigned y=24;y<216;y++){
        const volatile word_t *row=p+160*y;
        v=((v<<5)|(v>>27))^row[32]^row[63]^row[97]^row[127];
    }
    return v;
}
static int intact(const uint8_t *end){
    for(unsigned i=0;i<GUARD;i++)if(end[i]!=0xb5)return 0;
    return 1;
}
int air_square_open(unsigned width,unsigned height,unsigned quality){
    if(width!=SIDE||height!=SIDE||!quality||quality>100u)return -640;
    if(!sp.ready){
        if(!square_port_matches())return -641;
        int rc=xt->video->open(320,240,quality);
        if(rc)return rc;
        uint16_t *surface=xt->video->surface();
        if(!surface)return -642;
        sp.yuv=(uint8_t *)(((uintptr_t)surface+31u)&~31u);
        sp.bits=sp.yuv+PIXEL_BYTES+GUARD;
        memset(sp.yuv+PIXEL_BYTES,0xb5,GUARD);
        memset(sp.bits+CAPACITY,0xb5,GUARD);
        sp.ready=true;
    }
    void *handle=((create_t)SQ_JpegE_Create)();
    if(!handle)return -643;
    parameter_t p={YUYV,SIDE,SIDE,quality};
    unsigned rec=0;
    int rc=((setup_t)SQ_JpegE_SetParam)(handle,&p,&rec);
    if(rc||rec>CAPACITY){
        ((destroy_t)SQ_JpegE_Destroy)(handle);
        return -644;
    }
    if(sp.handle)((destroy_t)SQ_JpegE_Destroy)(sp.handle);
    sp.handle=handle;
    return 0;
}
int air_square_encode(xt_jpeg_t *out){
    if(!out||!sp.ready||!sp.handle)return -645;
    const uint8_t *raw=NULL;
    uint32_t age=0;
    int rc=((acquire_t)SQ_xt_sensor_yuyv)(&raw,&age,1);
    if(rc)return rc;
    uint32_t a=xt->video->us();
    if(!raw||((uintptr_t)raw&3u)){
        ((release_t)SQ_xt_sensor_return)();
        return -646;
    }
    uint32_t before=sample(raw);
    rc=air_square_pack(sp.yuv,raw);
    bool changed=before!=sample(raw);
    ((release_t)SQ_xt_sensor_return)();
    if(rc||changed){++sp.changed;return -625;}
    if(!intact(sp.yuv+PIXEL_BYTES))return -608;
    uint32_t b=xt->video->us();
    image_t in={YUYV,SIDE,SIDE,{sp.yuv,NULL,NULL}};
    unsigned size=CAPACITY;
    rc=((encode_t)SQ_JpegE_Encode)(sp.handle,&in,sp.bits,&size);
    uint32_t c=xt->video->us();
    if(!intact(sp.bits+CAPACITY))return -608;
    if(rc||size<32u||size>CAPACITY||sp.bits[0]!=255u||sp.bits[1]!=216u){
        ++sp.failed;return -607;
    }
    unsigned n=size;
    while(n>size-16u&&(sp.bits[n-2]!=255u||sp.bits[n-1]!=217u))--n;
    if(sp.bits[n-2]!=255u||sp.bits[n-1]!=217u){++sp.failed;return -609;}
    sp.frames++;sp.crop_us+=b-a;
    if(c-b>sp.max_us)sp.max_us=c-b;
    *out=(xt_jpeg_t){sp.bits,n,SIDE,SIDE,b-a,c-b,age};
    return 0;
}
void air_square_close(void){
    if(sp.handle)((destroy_t)SQ_JpegE_Destroy)(sp.handle);
    if(sp.ready){
        xt->report("live.video.square_enc",sp.frames);
        xt->report("live.video.square_changed",sp.changed);
        xt->report("live.video.square_err",sp.failed);
        xt->report("live.video.square_us",sp.max_us);
        xt->report("live.video.crop_us",sp.crop_us);
        memset(sp.yuv,0,PIXEL_BYTES+GUARD+CAPACITY);
    }
    memset(&sp,0,sizeof(sp));
}
