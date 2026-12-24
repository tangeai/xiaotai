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
#include "xiaotai/video_canvas.h"
#include "xiaotai/media_frame.h"
#include "../stream/frame_input.h"
#include "xiaotai/port/os.h"

int xt_ingest_audio(uint32_t generation,bool opus,uint32_t media_ms,const void *data,size_t n)
{
    (void)generation; (void)opus; (void)media_ms; (void)data; (void)n;
    assert(!"unexpected audio");
    return -EINVAL;
}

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
int main(void)
{
    assert(app_video_init(16)==-EINVAL);
    assert(!app_video_init(15));
    unsigned long len=0;
    unsigned char *encoded=jpeg(&len);
    unsigned char *bgra=malloc(APP_VIDEO_BYTES);
    assert(bgra && encoded);
    assert(!app_video_reset_fitted(XT_VIDEO_WECHAT,88,90,APP_VIDEO_FIT_COVER));
    int rc;
    xiaotai_media_frame_t frame={.format=XIAOTAI_FRAME_MJPEG,.data=encoded,.size=len,.timestamp_ms=2123};
    assert(xiaotai_media_submit(88,&frame)==XIAOTAI_FRAME_INVALID);
    frame.key=true;
    do { rc=xiaotai_media_submit(88,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_OK);
    AppVideoFrameInfo f={0};
    for (int i=0;i<500;i++) {
        int got=app_video_copy_latest(bgra,APP_VIDEO_BYTES,0,&f);
        if (got==1 && f.valid) break;
        xiaotai_delay_ms(4);
    }
    assert(f.valid && f.generation==88 && f.rotation_cw==90 && f.width==720 && f.height==512);
    size_t center=APP_VIDEO_STRIDE*256+360*4;
    assert(bgra[center]<25 && bgra[center+2]>225);
    assert(!app_video_reset(XT_VIDEO_CALL,89));
    app_video_flush(XT_VIDEO_WECHAT,88);
    frame.timestamp_ms=0;
    do { rc=xiaotai_media_submit(88,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_INACTIVE);
    do { rc=app_video_copy_latest(bgra,APP_VIDEO_BYTES,0,&f); } while(rc==-EAGAIN);
    assert(rc==1 && !f.valid && !bgra[center] && !bgra[center+2]);
    frame.timestamp_ms=1;
    do { rc=xiaotai_media_submit(89,&frame); } while(rc==XIAOTAI_FRAME_AGAIN);
    assert(rc==XIAOTAI_FRAME_OK);
    app_video_stop();
    assert(app_video_copy_latest(bgra,APP_VIDEO_BYTES,0,&f)<0);
    free(bgra);free(encoded);
    puts("canvas: actual JPEG, rotation/cover, late frame rejection and black reset passed");
    return 0;
}
