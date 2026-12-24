// SPDX-License-Identifier: MIT
/* Decode only on the video worker. Readers pin a canvas while copying. */
#include "xiaotai/video_canvas.h"
#include "frame_input.h"
#include "xiaotai/scaler.h"
#include "xiaotai/port/worker.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include <errno.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>
#include <jerror.h>

#define MAX_PENDING_AGE_MS 1000u
#define MAX_VISIBLE_AGE_MS 2000u
#define DEFAULT_FPS 8u
#define ROTATION_TILE 16u
#define CANVAS_COUNT 3u
#define QUEUE_CAPACITY 3u
#define QUEUE_JITTER_BUDGET_MS 220u

typedef struct {
    struct jpeg_decompress_struct jpeg;
    struct jpeg_error_mgr error;
    jmp_buf escape;
    int created, code;
    /* Libjpeg writes complete BGRA scanlines into one bounded, reusable image.
     * Keeping source pixels unpadded permits source rotation before letterbox. */
    uint32_t pixels[APP_VIDEO_MAX_INPUT_SIDE * APP_VIDEO_MAX_INPUT_SIDE];
    uint32_t columns[APP_VIDEO_WIDTH];
    uint32_t rows[APP_VIDEO_HEIGHT];
    struct { unsigned start, length, offset; } column_runs[APP_VIDEO_WIDTH], row_runs[APP_VIDEO_HEIGHT];
    unsigned column_run_count, row_run_count;
    unsigned mapped_width, mapped_height, mapped_rotation;
    AppVideoFit mapped_fit;
    AppVideoFrameInfo geometry;
    uint64_t fit_us;
    xt_scaler_t *accelerated;
    uint64_t accelerated_epoch;
    int accelerated_disabled, frame_accelerated, frame_accelerated_failed;
    struct {
        unsigned char *pointer;
        unsigned x, y, width, height;
    } canvas_geometry[CANVAS_COUNT];
} Decoder;

typedef struct {
    unsigned char *data;
    size_t length;
    AppVideoFrameInfo info;
} QueuedFrame;

typedef struct {

    xiaotai_mutex_t lock;
    xiaotai_signal_t readers_done, wake;
    xt_worker_t *thread;
    int running, started, active, writing;
    int business;
    uint64_t epoch, generation, sequence;
    unsigned fps, rotation_cw;
    AppVideoFit fit;
    unsigned char *jpeg_storage, *incoming, *encoded, *canvases[CANVAS_COUNT];
    QueuedFrame queue[QUEUE_CAPACITY];
    unsigned head, count;
    unsigned published_index, readers[CANVAS_COUNT];
    AppVideoFrameInfo latest;
    AppVideoStats stats;
    atomic_uint busy;
    atomic_uint input_calls, input_last_ms32, input_gap_max_ms;
    atomic_uint input_gap_histogram[5], input_session_calls, input_last_timestamp_ms, input_last_length;
    Decoder *decoder;
} Video;
static Video video;
static int ready;

static void *video_alloc(size_t bytes)
{
    return xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, bytes);
}
static uint64_t micros(void) { return (uint64_t)xiaotai_time_us(); }
static uint64_t millis(void) { return micros()/1000u; }

static void reset_arrivals(void)
{
    atomic_store(&video.input_last_ms32,0);atomic_store(&video.input_gap_max_ms,0);
    atomic_store(&video.input_session_calls,0);atomic_store(&video.input_last_timestamp_ms,0);
    atomic_store(&video.input_last_length,0);
    for(unsigned i=0;i<5;++i)atomic_store(&video.input_gap_histogram[i],0);
}
static void record_arrival_at(unsigned now,uint32_t timestamp_ms,size_t length)
{
    atomic_fetch_add(&video.input_calls,1);
    atomic_fetch_add(&video.input_session_calls,1);
    atomic_store(&video.input_last_timestamp_ms,timestamp_ms);
    atomic_store(&video.input_last_length,length>UINT32_MAX?UINT32_MAX:(unsigned)length);
    unsigned previous=atomic_load(&video.input_last_ms32);
    /* Bounded and lock-free on the ARM target. A competing arrival already
     * supplies a timestamp, so a failed CAS need not delay an SDK callback. */
    if(previous && (int32_t)(now-previous)<0)return;
    if(!atomic_compare_exchange_strong(&video.input_last_ms32,&previous,now))return;
    if(previous) {
        unsigned gap=now-previous,maximum=atomic_load(&video.input_gap_max_ms);
        unsigned bucket=gap<=80?0:gap<=150?1:gap<=300?2:gap<=1000?3:4;
        atomic_fetch_add(&video.input_gap_histogram[bucket],1);
        for(unsigned retry=0;retry<2 && gap>maximum;++retry)
            if(atomic_compare_exchange_strong(&video.input_gap_max_ms,&maximum,gap))break;
    }
}

