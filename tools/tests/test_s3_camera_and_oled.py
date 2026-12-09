"""Replay the ESP32-S3 boot camera probe and change-only OLED page output."""

import unittest

from test_s3_product_regressions import ROOT, function, run_c

COMPONENTS = ROOT / "platforms/esp-idf/components"


class S3CameraAndOled(unittest.TestCase):
    def test_boot_camera_requires_real_frame_and_powers_down_probe(self):
        source = (COMPONENTS / "starter_media_s3/starter_media.c").read_text()
        run_c(r'''
#include <assert.h>
#include "xiaotai_board_camera.h"
#define ESP_OK 0
#define ESP_ERR_INVALID_RESPONSE -5
typedef int esp_err_t;
static bool live, started, grabbed, released;
static int start_err, read_err;
static size_t frame_size;
static uint8_t pixels;
static int camera_start(void *context) {
    assert(!live);
    started=true;
    live=start_err==0;
    return start_err;
}
static int camera_acquire(void *context, xiaotai_board_camera_frame_t *frame) {
    assert(live);
    grabbed=true;
    if (read_err) return read_err;
    *frame=(xiaotai_board_camera_frame_t) {
        .token=&pixels,.data=&pixels,.size=frame_size,.width=320,.height=240,
        .format=XIAOTAI_CAMERA_FRAME_RGB565,
    };
    return 0;
}
static void release(void *context, xiaotai_board_camera_frame_t *frame) {
    assert(live && frame->token==&pixels);
    released=true;
}
static void szpi_board_camera_stop(void) {assert(live);live=false;}
static const xiaotai_board_camera_adapter_t adapter = {
    .start=camera_start, .acquire=camera_acquire, .release=release,
};
static const xiaotai_board_camera_adapter_t *s_camera_adapter=&adapter;
''' + function(source, "camera_frame_valid") + function(source, "camera_probe") + r'''
int main(void) {
    start_err=-6;
    assert(camera_probe()==-6 && started && !grabbed && !released && !live);
    start_err=0;read_err=-7;
    assert(camera_probe()==-7 && grabbed && !released && !live);
    read_err=0;frame_size=42;
    assert(camera_probe()==ESP_ERR_INVALID_RESPONSE && released && !live);
    frame_size=320*240*2;released=false;
    assert(camera_probe()==0 && released && !live);
}
''', [ROOT / "platforms/common/include"])

    def test_subscription_refuses_missing_camera_before_fanout(self):
        source = (COMPONENTS / "starter_tirtc/src/starter_tirtc.c").read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int starter_tirtc_mode_t;
typedef void *tirtc_conn_t;
enum { H5=1, VOIP=2 };
static int mode=H5, subscribed;
static bool camera, negotiated;
static bool (*s_video_admission)(starter_tirtc_mode_t mode);
static int starter_tirtc_mode(void) {return mode;}
static bool allowed(int current) {return camera && (current==H5 || negotiated);}
static int h5_fanout_on_subscribe_video(void *connection,uint8_t stream) {++subscribed;return 0;}
''' + function(source, "starter_tirtc_set_video_admission")
      + function(source, "video_admitted") + function(source, "s3_on_subscribe_video") + r'''
int main(void) {
    assert(s3_on_subscribe_video(NULL,11)==-1 && !subscribed);
    starter_tirtc_set_video_admission(allowed);
    assert(s3_on_subscribe_video(NULL,11)==-1 && !subscribed);
    camera=true;
    assert(s3_on_subscribe_video(NULL,11)==0 && subscribed==1);
    mode=VOIP;
    assert(s3_on_subscribe_video(NULL,1)==-1 && subscribed==1);
    negotiated=true;
    assert(s3_on_subscribe_video(NULL,1)==0 && subscribed==2);
    camera=false;
    assert(s3_on_subscribe_video(NULL,1)==-1 && subscribed==2);
}
''')

    def test_oled_draws_clipped_pixel_columns_and_sends_only_dirty_rows(self):
        component = COMPONENTS / "starter_product"
        run_c(r'''
#include <assert.h>
#include <string.h>
#include "starter_oled_text.h"
static uint8_t pages[4][128];
static unsigned writes, y_last;
static bool fail;
static int write_page(void *context,unsigned y,const uint8_t *data) {
    assert(y<=48 && y%16==0);
    assert(data[125]==0 && data[126]==0 && data[127]==0);
    if (fail) return -2;
    memcpy(pages[y/16],data,128);
    ++writes; y_last=y;
    return 0;
}
int main(void) {
    starter_oled_text_t view={0};
    const char *lines[]={"Wi-Fi online","listening","vol 7/10","mic muted"};
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==0 && writes==4);
    assert(pages[0][0] && pages[1][0] && pages[2][0] && pages[3][0]);
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==0 && writes==4);
    lines[1]="ANSWERING";
    fail=true;
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==-2 && writes==4);
    fail=false;
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==0 && writes==5 && y_last==16);
    lines[1]="AAAAAAAAAAAAAAAAAAAAA longer text";
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==0 && writes==6);
    assert(pages[1][120]==0x7e && pages[1][124]==0x7e);
    lines[1]="";
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==0 && writes==7);
    for (unsigned col=0;col<128;++col) assert(!pages[1][col]);
}
''', [component / "include"], sources=[component / "src/starter_oled_text.c"])


if __name__ == "__main__":
    unittest.main()
