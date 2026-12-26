// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>
#include "../stream/canvas.h"
#include "xiaotai/media_frame.h"
#include "../stream/frame_input.h"
#include "xiaotai/port/os.h"

/* Exercise the default HAL path without a hardware decoder or scaler. */
bool xiaotai_hal_board_ready(void) { return false; }

static unsigned char *jpeg(unsigned long *n)
{
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr e;
    unsigned char *data = NULL;
    c.err = jpeg_std_error(&e);
    jpeg_create_compress(&c);
    jpeg_mem_dest(&c,&data,n);
    c.image_width=320; c.image_height=240;
    c.input_components=3; c.in_color_space=JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_start_compress(&c,TRUE);
    unsigned char scan[320*3];
    for (int i=0;i<320;i++) { scan[3*i]=252; scan[3*i+1]=10; scan[3*i+2]=10; }
    JSAMPROW row=scan;
    while (c.next_scanline<c.image_height) assert(jpeg_write_scanlines(&c,&row,1)==1);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    return data;
}
static xiaotai_err_t copy(uint64_t g, xiaotai_ui_surface_buffer_t *dst, uint8_t turns, bool cover,
                          uint64_t *seq, bool *visible)
{
    for (int i = 0; i < 500; i++) {
        xiaotai_err_t result = xiaotai_media_live_video_copy(g, dst, turns, cover, seq, visible);
        if (result != XIAOTAI_ERR_BUSY) return result;
        xiaotai_delay_ms(2);
    }
    return XIAOTAI_ERR_BUSY;
}

static void exercise(unsigned width, unsigned height)
{
    uint64_t g = UINT64_C(0x100000058);
    const uint32_t stride = width * 4u + 8;
    const uint32_t bytes = stride * height;
    assert(!xt_canvas_open(g,15,width,height));
    assert(xt_canvas_open(g+1,15,width,height)==-EBUSY);
    unsigned long len=0;
    unsigned char *encoded=jpeg(&len);
    unsigned char *bgra=malloc(bytes+1);
    assert(bgra && encoded);
    memset(bgra,0xa5,bytes+1);
    xiaotai_ui_surface_buffer_t dst = {
        .pixels=bgra, .size_bytes=bytes-1, .width=width, .height=height,
        .stride_bytes=stride, .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_XRGB8888
    };
    uint64_t seq=0;
    bool visible=true;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    dst.size_bytes=bytes;
    dst.pixels=bgra+1;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    dst.pixels=bgra;
    dst.stride_bytes=stride-1;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    assert(!seq && visible && bgra[0]==0xa5);
    dst.stride_bytes=stride;
    dst.reserved[2]=1;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    dst.reserved[2]=0;
    dst.stride_bytes=width*4-1;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    dst.stride_bytes=UINT32_MAX;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    dst.stride_bytes=stride;
    dst.pixel_format=XIAOTAI_UI_SURFACE_PIXEL_RGB565;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_NOT_SUPPORTED);
    dst.pixel_format=XIAOTAI_UI_SURFACE_PIXEL_XRGB8888;
    assert(copy(0,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    assert(copy(g,&dst,4,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    assert(copy(g,&dst,1,true,NULL,&visible)==XIAOTAI_ERR_INVALID_ARG);
    assert(copy(g,&dst,1,true,&seq,NULL)==XIAOTAI_ERR_INVALID_ARG);
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_OK);
    assert(seq && !visible && !bgra[0] && bgra[bytes]==0xa5);
    xiaotai_media_frame_t frame={.format=XIAOTAI_FRAME_MJPEG,.data=encoded,.size=len,.timestamp_ms=2123};
    assert(xt_submit_jpeg(g,&frame)==XIAOTAI_FRAME_INVALID);
    frame.key=true;
    int rc;
    do { rc=xt_submit_jpeg(88,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_INACTIVE);
    do { rc=xt_submit_jpeg(g,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_OK);
    assert(!copy(g,&dst,1,true,&seq,&visible) && visible);
    AppVideoStats stats;
    assert(!xt_canvas_stats(&stats));
    AppVideoFrameInfo f=stats.latest;
    assert(f.valid && f.sequence==seq && f.generation==g && f.timestamp_ms==2123 &&
           f.rotation_cw==90 && f.width==width && f.height==height);
    size_t center=stride*(height/2u)+(width/2u)*4u;
    assert(bgra[center]<25 && bgra[center+2]>225);
    for (unsigned y=0;y<height;y++)
        for (unsigned i=width*4;i<stride;i++) assert(bgra[y*stride+i]==0xa5);
    assert(xiaotai_media_live_video_copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_BUSY);
    assert(copy(88,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_STATE);
    assert(visible && seq==f.sequence && bgra[center+2]>225);
    dst.width--;
    assert(copy(g,&dst,1,true,&seq,&visible)==XIAOTAI_ERR_INVALID_ARG);
    seq=0;
    dst.stride_bytes=0;
    assert(!copy(g,&dst,3,false,&seq,&visible) && !visible && seq>f.sequence);
    assert(!bgra[center] && !bgra[center+2]);
    do { rc=xt_submit_jpeg(g,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_OK);
    assert(!copy(g,&dst,3,false,&seq,&visible) && visible);
    assert(!xt_canvas_stats(&stats));
    assert(stats.latest.rotation_cw==270 && stats.latest.fit==CANVAS_CONTAIN);
    assert(stats.latest.width<=dst.width && stats.latest.height<=dst.height);
    assert(!xt_canvas_close());
    assert(copy(g,&dst,3,false,&seq,&visible)==XIAOTAI_ERR_INVALID_STATE);
    assert(!xt_canvas_open(g+1,0,width,height));
    seq=0;
    assert(!copy(g+1,&dst,0,false,&seq,&visible) && !visible);
    assert(!bgra[center] && !bgra[center+2]);
    do { rc=xt_submit_jpeg(g,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_INACTIVE);
    assert(!xt_canvas_close());
    assert(!xt_canvas_close());
    free(bgra);free(encoded);
}

int main(void)
{
    assert(xt_canvas_open(1,16,720,512)==-EINVAL);
    assert(xt_canvas_open(1,15,0,512)==-EINVAL);
    assert(xt_canvas_open(1,15,640,0)==-EINVAL);
    assert(xt_canvas_open(1,15,UINT32_MAX,UINT32_MAX)==-EINVAL);
    exercise(720,512);
    exercise(384,288);
    exercise(257,373);
    puts("canvas: actual JPEG, rotation/cover, late frame rejection and black reset passed");
    return 0;
}