static void wake_worker(void) { xiaotai_signal_give(&video.wake); }
static void black(unsigned char *canvas)
{
    memset(canvas, 0, APP_VIDEO_BYTES);
    for (size_t i=3;i<APP_VIDEO_BYTES;i+=4) canvas[i]=255;
}
static void clear_published_locked(void)
{
    /* Readers may be copying an older published surface. Invalidate metadata
     * only; copy_latest creates its black clear in the caller-owned destination. */
    video.latest=(AppVideoFrameInfo){.sequence=++video.sequence,
        .epoch=video.epoch,.business=video.business,.generation=video.generation,
        .rotation_cw=video.rotation_cw,.fit=video.fit};
}
static void clear_locked(void)
{
    video.stats.accelerated_backend=0;
    video.head=video.count=0;
    clear_published_locked();
}
static void jpeg_error(j_common_ptr common)
{
    Decoder *decoder=(Decoder *)common->client_data;
    decoder->code=common->err->msg_code;
    longjmp(decoder->escape,1);
}
static void jpeg_message(j_common_ptr common,int level)
{
    /* No stderr spam or silent partial-picture output for truncated input. */
    if (level<0) jpeg_error(common);
}
static void decoder_destroy(Decoder *decoder)
{
    if (decoder->created) jpeg_destroy_decompress(&decoder->jpeg);
    decoder->created=0;
    memset(&decoder->jpeg,0,sizeof(decoder->jpeg));
}
static void accelerated_epoch(Decoder *decoder,uint64_t epoch)
{
    if(decoder->accelerated_epoch==epoch)return;
    xt_hal_scaler_close(decoder->accelerated);decoder->accelerated=NULL;
    decoder->accelerated_disabled=0;decoder->accelerated_epoch=epoch;
}
static int fit_with_accelerated(Decoder *decoder,unsigned width,unsigned height,
                        unsigned char *canvas,AppVideoFrameInfo *info)
{
    accelerated_epoch(decoder,info->epoch);
    if(width!=320 || height!=240 || info->rotation_cw!=90 ||
       info->fit!=APP_VIDEO_FIT_COVER || decoder->accelerated_disabled)return 0;
    int result=decoder->accelerated?0:xt_hal_scaler_open(&decoder->accelerated);
    if(!result)result=xt_hal_scaler_fit(decoder->accelerated,decoder->pixels,320u*240u*4u,canvas,APP_VIDEO_BYTES);
    /* Hardware writes a full canvas. Invalidate a previous contain geometry so
     * later CPU fitting cannot reuse stale black-margin assumptions. */
    for(unsigned i=0;i<CANVAS_COUNT;++i)
        if(decoder->canvas_geometry[i].pointer==canvas)decoder->canvas_geometry[i].pointer=NULL;
    if(result) {
        decoder->frame_accelerated_failed=result!=-ENOSYS;
        xt_hal_scaler_close(decoder->accelerated);decoder->accelerated=NULL;decoder->accelerated_disabled=1;
        return 0;
    }
    info->source_width=320;info->source_height=240;
    info->crop_x=0;info->crop_width=240;
    info->crop_height=240u*APP_VIDEO_HEIGHT/APP_VIDEO_WIDTH;
    info->crop_y=(320u-info->crop_height)/2u;
    info->x=info->y=0;info->width=APP_VIDEO_WIDTH;info->height=APP_VIDEO_HEIGHT;
    decoder->frame_accelerated=1;return 1;
}
static unsigned sample_position(unsigned out,unsigned source,unsigned target)
{
    /* Pixel-centre nearest neighbour. All operands are <=1441*640. The maps
     * are cached per geometry; no divides or color math in the pixel loop. */
    return ((2u*out+1u)*source)/(2u*target);
}
static inline void store_triplet(uint32_t *out,uint32_t pixel)
{
    out[0]=pixel;out[1]=pixel;out[2]=pixel;
}

/* Each source column maps to exactly three destination pixels. Work on four
 * rotated rows together so adjacent pixels from a JPEG scanline are read
 * before stepping to the next scanline. The normal map handles the tail. */
static unsigned fit_rotated_triples(const Decoder *decoder,uint32_t *destination,int source_step)
{
    const AppVideoFrameInfo *geometry=&decoder->geometry;
    unsigned r=0;
    for(;r+4<=decoder->row_run_count;r+=4) {
        const uint32_t *in[4];
        uint32_t *out[4];
        for(unsigned i=0;i<4;++i) {
            in[i]=decoder->pixels+decoder->row_runs[r+i].offset+decoder->columns[0];
            out[i]=destination+(size_t)(geometry->y+decoder->row_runs[r+i].start)*APP_VIDEO_WIDTH+geometry->x;
        }
        for(unsigned x=0;x<geometry->crop_width;++x) {
            int offset=(int)x*source_step;
            store_triplet(out[0]+3*x,in[0][offset]);
            store_triplet(out[1]+3*x,in[1][offset]);
            store_triplet(out[2]+3*x,in[2][offset]);
            store_triplet(out[3]+3*x,in[3][offset]);
        }
        for(unsigned i=0;i<4;++i)
            for(unsigned j=1;j<decoder->row_runs[r+i].length;++j)
                memcpy(out[i]+(size_t)j*APP_VIDEO_WIDTH,out[i],geometry->width*sizeof(*destination));
    }
    return r;
}

