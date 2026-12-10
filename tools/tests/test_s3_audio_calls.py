"""S3 uplink-only WeChat video and audio-only device calls through runtime, UI and SDK seams."""
import re
import unittest
from test_s3_product_regressions import ROOT, function, run_c
from test_camera_rotation_report import FAKES, requests, runtime_config, selected_defines
from test_s3_voip_audio import COMMON

BASE = ROOT / 'platforms/esp-idf/components'
PROJECT = ROOT / 'firmware/esp-idf/esp32s3/m5stack-cores3-lite/components'


def defines(component, board):
    if board != "m5stack":
        return ""
    cmake = (PROJECT / component / 'CMakeLists.txt').read_text()
    return ''.join(f'#define {k} {v}\n' for k, v in re.findall(
        r'(XIAOTAI_BOARD_\w+)=("[^"\n]+"|\d+)', cmake))


class CoreS3Calls(unittest.TestCase):
    board = "m5stack"
    def test_advertisement_preserves_h5_and_enables_only_voip_video_uplink(self):
        profiles = requests(self.board)['/v1/device/profile']['profiles']
        self.assertNotIn('no_video', profiles['voip'])
        self.assertEqual(profiles['voip']['up_video_mt'], 'mjpeg')
        self.assertEqual(profiles['voip'].get('down_video_mt'), 'none')
        self.assertEqual(profiles['voip']['up_audio_mt'], 'alaw')
        self.assertEqual(profiles['voip']['audio_rate'], 8000)
        self.assertEqual(profiles['voip']['down_audio_mt'], 'alaw')
        self.assertEqual(profiles['stream']['up_video_mt'], ['mjpeg'])
        if self.board == 'm5stack':
            self.assertEqual(profiles['stream']['camera_rotation'], 180)
        self.assertNotIn('no_video', profiles['stream'])
        self.assertNotIn('down_video_mt', profiles['stream'])
        self.assertEqual({name: value for name, value in profiles['call'].items()
                          if name.endswith('_mt')},
                         {'up_audio_mt': ['alaw'], 'down_audio_mt': ['alaw']})
        self.assertNotIn('no_video', profiles['call'])

    def test_runtime_selects_video_only_for_wechat(self):
        source = (BASE / 'starter_runtime/src/starter_runtime.c').read_text()
        fakes = FAKES.replace('static void starter_media_set_call_video(bool v){}',
            'static bool media_video; static void starter_media_set_call_video(bool v){media_video=v;}')
        fakes = fakes.replace('printf("%s\\t%s\\n",url,body);', r'''
            if(service==PLATFORM_SERVICE_VOIP) {
                assert(strstr(body, media_video ? "\"wx_room_type\":\"video\"" :
                                                "\"wx_room_type\":\"voice\""));
            }''')
        run_c(selected_defines(self.board) + runtime_config(source) + fakes + '\n'.join(
            function(source, n) for n in ('call_video_for_request', 'dial_contact', 'accept_call')) + r'''
int main(void){
    (void)s_voip_profile_retry_at_ms;(void)s_voip_profile_inflight;(void)s_call_camera_enabled;
    const char *requests[]={NULL,"","video","voice","audio"};
    for(unsigned i=0;i<5;i++) {
        assert(call_video_for_request(requests[i],true) == (i < 3));
        assert(!call_video_for_request(requests[i],false));
    }
    s_call_wechat=true;
    dial_contact(0,true);assert(s_call_video && media_video);
    dial_contact(0,false);assert(!s_call_video && !media_video);
    s_call_video=true;media_video=false;accept_call();
    assert(s_call_video && media_video);
    s_call_video=false;media_video=true;accept_call();
    assert(!s_call_video && !media_video);
    s_call_wechat=false;dial_contact(0,true);assert(!s_call_video && !media_video);
    s_call_video=true;media_video=true;accept_call();
    assert(!s_call_video && !media_video);
}
''')

    def test_media_policy_opens_camera_only_for_h5_or_wechat_video(self):
        source = (BASE / 'starter_media_s3/starter_media.c').read_text()
        run_c(defines('starter_media', self.board) + r'''
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#define STARTER_TIRTC_H5 1
#define STARTER_TIRTC_AI 2
#define STARTER_TIRTC_VOIP 3
#define STARTER_TIRTC_CALL 4
#define STARTER_TIRTC_ROOM 5
typedef int starter_tirtc_mode_t;
static atomic_bool s_call_video;
static bool starter_media_camera_available(void){return true;}
''' + function(source,'starter_media_set_call_video') + function(source,'video_enabled_for_mode') + r'''
int main(void){
    for(int video=0;video<=1;video++) {
        starter_media_set_call_video(video);
        assert(video_enabled_for_mode(STARTER_TIRTC_H5));
        assert(video_enabled_for_mode(STARTER_TIRTC_VOIP) == (video != 0));
        for(int mode=2;mode<=5;mode++)
            if(mode!=STARTER_TIRTC_VOIP) assert(!video_enabled_for_mode(mode));
    }
}
''')

    def test_sdk_sends_wechat_jpeg_on_stream_one_and_keeps_device_calls_audio_only(self):
        source = (BASE / 'starter_tirtc/src/starter_tirtc.c').read_text()
        constants='\n'.join(re.findall(r'^#define (?:H5_VIDEO_STREAM|VOIP_VIDEO_STREAM) .*$',source,re.M))
        run_c(defines('starter_tirtc', self.board) + COMMON + r'''
#define TIRTC_E_BUSY -9
#define TIRTC_VIDEO_JPEG 8
#define TIRTC_FRAME_FLAG_KEY_FRAME 1
static atomic_bool s_video_subscribed;
static atomic_uint s_send_buffer_limit=262144;
static bool connected=true;
static unsigned sends;
static bool starter_tirtc_connected(void){return connected;}
static size_t used;
static size_t TiRtcGetSendBufferUsed(void*c){return used;}
static int TiRtcSendVideoStream(void*c,TIRTCFRAMEINFO*f,const void*d){
 assert(f->stream_id == (current_mode==STARTER_TIRTC_VOIP ? 1 : 11));
 assert(f->media==TIRTC_VIDEO_JPEG && f->flags==TIRTC_FRAME_FLAG_KEY_FRAME);
 sends++;return 0;
}
''' + constants + '\n' + '\n'.join(function(source,n) for n in
            ('video_stream_for_mode','starter_tirtc_video_ready','starter_tirtc_send_mjpeg')) + r'''
int main(void){
 current_mode=STARTER_TIRTC_VOIP;s_video_subscribed=false;
 connected=false;assert(!starter_tirtc_video_ready());
 assert(starter_tirtc_send_mjpeg(42,"jpeg",100)<0 && sends==0);
 connected=true;assert(starter_tirtc_video_ready());
 assert(starter_tirtc_send_mjpeg(42,"jpeg",100)==0 && sends==1);
 used=229376;assert(starter_tirtc_send_mjpeg(42,"jpeg",100)==TIRTC_E_BUSY && sends==1);
 s_video_subscribed=true;
 current_mode=STARTER_TIRTC_CALL;
 assert(!starter_tirtc_video_ready());
 assert(starter_tirtc_send_mjpeg(42,"jpeg",100)<0 && sends==1);
 current_mode=STARTER_TIRTC_H5;
 assert(starter_tirtc_video_ready());
 assert(starter_tirtc_send_mjpeg(42,"jpeg",100)==0 && sends==2);
}
''')

    def test_contact_ui_offers_video_only_for_wechat_with_camera_admission(self):
        source=(BASE / 'starter_product/src/starter_product.c').read_text()
        run_c(defines('starter_product', self.board) + r'''
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define CONFIG_IDF_TARGET_ESP32P4 0
#define STARTER_CONTACT_WECHAT 1
#define LV_TEXT_ALIGN_CENTER 0
#define ACTION_CONTACTS_BACK 1
#define ACTION_VOICE_CALL 2
#define ACTION_VIDEO_CALL 3
typedef int lv_obj_t;
typedef struct {int source;char name[32],id[65],wx_app_id[65],wx_model_id[65];} starter_product_contact_t;
typedef struct {unsigned contact_count;starter_product_contact_t contacts[1];} starter_runtime_product_snapshot_t;
static starter_runtime_product_snapshot_t snapshot={.contact_count=1};
static unsigned voice,video;
static bool camera_available = true, s_contact_video_visible;
static bool starter_media_camera_available(void){return camera_available;}
static starter_product_contact_t s_selected_target;
static starter_runtime_product_snapshot_t starter_runtime_product_snapshot(void){return snapshot;}
static void make_header_back_button(lv_obj_t*s,int a){}
static void render_header(lv_obj_t*s,const char*t){}
static int lv_color_hex(unsigned c){return c;}
static lv_obj_t *make_label(lv_obj_t*s,const char*t,int x,int y,int w,int c){return s;}
static void lv_obj_set_style_text_align(lv_obj_t*s,int a,int b){}
static void make_button(lv_obj_t*s,const char*t,int x,int y,int w,int h,int a){
 assert(x>=0 && x+w<=320 && y+h<=240);
 if(a==ACTION_VIDEO_CALL) video++;
 else {assert(a==ACTION_VOICE_CALL);voice++;}
}
''' + function(source,'contact_video_available') + function(source,'render_contact_detail') + r'''
int main(void){
 s_selected_target.source=STARTER_CONTACT_WECHAT;snapshot.contacts[0]=s_selected_target;render_contact_detail(NULL);
 assert(voice==1 && video==1);
 camera_available=false;render_contact_detail(NULL);assert(voice==2 && video==1);
 camera_available=true;
 s_selected_target.source=0;snapshot.contacts[0]=s_selected_target;render_contact_detail(NULL);assert(voice==3 && video==1);
 snapshot.contact_count=0;render_contact_detail(NULL);assert(voice==3 && video==1); /* Removed target is visibly unavailable and cannot be dialled. */
}
''')


class LckfbCalls(CoreS3Calls):
    board = 'lckfb'


if __name__ == '__main__':
    unittest.main()
