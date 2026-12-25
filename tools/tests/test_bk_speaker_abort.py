"""Replay the build-selected SDK speaker abort and board shutdown request."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_s3_product_regressions import ROOT, function, run_c


class BkSpeakerAbort(unittest.TestCase):
    def test_stop_request_wakes_writer_without_destroying_the_speaker(self):
        build = (ROOT/'platforms/beken/tools/build.sh').read_text()
        patches = re.findall(r'"\$support_dir/(tools/patches/bk-avdk-speaker-abort-write\.patch)"', build)
        with tempfile.TemporaryDirectory() as temporary:
            sdk = Path(temporary)
            component = sdk/'ap/components/audio_play'
            (component/'include').mkdir(parents=True)
            (component/'src').mkdir()
            fixtures = ROOT/'tools/tests/fixtures'
            header = component/'include/audio_play.h'
            source = component/'src/onboard_speaker_play.c'
            header.write_text((fixtures/'bk7258_speaker_control.h').read_text())
            source.write_text((fixtures/'bk7258_speaker_control.c').read_text())
            for patch in patches:
                subprocess.run(['patch','--batch','-p1','-i',str(ROOT/'platforms/beken'/patch)],
                               cwd=sdk,check=True,capture_output=True)
            run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define BK_OK 0
#define BK_FAIL -1
#define RB_OK 0
#define RB_FAIL -1
#define LOGE(...) ((void)0)
#define ONBOARD_SPK_PLAY_CHECK_NULL(p) do{if(!(p))return BK_FAIL;}while(0)
#define AUDIO_PLAY_STA_PAUSED 1
#define AUDIO_PLAY_STA_RUNNING 2
typedef int bk_err_t;
typedef struct {bool abort_write;int can_write;} ring_buffer;
typedef ring_buffer *ringbuf_handle_t;
typedef struct {ringbuf_handle_t rb;} onboard_speaker_play_priv_t;
typedef struct {void *play_ctx;struct {int volume;} config;} audio_play_t;
''' + header.read_text() + r'''
static ring_buffer buffer;
static onboard_speaker_play_priv_t priv={&buffer};
static audio_play_t speaker={&priv,{0}};
static int wakes;
static int xSemaphoreGive(int sem){assert(sem==buffer.can_write);wakes++;return 1;}
static int onboard_speaker_state_get(void *p){return 0;}
static void onboard_speaker_state_set(void *p,int state){}
static int onboard_speaker_stop(void *p){assert(0);return 0;}
static int onboard_speaker_start(void *p){assert(0);return 0;}
static int onboard_speaker_mute(void){assert(0);return 0;}
static int onboard_speaker_unmute(void){assert(0);return 0;}
static int onboard_speaker_set_volume(int v){assert(0);return 0;}
''' + (fixtures/'bk7258_speaker_abort.c').read_text() + source.read_text() + r'''
int main(void){
 assert(onboard_speaker_play_control(&speaker, AUDIO_PLAY_ABORT_WRITE)==BK_OK);
 assert(buffer.abort_write && wakes==1);
 /* The writer still owns its object until the runtime joins it. */
 assert(speaker.play_ctx==&priv && priv.rb==&buffer);
 assert(onboard_speaker_play_control(&speaker, AUDIO_PLAY_ABORT_WRITE)==BK_OK);
 assert(wakes==2);
 assert(onboard_speaker_play_control(NULL, AUDIO_PLAY_ABORT_WRITE)==BK_FAIL && wakes==2);
}
''')


if __name__ == '__main__':
    unittest.main()