static void fit_source(Decoder *decoder,unsigned source_width,unsigned source_height,
                       unsigned char *canvas,AppVideoFrameInfo *info)
{
    unsigned rotation=info->rotation_cw;
    int quarter=rotation==90 || rotation==270;
    unsigned width=quarter?source_height:source_width;
    unsigned height=quarter?source_width:source_height;
    if(decoder->mapped_width!=source_width || decoder->mapped_height!=source_height ||
       decoder->mapped_rotation!=rotation || decoder->mapped_fit!=info->fit) {
        unsigned dw=APP_VIDEO_WIDTH,dh=APP_VIDEO_HEIGHT,cw=width,ch=height;
        int wide=(uint64_t)width*APP_VIDEO_HEIGHT>(uint64_t)height*APP_VIDEO_WIDTH;
        if(info->fit==APP_VIDEO_FIT_COVER) {
            if(wide)cw=(unsigned)((uint64_t)height*APP_VIDEO_WIDTH/APP_VIDEO_HEIGHT);
            else ch=(unsigned)((uint64_t)width*APP_VIDEO_HEIGHT/APP_VIDEO_WIDTH);
        } else if(wide)dh=(unsigned)((uint64_t)height*dw/width);
        else dw=(unsigned)((uint64_t)width*dh/height);
        if(!dw)dw=1;
        if(!dh)dh=1;
        if(!cw)cw=1;
        if(!ch)ch=1;
        unsigned cx=(width-cw)/2u,cy=(height-ch)/2u;
        for(unsigned x=0;x<dw;++x) {
            unsigned position=cx+sample_position(x,cw,dw);
            if(rotation==90)decoder->columns[x]=(source_height-1u-position)*source_width;
            else if(rotation==270)decoder->columns[x]=position*source_width;
            else if(rotation==180)decoder->columns[x]=source_width-1u-position;
            else decoder->columns[x]=position;
        }
        for(unsigned y=0;y<dh;++y) {
            unsigned position=cy+sample_position(y,ch,dh);
            if(rotation==90)decoder->rows[y]=position;
            else if(rotation==270)decoder->rows[y]=source_width-1u-position;
            else if(rotation==180)decoder->rows[y]=(source_height-1u-position)*source_width;
            else decoder->rows[y]=position*source_width;
        }
        decoder->column_run_count=decoder->row_run_count=0;
        for(unsigned x=0;x<dw;) {
            unsigned end=x+1;while(end<dw && decoder->columns[end]==decoder->columns[x])++end;
            unsigned run=decoder->column_run_count++;
            decoder->column_runs[run].start=x;decoder->column_runs[run].length=end-x;
            decoder->column_runs[run].offset=decoder->columns[x];x=end;
        }
        for(unsigned y=0;y<dh;) {
            unsigned end=y+1;while(end<dh && decoder->rows[end]==decoder->rows[y])++end;
            unsigned run=decoder->row_run_count++;
            decoder->row_runs[run].start=y;decoder->row_runs[run].length=end-y;
            decoder->row_runs[run].offset=decoder->rows[y];y=end;
        }
        decoder->geometry=(AppVideoFrameInfo){.x=(APP_VIDEO_WIDTH-dw)/2u,
            .y=(APP_VIDEO_HEIGHT-dh)/2u,.width=dw,.height=dh,
            .crop_x=cx,.crop_y=cy,.crop_width=cw,.crop_height=ch};
        decoder->mapped_width=source_width;decoder->mapped_height=source_height;
        decoder->mapped_rotation=rotation;decoder->mapped_fit=info->fit;
    }
    const AppVideoFrameInfo *geometry=&decoder->geometry;
    unsigned dw=geometry->width,dh=geometry->height,left=geometry->x,top=geometry->y;
    /* Each worker canvas retains its black bars. Cover writes every pixel, so
     * it needs no clear; contain clears only when that canvas' rectangle changes.
     * Control-thread resets only change publication metadata. */
    unsigned slot=0;
    for(unsigned i=0;i<CANVAS_COUNT;++i) {
        if(decoder->canvas_geometry[i].pointer==canvas){slot=i;break;}
        if(!decoder->canvas_geometry[i].pointer)slot=i;
    }
    if(decoder->canvas_geometry[slot].pointer!=canvas ||
       decoder->canvas_geometry[slot].x!=left || decoder->canvas_geometry[slot].y!=top ||
       decoder->canvas_geometry[slot].width!=dw || decoder->canvas_geometry[slot].height!=dh) {
        if(dw!=APP_VIDEO_WIDTH || dh!=APP_VIDEO_HEIGHT)black(canvas);
        decoder->canvas_geometry[slot].pointer=canvas;
        decoder->canvas_geometry[slot].x=left;decoder->canvas_geometry[slot].y=top;
        decoder->canvas_geometry[slot].width=dw;decoder->canvas_geometry[slot].height=dh;
    }
    uint32_t *destination=(uint32_t *)canvas;
    if(decoder->column_run_count<dw || decoder->row_run_count<dh) {
        /* Upscaling repeats source pixels. Load each distinct column once and
         * duplicate complete destination rows with libc's optimized memcpy.
         * This covers integer 3x and noninteger ratios using the same exact map. */
        unsigned r=0;
        if(quarter && dw==3u*geometry->crop_width)
            r=fit_rotated_triples(decoder,destination,rotation==90?-(int)source_width:(int)source_width);
        for(;r<decoder->row_run_count;++r) {
            const uint32_t *source=decoder->pixels+decoder->row_runs[r].offset;
            unsigned y=decoder->row_runs[r].start;
            uint32_t *out=destination+(size_t)(top+y)*APP_VIDEO_WIDTH+left;
            for(unsigned c=0;c<decoder->column_run_count;++c) {
                uint32_t pixel=source[decoder->column_runs[c].offset];
                uint32_t *at=out+decoder->column_runs[c].start;
                unsigned count=decoder->column_runs[c].length;
                if(count==3){at[0]=pixel;at[1]=pixel;at[2]=pixel;}
                else if(count==2){at[0]=pixel;at[1]=pixel;}
                else if(count==1)at[0]=pixel;
                else for(unsigned i=0;i<count;++i)at[i]=pixel;
            }
            for(unsigned repeat=1;repeat<decoder->row_runs[r].length;++repeat)
                memcpy(out+(size_t)repeat*APP_VIDEO_WIDTH,out,(size_t)dw*4u);
        }
    } else {
        /* Generic nonrepeating map; quarter-turn tiles retain source locality. */
        unsigned tile=quarter?ROTATION_TILE:APP_VIDEO_WIDTH;
        for(unsigned ty=0;ty<dh;ty+=tile) {
            unsigned end_y=ty+tile<dh?ty+tile:dh;
            for(unsigned tx=0;tx<dw;tx+=tile) {
                unsigned end_x=tx+tile<dw?tx+tile:dw;
                for(unsigned y=ty;y<end_y;++y) {
                    const uint32_t *source=decoder->pixels+decoder->rows[y];
                    uint32_t *out=destination+(size_t)(top+y)*APP_VIDEO_WIDTH+left;
                    for(unsigned x=tx;x<end_x;++x)out[x]=source[decoder->columns[x]];
                }
            }
        }
    }
    info->source_width=source_width;info->source_height=source_height;
    info->x=left;info->y=top;info->width=dw;info->height=dh;
    info->crop_x=geometry->crop_x;info->crop_y=geometry->crop_y;
    info->crop_width=geometry->crop_width;info->crop_height=geometry->crop_height;
}
static int baseline_header(const unsigned char *bytes,size_t length)
{
    /* Restrict remote input to baseline MJPEG before libjpeg allocates image
     * storage. In particular, lossless JPEG is not necessarily progressive. */
    size_t at=2;
    int frame=0;
    while(at<length) {
        if(bytes[at++]!=0xff)return -EBADMSG;
        while(at<length && bytes[at]==0xff)++at;
        if(at>=length)return -EBADMSG;
        unsigned marker=bytes[at++];
        if(marker==0xda)return frame?0:-EBADMSG;
        if(marker==0 || marker==0xd8 || marker==0xd9 ||
           (marker>=0xd0 && marker<=0xd7))return -EBADMSG;
        if(marker==0x01)continue;
        if(length-at<2)return -EBADMSG;
        size_t size=((size_t)bytes[at]<<8)|bytes[at+1];
        if(size<2 || size>length-at)return -EBADMSG;
        if(marker>=0xc0 && marker<=0xcf && marker!=0xc4 && marker!=0xc8 && marker!=0xcc) {
            if(marker!=0xc0)return -ENOTSUP;
            if(frame++)return -EBADMSG;
        }
        at+=size;
    }
    return -EBADMSG;
}

