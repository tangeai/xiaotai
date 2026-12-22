"""Exercise real A-law ingress and DAC pacing against a deterministic device clock."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c

R = ROOT / 'platforms/byle/runtime/src'


class ByleVoiceCall(unittest.TestCase):
    def test_playout(self):
        source = (R / 'xiaotai_audio.c').read_text()
        take = function(source, 'ring_take')
        body = r"""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include "xiaotai_media_policy.h"
#define AUDIO_ALAW_FRAME_BYTES 160U
#define AUDIO_MAX_FRAME_SAMPLES 320U
#define AUDIO_RING_BYTES 1280U
#define AUDIO_RING_FRAMES 8U
#define XIAOTAI_AUDIO_BLACKBOX 0
#define XIAOTAI_AUDIO_CODEC_ALAW_8K 0
#define BK_OK 0
#define BK_ERR_PARAM -1
#define BK_ERR_NOT_INIT -2
#define BK_ERR_BUSY -3
#define BK_LOGW(...) ((void)0)
#define xbb_take(...) ((void)0)
#define xbb_rx_done(...) ((void)0)
#define byle_transport_rx() ((void)0)
#define rtos_trylock_mutex(m) (locked ? -1 : 0)
#define rtos_lock_mutex_timeout(m,n) (locked ? -1 : 0)
#define rtos_unlock_mutex(m) ((void)0)
#define xiaotai_audio_drop_report_due(x,y) ((x)>0)
static int locked,s_codec,s_running=1,s_play_run=1,s_ring_mutex_ready=1;
static uint8_t s_alaw_ring[1280],in[320],out[160];
static uint32_t s_alaw_arrival_ms[8],now,s_dropped_bytes,s_alaw_received_packets;
static size_t s_ring_count,s_ring_head,s_alaw_queue_peak_bytes;
static atomic_uint s_last_downlink_ms,s_playback_tail_ms,s_admission_busy;
static uint32_t rtos_get_time(void){return now;}
static int16_t alaw2linear(uint8_t a){return a?32767:-32768;}
#include "xiaotai_wechat_pcm.inc"
"""
        body += function(source, 'xiaotai_audio_play_alaw_timestamped') + '\n' + take
        body += r"""
