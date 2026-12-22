"""Run the real JL701N ingress functions with a bounded queue and synthetic clock."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c


class Ingress(unittest.TestCase):
    def test_shared_queue_policy_and_release_owner(self):
        source = (ROOT/'platforms/byle/runtime/src/xiaotai_audio.c').read_text()
        adapter = '\n'.join(function(source, name) for name in (
            'xiaotai_audio_play_alaw_timestamped', 'ring_take', 'xiaotai_audio_play_opus',
            'opus_ring_take', 'xiaotai_audio_playback_boundary', 'mix_call_ringtone', 'write_opus_pause'))
        adapter = function((ROOT/'platforms/byle/runtime/src/xiaotai_audio_policy.c').read_text(),
                           'xiaotai_audio_playback_tail_after_write') + '\n' + adapter
        run_c(r"""
#include <assert.h>
#include <string.h>
#include <stdatomic.h>
#include "xiaotai_media_policy.h"
#include "xiaotai_live_playout.h"
#include "xiaotai_byle_playout.h"
#include "xiaotai_audio_pause.h"
#define echo142_boundary(...) ((void)0)
static xiaotai_audio_buffer_t s_ai_buffer;
static atomic_bool s_playback_in_progress,s_speaker_muted;
static atomic_uint s_volume=7;
static bool s_ai_buffer_ended,s_round_boundary;
static uint8_t s_opus_stream[2];
static uint32_t s_opus_ts[2];
static bool s_opus_boundary[2];
static int silence, cancel_at, fail_at, ring_test;
typedef unsigned xiaotai_call_ring_t;
#define XIAOTAI_CALL_RING_NONE 0
static atomic_uint s_call_ring_kind, s_call_ring_started_ms;
static const int16_t *call_ringtone_pcm(unsigned kind,size_t *len){
    static const int16_t ring[2000]={4000};
    *len=2000;return ring;
}
#define BK_OK 0
#define BK_ERR_BUSY -1
#define BK_ERR_PARAM -2
#define BK_ERR_NOT_INIT -3
#define XIAOTAI_AUDIO_CODEC_ALAW_8K 1
#define XIAOTAI_AUDIO_CODEC_OPUS_16K 2
#define AUDIO_ALAW_FRAME_BYTES 160
#define AUDIO_RING_FRAMES 2
#define AUDIO_RING_BYTES (AUDIO_RING_FRAMES * AUDIO_ALAW_FRAME_BYTES)
#define OPUS_PACKET_SLOTS 2
#define OPUS_MAX_PACKET_BYTES 512
#define OPUS_MAX_DECODE_SAMPLES 960
#define OPUS_SAMPLE_RATE_HZ 16000
#define BK_LOGW(...) ((void)0)
#define xbb_rx_done(...) ((void)0)
#define xbb_take(...) ((void)0)
#define echo142_offer(...) ((void)0)
#define audio_diag_first_packet(...) ((void)0)
#define xiaotai_audio_drop_report_due(a,b) ((void)(a), false)
typedef int opus_int32;
static int s_codec=1,s_running=1,s_play_run=1,s_ring_mutex_ready=1,s_ring_mutex;
static unsigned owner,now,s_dropped_bytes,s_alaw_received_packets,s_alaw_queue_peak_bytes;
static unsigned s_alaw_arrival_ms[2],s_opus_lengths[2],s_opus_samples[2],s_opus_rx_ms[2];
static unsigned s_opus_count,s_opus_head,s_opus_queued_samples,s_opus_queue_peak;
static atomic_uint s_playback_tail_ms,s_admission_busy,s_last_downlink_ms,s_last_opus_rx_ms,s_opus_received_frames;
static uint8_t s_opus_ring[1024],s_alaw_ring[320];
static size_t s_ring_head,s_ring_count;
static unsigned rtos_get_time(void){return now;}
static int rtos_trylock_mutex(int *p){if(*p)return -1;*p=1;return 0;}
static int rtos_lock_mutex_timeout(int *p,unsigned n){assert(n==1);return rtos_trylock_mutex(p);}
static void rtos_lock_mutex(int *p){assert(!*p);*p=1;}
static int playback_write_frame(const int16_t *pcm,size_t n,bool media,uint32_t *frac,
                                size_t *written,unsigned *partial,unsigned *zero){
    assert(!media && n<=320);
    for(size_t i=0;i<n;++i)assert(pcm[i]==(ring_test && silence==320 && i<2 ? 2000 : 0));
    if(ring_test){
        s_call_ring_kind=silence==0;
        s_call_ring_started_ms=now;
    }
    silence+=n;
    if(silence==cancel_at)s_play_run=0;
    if(silence==fail_at)return BK_ERR_BUSY;
    *written=n*2;
    return BK_OK;
}
static void rtos_unlock_mutex(int *p){assert(*p);*p=0;}
static int opus_packet_get_nb_samples(const uint8_t *p,int n,int hz){return 320;}
static void byle_transport_rx(void){++owner;}
""" + adapter + r"""
int main(void){
    uint8_t frame[160]={1},out[160];
    int16_t pcm[320];
    assert(xiaotai_audio_play_alaw_timestamped(frame,160,0)==160);
    frame[0]=2;
    assert(xiaotai_audio_play_alaw_timestamped(frame,160,20)==160);
    frame[0]=3;
    assert(xiaotai_audio_play_alaw_timestamped(frame,160,40)==160);
    assert(s_dropped_bytes==160 && ring_take(out,160,NULL)==160 && out[0]==2);
    now+=XIAOTAI_LIVE_RX_MS+1;
    assert(!ring_take(out,160,NULL) && s_dropped_bytes==320);
    assert(out[0]==2 && owner==3);
    s_codec=2;s_playback_tail_ms=now;
    assert(xiaotai_audio_play_opus(frame,160,0,1)==160);
    frame[0]=4;
    assert(xiaotai_audio_play_opus(frame,160,120,1)==160);
    frame[0]=5;
    assert(xiaotai_audio_play_opus(frame,160,140,1)==BK_ERR_BUSY);
    assert(s_opus_count==2 && s_opus_ring[0]==3 && s_opus_ring[512]==4);
    assert(s_opus_queued_samples==640 && owner==6);
    s_ring_mutex=1;
    assert(xiaotai_audio_play_opus(frame,160,160,1)==BK_ERR_BUSY);
    assert(s_ring_mutex && s_opus_count==2 && s_opus_ring[0]==3);
    s_ring_mutex=0;
    xiaotai_audio_pause_t pause={0};
    uint32_t gap;
    xiaotai_audio_playback_boundary(true);
    assert(opus_ring_take(out,sizeof out,&pause,&gap)==160 && gap==0);
    assert(opus_ring_take(out,sizeof out,&pause,&gap)==160 && gap==100);
    assert(!write_opus_pause(gap,pcm) && silence==1600);
    xiaotai_audio_playback_boundary(false);
    assert(xiaotai_audio_play_opus(frame,160,400,1)==160);
    assert(xiaotai_audio_play_opus(frame,160,620,2)==160);
    xiaotai_audio_playback_boundary(true);
    assert(opus_ring_take(out,sizeof out,&pause,&gap)==160 && gap==0);
    assert(opus_ring_take(out,sizeof out,&pause,&gap)==160 && gap==0);
    s_playback_tail_ms=now;
    now+=60;
    assert(xiaotai_audio_play_opus(frame,160,740,2)==160);
    assert(opus_ring_take(out,sizeof out,&pause,&gap)==160 && gap==40);
    silence=0;ring_test=1;
    assert(write_opus_pause(60,pcm)==BK_OK && silence==960);
    ring_test=0;
    silence=0;cancel_at=320;
    assert(write_opus_pause(120,pcm)!=BK_OK && silence==320);
    s_play_run=1;cancel_at=0;silence=0;fail_at=640;
    assert(write_opus_pause(120,pcm)==BK_ERR_BUSY && silence==640);
    s_speaker_muted=true;
    assert(write_opus_pause(120,pcm)==BK_OK && silence==640);
}
""", include_dirs=(ROOT/'platforms/common/include', ROOT/'platforms/byle/runtime/include'))
