/* EC718HM JPEG / video accelerators. Product-specific modes and UI live in the app. */
#include "common_api.h"
#include "luat_mem.h"
#include "luat_mcu.h"
#include "luat_rtos.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "mm_jpeg_if.h"
#include "mm_video_if.h"
#include "xt_internal.h"
#include <string.h>
#if configGENERATE_RUN_TIME_STATS != 1 || configUSE_TRACE_FACILITY != 1
#error Need the FreeRTOS run-time counters
#endif
extern uint32_t SystemCoreClock;
extern int xt_sensor_yuyv(const uint8_t **data,uint32_t *age,int compact);
extern void xt_sensor_qvga(int on);
extern void xt_sensor_return(void);
extern const uint8_t *xt_sensor_encoder_input(const uint8_t *);
extern void vApplicationGetIdleTaskMemory(StaticTask_t **buf,StackType_t **stack,uint32_t *depth);
static uint32_t now_us(void){return (uint32_t)(soc_get_poweron_time_tick()/26u);}
static void load(xt_load_t *o) {
    StaticTask_t *idle;
    StackType_t *stack;
    uint32_t depth,used,peak,all;
    TaskStatus_t st={0};
    vApplicationGetIdleTaskMemory(&idle,&stack,&depth);
    vTaskGetInfo((TaskHandle_t)idle,&st,pdFALSE,eReady);
    o->idle=st.ulRunTimeCounter;
    vTaskGetInfo(NULL,&st,pdFALSE,eRunning);
    o->worker=st.ulRunTimeCounter;
    o->ticks=xTaskGetTickCount();
    o->clock_hz=SystemCoreClock;
    luat_meminfo_opt_sys(LUAT_HEAP_SRAM,&all,&used,&peak);
    o->sram_total=all;o->sram_free=all-used;o->sram_peak=peak;
    luat_meminfo_opt_sys(LUAT_HEAP_PSRAM,&all,&used,&peak);
    o->psram_total=all;o->psram_free=all-used;o->psram_peak=peak;
}
typedef struct {
    unsigned w,h,cap,dw,dh;
    uint8_t *yuv,*bits;
    uint16_t *rgb,*scaled,*surface;
    uint16_t from_x[640],from_y[480],to_x[320],to_y[240];
    void *enc,*dec;
} session_t;
static session_t s;
static uint32_t checked_raw,changed_raw,encode_max,source_age_max;
static uint32_t frame_probe(const uint8_t *raw){
    const volatile uint32_t *p=(const volatile uint32_t*)raw;
    uint32_t val=0x725c0035u;
    for(unsigned y=0;y<240;y++){
        const volatile uint32_t *line=p+160*y;
        val=(val<<5)|(val>>27);
        val^=line[0]^line[53]^line[107]^line[159];
    }
    return val;
}
extern void xt_video_session_gate(int);
static int session_gated;
static int intact(const void *p,unsigned size);
static SemaphoreHandle_t draw_start,draw_complete;
static luat_rtos_task_handle draw_task;
static uint8_t pending;
static xt_done_t done;
static void display_worker(void *arg){
    (void)arg;
    for(;;){
        if(xSemaphoreTake(draw_start,portMAX_DELAY)!=pdTRUE)continue;
        unsigned t=now_us();
        int y=s.dh==480?0:80+(320-(int)s.dh)/2;
        done.error=xt_screen_write((320-s.dw)/2,y,s.dw,s.dh,s.surface);
        done.finished_us=now_us();
        done.lcd_us=done.finished_us-t;
        xSemaphoreGive(draw_complete);
    }
}
static int init_worker(void){
    if (draw_task)return 0;
    draw_start=xSemaphoreCreateBinary();
    draw_complete=xSemaphoreCreateBinary();
    if(!draw_start || !draw_complete ||
       luat_rtos_task_create(&draw_task,8192,42,"lcd_pipe",display_worker,NULL,0)){
        if(draw_start)vSemaphoreDelete(draw_start);
        if(draw_complete)vSemaphoreDelete(draw_complete);
        draw_start=draw_complete=NULL;
        return -615;
    }
    return 0;
}
static uint16_t *surface(void){return pending?NULL:s.surface;}
static int submit(void) {
    if (!s.surface || pending || !draw_task)return -616;
    pending=1;
    if(xSemaphoreGive(draw_start)!=pdTRUE){pending=0;return -617;}
    return 0;
}
static int submit_native(const xt_picture_t *frame){
    uint16_t **src=s.scaled?&s.scaled:&s.rgb;
    if(!frame || !*src || pending || frame->pixels!=*src ||
       frame->w!=s.dw || frame->h!=s.dh)return -623;
    uint16_t *prev=s.surface;
    s.surface=*src;
    *src=prev;
    int rc=submit();
    if(rc){*src=s.surface;s.surface=prev;}
    return rc;
}
static int finish(xt_done_t *out){
    if(!pending)return 1;
    if(xSemaphoreTake(draw_complete,pdMS_TO_TICKS(1500))!=pdTRUE)return -618;
    pending=0;
    if(out)*out=done;
    if (!intact(s.surface,s.dw*s.dh*2))return -619;
    return done.error;
}
static void *allocate(unsigned size) {
    uint8_t *p=luat_heap_opt_malloc(LUAT_HEAP_PSRAM,size+64);
    if(p)memset(p+size,0xb5,64);
    return p;
}
static int intact(const void *p,unsigned size) {
    if (!p)return 1;
    const uint8_t *f=(const uint8_t *)p+size;
    for(unsigned i=0;i<64;i++)if(f[i]!=0xb5)return 0;
    return 1;
}
static void discard(void) {
    if(pending){(void)finish(NULL);if(pending)return;}
    if(s.enc){
        xt_report("live.sensor.checked",checked_raw);
        xt_report("live.sensor.changed",changed_raw);
        xt_report("live.sensor.enc_us",encode_max);
        xt_report("live.sensor.age_us",source_age_max);
        JpegE_Destroy(s.enc);
    }
    if(s.dec)JpegD_Destroy(s.dec);
    if(s.yuv)luat_heap_opt_free(LUAT_HEAP_PSRAM,s.yuv);
    if(s.bits)luat_heap_opt_free(LUAT_HEAP_PSRAM,s.bits);
    if(s.rgb)luat_heap_opt_free(LUAT_HEAP_PSRAM,s.rgb);
    if(s.scaled)luat_heap_opt_free(LUAT_HEAP_PSRAM,s.scaled);
    if(s.surface)luat_heap_opt_free(LUAT_HEAP_PSRAM,s.surface);
    memset(&s,0,sizeof(s));
    xt_sensor_qvga(0);
    if(session_gated){session_gated=0;xt_video_session_gate(0);}
}
static int setup(unsigned w,unsigned h,unsigned quality) {
    discard();
    if(pending || init_worker())return -615;
    if (!w || w>640 || w%16 || !h || h>480 || h%8 || !quality || quality>100)return -602;
    xt_video_session_gate(1);session_gated=1;
    checked_raw=changed_raw=encode_max=source_age_max=0;
    s.w=w;s.h=h;
    s.enc=JpegE_Create();
    s.dec=JpegD_Create();
    if(!s.enc || !s.dec){discard();return -603;}
    JPEG_ENC_PARAM param={.eFmt=JPEG_COLOR_FMT_YUYV,.uWidth=w,.uHeight=h,.uQuality=quality};
    unsigned recommended=0;
    int rc=JpegE_SetParam(s.enc,&param,&recommended);
    if(rc || recommended>2*1024*1024){discard();return -604;}
    s.cap=2*w*h+4096;
    if(recommended>s.cap)s.cap=recommended;
    s.cap=(s.cap+31u)&~31u;
    s.dw=w<=320?w:320;s.dh=w<=320?h:240;
    for(unsigned x=0;x<w;x++)s.from_x[x]=(x*640+320)/w;
    for(unsigned y=0;y<h;y++)s.from_y[y]=(y*480+240)/h;
    for(unsigned x=0;x<s.dw;x++)s.to_x[x]=(x*w+w/2)/s.dw;
    if(w>320)for(unsigned y=0;y<s.dh;y++)s.to_y[y]=(y*h+h/2)/s.dh;
    s.surface=allocate(s.dw*s.dh*2);
    /* Keep CSPI and DMA at QVGA for both QVGA and its 4:3 thumbnail.
     * Allocate the smaller encoder input independently from the sensor. */
    int compact=(w==320&&h==240)||(w==192&&h==144);
    xt_sensor_qvga(compact);
    int reduce=(w!=320||h!=240)&&(w!=640||h!=480);
    if (reduce)s.yuv=allocate(w*h*2);
    if (w>320)s.scaled=allocate(s.dw*s.dh*2);
    s.bits=allocate(s.cap);
    s.rgb=allocate(w*h*2);
    if(!s.surface || !s.bits || !s.rgb || (reduce && !s.yuv) || (w>320 && !s.scaled)) {
        discard(); return -605;
    }
    return 0;
}
/* 320x240 -> 192x144. Keep two Y samples and a single U/V pair per
 * output word. Average 2x2 luma and two rows of chroma before JPEG.
 * Last luma footprint ends at (319,239). No VGA DMA is needed. */
