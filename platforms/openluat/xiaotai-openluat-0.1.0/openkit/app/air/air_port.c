/* Full 480 x 320 landscape. LCD and touch share the same inverse map.
 * The controller retains the board's known-good portrait mode. */
#include "air_port.h"
#include "media_profile.h"
#include "xt_input.h"
#include "hm_touch.h"
#include "gesture.h"
#include "port/tirtc_port.h"
#include "lvgl.h"
#include <string.h>

enum { W=320,H=240, PW=320, PH=480, STRIPE=24 };
static uint16_t rows[PW], cols[PH], out[PW*32] __attribute__((aligned(4)));
static lv_color_t draw[W*STRIPE] __attribute__((aligned(4)));
static lv_disp_draw_buf_t db;
static lv_disp_drv_t dd;
static lv_indev_drv_t id;
static uint16_t tw,th;
static unsigned touch_count,io_errors,transfers,pages,draw_errors,max_transfer;
static uint32_t prev_ms,last_good;
static int16_t tx,ty;
static bool pressed,lit=true,quarantine;
static bool square_active;
static volatile bool light=true;
extern void *xQueueCreateMutex(uint8_t);
extern int xQueueGenericReceive(void *,void *,uint32_t,int);
extern int xQueueGenericSend(void *,const void *,uint32_t,int);
static void *guard;
void tirtc_ui_platform_lock(void){ if(guard)xQueueGenericReceive(guard,NULL,0xffffffffu,0); }
void tirtc_ui_platform_unlock(void){ if(guard)xQueueGenericSend(guard,NULL,0,0); }
void tirtc_port_set_brightness(uint8_t pct){ light=(pct>0); }
static inline unsigned ceil_scale(unsigned x, unsigned n,unsigned d){return (x*n+d-1)/d;}
/* Full and partial refreshes have identical rounding at all four edges.
 * Write in wire order so no second reversal or old side bands remain. */
static int paint(int left,int top,int w,int h,const uint16_t *p){
    if(!p||w<1||h<1||left<0||top<0||left+w>W||top+h>H)return -1;
    if(square_active ? left<214 : left<267 && left+w>53 && top<210 && top+h>30)air_video_damage();
    int x0=ceil_scale(top,PW,H),x1=ceil_scale(top+h,PW,H);
    int y0=ceil_scale(left,PH,W),y1=ceil_scale(left+w,PH,W);
    const int width=x1-x0;
#if AIR_ROTATE_180
    x0=PW-x1;
#else
    int end=PH-y0;y0=PH-y1;y1=end;
#endif
    int n=(int)(sizeof(out)/sizeof(out[0]))/width;
    uint32_t start=xt->now_ms();
    for(int a=y0;a<y1;a+=n){
        int stop=(a+n<y1)?a+n:y1;
        uint16_t *dst=out;
        for(int y=a;y<stop;y++){
            const uint16_t *s=p+cols[AIR_ROTATE_180?PH-1-y:y]-left;
            for(int x=x0;x<x0+width;x++)
                *dst++=s[(rows[AIR_ROTATE_180?PW-1-x:x]-top)*w];
        }
        int rc=xt->display_rgb565(x0,a,width,stop-a,out);
        if(rc){draw_errors++;return rc;}
    }
    uint32_t dt=xt->now_ms()-start;
    if(dt>max_transfer)max_transfer=dt;
    transfers++;
    return 0;
}
static void flush(lv_disp_drv_t *d,const lv_area_t *a,lv_color_t *data){
    bool ok=paint(a->x1,a->y1,lv_area_get_width(a),lv_area_get_height(a),(const uint16_t *)data)==0;
    bool last=lv_disp_flush_is_last(d);
    if(last)pages++;
    tirtc_ui_video_flush_done(ok,last);
    lv_disp_flush_ready(d);
}
static void grid(lv_disp_drv_t *d,lv_area_t *a){
    (void)d;
    /* Groups of 3 logical rows produce 4 physical pixels for 32-bit DMA. */
    a->y1=(a->y1/3)*3; a->y2=((a->y2/3)+1)*3-1;
}
/* The driver splits each centred window into DMA-safe stripes.
 * Only the GUI task submits the completed native-order buffer. */
