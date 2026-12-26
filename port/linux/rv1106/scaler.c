// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "scaler_driver.h"
/* The optional acceleration kernel accepts a fixed 320x240 source. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef APP_VIDEO_RGA
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "im2d.h"

#define SOURCE_BYTES (320u * 240u * 4u)
#define SOURCE_CROP_WIDTH ((240u * context->height) / context->width)
#define SOURCE_CROP_X ((320u - SOURCE_CROP_WIDTH) / 2u)
/* Matching RV1106 SDK CMA heap ioctl ABI. Never import malloc/userptr memory:
 * this chip's RGA has NONE_MMU and requires physically contiguous buffers. */
struct video_heap_alloc { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };
struct video_dma_sync { uint64_t flags; };
#define VIDEO_HEAP_ALLOC _IOWR('H', 0, struct video_heap_alloc)
#define VIDEO_DMA_SYNC _IOW('b', 0, struct video_dma_sync)
typedef struct { int fd; size_t bytes; void *pixels; rga_buffer_handle_t handle; } RgaBuffer;
struct xt_scaler_t { unsigned width, height; RgaBuffer source, destination; rga_buffer_t src, dst; };

static void buffer_close(RgaBuffer *buffer)
{
    if(buffer->handle)releasebuffer_handle(buffer->handle);
    if(buffer->pixels!=MAP_FAILED)munmap(buffer->pixels,buffer->bytes);
    if(buffer->fd>=0)close(buffer->fd);
    *buffer=(RgaBuffer){.fd=-1,.pixels=MAP_FAILED};
}
static int buffer_open(RgaBuffer *buffer,unsigned width,unsigned height)
{
    int heap=open("/dev/rk_dma_heap/rk-dma-heap-cma",O_RDWR|O_CLOEXEC);
    if(heap<0)return -errno;
    struct video_heap_alloc allocation={.len=(uint64_t)width*height*4u,
        .fd_flags=O_RDWR|O_CLOEXEC};
    int result=ioctl(heap,VIDEO_HEAP_ALLOC,&allocation),error=errno;
    close(heap);
    if(result)return error?-error:-EIO;
    if (allocation.len < (uint64_t)width * height * 4u
#if SIZE_MAX < UINT64_MAX
        || allocation.len > SIZE_MAX
#endif
    ) {
        close((int)allocation.fd);
        return -EOVERFLOW;
    }
    buffer->fd=(int)allocation.fd;buffer->bytes=(size_t)allocation.len;
    buffer->pixels=mmap(NULL,buffer->bytes,PROT_READ|PROT_WRITE,MAP_SHARED,buffer->fd,0);
    if(buffer->pixels==MAP_FAILED)return -errno;
    im_handle_param_t parameters={.width=width,.height=height,.format=RK_FORMAT_BGRA_8888};
    buffer->handle=importbuffer_fd(buffer->fd,&parameters);
    return buffer->handle?0:-EIO;
}
static int buffer_sync(RgaBuffer *buffer,int begin)
{
    struct video_dma_sync sync={.flags=3u|(begin?0u:4u)}; /* RW, START/END */
    return ioctl(buffer->fd,VIDEO_DMA_SYNC,&sync)?-EIO:0;
}
void xt_port_scaler_close(xt_scaler_t *context)
{
    if(!context)return;
    buffer_close(&context->destination);buffer_close(&context->source);free(context);
}
int xt_port_scaler_open(xt_scaler_t **out, unsigned width, unsigned height)
{
    if(!out)return -EINVAL;
    *out=NULL;
    /* This hardware kernel handles rotated centre crops only. Reject
     * unsupported aspect ratios before calculating unsigned crop offsets. */
    if (!width || !height || width>4096 || height>4096 ||
        240u * height > 320u * width || 240u * height < width) return -ENOTSUP;
    xt_scaler_t *context=calloc(1,sizeof(*context));
    if(!context)return -ENOMEM;
    context->width=width;context->height=height;
    context->source=(RgaBuffer){.fd=-1,.pixels=MAP_FAILED};
    context->destination=context->source;
    int result=buffer_open(&context->source,320,240);
    if(!result)result=buffer_open(&context->destination,context->width,context->height);
    if(!result) {
        context->src=wrapbuffer_handle_t(context->source.handle,320,240,320,240,RK_FORMAT_BGRA_8888);
        context->dst=wrapbuffer_handle_t(context->destination.handle,context->width,context->height,
                                            context->width,context->height,RK_FORMAT_BGRA_8888);
        im_rect source={SOURCE_CROP_X,0,SOURCE_CROP_WIDTH,240},destination={0,0,context->width,context->height},empty={0};
        IM_STATUS checked=imcheck_t(context->src,context->dst,(rga_buffer_t){0},
            source,destination,empty,IM_SYNC|IM_HAL_TRANSFORM_ROT_90);
        if(checked!=IM_STATUS_NOERROR && checked!=IM_STATUS_SUCCESS)result=-ENOTSUP;
    }
    if(result){xt_port_scaler_close(context);return result;}
    *out=context;return 0;
}
int xt_port_scaler_fit(xt_scaler_t *context,const uint32_t *source,size_t source_bytes,
                  unsigned char *destination,size_t destination_bytes)
{
    if(!context || !source || !destination || source_bytes!=SOURCE_BYTES ||
       destination_bytes!=((size_t)context->width * context->height * 4u))return -EINVAL;
    if(buffer_sync(&context->source,1))return -EIO;
    memcpy(context->source.pixels,source,SOURCE_BYTES);
    if(buffer_sync(&context->source,0))return -EIO;
    im_rect sr={SOURCE_CROP_X,0,SOURCE_CROP_WIDTH,240},dr={0,0,context->width,context->height},empty={0};
    IM_STATUS result=improcess(context->src,context->dst,(rga_buffer_t){0},sr,dr,empty,
        IM_SYNC|IM_HAL_TRANSFORM_ROT_90);
    if(result!=IM_STATUS_SUCCESS)return -EIO;
    if(buffer_sync(&context->destination,1))return -EIO;
    memcpy(destination,context->destination.pixels,((size_t)context->width * context->height * 4u));
    return buffer_sync(&context->destination,0);
}
#else
struct xt_scaler_t { int unavailable; };
int xt_port_scaler_open(xt_scaler_t **out, unsigned width, unsigned height) { (void)width; (void)height; if(!out)return -EINVAL;*out=NULL;return -ENOSYS; }
int xt_port_scaler_fit(xt_scaler_t *context,const uint32_t *source,size_t source_bytes,
                  unsigned char *destination,size_t destination_bytes)
{
    (void)context;(void)source;(void)source_bytes;(void)destination;(void)destination_bytes;
    return -ENOSYS;
}
void xt_port_scaler_close(xt_scaler_t *context) { (void)context; }
#endif
