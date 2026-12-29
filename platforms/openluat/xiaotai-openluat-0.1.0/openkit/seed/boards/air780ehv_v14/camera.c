/* Native SPI capture. The DMA interrupt never converts pixels or calls the UI.
 * Two independent raw buffers prevent a frame being overwritten while it is borrowed. */
#include "common_api.h"
#include "luat_camera.h"
#include "luat_rtos.h"
#include "luat_gpio.h"
#include "luat_i2c.h"
#include "luat_mem.h"
#include "xt_internal.h"
#include <string.h>
extern int gc032a_reg_init(int);
extern int gc0310_reg_init(int);
extern int bf30a2_reg_init(int);
enum { BUS=1, CAM=CSPI_ID1, PWDN=5 };
static uint8_t *raw[2];
static uint16_t *rgb;
static unsigned width,height;
static unsigned receiving;
static volatile int published=-1;
static volatile unsigned running;
static int borrowed,configured;
static volatile int priming;
/* CSPI and the application run on one EC718HM AP. A third state distinguishes
 * a published (replaceable) buffer from a borrowed (immutable) buffer. */
#include "luat_mcu.h"
enum { SLOT_EMPTY=-1, SLOT_HELD=-2 };
static uint32_t capture_tick[2];
static void publish_latest(void){
    int old=__atomic_load_n(&published,__ATOMIC_ACQUIRE);
    if(old!=SLOT_EMPTY)xt_counts.lost++;
    if(old==SLOT_HELD)return;
    unsigned ready=receiving;
    capture_tick[ready]=(uint32_t)soc_get_poweron_time_tick();
    receiving^=1;
    __atomic_store_n(&published,(int)ready,__ATOMIC_RELEASE);
}
static int claim_latest(void){
    int slot=__atomic_load_n(&published,__ATOMIC_ACQUIRE);
    while(slot>=0){
        if(__atomic_compare_exchange_n(&published,&slot,SLOT_HELD,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            return slot;
    }
    return SLOT_EMPTY;
}

static int frame_irq(void *event,void *arg){
    (void)arg;
    if (!running) return 0;
    /* CSPI_RxContinue stops and rearms DMA. Doing that on SOF/EOF
     * cancels the very frame that is being transferred. */
    if ((uintptr_t)event==LUAT_CAMERA_FRAME_START) {xt_counts.frame_start++;return 0;}
    if ((uintptr_t)event==LUAT_CAMERA_FRAME_END) {xt_counts.frame_end++;return 0;}
    if ((uintptr_t)event==LUAT_CAMERA_FRAME_RX_DONE) {
        if (priming) {
            priming=0;
            luat_camera_continue_with_buffer(CAM,raw[0]);
            return 0;
        }
        xt_counts.captured++;
        publish_latest();
    } else if ((uintptr_t)event==LUAT_CAMERA_FRAME_ERROR) {
        xt_counts.cam_errors++;
        return 0;
    } else return 0;
    if (running) luat_camera_continue_with_buffer(CAM,raw[receiving]);
    return 0;
}
static void stop(void *ctx){
    (void)ctx;
    running=0;
    if(configured) {
        luat_camera_close(CAM);
        luat_rtos_task_sleep(10);
        configured=0;
    }
    luat_gpio_set(PWDN,1);
    for (unsigned i=0;i<2;i++) {
        if (raw[i]) luat_heap_opt_free(LUAT_HEAP_PSRAM,raw[i]);
        raw[i]=NULL;
    }
    if (rgb) luat_heap_opt_free(LUAT_HEAP_PSRAM,rgb);
    rgb=NULL;borrowed=0;published=-1;
}
static int open_bus(int small) {
    luat_spi_camera_t cfg={
        .camera_speed=small?25500000:24000000,.only_y=0,
        .sensor_width=small?240:640,.sensor_height=small?320:480,
        .spi_mode=small?SPI_MODE_0:SPI_MODE_1,.is_msb=!small,.is_two_line_rx=!small,
        .seq_type=!small,.plat_param={!small,!small,!small,0}
    };
    width=cfg.sensor_width;height=cfg.sensor_height;
    int r=luat_camera_setup(CAM,&cfg,frame_irq,NULL);
    /* This CSDK returns the CSPI ID on success, including ID 1. */
    if (r!=CAM) return r<0?r:-306;
    configured=1;
    luat_rtos_task_sleep(25);
    return 0;
}
static int start(void *ctx){
    if (running) return 0;
    uint8_t addr=0xf0, id[2]={0,0};
    int rc=xt_pin(PWDN,0);
    if (rc) return rc;
    if ((rc=luat_i2c_setup(BUS,1))!=0 || (rc=open_bus(0))!=0) goto fail;
    rc=luat_i2c_transfer(BUS,0x21,&addr,1,id,2);
    xt_report("camera.probe.gc",rc);
    if (rc) {
        addr=0xfc;
        rc=luat_i2c_transfer(BUS,0x6e,&addr,1,id,2);
        xt_report("camera.probe.bf",rc);
        if (rc) {rc=-301;goto fail;}
    }
    xt_counts.sensor_id=((uint32_t)id[0]<<8)|id[1];
    xt_report("camera.id",xt_counts.sensor_id);
    if (addr==0xf0 && id[0]==0x23) rc=gc032a_reg_init(BUS);
    else if (addr==0xf0 && id[0]==0xa3) rc=gc0310_reg_init(BUS);
    else if (addr==0xfc && id[0]==0x3b && id[1]==0x02) {
        luat_camera_close(CAM);configured=0;
        if ((rc=open_bus(1))) goto fail;
        rc=bf30a2_reg_init(BUS);
    } else {rc=-302;goto fail;}
    if(rc) {rc=-303;goto fail;}
    raw[0]=luat_heap_opt_malloc(LUAT_HEAP_PSRAM,2u*width*height);
    raw[1]=luat_heap_opt_malloc(LUAT_HEAP_PSRAM,2u*width*height);
    rgb=luat_heap_opt_malloc(LUAT_HEAP_PSRAM,320u*240u*2u);
    if (!raw[0] || !raw[1] || !rgb) {rc=-304;goto fail;}
    luat_camera_set_image_w_h(CAM,width,height);
    /* First synchronize through the CSDK's discard buffer like example_camera. */
    receiving=0;published=-1;priming=1;running=1;
    rc=luat_camera_start_with_buffer(CAM,NULL);
    if (!rc) return 0;
fail:
    stop(ctx);
    return rc;
}
static bool ready(void *ctx){(void)ctx;return running!=0;}
static inline uint32_t clamp8(int v){return v<0?0:(v>255?255:(uint32_t)v);}
static inline uint16_t pixel(int y,int u,int v){
    y=298*(y-16)+128;u-=128;v-=128;
    uint32_t r=clamp8((y+409*v)>>8);
    uint32_t g=clamp8((y-100*u-208*v)>>8);
    uint32_t b=clamp8((y+516*u)>>8);
    return (uint16_t)(((r&248)<<8)|((g&252)<<3)|(b>>3));
}
static int acquire(void *ctx,xiaotai_board_camera_frame_t *out){
    (void)ctx;
    if (!out || !running || borrowed) return -305;
    int index=claim_latest();
    if (index<0) return 1;
    borrowed=1;
    const uint8_t *src=raw[index];
    unsigned step=(width==640)?2:1,w=width/step,h=height/step;
    for (unsigned y=0;y<h;y++){
        const uint8_t *p=src+2*width*(y*step);
        for (unsigned x=0;x<w;x++){
            unsigned sx=x*step;
            const uint8_t *q=p+2*(sx&~1u);
            rgb[y*w+x]=pixel(q[(sx&1)*2],q[1],q[3]);
        }
    }
    __atomic_store_n(&published,-1,__ATOMIC_RELEASE);
    *out=(xiaotai_board_camera_frame_t){.data=(const uint8_t*)rgb,.size=2*w*h,.width=w,.height=h,
          .format=XIAOTAI_CAMERA_FRAME_RGB565,.token=rgb};
    xt_counts.delivered++;
    return 0;
}
static void release(void *ctx,xiaotai_board_camera_frame_t *f){
    (void)ctx;
    if (f && f->token==rgb) {borrowed=0;memset(f,0,sizeof(*f));}
}
const xiaotai_board_camera_adapter_t xt_cam={
    .start=start,.stop=stop,.ready=ready,.acquire=acquire,.release=release
};

/* Borrow a completed YUYV frame. 'published' blocks reuse by the DMA ISR. */
int xt_sensor_yuyv(const uint8_t **data,uint32_t *age) {
    if (!data || !age || !running || borrowed || width!=640 || height!=480) return -601;
    int slot=claim_latest();
    if (slot<0) return 1;
    borrowed=1;
    *data=raw[slot];
    *age=((uint32_t)soc_get_poweron_time_tick()-capture_tick[slot])/26u;
    return 0;
}
void xt_sensor_return(void) {
    __atomic_store_n(&published,-1,__ATOMIC_RELEASE);
    borrowed=0;
    xt_counts.delivered++;
}