/* Worker-only. The error state and decompressor live on the heap so longjmp
 * never reads an automatic object modified after setjmp. No LVGL/SDK access. */
static int decode(Decoder *decoder,const unsigned char *encoded,size_t length,
                  unsigned char *canvas,AppVideoFrameInfo *info)
{
    decoder->fit_us=0;
    decoder->frame_accelerated=decoder->frame_accelerated_failed=0;
    int header=baseline_header(encoded,length);
    if(header)return header;
    if(setjmp(decoder->escape)) {
        int result=decoder->code==JERR_OUT_OF_MEMORY?-ENOMEM:-EBADMSG;
        decoder_destroy(decoder);
        return result;
    }
    if(!decoder->created) {
        decoder->jpeg.err=jpeg_std_error(&decoder->error);
        decoder->error.error_exit=jpeg_error;
        decoder->error.emit_message=jpeg_message;
        decoder->jpeg.client_data=decoder;
        /* jpeg_destroy is safe even if jpeg_create fails during allocation. */
        decoder->created=1;
        jpeg_create_decompress(&decoder->jpeg);
        decoder->jpeg.mem->max_memory_to_use=8L*1024*1024;
    }
    jpeg_mem_src(&decoder->jpeg,encoded,(unsigned long)length);
    if(jpeg_read_header(&decoder->jpeg,TRUE)!=JPEG_HEADER_OK) {
        jpeg_abort_decompress(&decoder->jpeg);return -EBADMSG;
    }
    unsigned width=decoder->jpeg.image_width,height=decoder->jpeg.image_height;
    if(!width || !height || width>APP_VIDEO_MAX_INPUT_SIDE || height>APP_VIDEO_MAX_INPUT_SIDE) {
        jpeg_abort_decompress(&decoder->jpeg);return -EMSGSIZE;
    }
    /* MJPEG is sequential 8-bit JPEG. Reject progressive/arithmetic/lossless
     * and unusual component modes before they can allocate coefficient planes. */
    if(decoder->jpeg.data_precision!=8 || decoder->jpeg.progressive_mode ||
       decoder->jpeg.arith_code ||
       (decoder->jpeg.num_components!=1 && decoder->jpeg.num_components!=3) ||
       (decoder->jpeg.jpeg_color_space!=JCS_GRAYSCALE &&
        decoder->jpeg.jpeg_color_space!=JCS_YCbCr && decoder->jpeg.jpeg_color_space!=JCS_RGB)) {
        jpeg_abort_decompress(&decoder->jpeg);return -ENOTSUP;
    }
    decoder->jpeg.out_color_space=JCS_EXT_BGRA;
    decoder->jpeg.dct_method=JDCT_ISLOW;
    /* The pinned libjpeg-turbo ARM build provides NEON BGRA conversion and
     * merged non-fancy upsampling. Alpha is explicitly 255 for EXT_BGRA. */
    decoder->jpeg.do_fancy_upsampling=FALSE;
    if(!jpeg_start_decompress(&decoder->jpeg) || decoder->jpeg.output_components!=4 ||
       decoder->jpeg.output_width!=width || decoder->jpeg.output_height!=height) {
        jpeg_abort_decompress(&decoder->jpeg);return -EBADMSG;
    }
    while(decoder->jpeg.output_scanline<height) {
        JSAMPROW row=(unsigned char *)(decoder->pixels+(size_t)decoder->jpeg.output_scanline*width);
        if(jpeg_read_scanlines(&decoder->jpeg,&row,1)!=1) {
            jpeg_abort_decompress(&decoder->jpeg);return -EBADMSG;
        }
    }
    if(!jpeg_finish_decompress(&decoder->jpeg)) {
        jpeg_abort_decompress(&decoder->jpeg);return -EBADMSG;
    }
    uint64_t fit_began=micros();
    if(!fit_with_accelerated(decoder,width,height,canvas,info))fit_source(decoder,width,height,canvas,info);
    decoder->fit_us=micros()-fit_began;
    info->valid=1;info->decoded_ms=millis();
    return 0;
}