__attribute__((optimize("O3"),noinline,noclone))
static void qvga_thumbnail(uint8_t *dst,const uint8_t *src){
    for(unsigned y=0;y<144;y++){
        const uint8_t *a=src+640u*((y*5u)/3u),*b=a+640u;
        for(unsigned x=0;x<192;x+=2){
            unsigned l=2u*((x*5u)/3u),r=2u*(((x+1u)*5u)/3u);
            unsigned uv=4u*(((x+1u)*5u)/6u);
            dst[0]=(uint8_t)((a[l]+a[l+2]+b[l]+b[l+2]+2u)>>2);
            dst[1]=(uint8_t)((a[uv+1]+b[uv+1]+1u)>>1);
            dst[2]=(uint8_t)((a[r]+a[r+2]+b[r]+b[r+2]+2u)>>2);
            dst[3]=(uint8_t)((a[uv+3]+b[uv+3]+1u)>>1);
            dst+=4;
        }
    }
}
/* Center-of-pixel nearest neighbour, respecting the shared U/V of YUYV pairs. */
__attribute__((optimize("O3"))) static void reduce_yuyv(const uint8_t *raw){
    uint32_t *dst=(uint32_t *)s.yuv;
    const unsigned w=s.w,h=s.h;
    if(w==320 && h==480){
        for(unsigned y=0;y<h;y++){
            const uint32_t *in=(const uint32_t*)(raw+y*1280+320);
            for(unsigned x=0;x<160;x++)*dst++=in[x];
        }
        return;
    }
    for(unsigned y=0;y<h;y++){
        const uint8_t *r=raw+1280*s.from_y[y];
        if(w==320){
            const uint32_t *in=(const uint32_t*)r;
            for(unsigned x=0;x<320;x+=2){
                uint32_t a=in[x],b=in[x+1];
                *dst++=(a&0xff00ff00u)|((a>>16)&255u)|(b&0xff0000u);
            }
        }else{
            for(unsigned x=0;x<w;x+=2){
                unsigned l=s.from_x[x],rr=s.from_x[x+1];
                uint32_t uv=((const uint32_t*)r)[((l+rr)>>2)]&0xff00ff00u;
                *dst++=uv|r[l*2]|((unsigned)r[rr*2]<<16);
            }
        }
    }
}
__attribute__((optimize("O3"))) static void fit_rgb(void){
    uint16_t *out=s.scaled;
    for(unsigned y=0;y<240;y++){
        const uint16_t *in=s.rgb+s.w*s.to_y[y];
        for(unsigned x=0;x<320;x++)*out++=in[s.to_x[x]];
    }
}
static int encode(xt_jpeg_t *out) {
    const uint8_t *raw=NULL;
    if(!out || !s.enc)return -606;
    uint32_t age=0;
    const int small=s.w==192&&s.h==144;
    const int verify=small||(s.w==320&&s.h==240);
    int rc=xt_sensor_yuyv(&raw,&age,verify);
    if(rc)return rc;
    uint32_t a=now_us();
    uint32_t before=verify?frame_probe(raw):0;
    if (s.yuv) {
        if(small)qvga_thumbnail(s.yuv,raw);
        else reduce_yuyv(raw);
        if(small){
            checked_raw++;
            if(frame_probe(raw)!=before){++changed_raw;xt_sensor_return();return -625;}
        }
        xt_sensor_return();
    }
    const uint8_t *input=s.yuv?s.yuv:xt_sensor_encoder_input(raw);
    if(!input){if(!s.yuv)xt_sensor_return();return -626;}
    uint32_t b=now_us();
    JPEG_IMAGE_BUF in={.eFmt=JPEG_COLOR_FMT_YUYV,.uWidth=s.w,.uHeight=s.h};
    in.pData[0]=(uint8_t *)input;
    unsigned n=s.cap;
    rc=JpegE_Encode(s.enc,&in,s.bits,&n);
    unsigned changed=!s.yuv && verify && frame_probe(raw)!=before;
    if(!s.yuv)xt_sensor_return();
    if(!s.yuv&&verify)++checked_raw;
    if(changed){++changed_raw;return -625;}
    if(age>source_age_max)source_age_max=age;
    uint32_t c=now_us();
    if(c-b>encode_max)encode_max=c-b;
    if(rc || n<32 || n>s.cap || s.bits[0]!=0xff || s.bits[1]!=0xd8)return -607;
    if(!intact(s.bits,s.cap)||!intact(s.yuv,s.w*s.h*2))return -608;
    int eoi=0;
    for(unsigned i=0;i<16 && i+1<n;i++)
        if(s.bits[n-1-i]==0xd9 && s.bits[n-2-i]==0xff){eoi=1;break;}
    if(!eoi)return -609;
    *out=(xt_jpeg_t){s.bits,n,s.w,s.h,b-a,c-b,age};
    return 0;
}
static int decode(const xt_jpeg_t *frame,xt_picture_t *out){
    if(!s.dec||!out||!frame||!frame->data||frame->size>s.cap||frame->size<32)return -610;
    uint32_t a=now_us();
    JPEG_INFO info={0};
    int rc=JpegD_DecodeInfo(s.dec,(uint8_t*)frame->data,frame->size,&info);
    if(rc)return -611;
    if(info.uWidth!=s.w || info.uHeight!=s.h)return -612;
    JPEG_IMAGE_BUF image={.eFmt=JPEG_COLOR_FMT_RGB565,.uWidth=s.w,.uHeight=s.h};
    image.pData[0]=s.rgb;
    rc=JpegD_DecodeImage(s.dec,&image);
    if(rc)return -613;
    uint32_t b=now_us();
    if(s.scaled)fit_rgb();
    uint32_t c=now_us();
    if(!intact(s.rgb,s.w*s.h*2)||!intact(s.scaled,s.dw*s.dh*2))return -614;
    *out=(xt_picture_t){s.scaled?s.scaled:s.rgb,s.dw,s.dh,b-a,c-b};
    return 0;
}
const xt_video_t xt_video={now_us,load,setup,encode,decode,discard,surface,submit,finish,submit_native};

/* Received pictures can differ from TX dimensions, including portrait. */
#include "xt_receiver.h"
int xt_jpeg_receive(uint8_t *jpeg,unsigned size,uint16_t *buf,unsigned pixels,xt_picture_t *out){
    if(!s.dec||!out||!jpeg||size>65536||size<32||!buf||((uintptr_t)buf&3u))return -610;
    uint32_t start=now_us();
    JPEG_INFO info={0};
    if(JpegD_DecodeInfo(s.dec,jpeg,size,&info))return -611;
    unsigned w=info.uWidth,h=info.uHeight;
    if(!w||!h||w>640||h>640||(w&7)||(h&7)||w*h>pixels)return -612;
    JPEG_IMAGE_BUF dst={.eFmt=JPEG_COLOR_FMT_RGB565,.uWidth=w,.uHeight=h};
    dst.pData[0]=(uint8_t *)buf;
    if(JpegD_DecodeImage(s.dec,&dst))return -613;
    *out=(xt_picture_t){buf,w,h,now_us()-start,0};
    return 0;
}