void air_frame_shown(void){air_call_screen_update(xt->now_ms());}
unsigned air_wx_view_side(void){ return AIR_WX_VIEW_SIDE; }
bool air_video_window(const uint16_t *p,unsigned w,unsigned h){
    const bool square=w==h;
    if(!p||((uintptr_t)p&3u))return false;
    if(square){
        if(w!=240u&&w!=256u&&w!=288u&&w!=320u)return false;
    }else if(w!=320u||h!=240u)return false;
    const unsigned left=square?(320u-w)/2u:(PH-w)/2u;
    uint32_t begin=xt->now_ms();
    if(xt->display_rgb565((PW-h)/2u,AIR_ROTATE_180?left:PH-w-left,h,w,p)){
        draw_errors++;return false;
    }
    square_active=square;
    uint32_t end=xt->now_ms();
    if(end-begin>max_transfer)max_transfer=end-begin;
    air_video_drawn(begin,end);
    transfers++;return true;
}
bool tirtc_port_present_call_video(const uint16_t *p,bool square){
    return !square && air_video_window(p,W,H);
}
/* GUI only. LVGL may report PRESSING between consecutive GT911 samples. */
static bool point_sampled;
bool air_touch_sample_valid(void){return point_sampled;}
static void read_input(lv_indev_drv_t *d,lv_indev_data_t *data){
    point_sampled=false;
    (void)d;
    uint16_t x=0,y=0;
    int rc=(tw&&th)?xt_input_read(&x,&y):-1;
    uint32_t now=xt->now_ms();
    if(quarantine){
        /* A stale held contact must not re-arm a key or PTT by itself. */
        if(rc==0)quarantine=false;
    }else if(rc==1&&x<tw&&y<th){
        unsigned a=(unsigned)x*PW/tw,b=(unsigned)y*PH/th;
        if(tw>th){
            a=(unsigned)y*PW/th;
            b=PH-1-(unsigned)x*PH/tw;
        }
#if AIR_ROTATE_180
        a=PW-1-a;b=PH-1-b;
#endif
        if(!pressed)touch_count++;
        point_sampled=true;
        tx=cols[b];ty=rows[a];
        air_pointer_sample(tx,ty,!pressed,true);
        pressed=true;
        last_good=now;
    }else if(rc==0){
        pressed=false;last_good=now;
    }else{
        /* An old held contact cannot cross a page or re-arm PTT. */
        if(rc!=-1)++io_errors;
        if(pressed&&now-last_good>260u){
            air_touch_cancel();
            pressed=false;quarantine=true;
        }
    }
    data->point.x=tx;data->point.y=ty;
    data->state=pressed?LV_INDEV_STATE_PRESSED:LV_INDEV_STATE_RELEASED;
}
unsigned air_input_count(void){return touch_count;}
int air_ui_open(void){
    int rc=xt->display_init();
    xt->report("panel.init",rc);
    xt->report("panel.rotate180",AIR_ROTATE_180);
    if(rc)return rc;
    for(unsigned x=0;x<PW;x++)rows[x]=x*H/PW;
    for(unsigned y=0;y<PH;y++)cols[y]=(PH-1-y)*W/PH;
    int tr=xt_input_init(&tw,&th);
    xt->report("touch.init",tr);xt->report("touch.w",tw);xt->report("touch.h",th);
    if(tr)tw=th=0;
    guard=xQueueCreateMutex(1);
    if(!guard)return -8;
    extern void air_unpack_background(void);
    air_unpack_background();
    lv_init();
    lv_disp_draw_buf_init(&db,draw,NULL,W*STRIPE);
    lv_disp_drv_init(&dd);
    dd.hor_res=W;dd.ver_res=H;dd.draw_buf=&db;dd.flush_cb=flush;dd.rounder_cb=grid;
    if(!lv_disp_drv_register(&dd))return -9;
    lv_indev_drv_init(&id);
    id.type=LV_INDEV_TYPE_POINTER;id.read_cb=read_input;
    if(!lv_indev_drv_register(&id))return -10;
    prev_ms=xt->now_ms();
    tirtc_ui_init();
    return 0;
}
void air_ui_step(void){
    uint32_t now=xt->now_ms();
    lv_tick_inc(now-prev_ms);prev_ms=now;
    tirtc_ui_process();
    lv_timer_handler();
    air_video_after_gui();
    bool requested=light;
    if(lit!=requested&&!xt->display_light(requested))lit=requested;
}
void air_ui_stats(void){
    if(air_reporting_video){
        if(draw_errors)xt->report("live.ui.err",draw_errors);
        return;
    }
    tirtc_ui_page_t page;
    xt_counters_t counters;
    lv_mem_monitor_t mem;
    lv_mem_monitor(&mem);
    xt->counters(&counters);
    xt->report("live.uptime",xt->now_ms());
    xt->report("live.ui.page",tirtc_ui_get_rendered_page(&page)?(int)page:-1);
    xt->report("live.ui.flush",transfers);
    xt->report("live.ui.refresh",pages);
    xt->report("live.ui.err",draw_errors);
    xt->report("live.ui.maxms",max_transfer);
    xt->report("live.ui.free",mem.free_size);
    xt->report("live.touch.count",touch_count);
    xt->report("live.touch.err",io_errors);
    xt->report("live.psram.free",counters.heap_psram_free);
    xt->report("live.sram.free",counters.heap_free);
    max_transfer=0;
}
