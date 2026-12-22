"""BR28 network feedback and arbitration with verification TTS."""
import sys
import unittest
from test_s3_product_regressions import ROOT, run_c, function


RUNTIME = ROOT / "platforms/byle/runtime"


class NetworkFeedback(unittest.TestCase):
    def test_edges_and_recovery(self):
        run_c("""
#include <assert.h>
#include "xiaotai_net_prompt.h"
int main(void) {
    net204_state s = {0};
    assert(!net204_step(&s, 0, 0, 0, 0, 0));
    assert(!net204_step(&s, 7900, 0, 0, 0, 0));
    assert(net204_step(&s, 8000, 0, 0, 0, 1)==NET204_DOWN);
    net204_sent(&s,8000);
    assert(!net204_step(&s, 12000, 0, 0, 0, 0));
    assert(!net204_step(&s, 16000, 0, 0, 0, 1));
    assert(!net204_step(&s, 17000, 1, 0, 0, 0));
    assert(net204_step(&s, 19000, 1, 0, 0, 0)==NET204_SETUP);
    net204_sent(&s,19000);
    assert(!net204_step(&s, 31000, 1, 0, 0, 0));
    assert(!net204_step(&s, 32000, 0, 1, 0, 0));
    assert(net204_step(&s, 40000, 0, 1, 0, 1)==NET204_BUSY);
    assert(!net204_step(&s, 40200, 0, 1, 1, 0));
    assert(!net204_step(&s, 41000, 0, 0, 0, 0));
    assert(!net204_step(&s, 42000, 0, 1, 1, 0));
    assert(!net204_step(&s, 49000, 0, 1, 1, 0));
}
""", include_dirs=[RUNTIME / 'include'])

    def test_bounded_and_wrap(self):
        run_c("""
#include <assert.h>
#include "xiaotai_net_prompt.h"
int main(void) {
    net204_state s={0};
    assert(!net204_step(&s,UINT32_MAX-999,0,0,0,0));
    assert(net204_step(&s,11000,0,0,0,0)==NET204_DOWN);
    assert(!net204_step(&s,17000,0,0,0,0));
    assert(!net204_step(&s,25000,0,1,1,0));
    assert(!net204_step(&s,26000,0,0,1,0));
    assert(net204_step(&s,29000,0,0,1,0)==NET204_DOWN);
    assert(!net204_step(&s,29100,0,1,1,0));
}
""",include_dirs=[RUNTIME / 'include'])

    def test_binding_in_both_orders(self):
        audio = (RUNTIME / 'src/xiaotai_audio.c').read_text()
        platform = (RUNTIME / 'src/xiaotai_platform_client.c').read_text()
        run_c("""
#include <assert.h>
#include <stdbool.h>
#include <stdatomic.h>
#define XIAOTAI_204D1 1
#include "xiaotai_net_prompt.h"
typedef struct {atomic_uint state; unsigned generation;} binding_tts_job_t;
#define BIND_TTS_RUNNING 0
#define X202(e,g,v) ((void)0)
static unsigned ms, held, end, plays, cancel;
static binding_tts_job_t j;
static bool s_running;
static atomic_bool s_prompt_active, s_stream_active, s_stream_dac_open, s_speaker_muted;
static atomic_uint s_volume=7;
static unsigned s_binding_producer_refs;
static int audio_control_enter(bool wait){assert(!held && !wait); held++; return 1;}
static void audio_control_leave(void){assert(held); held--;}
static unsigned rtos_get_time(void){return ms;}
int xiaotai_board_tone_active(void){return ms < end;}
int xiaotai_board_net_prompt(unsigned k){
    assert(held && !s_binding_producer_refs && !s_stream_active && k==NET204_UP);
    plays++; end=ms+1200; return 0;
}
static void rtos_delay_milliseconds(unsigned delay){
    assert(!held); ms+=delay;
    assert(xiaotai_audio_net_prompt(NET204_UP)==1);
    if(cancel) j.state=2;
}
""" + function(audio,'xiaotai_audio_net_prompt') + function(platform,'wait_binding_tone') + """
int main(void){
    assert(!xiaotai_audio_net_prompt(NET204_UP));
    s_binding_producer_refs=1;
    assert(wait_binding_tone(&j) && ms==1200 && plays==1);
    assert(xiaotai_audio_net_prompt(NET204_UP)==1);
    s_stream_active=1; s_binding_producer_refs=0;
    assert(xiaotai_audio_net_prompt(NET204_UP)==1);
    s_stream_active=0; s_stream_dac_open=1;
    assert(xiaotai_audio_net_prompt(NET204_UP)==1);
    s_stream_dac_open=0;
    assert(!xiaotai_audio_net_prompt(NET204_UP) && plays==2);
    s_binding_producer_refs=1; cancel=1;
    assert(!wait_binding_tone(&j) && ms==1220);
    j.state=0; cancel=0; end=10000;
    assert(!wait_binding_tone(&j) && ms==5720 && !held);
    s_binding_producer_refs=0; s_running=1;
    assert(xiaotai_audio_net_prompt(NET204_UP)==1);
    s_running=0; s_speaker_muted=1;
    assert(xiaotai_audio_net_prompt(NET204_UP)==1 && plays==2);
}
""",include_dirs=[RUNTIME / 'include'])


if __name__ == "__main__":
    unittest.main()