static size_t pop(wechat_playback_t *wx){return ring_take(out,160,wx ? &wx->clock : NULL);}
static void push(unsigned size){
    assert(xiaotai_audio_play_alaw_timestamped(in,size,now)==(int)size);
}
static void reset(void){
    s_ring_head=s_ring_count=s_dropped_bytes=s_alaw_queue_peak_bytes=0;
    atomic_store(&s_playback_tail_ms,now);
}
static void replay(unsigned cycle_us, unsigned packet, unsigned burst){
    /* Model 800 samples of FIFO, 10 ms wakeups, partial writes and
     * a 31 or 87 ms late arrival every 127 groups. No board timing claims. */
    reset();
    wechat_playback_t wx={0};
    unsigned seq=0, fifo=0, pending=0, gaps=0, played=0, frames=0;
    unsigned high=0, max_age=0;
    int16_t pcm[329];
    for(now=0;now<246000;now+=10){
        if(fifo<160 && frames>20) ++gaps;
        fifo=fifo<160?0:fifo-160;
        while((uint64_t)seq*cycle_us+(seq%127==80?burst:0)<=now*1000){
            push(packet);seq++;
        }
        for(;;){
            if(!pending){
                unsigned at=s_alaw_arrival_ms[s_ring_head/160];
                if(!pop(&wx)){
                    pending=wechat_conceal(&wx,out,pcm);
                    if(!pending)break;
                    assert(pending==160 && pcm[159]==0);
                    played+=pending;
                    continue;
                }
                if(now-at>max_age)max_age=now-at;
                pcm[328]=123;
                pending=wechat_decode_16k(&wx,out,pcm);
                assert(pending>=312 && pending<=328 && pcm[328]==123);
                assert(pcm[pending-1]==alaw2linear(out[159]));
                played+=pending;frames++;
            }
            unsigned n=pending<800-fifo?pending:800-fifo;
            pending-=n;fifo+=n;
            atomic_store(&s_playback_tail_ms,now+fifo/16);
            if(pending)break;
        }
        if(s_ring_count>high)high=s_ring_count;
    }
    printf("cycle_us=%u packet=%u frames=%u gaps=%u drop=%u high=%u age=%u ppm=%d\n",
        cycle_us,packet,frames,gaps,s_dropped_bytes,high,max_age,
        (int)((((int64_t)played-320*frames)*1000000)/(320*frames)));
    fflush(stdout);
    assert(!s_dropped_bytes && gaps<(burst==87000?8U:1U) && max_age<140 && high<1280);
    unsigned consumed=played-pending-fifo;
    assert(consumed>245800*16 && consumed<=246000*16);
}
int main(void){
    wechat_playback_t wx={0};
    memset(in,1,sizeof(in));
    now=UINT32_MAX-30;reset();push(320);
    assert(!pop(&wx));now+=40;push(320);
    assert(pop(&wx)==160);
    int16_t pcm[328];
    unsigned n=wechat_decode_16k(&wx,out,pcm);
    assert(n==320 && pcm[0]>0 && pcm[0]<2000 && pcm[31]==32767);
    atomic_store(&s_playback_tail_ms,now+20);
    for(int i=0;i<3;i++)assert(pop(&wx)==160);
    now+=100;assert(!pop(&wx));push(160);assert(!pop(&wx));
    now+=60;assert(pop(&wx)==160);
    assert(!wechat_conceal(&wx,out,pcm));
    atomic_store(&s_playback_tail_ms,now+10);
    assert(!pop(&wx) && wx.clock.boost_ms==20);
    assert(wechat_conceal(&wx,out,pcm)==160 && pcm[159]==0);
    assert(!pop(&wx) && !wechat_conceal(&wx,out,pcm));
    push(320);assert(pop(&wx)==160 && wx.clock.ramp);
    assert(pop(&wx)==160 && !wx.clock.ramp);
    assert(!pop(&wx) && wx.clock.boost_ms==40);
    assert(wechat_conceal(&wx,out,pcm)==160);
    now+=45000;assert(!pop(&wx) && wx.clock.boost_ms==20);
    now+=45000;assert(!pop(&wx) && !wx.clock.boost_ms);
    /* Other A-law calls continue to drain immediately. */
    reset();push(160);assert(pop(NULL)==160);
    locked=1;assert(!pop(NULL));locked=0;
    push(320);now+=161;assert(!pop(&wx) && s_dropped_bytes==320);
    reset();for(unsigned i=0;i<5;i++)push(320);
    assert(s_dropped_bytes==320 && pop(&wx)==160);
    /* All allowed ratios must end on the actual last input sample.
     * Stress both signs of the 16-bit full-scale difference. */
    for(unsigned i=0;i<160;i++)out[i]=i&1U;
    for(int delta=-8;delta<=8;delta++){
        wx.clock.ramp=false;wx.clock.age_q4=16*(40-3*delta);
        wx.last=32767;
        unsigned count=wechat_decode_16k(&wx,out,pcm);
        assert(count==(unsigned)(320+delta));
        assert(pcm[count-1]==32767 && wx.last==32767);
        for(unsigned i=1;i<=count;i++){
            unsigned k=(i*160-1)/count;
            int32_t a=k%2 ? -32768 : 32767;
            int32_t b=k%2 ? 32767 : -32768;
            int32_t ref=a+(b-a)*(int32_t)(i*160-k*count)/(int32_t)count;
            assert(pcm[i-1]-ref<680 && ref-pcm[i-1]<680);
        }
    }
    replay(40400,320,31000);replay(40000,320,31000);
    replay(39600,320,31000);replay(20000,160,31000);
    replay(40400,320,87000);
    return 0;
}
"""
        run_c(body, include_dirs=[R, ROOT / 'platforms/common/include'])


if __name__ == '__main__':
    unittest.main()