static void worker(void *unused)
{
    (void)unused;
    uint64_t next_us=0, pace_epoch=0;
    for(;;) {
        size_t length=0;AppVideoFrameInfo info={0};unsigned work_index=CANVAS_COUNT;
        xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
        if(!video.running) { xiaotai_mutex_unlock(&video.lock);break; }
        uint64_t current_epoch=video.epoch;
        uint64_t now_us=micros(),now=now_us/1000u;
        uint64_t period_us=(1000000u+video.fps/2u)/video.fps;
        unsigned budget_ms=(1000u+video.fps-1u)/video.fps+20u;
        if(budget_ms<QUEUE_JITTER_BUDGET_MS)budget_ms=QUEUE_JITTER_BUDGET_MS;
        if(pace_epoch!=current_epoch){pace_epoch=current_epoch;next_us=0;}
        if(video.latest.valid && now-video.latest.received_ms>MAX_VISIBLE_AGE_MS) {
            ++video.stats.expired;clear_published_locked();
        }
        while(video.count && now-video.queue[video.head].info.received_ms>budget_ms) {
            video.head=(video.head+1u)%QUEUE_CAPACITY;--video.count;
            ++video.stats.queue_late_drops;++video.stats.expired;
        }
        if(video.count && now_us>=next_us) {
            for(unsigned i=0;i<CANVAS_COUNT;++i)
                if(i!=video.published_index && !video.readers[i]){work_index=i;break;}
            if(work_index<CANVAS_COUNT) {
                QueuedFrame *frame=&video.queue[video.head];
                unsigned char *spare=video.encoded;
                video.encoded=frame->data;frame->data=spare;
                length=frame->length;info=frame->info;
                video.head=(video.head+1u)%QUEUE_CAPACITY;--video.count;
                unsigned wait_ms=(unsigned)(now-info.received_ms);
                if(wait_ms>video.stats.queue_wait_max_ms)video.stats.queue_wait_max_ms=wait_ms;
                /* Correct ordinary poll rounding without playing a backlog in a burst. */
                if(!next_us || now_us-next_us>5000u)next_us=now_us;
                next_us+=period_us;
            }
        }
        int delay=video.count && next_us>now_us?(int)((next_us-now_us+999u)/1000u):200;
        if(delay>200)delay=200;
        xiaotai_mutex_unlock(&video.lock);
        /* Flush/reset wakes this worker even without another frame. Release
         * old CMA promptly so the next camera business is not kept competing
         * with idle downlink buffers. Only this worker touches the backend. */
        accelerated_epoch(video.decoder,current_epoch);
        if(length) {
            uint64_t began=micros();
            int result=decode(video.decoder,video.encoded,length,video.canvases[work_index],&info);
            uint64_t elapsed=micros()-began,fit_us=video.decoder->fit_us;
            uint64_t decode_us=elapsed>=fit_us?elapsed-fit_us:0;
            xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
            video.stats.accelerated_frames+=(unsigned)video.decoder->frame_accelerated;
            video.stats.accelerated_failures+=(unsigned)video.decoder->frame_accelerated_failed;
            if(!result && video.active && info.epoch==video.epoch)
                video.stats.accelerated_backend=video.decoder->frame_accelerated;
            ++video.stats.decode_attempts;video.stats.decode_us_total+=decode_us;
            if(decode_us>video.stats.decode_us_max)video.stats.decode_us_max=decode_us;
            if(!result) {
                ++video.stats.fit_frames;video.stats.fit_us_total+=fit_us;
                if(fit_us>video.stats.fit_us_max)video.stats.fit_us_max=fit_us;
            }
            if(!video.running || !video.active || info.epoch!=video.epoch ||
               info.generation!=video.generation || info.business!=video.business) ++video.stats.stale;
            else if(result) {
                ++video.stats.decode_errors;
                if(result==-EMSGSIZE)++video.stats.oversized;else ++video.stats.malformed;
            } else if(millis()-info.received_ms>MAX_PENDING_AGE_MS) ++video.stats.expired;
            else {
                ++video.stats.decoded;
                /* Pinned old surfaces remain immutable until their copies end. */
                video.published_index=work_index;
                info.sequence=++video.sequence;video.latest=info;++video.stats.published;
                /* A slow decode can finish after the next start was due.
                 * Leave a display interval before decoding its successor. */
                uint64_t earliest=micros()+period_us/2u;
                if(next_us<earliest)next_us=earliest;
            }
            xiaotai_mutex_unlock(&video.lock);
            continue;
        }

        (void)xiaotai_signal_take(&video.wake, delay < 0 ? XIAOTAI_WAIT_FOREVER : (uint32_t)delay);
    }
    decoder_destroy(video.decoder);
    xt_hal_scaler_close(video.decoder->accelerated);video.decoder->accelerated=NULL;
}
static void free_buffers(void)
{
    xiaotai_mem_free(video.jpeg_storage);xiaotai_mem_free(video.decoder);
    video.jpeg_storage=video.incoming=video.encoded=NULL;video.decoder=NULL;
    memset(video.queue,0,sizeof(video.queue));
    for(unsigned i=0;i<CANVAS_COUNT;++i){xiaotai_mem_free(video.canvases[i]);video.canvases[i]=NULL;}
}
int app_video_init(unsigned fps)
{
    if(fps>APP_VIDEO_MAX_FPS)return -EINVAL;

    if (ready) return -EALREADY;
    if (xiaotai_mutex_init(&video.lock)) return -ENOMEM;
    if (xiaotai_signal_init(&video.wake)) goto destroy_lock;
    if (xiaotai_signal_init(&video.readers_done)) goto destroy_wake;
    video.jpeg_storage=video_alloc((QUEUE_CAPACITY+2u)*APP_VIDEO_MAX_JPEG);
    for(unsigned i=0;i<CANVAS_COUNT;++i)video.canvases[i]=video_alloc(APP_VIDEO_BYTES);
    video.decoder=video_alloc(sizeof(*video.decoder));
    if(!video.jpeg_storage || !video.canvases[0] || !video.canvases[1] ||
       !video.canvases[2] || !video.decoder) {
        goto failed;
    }
    video.incoming=video.jpeg_storage;
    video.encoded=video.jpeg_storage+APP_VIDEO_MAX_JPEG;
    for(unsigned i=0;i<QUEUE_CAPACITY;++i)video.queue[i].data=video.jpeg_storage+(i+2u)*APP_VIDEO_MAX_JPEG;
    memset(&video.stats,0,sizeof(video.stats));atomic_store(&video.busy,0);
    atomic_store(&video.input_calls,0);reset_arrivals();
    memset(video.readers,0,sizeof(video.readers));video.published_index=0;
    video.fps=fps?fps:DEFAULT_FPS;video.active=0;video.business=0;video.generation=0;video.rotation_cw=0;
    video.fit=APP_VIDEO_FIT_CONTAIN;
    ++video.epoch;clear_locked();video.running=1;

    if (xt_worker_start(&video.thread, worker, NULL, 512u * 1024u, XT_WORKER_NORMAL)) goto failed;
    video.started = ready = 1;
    return 0;
failed:
    video.running = 0;
    free_buffers();
    xiaotai_signal_deinit(&video.readers_done);
destroy_wake:
    xiaotai_signal_deinit(&video.wake);
destroy_lock:
    xiaotai_mutex_deinit(&video.lock);
    return -ENOMEM;
}

