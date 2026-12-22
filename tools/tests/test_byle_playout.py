"""Replay the bounded JL701N AI watermarks with the common buffer policy."""
import unittest
from test_s3_product_regressions import ROOT, run_c

R = ROOT / 'platforms/byle/runtime'


class BylePlayback(unittest.TestCase):
    def test_gate(self):
        run_c(r"""
#include <assert.h>
#include "xiaotai_byle_playout.h"
int main(void){
    xiaotai_audio_buffer_t g;
    xiaotai_audio_buffer_reset(&g);
    assert(!xiaotai_audio_buffer_ready(&g,0,180,0,0,0,0));
    assert(xiaotai_audio_buffer_ready(&g,20,200,0,0,0,0));
    xiaotai_audio_buffer_written(&g,20,20); byle_playout_after_write(&g);
    assert(xiaotai_audio_buffer_ready(&g,40,20,40,40,0,0));
    xiaotai_audio_buffer_begin_round(&g);
    assert(!xiaotai_audio_buffer_ready(&g,160,200,150,40,0,0));
    assert(xiaotai_audio_buffer_ready(&g,220,280,150,40,0,0));
    xiaotai_audio_buffer_written(&g,20,220);
    assert(!xiaotai_audio_buffer_ready(&g,430,0,430,240,0,0));
    assert(!xiaotai_audio_buffer_ready(&g,460,160,430,240,0,0));
    assert(xiaotai_audio_buffer_ready(&g,510,240,430,240,0,0));
    xiaotai_audio_buffer_begin_round(&g);
    assert(xiaotai_audio_buffer_ready(&g,520,20,520,520,1,0));
    xiaotai_audio_buffer_begin_round(&g);
    assert(xiaotai_audio_buffer_ready(&g,540,120,540,540,0,1));
    xiaotai_audio_buffer_reset(&g);
    assert(g.target_ms==200);
    assert(!xiaotai_audio_buffer_ready(&g,1000,20,1000,0,0,0));
    assert(xiaotai_audio_buffer_ready(&g,1400,20,1000,0,0,0));
    return 0;
}
""",include_dirs=[R/'include',ROOT/'platforms/common/include'])
