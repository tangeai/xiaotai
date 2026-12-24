"""BK AI face policy and PCM driven dot columns through production interfaces."""
import unittest

from test_s3_product_regressions import ROOT, function, run_c

UI_INCLUDE = ROOT / 'platforms/beken/runtime/include'
AUDIO = ROOT / 'platforms/beken/runtime/src/xiaotai_audio.c'
UI = ROOT / 'platforms/beken/runtime/src/xiaotai_ui.c'


class BKFaceAnimation(unittest.TestCase):
    def test_explicit_ai_tag_wins_and_default_speaking_uses_dots(self):
        run_c(f'#include "{UI_INCLUDE / "xiaotai_ai_face_policy.h"}"\n' + r'''
#include <assert.h>
int main(void) {
    assert(xiaotai_ai_face_mode(XIAOTAI_AI_UI_SPEAKING, true) ==
           XIAOTAI_AI_FACE_TAG);
    assert(xiaotai_ai_face_mode(XIAOTAI_AI_UI_LISTENING, true) ==
           XIAOTAI_AI_FACE_TAG);
    assert(xiaotai_ai_face_mode(XIAOTAI_AI_UI_SPEAKING, false) ==
           XIAOTAI_AI_FACE_DOTS);
    assert(xiaotai_ai_face_mode(XIAOTAI_AI_UI_LISTENING, false) ==
           XIAOTAI_AI_FACE_DEFAULT);
}
''', include_dirs=(ROOT / 'product/include',))

    def test_played_pcm_sets_bounded_columns_and_silence_clears_them(self):
        source = AUDIO.read_text()
        run_c(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
''' + function(source, 'playback_columns_pack') + r'''
int main(void) {
    int16_t samples[70] = {0};
    assert(playback_columns_pack(samples, 70) == 0);
    for (unsigned i = 0; i < 10; ++i) samples[i] = 8192;
    uint32_t columns = playback_columns_pack(samples, 70);
    assert((columns & 15U) > 0U);
    for (unsigned i = 1; i < 7; ++i)
        assert(((columns >> (i * 4U)) & 15U) == 0U);
    assert(playback_columns_pack(NULL, 70) == 0U);
    assert(playback_columns_pack(samples, 0) == 0U);
    for (unsigned i = 0; i < 10; ++i) samples[i] = 512;
    assert((playback_columns_pack(samples, 70) & 15U) > 0U);
}
''')

    def test_playback_snapshot_expires_and_respects_mute(self):
        source = AUDIO.read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
static atomic_bool s_running=true,s_speaker_muted;
static atomic_uint s_volume=7,s_playback_columns,s_playback_columns_at_ms;
static uint32_t now_ms;
static uint32_t rtos_get_time(void){return now_ms;}
''' + function(source, 'xiaotai_audio_playback_columns') + r'''
int main(void){
    s_playback_columns=0x7654321U;
    s_playback_columns_at_ms=90U;now_ms=100U;
    assert(xiaotai_audio_playback_columns()==0x7654321U);
    now_ms=291U;assert(xiaotai_audio_playback_columns()==0U);
    now_ms=100U;s_speaker_muted=true;
    assert(xiaotai_audio_playback_columns()==0U);
    s_speaker_muted=false;s_volume=0U;
    assert(xiaotai_audio_playback_columns()==0U);
    s_volume=7U;s_running=false;
    assert(xiaotai_audio_playback_columns()==0U);
    s_running=true;s_playback_columns_at_ms=UINT32_MAX-10U;now_ms=9U;
    assert(xiaotai_audio_playback_columns()==0x7654321U);
}
''')

    def test_dot_mouth_stays_inside_partial_region_and_has_closed_base(self):
        source = UI.read_text()
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>
#define BK_OK 0
#define AI_MOUTH_X 127U
#define AI_MOUTH_Y 116U
#define AI_MOUTH_W 66U
#define AI_MOUTH_H 36U
static uint8_t storage[AI_MOUTH_W * AI_MOUTH_H * 2U + 2U];
static uint8_t *s_ai_mouth_pixels;
typedef struct {uint8_t *frame;} frame_buffer_t;
static frame_buffer_t frame={storage};
static frame_buffer_t *s_ai_mouth_frame;
static frame_buffer_t *frame_buffer_display_malloc(size_t bytes){
    assert(bytes==AI_MOUTH_W*AI_MOUTH_H*2U);return &frame;
}
static bool s_ai_mouth_mutex_ready=true,s_ai_mouth_enabled=true,locked;
static int s_ai_mouth_mutex;
static uint32_t s_ai_mouth_generation=1,s_ai_mouth_columns=~0U;
static unsigned flushes;
static void rtos_lock_mutex(int *m){assert(!locked);locked=true;}
static void rtos_unlock_mutex(int *m){assert(locked);locked=false;}
static unsigned xiaotai_board_display_generation(void){return 1;}
static int xiaotai_board_display_flush_region(unsigned x,unsigned y,unsigned w,
    unsigned h,const uint8_t *pixels,unsigned generation){
    assert(locked && x==127 && y==116 && w==66 && h==36);
    assert(pixels==storage && generation==1);flushes++;return BK_OK;
}
''' + function(source, 'ai_mouth_pixels') + function(source, 'xiaotai_ui_update_ai_mouth') + r'''
int main(void){
    storage[sizeof(storage)-2]=0xa5;storage[sizeof(storage)-1]=0x5a;
    xiaotai_ui_update_ai_mouth(0);
    assert(s_ai_mouth_pixels==storage);
    assert(storage[((32*AI_MOUTH_W)+6)*2]==0x55);
    assert(storage[((32*AI_MOUTH_W)+6)*2+1]==0xd8);
    assert(storage[((27*AI_MOUTH_W)+6)*2]==0);
    xiaotai_ui_update_ai_mouth(7);
    const uint16_t expected[]={0x55d8,0x55d8,0x55d8,0x7633,0x7633,0xddad,0xddad};
    for(unsigned row=0;row<7;row++){
        unsigned offset=((32-row*5)*AI_MOUTH_W+6)*2;
        assert(((unsigned)storage[offset]<<8 | storage[offset+1])==expected[row]);
    }
    assert(storage[((27*AI_MOUTH_W)+15)*2]==0);
    assert(flushes==2);
    xiaotai_ui_update_ai_mouth(7);assert(flushes==2);
    s_ai_mouth_enabled=false;xiaotai_ui_update_ai_mouth(0);assert(flushes==2);
    assert(storage[sizeof(storage)-2]==0xa5 && storage[sizeof(storage)-1]==0x5a);
}
''')


if __name__ == '__main__':
    unittest.main()