void app_video_stop(void)
{
    if (!ready) return;
    xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
    if(!video.started) { xiaotai_mutex_unlock(&video.lock);return; }
    video.running=0;video.active=0;++video.epoch;clear_locked();wake_worker();
    xiaotai_mutex_unlock(&video.lock);

    xt_worker_join(&video.thread);
    xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
    while(video.writing || video.readers[0] || video.readers[1] || video.readers[2])

    {
        xiaotai_mutex_unlock(&video.lock);
        (void)xiaotai_signal_take(&video.readers_done, 50);
        xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
    }
    free_buffers();video.started=0;
    xiaotai_mutex_unlock(&video.lock);

    ready = 0;
    xiaotai_signal_deinit(&video.readers_done);
    xiaotai_signal_deinit(&video.wake);
    xiaotai_mutex_deinit(&video.lock);
}
int app_video_reset(int business,uint64_t generation)
{
    return app_video_reset_rotated(business,generation,0);
}
int app_video_reset_rotated(int business,uint64_t generation,unsigned cw_degrees)
{
    return app_video_reset_fitted(business,generation,cw_degrees,APP_VIDEO_FIT_CONTAIN);
}
int app_video_reset_fitted(int business,uint64_t generation,unsigned cw_degrees,AppVideoFit fit)
{
    if(!ready)return -ESHUTDOWN;
    if(business<0 || (!!business != !!generation))return -EINVAL;
    if(cw_degrees!=0 && cw_degrees!=90 && cw_degrees!=180 && cw_degrees!=270)return -EINVAL;
    if(fit!=APP_VIDEO_FIT_CONTAIN && fit!=APP_VIDEO_FIT_COVER)return -EINVAL;
    xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
    if(!video.running) { xiaotai_mutex_unlock(&video.lock);return -ESHUTDOWN; }
    video.active=business!=0;video.business=business;video.generation=generation;
    video.rotation_cw=cw_degrees;video.fit=fit;
    reset_arrivals();
    ++video.epoch;++video.stats.resets;clear_locked();wake_worker();
    xiaotai_mutex_unlock(&video.lock);return 0;
}
void app_video_flush(int business,uint64_t generation)
{
    if(!ready)return;
    xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
    if(video.running && video.active && video.business==business && video.generation==generation) {
        video.active=0;video.business=0;video.generation=0;video.rotation_cw=0;
        video.fit=APP_VIDEO_FIT_CONTAIN;
        reset_arrivals();
        ++video.epoch;++video.stats.resets;clear_locked();wake_worker();
    }
    xiaotai_mutex_unlock(&video.lock);
}
int xt_ingest_jpeg(uint32_t generation,uint32_t timestamp_ms,const void *jpeg,size_t length)
{
    if(!ready)return -ESHUTDOWN;
    if(!jpeg || !length)return -EINVAL;
    uint64_t received=millis();
    record_arrival_at((unsigned)received,timestamp_ms,length);
    if(!xiaotai_mutex_lock(&video.lock, 0)) { atomic_fetch_add(&video.busy,1);return -EAGAIN; }
    int result=0;
    if(!video.running)result=-ESHUTDOWN;
    else if(!video.active || generation!=video.generation) { ++video.stats.stale;result=-ESTALE; }
    else if(length>APP_VIDEO_MAX_JPEG) { ++video.stats.oversized;result=-EMSGSIZE; }
    else {
        const unsigned char *bytes=jpeg;
        if(length<4 || bytes[0]!=0xff || bytes[1]!=0xd8 || bytes[length-2]!=0xff || bytes[length-1]!=0xd9) {
            ++video.stats.malformed;result=-EBADMSG;
        } else if(video.writing){
            atomic_fetch_add(&video.busy,1);result=-EAGAIN;
        } else {
            uint64_t epoch=video.epoch;
            unsigned char *incoming=video.incoming;
            video.writing=1;
            xiaotai_mutex_unlock(&video.lock);
            memcpy(incoming,bytes,length);
            xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
            video.writing=0;
            if(!video.running){result=-ESHUTDOWN;xiaotai_signal_give(&video.readers_done);}
            else if(epoch!=video.epoch){++video.stats.stale;result=-ESTALE;}
            else {
                if(video.count==QUEUE_CAPACITY){
                    video.head=(video.head+1u)%QUEUE_CAPACITY;--video.count;++video.stats.replaced;
                }
                QueuedFrame *frame=&video.queue[(video.head+video.count)%QUEUE_CAPACITY];
                video.incoming=frame->data;frame->data=incoming;frame->length=length;
                frame->info=(AppVideoFrameInfo){.business=video.business,.generation=generation,
                    .epoch=epoch,.received_ms=received,.timestamp_ms=timestamp_ms,
                    .rotation_cw=video.rotation_cw,.fit=video.fit};
                ++video.count;
                if(video.count>video.stats.queue_highwater)video.stats.queue_highwater=video.count;
                ++video.stats.submitted;if(video.count==1)wake_worker();
            }
        }
    }
    xiaotai_mutex_unlock(&video.lock);return result;
}
int app_video_copy_latest(void *bgra,size_t capacity,uint64_t after_sequence,AppVideoFrameInfo *info)
{
    if(!ready)return -ESHUTDOWN;
    if(!bgra || !info || capacity<APP_VIDEO_BYTES)return -EINVAL;
    if(!xiaotai_mutex_lock(&video.lock, 0))return -EAGAIN;
    int result=0;unsigned index=CANVAS_COUNT;
    AppVideoFrameInfo snapshot={0};
    if(!video.running)result=-ESHUTDOWN;
    else if(video.latest.sequence!=after_sequence) {
        snapshot=video.latest;result=1;
        if(snapshot.valid){index=video.published_index;++video.readers[index];}
    }
    xiaotai_mutex_unlock(&video.lock);
    if(result!=1)return result;
    if(index==CANVAS_COUNT){black(bgra);*info=snapshot;return 1;}
    memcpy(bgra,video.canvases[index],APP_VIDEO_BYTES);
    xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);
    int invalidate=!video.running || snapshot.epoch!=video.epoch ||
        millis()-snapshot.received_ms>MAX_VISIBLE_AGE_MS;
    if(invalidate) {
        /* Do not consume a newer session's published sequence without copying
         * its pixels. Zero forces the UI's next poll to fetch the current image. */
        snapshot=(AppVideoFrameInfo){.epoch=video.epoch,.generation=video.generation,
            .business=video.business,.rotation_cw=video.rotation_cw,.fit=video.fit};
        if(!video.running)result=-ESHUTDOWN;
    }
    --video.readers[index];
    if(!video.running)xiaotai_signal_give(&video.readers_done);
    if(video.count && !video.readers[index])wake_worker();
    xiaotai_mutex_unlock(&video.lock);
    if(invalidate)black(bgra);
    *info=snapshot;return result;
}
int app_video_stats(AppVideoStats *out)
{
    if(!ready)return -ESHUTDOWN;
    if(!out)return -EINVAL;
    xiaotai_mutex_lock(&video.lock, XIAOTAI_WAIT_FOREVER);*out=video.stats;
    out->running=video.running;out->active=video.active;out->fps=video.fps;
    out->queue_depth=video.count;
    out->latest=video.latest;out->busy_dropped=atomic_load(&video.busy);
    out->input_calls=atomic_load(&video.input_calls);
    out->input_last_ms32=atomic_load(&video.input_last_ms32);
    out->input_gap_max_ms=atomic_load(&video.input_gap_max_ms);
    for(unsigned i=0;i<5;++i)out->input_gap_histogram[i]=atomic_load(&video.input_gap_histogram[i]);
    out->input_session_calls=atomic_load(&video.input_session_calls);
    out->input_last_timestamp_ms=atomic_load(&video.input_last_timestamp_ms);
    out->input_last_length=atomic_load(&video.input_last_length);
    xiaotai_mutex_unlock(&video.lock);return 0;
}
