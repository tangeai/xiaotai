"""Exercise the S3 camera loop for H5 and uplink-only WeChat video."""
import unittest
from test_s3_product_regressions import MEDIA, function, run_c

class S3H5Cadence(unittest.TestCase):
    def test_encoder_within_budget_reaches_eight_fps_without_starving_idle(self):
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <setjmp.h>
#define ESP_OK 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define pdMS_TO_TICKS(x) (x)
#define STARTER_TIRTC_H5 1
#define STARTER_TIRTC_VOIP 3
#define XIAOTAI_CAMERA_FRAME_RGB565 1
#define PIXFORMAT_RGB565 1
#define BOARD_CAMERA_FRAME_SIZE 0
#define CAMERA_FRAME_INTERVAL_MS 125U
#define VIDEO_BACKPRESSURE_BYTES 196608U
#define JPEG_BUFFER_BYTES 131072U
#define CAMERA_JPEG_QUALITY 80U
#define MEDIA_CPU_YIELD_MS 1U
typedef unsigned TickType_t;
typedef int esp_err_t;
typedef int starter_tirtc_mode_t;
typedef struct {unsigned width,height;} resolution_info_t;
static resolution_info_t resolution[] = {{320,240}};
typedef struct {const void *data;size_t size,width,height;int format;void *token;} xiaotai_board_camera_frame_t;
typedef struct {uint8_t *buf;size_t len,width,height;int format;} camera_fb_t;
typedef struct {uint8_t *buffer;size_t capacity,length;bool overflow;} starter_jpeg_collector_t;
static atomic_uint s_mode,s_generation,s_video_sent,s_jpeg_deadline_misses;
static atomic_bool s_video_refresh_requested, s_call_video;
static atomic_bool s_camera_available = true;
static bool starter_media_camera_available(void){return s_camera_available;}
static bool invalidate_during_encode, disable_during_encode, stopped;
static atomic_uint_fast32_t s_jpeg_max_encode_us;
static uint8_t s_jpeg_buffer[JPEG_BUFFER_BYTES];
static uint32_t now_ms,encoding_ms,acquired,released,sends,yields,last_timestamp;
static jmp_buf done;
static int64_t esp_timer_get_time(void){return (int64_t)now_ms*1000;}
static void vTaskDelay(unsigned ticks){assert(ticks>0);now_ms+=ticks;yields++;if(now_ms>5000)longjmp(done,1);}
static bool same_session(int m,uint32_t g){return m==s_mode && g==s_generation && !stopped;}
static bool subscribed = true, capture_live, start_fails, first_frame_timeout, bad_frame, bad_jpeg;
static unsigned starts, stops, valid_before_failure;
static bool starter_tirtc_video_ready(void){return subscribed;}
static bool camera_stream_start(void){
    assert(!capture_live);
    ++starts;
    return capture_live=!start_fails;
}
static void camera_stream_stop(void){assert(capture_live);++stops;capture_live=false;}
static size_t starter_tirtc_send_buffer_used(void){return 0;}
static bool xiaotai_board_camera_frame_is_valid(const xiaotai_board_camera_frame_t *f){return true;}
static int acquire(void *ctx,xiaotai_board_camera_frame_t *f){
    assert(capture_live);
    acquired++;
    if (first_frame_timeout) return -1;
    *f=(xiaotai_board_camera_frame_t){.data=s_jpeg_buffer,.size=153600,.width=320,.height=240,.format=1,.token=(void*)1};
    return bad_frame && acquired > valid_before_failure ? -1 : 0;
}
static void release(void *ctx,xiaotai_board_camera_frame_t *f){released++;}
static struct {void *context;int (*acquire)(void *,xiaotai_board_camera_frame_t *);
    void (*release)(void *,xiaotai_board_camera_frame_t *);} adapter={NULL,acquire,release},*s_camera_adapter=&adapter;
