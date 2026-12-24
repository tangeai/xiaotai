"""Replay starter_runtime AI playback drain logging and verify 43C 3.0 shared media pipeline."""
from functools import partial
import json
import unittest

from test_esp_ai_playout import run_media_c
from test_s3_product_regressions import ROOT, function

run_c = partial(run_media_c, profile=3)


class P4AIPlayback(unittest.TestCase):
    def test_end_logs_distinguish_received_written_and_dma_tail(self):
        source = (ROOT / 'platforms/esp-idf/components/starter_runtime/src/starter_runtime.c').read_text()
        header = (ROOT / 'platforms/esp-idf/components/starter_media_common/include/starter_media.h').read_text()
        status_type = header[header.index('typedef struct {'):header.index('} starter_media_status_t;') + len('} starter_media_status_t;')]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int starter_tirtc_mode_t;
''' + status_type + r'''
static starter_media_status_t media;
static uint32_t session_generation(void){return 7;}
static int64_t now_ms(void){return 210000;}
static starter_media_status_t starter_media_status(void){return media;}
static char log_text[512];
#define ESP_LOGI(tag,...) snprintf(log_text,sizeof(log_text),__VA_ARGS__)
''' + function(source, 'log_ai_playback_status') + r'''
int main(void){starter_ai_playout_reset(7);
    media=(starter_media_status_t){.audio_received=2614,.audio_decoded=2600,
        .audio_played=2599,.audio_rx_overflow=2,.audio_playback_pending=15,
        .audio_playback_active=true,.audio_playback_pcm_ms=51980,
        .audio_playback_dma_ms=90,.audio_rx_last_ms=209950,
        .audio_rx_queue_peak=62,.audio_decode_failed=3,.audio_playback_blocked=1,.audio_write_failed=2};
    log_ai_playback_status("transport-close");
    assert(strstr(log_text,"stage=transport-close generation=7"));
    assert(strstr(log_text,"rx=2614 decoded=2600 written=2599 overflow=2"));
    assert(strstr(log_text,"pending=15 active=1 pcm-ms=51980 dma-ms=90 queued-ms=0 target-ms=0 underruns=0 timeout-releases=0 last-rx-age-ms=50"));
    assert(strstr(log_text,"peak=62 decode-fail=3 blocked=1 write-fail=2"));
    media.audio_playback_pending=0;media.audio_playback_active=false;
    media.audio_playback_dma_ms=0;
    log_ai_playback_status("drained");
    assert(strstr(log_text,"stage=drained"));
    assert(strstr(log_text,"pending=0 active=0"));
}
''')

    def test_43c_uses_shared_3_0_media_pipeline(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["project_dir"], "firmware/esp-idf/app")
        pipeline = (ROOT / "core/media/src/pipeline.c").read_text()
        audio = (ROOT / "core/media/src/audio.c").read_text()
        self.assertIn("XIAOTAI_FRAME_AGAIN", pipeline)
        self.assertIn("XIAOTAI_PLAYBACK_BURST", audio)
        self.assertIn("XIAOTAI_PLAYBACK_CONTINUOUS", audio)


if __name__ == "__main__":
    unittest.main()
