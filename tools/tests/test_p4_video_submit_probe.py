"""Replay the shared starter_tirtc diagnostic video-submit control and verify 43C ST7701 timings."""
import json
import unittest
from test_s3_product_regressions import ROOT, function, run_c


class VideoSubmitProbe(unittest.TestCase):
    def test_pause_and_resume_state_machine_and_console_command(self):
        source = (ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c").read_text()
        names = (
            "starter_tirtc_debug_video_submit_reset",
            "starter_tirtc_debug_video_submit_pause",
            "starter_tirtc_debug_video_submit_state",
            "starter_tirtc_debug_video_submit_skipped",
            "starter_tirtc_debug_video_submit_admit",
            "clear_subscriptions",
        )
        functions = "\n".join(function(source, n) for n in names)
        console = function(
            (ROOT / "platforms/esp-idf/components/starter_console/src/starter_console.c").read_text(),
            "command_video_submit",
        )
        run_c(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#define CONFIG_STARTER_PIPELINE_DIAGNOSTICS 1
#define CONFIG_IDF_TARGET_ESP32P4 1
#define STARTER_TIRTC_CALL 4
#define STARTER_TIRTC_VOIP 3
typedef int starter_tirtc_mode_t;
static atomic_uint s_debug_video_submit_state, s_debug_video_submit_skipped;
static atomic_bool s_audio_subscribed, s_video_subscribed;
static atomic_uint s_call_audio_rx_generation, s_call_video_rx_generation;
static unsigned mode = 4;
static bool connected = true;
static int starter_tirtc_mode(void) { return mode; }
static bool starter_tirtc_connected(void) { return connected; }
''' + functions + "\n" + console + r'''
int main(void) {
    char *bad[] = {"video-submit", "bad"}, *pause[] = {"video-submit", "pause"},
         *resume[] = {"video-submit", "resume"}, *show[] = {"video-submit", "show"};
    assert(command_video_submit(1, bad) == 1 && command_video_submit(2, bad) == 1);
    assert(command_video_submit(2, show) == 0);
    assert(starter_tirtc_debug_video_submit_state() == 0);
    assert(starter_tirtc_debug_video_submit_admit(true));
    assert(command_video_submit(2, pause) == 0);
    for (unsigned i = 0; i < 50; i++) {
        assert(!starter_tirtc_debug_video_submit_admit(true));
    }
    assert(starter_tirtc_debug_video_submit_skipped() == 50);
    assert(command_video_submit(2, resume) == 0);
    assert(starter_tirtc_debug_video_submit_state() == 2);
    assert(starter_tirtc_debug_video_submit_pause(false));
    assert(!starter_tirtc_debug_video_submit_admit(false));
    assert(starter_tirtc_debug_video_submit_state() == 2);
    assert(starter_tirtc_debug_video_submit_admit(true));
    assert(starter_tirtc_debug_video_submit_state() == 0);
    assert(starter_tirtc_debug_video_submit_pause(false) && starter_tirtc_debug_video_submit_state() == 0);
    assert(starter_tirtc_debug_video_submit_pause(true));
    clear_subscriptions();
    assert(starter_tirtc_debug_video_submit_state() == 0 && !starter_tirtc_debug_video_submit_skipped());
    connected = false; assert(!starter_tirtc_debug_video_submit_pause(true));
    connected = true; mode = 3; assert(!starter_tirtc_debug_video_submit_pause(true));
    assert(starter_tirtc_debug_video_submit_admit(false));
}
''')

    def test_compile_out_cannot_pause_video(self):
        source = (ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c").read_text()
        names = (
            "starter_tirtc_debug_video_submit_reset",
            "starter_tirtc_debug_video_submit_pause",
            "starter_tirtc_debug_video_submit_state",
            "starter_tirtc_debug_video_submit_skipped",
            "starter_tirtc_debug_video_submit_admit",
        )
        run_c(
            "#include <assert.h>\n#include <stdbool.h>\n"
            "#define CONFIG_STARTER_PIPELINE_DIAGNOSTICS 0\n"
            "#define CONFIG_IDF_TARGET_ESP32P4 1\n"
            + "\n".join(function(source, n) for n in names)
            + r'''
int main(void){starter_tirtc_debug_video_submit_reset();assert(!starter_tirtc_debug_video_submit_pause(true));assert(!starter_tirtc_debug_video_submit_state());assert(!starter_tirtc_debug_video_submit_skipped());assert(starter_tirtc_debug_video_submit_admit(false));}
'''
        )

    def test_43c_st7701_timings_and_backlight_polarity(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        disp = board["wiring"]["devices"]["display"]
        self.assertEqual((disp["pixel_clock_hz"], disp["hbp"], disp["hsync"], disp["hfp"]),
                         (30000000, 42, 12, 42))
        self.assertEqual((disp["vbp"], disp["vsync"], disp["vfp"]), (2, 8, 60))
        self.assertEqual((disp["reset_pin"], disp["backlight_pin"], disp["backlight_hz"]),
                         (27, 26, 5000))
        self.assertTrue(disp["backlight_active_low"])


if __name__ == "__main__":
    unittest.main()
