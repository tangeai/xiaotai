"""Replay BK AI uplink workers through DSP, codec and SDK boundaries."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c
import test_s3_opus_media as opus
COMMON = opus.COMMON

BK=ROOT/'platforms/beken/runtime/src'
RESAMPLER=ROOT/'platforms/common'
FIR=(RESAMPLER/'src/starter_audio_resampler.c').read_text()

class AiAlawRollout(unittest.TestCase):
    def test_bk_capture_preserves_aec_ns_agc_and_selects_ai_16k(self):
        source=(BK/'xiaotai_audio.c').read_text()
        run_c(FIR+r'''
#include <assert.h>
#include <stdatomic.h>
#define BK_OK 0
#define XIAOTAI_AUDIO_CODEC_ALAW_8K 0
#define XIAOTAI_AUDIO_CODEC_OPUS_16K 1
#define XIAOTAI_AUDIO_CODEC_ALAW_16K 2
#define AUDIO_MAX_FRAME_SAMPLES 320
#define AUDIO_ALAW_FRAME_BYTES 160
#define OPUS_MAX_PACKET_BYTES 512
#include "xiaotai_media_policy.h"
#define OPUS_FRAME_SAMPLES 320
#define UPLINK_LEVEL_LOG_INTERVAL_FRAMES 50
#define BK_LOGI(...) ((void)0)
typedef struct {int unused;} ai_uplink_timing_t;
static void ai_audio_uplink_timing(ai_uplink_timing_t *s, uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool e, bool f, bool g, int h){}
#define BK_LOGD(...) ((void)0)
#define BK_LOGW(...) ((void)0)
typedef void *beken_thread_arg_t;
typedef struct {unsigned input_peak,output_peak,limited_samples;} xiaotai_audio_agc_stats_t;
typedef int (*xiaotai_audio_uplink_fn)(const uint8_t*,size_t,uint32_t,void*);
static int s_codec=1,s_uplink_codec=2,s_uplink_ns,s_uplink_agc,s_capture_stopped;
static void *s_opus_encoder,*s_capture_thread,*s_uplink_context;
static size_t s_frame_samples=320;
static bool s_capture_run=true;
static unsigned s_uplink_ns_speech_frames,s_uplink_ns_noise_frames,s_uplink_ns_failures,s_uplink_agc_failures,
 s_uplink_level_frames,s_uplink_frames,s_uplink_rejected,stage,frames,encoded_samples;
static atomic_bool s_microphone_muted,s_uplink_enabled=true;
static atomic_uint s_uplink_epoch;
static bool late_ptt,late_mute_toggle,repeat_gate,stall_dsp;
static unsigned delay_ms;
void xiaotai_audio_set_uplink_enabled(bool enabled);
void xiaotai_audio_set_microphone_muted(bool muted);
static starter_audio_resampler_16k_to_8k_t s_uplink_resampler;
static int read_pcm(void *c,int16_t *pcm,size_t count,size_t *bytes){
 if(frames==3)s_capture_run=false;
 assert(count==s_frame_samples);frames++;stage=0;
 for(unsigned i=0;i<count;i++)pcm[i]=100;
 *bytes=count*2;return 0;
}
static struct {void *context;int (*read_pcm)(void *,int16_t *,size_t,size_t *);} adapter={0,read_pcm},*s_board_audio=&adapter;
static void aec_process_capture(int16_t *p,size_t n){
 if(late_ptt){xiaotai_audio_set_uplink_enabled(false);xiaotai_audio_set_uplink_enabled(true);}
 if(late_mute_toggle){xiaotai_audio_set_microphone_muted(true);xiaotai_audio_set_microphone_muted(false);}
 if(repeat_gate)xiaotai_audio_set_uplink_enabled(true);
 if(stall_dsp)delay_ms+=200;
assert(stage++==0 && n==s_frame_samples);for(unsigned i=0;i<n;i++)p[i]=200;}
static bool xiaotai_audio_ns_process(void *h,int16_t *p,size_t n,bool *speech){assert(stage++==1 && n==320 && p[0]==200);for(unsigned i=0;i<n;i++)p[i]=300;*speech=true;return true;}
static bool xiaotai_audio_agc_process(void *h,int16_t *p,size_t n,void *s){assert(stage++==(s_codec==1?2:1) && n==s_frame_samples && p[0]==(s_codec==1?300:200));for(unsigned i=0;i<n;i++)p[i]=400;return true;}
static int opus_encode(void *h,int16_t *p,unsigned n,uint8_t *o,size_t cap){assert(!"AI must not encode Opus");return -1;}
static uint8_t linear2alaw(int sample){assert(stage==(s_codec==1?3:2) && sample>=399 && sample<=401);encoded_samples++;return 0x42;}
static void rtos_delay_milliseconds(int ms){}
static unsigned rtos_get_time(void){return 1000+frames*20+delay_ms;}
static void rtos_set_semaphore(void *p){}
static void rtos_delete_thread(void *p){}
static int send(const uint8_t *data,size_t size,uint32_t ts,void *c){assert(size==(s_uplink_codec==2?320:160) && ts==1000+frames*20);for(unsigned i=0;i<size;i++)assert(data[i]==(s_microphone_muted?0xd5:0x42));return 0;}
static xiaotai_audio_uplink_fn s_uplink=send;
''' + function(source,'xiaotai_audio_set_uplink_enabled') + function(source,'xiaotai_audio_set_microphone_muted') + function(source,'capture_task')+r'''
static void replay(void){frames=0;s_capture_run=true;starter_audio_resampler_16k_to_8k_reset(&s_uplink_resampler);capture_task(NULL);}
int main(void){
 replay();assert(s_uplink_frames==4 && s_uplink_rejected==0 && encoded_samples==1280);
 s_microphone_muted=true;replay();assert(s_uplink_frames==4 && encoded_samples==1280);
 s_microphone_muted=false;s_codec=0;s_frame_samples=160;
 s_uplink_codec=0;replay();assert(s_uplink_frames==8 && encoded_samples==1920);
 s_uplink_enabled=false;replay();assert(s_uplink_frames==8 && encoded_samples==2560);
 s_uplink_enabled=true;s_codec=1;s_frame_samples=320;
 replay();assert(s_uplink_frames==12 && encoded_samples==3200);
 late_ptt=true;replay();late_ptt=false;assert(s_uplink_frames==12);
 late_mute_toggle=true;replay();late_mute_toggle=false;assert(s_uplink_frames==12);
 repeat_gate=true;replay();repeat_gate=false;assert(s_uplink_frames==16);
 stall_dsp=true;replay();assert(s_uplink_frames==16 && s_uplink_rejected==4);
}
''',include_dirs=[RESAMPLER/'include'])

    def test_bk_ai_prepare_and_wire_contract(self):
        source=(BK/'xiaotai_tirtc.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#define BK_OK 0
#define TIRTC_E_BUSY -1
#define TIRTC_E_INVALID_HANDLE -2
#define CONNECTION_STREAM 1
#define CONNECTION_AI 2
#define CONNECTION_VOIP 3
#define CONNECTION_ROOM 4
#define CONNECTION_CALL 5
#define AI_AUDIO_ID 1
#define ROOM_AUDIO_ID 1
#define VOIP_AUDIO_ID 0
#define STREAM_UP_AUDIO_ID 10
#define TIRTC_AUDIO_OPUS 9
#define TIRTC_AUDIO_ALAW 8
#define TIRTC_AUDIOSAMPLE_8K16B1C 80
#define TIRTC_AUDIOSAMPLE_16K16B1C 160
#define XIAOTAI_AUDIO_CODEC_ALAW_8K 0
#define XIAOTAI_AUDIO_CODEC_OPUS_16K 1
#define XIAOTAI_AUDIO_CODEC_ALAW_16K 2
typedef void *tirtc_conn_t;
typedef int connection_mode_t;
typedef struct {unsigned stream_id,media,flags,ts,length;} TIRTCFRAMEINFO;
static atomic_uintptr_t s_connection=1;
static atomic_int s_connection_mode=CONNECTION_AI;
static atomic_bool s_active_disconnect_queued,s_audio_subscribed=true;
static bool enabled=true;
static unsigned sends,starts,subscribes,stops;
static int start_error,subscribe_error;
static int TiRtcSendAudioStream(tirtc_conn_t c,const TIRTCFRAMEINFO *f,const void *data){
 assert(c==(void *)1 && data && f->length==(s_connection_mode==CONNECTION_AI?320:160) && f->ts==20);
 assert(f->media==TIRTC_AUDIO_ALAW && f->flags==(s_connection_mode==CONNECTION_AI?TIRTC_AUDIOSAMPLE_16K16B1C:TIRTC_AUDIOSAMPLE_8K16B1C));
 unsigned id=s_connection_mode==CONNECTION_AI || s_connection_mode==CONNECTION_ROOM ? 1 : (s_connection_mode==CONNECTION_VOIP?0:10);
 assert(f->stream_id==id);sends++;return 0;
}
static void xiaotai_audio_set_uplink_enabled(bool value){enabled=value;}
static int xiaotai_audio_start_duplex(int up,int down,void *fn,void *ctx){
 assert(up==2 && down==1 && fn && !enabled && !s_audio_subscribed);starts++;return start_error;
}
static int xiaotai_audio_start(int codec,void *fn,void *ctx){assert(!"AI must configure independent directions");return -1;}
static int TiRtcSubscribeAudio(tirtc_conn_t c,unsigned id){assert(c==(void*)1 && id==1);subscribes++;return subscribe_error;}
static int xiaotai_audio_stop(void){stops++;return 0;}
static int normalize_tirtc_result(int rc){return rc;}
'''+function(source,'send_encoded_audio')+function(source,'xiaotai_tirtc_ai_prepare_media')+r'''
int main(void){
 char data[320]={0};
 assert(send_encoded_audio((uint8_t *)data,320,20,NULL)==0);
 s_audio_subscribed=false;assert(send_encoded_audio((uint8_t *)data,320,20,NULL)==-1);
 s_audio_subscribed=true;s_active_disconnect_queued=true;assert(send_encoded_audio((uint8_t *)data,320,20,NULL)==-1);
 s_active_disconnect_queued=false;
 for(int mode=1;mode<=4;mode++){s_connection_mode=mode;assert(send_encoded_audio((uint8_t *)data,mode==CONNECTION_AI?320:160,20,NULL)==0);}
 s_connection_mode=CONNECTION_AI;
 assert(xiaotai_tirtc_ai_prepare_media()==0 && starts==1 && subscribes==1 && !enabled);
 start_error=-5;assert(xiaotai_tirtc_ai_prepare_media()==-5 && subscribes==1 && stops==1);
 start_error=0;subscribe_error=-6;assert(xiaotai_tirtc_ai_prepare_media()==-6 && stops==2);
 s_connection=0;assert(xiaotai_tirtc_ai_prepare_media()==-2 && starts==3);
}
''')

if __name__=='__main__':unittest.main()
