"""Replay the BR28 AI greeting on the same monotonic clock as X202D."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from test_s3_product_regressions import function, run_c

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / 'platforms/byle/runtime'


class Greeting(unittest.TestCase):
    def test_capture_boundary(self):
        src = (RUNTIME/'src/xiaotai_capture142.inc').read_text()
        run_c(r'''
#include <assert.h>
#include <stdatomic.h>
#include "echo142_policy.h"
#include "xiaotai_guard203.h"
#include "xiaotai_greeting207.h"
#define XIAOTAI_203D1 1
#define XIAOTAI_GREETING207 1
#define XIAOTAI_AUDIO_CODEC_OPUS_16K 1
#define XIAOTAI_AUDIO_CODEC_ALAW_16K 3
#define BK_OK 0
#define rtos_trylock_mutex(p) busy_lock
#define rtos_unlock_mutex(p) ((void)0)
static unsigned s_codec=1,s_uplink_codec=3,s_opus_count,flush,busy_lock,now;
static unsigned rtos_get_time(void){return now;}
static atomic_uint s_playback_in_progress,s_echo142_mode=1,s_prompt_active;
static atomic_uint s_playback_tail_ms,first_dac203;
static echo142_round_t s_echo142_round;
static greeting207_t greeting207;
static struct {unsigned lock_busy,greeting_open,held,resumes,was_held;} s_cap142;
static void byle_capture142_discard(void){flush++;}
''' + ''.join(function(src,k) for k in
              ('protect207','capture142_held','capture142_allow')) + r'''
int main(void){
    echo142_reset(&s_echo142_round);
    assert(protect207() && capture142_held());
    echo142_offer(&s_echo142_round);
    first_dac203=470192; s_playback_tail_ms=476230;
    now=470550; assert(protect207() && !capture142_allow(1));
    echo142_boundary(&s_echo142_round,true);
    s_opus_count=8;now=476500;assert(capture142_held());
    s_opus_count=0;s_playback_in_progress=1;assert(capture142_held());
    s_playback_in_progress=0;s_playback_tail_ms=476520;
    now=476679;assert(protect207() && capture142_held());
    busy_lock=1;now++;assert(capture142_held());
    busy_lock=0;assert(!capture142_allow(1) && flush==1);
    assert(!protect207() && capture142_allow(0));
    echo142_boundary(&s_echo142_round,false);
    s_opus_count=10;assert(!capture142_held() && !protect207());
    s_prompt_active=1;assert(capture142_held());
    s_prompt_active=0;s_codec=2;s_uplink_codec=2;
    greeting207=(greeting207_t){0};
    assert(!protect207() && !capture142_held());
}
''', include_dirs=[RUNTIME/'include'])


    def test_guard(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'ai207'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(RUNTIME/'include'),
                            '-x', 'c', '-', '-o', str(exe)], input=r'''
#include <assert.h>
#include "xiaotai_greeting207.h"
int main(void){
    greeting207_t g={0};
    unsigned char frame[320];
    memset(frame,42,sizeof frame);
    assert(!greeting207_enabled(0,1,1) && !greeting207_enabled(1,0,1));
    assert(!greeting207_enabled(1,1,2) && greeting207_enabled(1,1,1));
    assert(greeting207_hold(&g,0,0,0,20000,0)); /* before first PCM */
    assert(greeting207_hold(&g,1,0,0,25061,22690)); /* first run gap */
    assert(greeting207_hold(&g,1,1,1,480000,476230)); /* end ahead of queue */
    assert(greeting207_hold(&g,1,1,0,476200,476230));
    assert(greeting207_hold(&g,1,1,0,476389,476230));
    assert(!greeting207_hold(&g,1,1,0,476390,476230));
    assert(g.reason==1 && !greeting207_hold(&g,1,0,1,490000,490100));
    greeting207_silence(frame,sizeof frame);
    for(unsigned i=0;i<sizeof frame;i++)assert(frame[i]==0xd5);
    g=(greeting207_t){0};
    assert(greeting207_hold(&g,1,1,0,50,UINT32_MAX-49));
    assert(!greeting207_hold(&g,1,1,0,110,UINT32_MAX-49));
    g=(greeting207_t){0};
    assert(greeting207_hold(&g,1,0,0,3199,200));
    assert(!greeting207_hold(&g,1,0,0,3200,200) && g.reason==2);
    return 0;
}
''', text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=5)


if __name__ == '__main__':
    unittest.main()
