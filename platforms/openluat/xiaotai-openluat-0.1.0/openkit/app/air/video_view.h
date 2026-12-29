#ifndef AIR_VIDEO_VIEW_H
#define AIR_VIDEO_VIEW_H
#include <stdint.h>
#include <stdbool.h>

/* The LCD scan order is portrait on this carrier. Produce that order in
 * the worker, directly in the GUI back buffer. The GUI only submits it.
 * Keep writes linear in each narrow strip, fetching adjacent pairs from
 * consecutive source rows. The QVGA path is a permutation, not a resize. */
typedef uint32_t air_pair_t __attribute__((may_alias));
static inline void air_transpose(air_pair_t *restrict dst,const air_pair_t *restrict src,
                                 unsigned vw,unsigned vh)
{
    const unsigned SW=vw/2u, DW=vh/2u;
    for(unsigned x=0;x<SW;x+=4){
        for(unsigned j=0;j<DW;j++){
            unsigned y=AIR_ROTATE_180?vh-2u-2u*j:2u*j;
            const air_pair_t *lo=src+(y+AIR_ROTATE_180)*SW+x;
            const air_pair_t *hi=src+(y+!AIR_ROTATE_180)*SW+x;
#pragma GCC unroll 4
            for(unsigned k=0;k<4;k++){
                unsigned col=2*(x+k);
                uint32_t a=lo[k],b=hi[k];
                dst[(AIR_ROTATE_180?col:vw-1u-col)*DW+j]=(uint16_t)a|(b<<16);
                dst[(AIR_ROTATE_180?col+1:vw-2u-col)*DW+j]=(a>>16)|(b&0xffff0000u);
            }
        }
    }
}

/* Use a centred cover crop in the upright 4:3 space. The session-specific
 * correction is applied exactly once. Map destination pixel centres using
 * integer ratios, avoiding interpolation and intermediate frame copies. */
__attribute__((optimize("O3"),noinline))
static void air_video_pack(uint16_t *restrict dst,const uint16_t *restrict src,
                           unsigned width,unsigned height,bool clockwise,unsigned VW)
{
    const unsigned VH=VW*3u/4u;
    if(VW!=320u && VW!=256u && VW!=192u)return;
    if(!clockwise && width==VW && height==VH && !(((uintptr_t)dst|(uintptr_t)src)&3u)){
        air_transpose((air_pair_t *)(void *)dst,(const air_pair_t *)(const void *)src,VW,VH);
        return;
    }
    /* A portrait uplink may already have the LCD's scan dimensions. */
    if(clockwise && width==VH && height==VW && !(((uintptr_t)dst|(uintptr_t)src)&3u)){
        air_pair_t *out=(air_pair_t *)(void *)dst;
        const air_pair_t *in=(const air_pair_t *)(const void *)src;
#if AIR_ROTATE_180
        const unsigned pairs=VW*VH/2u;
#pragma GCC unroll 8
        for(unsigned i=0;i<pairs;i++){
            uint32_t p=in[pairs-1u-i];
            out[i]=(p>>16)|(p<<16);
        }
#else
        __builtin_memcpy(out,in,VW*VH*sizeof(*dst));
#endif
        return;
    }
    const unsigned w=clockwise?height:width,h=clockwise?width:height;
    const bool wide=w*3u>h*4u;
    unsigned offsets[240];
    for(unsigned j=0;j<VH;j++){
        unsigned y=AIR_ROTATE_180?VH-1u-j:j;
        unsigned v=wide?(2u*y+1u)*h/(2u*VH)
                       :((4u*h-3u*w)*VH+(2u*y+1u)*3u*w)/(8u*VH);
        offsets[j]=clockwise?v:v*width;
    }
    for(unsigned i=0;i<VW;i++){
        unsigned x=AIR_ROTATE_180?i:VW-1u-i;
        unsigned u=wide?((3u*w-4u*h)*VW+(2u*x+1u)*4u*h)/(6u*VW)
                       :(2u*x+1u)*w/(2u*VW);
        const uint16_t *base=src+(clockwise?(height-1u-u)*width:u);
#pragma GCC unroll 8
        for(unsigned j=0;j<VH;j++)dst[j]=base[offsets[j]];
        dst+=VH;
    }
}

/* Existing application ABI for compatibility publishers and device calls. */
void air_video_fit(uint16_t *restrict dst,const uint16_t *restrict src,
                   unsigned width,unsigned height,bool clockwise)
{
    air_video_pack(dst,src,width,height,clockwise,320u);
}
/* Keep the square display size independent of the compressed frame.
 * Centre crops preserve proportions for peers using a different SOF.
 * One horizontal source coordinate feeds one or more consecutive native
 * LCD lines. Never upscale a whole RGB picture into a second workspace. */
__attribute__((optimize("O3"),noinline))
void air_square_view(uint16_t *restrict dst,const uint16_t *restrict src,
                     unsigned width,unsigned height,bool clockwise,unsigned side)
{
    if(!dst||!src||width<8u||height<8u||width>640u||height>640u||
       (side!=240u&&side!=256u&&side!=288u&&side!=320u))return;
    const unsigned span=width<height?width:height;
    const unsigned left=(width-span)/2u,top=(height-span)/2u;
    unsigned map[320];
    for(unsigned j=0;j<side;j++){
        unsigned v=AIR_ROTATE_180?side-1u-j:j;
        unsigned value=(2u*v+1u)*span/(2u*side);
        map[j]=clockwise?left+value:(top+value)*width;
    }
    unsigned last=~0u;
    for(unsigned i=0;i<side;i++){
        unsigned x=AIR_ROTATE_180?i:side-1u-i;
        unsigned u=(2u*x+1u)*span/(2u*side);
        if(u==last){
            __builtin_memcpy(dst,dst-side,side*2u);
        }else{
            const uint16_t *line=src+(clockwise?(top+span-1u-u)*width:left+u);
#pragma GCC unroll 8
            for(unsigned j=0;j<side;j++)dst[j]=line[map[j]];
            last=u;
        }
        dst+=side;
    }
}
#endif
