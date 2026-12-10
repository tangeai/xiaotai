"""Replay the ESP32-S3 deferred camera startup and change-only OLED page output."""

import unittest

from test_s3_product_regressions import ROOT, function, run_c

COMPONENTS = ROOT / "platforms/esp-idf/components"


class S3CameraAndOled(unittest.TestCase):
    def test_audio_boot_stages_camera_worker_without_start_or_acquire(self):
        source = (COMPONENTS / "starter_media_s3/starter_media.c").read_text()
        boot = function(source, "starter_media_init")
        self.assertIn("camera_task", boot)
        self.assertNotIn("camera_probe()", boot)
        self.assertNotIn("camera_stream_start()", boot)

    def test_camera_failure_replaces_inflight_profile_once(self):
        source = (COMPONENTS / "starter_runtime/src/starter_runtime.c").read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#define XIAOTAI_BOARD_CAMERA_CODEC "mjpeg"
static bool s_profile_requested_camera = true, camera = true;
static bool s_voip_profile_inflight = true, s_voip_profile_ready = true;
static int64_t s_voip_profile_retry_at_ms;
static bool starter_media_camera_available(void) { return camera; }
''' + function(source, "service_camera_profile_change") + r'''
int main(void) {
    service_camera_profile_change(10);
    assert(s_voip_profile_ready && s_voip_profile_retry_at_ms == 0);
    camera = false;
    service_camera_profile_change(20);
    assert(s_voip_profile_ready && s_voip_profile_retry_at_ms == 0);
    s_voip_profile_inflight = false;
    service_camera_profile_change(30);
    assert(!s_voip_profile_ready && s_voip_profile_retry_at_ms == 30);
    s_voip_profile_retry_at_ms = 9000; /* normal transport backoff */
    service_camera_profile_change(40);
    assert(s_voip_profile_retry_at_ms == 9000);
}
''')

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
    const char *lines[]={"xiaotai.chat","Code: 001234","vol 7/10","mic muted"};
    assert(starter_oled_text_update(&view,lines,write_page,NULL)==0 && writes==4);
    assert(pages[0][0] && pages[1][0] && pages[2][0] && pages[3][0]);
    assert(pages[0][7*6+2] == 0x60 && pages[1][4*6+2] == 0x36);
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
