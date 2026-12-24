"""Replay SDK queue saturation and generation-scoped bitrate suggestions."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c
from test_s3_voip_audio import COMMON
SOURCE=ROOT/'platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c'
class VideoCongestion(unittest.TestCase):
 def test_video_leaves_audio_capacity(self):
  s=SOURCE.read_text()
  run_c(COMMON+r'''
#define AI_AUDIO_STREAM 1
#define VOIP_AUDIO_STREAM 0
#define ROOM_AUDIO_STREAM 1
#define CALL_AUDIO_STREAM 10
#define TIRTC_E_BUSY -9
#define TIRTC_VIDEO_H264 9
#define TIRTC_FRAME_FLAG_KEY_FRAME 1
static atomic_uint s_send_buffer_limit=2097152;
static size_t used;static unsigned video_sends;
static size_t TiRtcGetSendBufferUsed(void *c){return used;}
static bool starter_tirtc_video_ready(void){return true;}
static unsigned video_stream_for_mode(int mode){return mode==3?1:11;}
static int TiRtcSendVideoStream(void*c,TIRTCFRAMEINFO*f,const void*d){video_sends++;used+=f->length;return 0;}
''' + function(s,'audio_stream_for_mode') + function(s,'starter_tirtc_send_h264') + function(s,'starter_tirtc_send_alaw') + r'''
int main(void){current_mode=3;expected=0;
 used=2097152-65536-100;assert(starter_tirtc_send_h264(20,"v",100,true)==0);
 assert(video_sends==1 && used==2097152-65536);
 assert(starter_tirtc_send_h264(20,"v",1,true)==TIRTC_E_BUSY && video_sends==1);
 assert(starter_tirtc_send_alaw(20,"a",160)==0);
 used=2097152;assert(starter_tirtc_send_h264(20,"v",100,false)==TIRTC_E_BUSY);
 used=100;assert(starter_tirtc_send_h264(20,"v",100,true)==0);
 s_send_buffer_limit=1024;used=800;assert(starter_tirtc_send_h264(20,"v",200,true)==TIRTC_E_BUSY);
}
''')
 def test_sdk_bitrate_is_a_bounded_generation_scoped_mailbox(self):
  s=SOURCE.read_text()
  self.assertIn('.on_update_bitrate = on_update_bitrate', s)
  run_c(COMMON+r'''
static int s_bitrate_lock;
#define taskENTER_CRITICAL(x) ((void)(x))
#define taskEXIT_CRITICAL(x) ((void)(x))
static uint32_t s_bitrate_generation, s_bitrate_target;
static unsigned video_stream_for_mode(int mode){return mode==3?1:11;}
''' + function(s,'on_update_bitrate') + function(s,'starter_tirtc_take_video_bitrate') + r'''
int main(void){uint32_t target=0;current_mode=3;
 on_update_bitrate((void*)2,1,900000);assert(!starter_tirtc_take_video_bitrate(7,&target));
 on_update_bitrate((void*)1,11,900000);assert(!starter_tirtc_take_video_bitrate(7,&target));
 on_update_bitrate((void*)1,1,900000);on_update_bitrate((void*)1,1,300000);
 assert(!starter_tirtc_take_video_bitrate(6,&target));
 assert(starter_tirtc_take_video_bitrate(7,&target)&&target==300000);
 assert(!starter_tirtc_take_video_bitrate(7,&target));
 on_update_bitrate((void*)1,1,500000);s_active_generation=8;
 assert(!starter_tirtc_take_video_bitrate(8,&target));
 on_update_bitrate((void*)1,1,0);assert(!starter_tirtc_take_video_bitrate(8,&target));
 current_mode=2;on_update_bitrate((void*)1,11,500000);assert(!starter_tirtc_take_video_bitrate(8,&target));
}
''')
 def test_bitrate_range_uses_current_video_stream(self):
  s=SOURCE.read_text()
  run_c(COMMON+r'''
static unsigned configurations;
static unsigned video_stream_for_mode(int mode){return mode==3?1:11;}
static int TiRtcConnSetVideoBitrateParams(void*c,unsigned stream,uint32_t a,uint32_t b,uint32_t d){
 assert(c==(void*)1&&stream==expected&&a==200000&&b==1500000&&d==1200000);configurations++;return -42;
}
'''+function(s,'starter_tirtc_set_video_bitrate_range')+r'''
int main(void){int modes[]={1,3,4};
 for(unsigned i=0;i<3;i++){current_mode=modes[i];expected=current_mode==3?1:11;
 assert(starter_tirtc_set_video_bitrate_range(200000,1500000,1200000)==-42);}
 assert(configurations==3);
 assert(starter_tirtc_set_video_bitrate_range(0,1500000,1200000)<0);
 assert(starter_tirtc_set_video_bitrate_range(200000,1000000,1200000)<0);
 current_mode=2;assert(starter_tirtc_set_video_bitrate_range(200000,1500000,1200000)<0);
 current_mode=3;s_connection=0;assert(starter_tirtc_set_video_bitrate_range(200000,1500000,1200000)<0);
 assert(configurations==3);}
''')
if __name__=='__main__':unittest.main()