static void starter_jpeg_collect(void){}
static bool frame2jpg_cb(camera_fb_t *f,unsigned quality,void (*cb)(void),starter_jpeg_collector_t *jpg){
    assert(f->width==320 && f->height==240 && quality==80);
    now_ms+=encoding_ms;jpg->length=100;
    if(invalidate_during_encode){s_generation++;stopped=true;}
    if(disable_during_encode)s_call_video=false;
    return !bad_jpeg;
}
static void update_max_counter(atomic_uint_fast32_t *p,uint32_t v){if(v>*p)*p=v;}
static int starter_tirtc_send_mjpeg(uint32_t timestamp,const void *data,size_t size){
    if(sends){
        uint32_t expected=encoding_ms<125 ? 125 : encoding_ms+1;
        assert(timestamp-last_timestamp==expected && "H5 scheduling must not oversleep its 125ms frame budget");
    }
    last_timestamp=timestamp;sends++;
    if(sends==20)longjmp(done,1);
    return 0;
}
''' + function(MEDIA.read_text(),'starter_media_set_call_video') + function(MEDIA.read_text(),'video_enabled_for_mode') + function(MEDIA.read_text(),'camera_frame_valid') + function(MEDIA.read_text(),'camera_task') + r'''
int main(void){
    xiaotai_board_camera_frame_t frame = {.width=160,.height=120,.size=38400,.format=1};
    assert(!camera_frame_valid(&frame));
    resolution[0]=(resolution_info_t){160,120};
    assert(camera_frame_valid(&frame));
    frame.size--;
    assert(!camera_frame_valid(&frame));
    resolution[0]=(resolution_info_t){320,240};

    s_mode=1;s_generation=7;
    const unsigned durations[]={90,110,124,200};
    for(unsigned i=0;i<4;i++){
        s_mode=STARTER_TIRTC_H5;starter_media_set_call_video(true);
        capture_live=false;now_ms=0;acquired=released=sends=yields=0;encoding_ms=durations[i];
        s_jpeg_deadline_misses=0;
        if(!setjmp(done))camera_task(NULL);
        assert(acquired==20 && released==20 && yields>=20);
        assert(s_jpeg_deadline_misses==(encoding_ms>125 ? 20U : 0U));
    }
    // Only an active WeChat video call can capture and send call video.
    for(unsigned mode=2;mode<=5;mode++) for(unsigned video=0;video<=1;video++){
        unsigned frames=mode==STARTER_TIRTC_VOIP && video ? 20 : 0;
        s_mode=mode;starter_media_set_call_video(video);
        capture_live=false;now_ms=0;acquired=released=sends=0;encoding_ms=90;
        if(!setjmp(done))camera_task(NULL);
        assert(acquired==frames && released==frames && sends==frames);
    }
    s_mode=STARTER_TIRTC_VOIP;starter_media_set_call_video(true);
    capture_live=false;now_ms=0;acquired=released=sends=0;disable_during_encode=true;
    if(!setjmp(done))camera_task(NULL);
    assert(acquired==1 && released==1 && sends==0);
    disable_during_encode=false;
    // A hangup while H5 JPEG encodes cannot leak the old frame.
    s_mode=STARTER_TIRTC_H5;s_generation=7;stopped=false;
    capture_live=false;now_ms=0;acquired=released=sends=0;invalidate_during_encode=true;
    if(!setjmp(done))camera_task(NULL);
    assert(acquired==1 && released==1 && sends==0 && !capture_live);

    invalidate_during_encode=false;stopped=false;
    now_ms=0;sends=acquired=released=starts=stops=0;subscribed=false;
    if(!setjmp(done))camera_task(NULL);
    assert(!starts && !sends && !acquired);
    subscribed=true;now_ms=0;start_fails=true;
    if(!setjmp(done))camera_task(NULL);
    assert(starts==1 && !s_camera_available && !sends && !capture_live);

    start_fails=false;first_frame_timeout=true;now_ms=0;s_camera_available=true;
    if(!setjmp(done))camera_task(NULL);
    assert(acquired==1 && released==0 && !sends && !capture_live && !s_camera_available);

    first_frame_timeout=false;bad_frame=true;now_ms=0;s_camera_available=true;
    acquired=0;
    if(!setjmp(done))camera_task(NULL);
    assert(acquired==1 && released==1 && !sends && !capture_live && !s_camera_available);
    bad_frame=false;bad_jpeg=true;now_ms=0;s_camera_available=true;
    acquired=released=0;
    if(!setjmp(done))camera_task(NULL);
    assert(acquired==1 && released==1 && !sends && !capture_live && !s_camera_available);

    bad_frame=true;bad_jpeg=false;now_ms=0;s_camera_available=true;
    acquired=released=0;valid_before_failure=1;
    if(!setjmp(done))camera_task(NULL);
    assert(acquired==4 && released==4 && sends==1 && !capture_live && !s_camera_available);
}
''')

if __name__ == '__main__':
    unittest.main()
