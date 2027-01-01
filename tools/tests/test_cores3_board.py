"""CoreS3-Lite build selection and actual board-boundary regressions."""
import json
import subprocess
import sys
import tempfile
import unittest

from test_s3_product_regressions import ROOT, function, run_c
from test_camera_rotation_report import runtime_config

sys.path.insert(0, str(ROOT / "tools"))
from firmware.board_registry import build_command, find_board, load_boards
import generate_3_0_config as gen

BOARD = ROOT / "boards/m5stack/cores3-lite"


class CoreS3BoardTest(unittest.TestCase):
    def test_registered_build_selects_shared_app_and_one_panel(self):
        board = find_board(load_boards(ROOT), "m5stack-cores3-lite")
        self.assertEqual(board.project_dir, "firmware/esp-idf/app")
        self.assertEqual(board.default_variant(), "default")
        command, project = build_command(ROOT, board, "default")
        self.assertEqual(project, ROOT)
        self.assertEqual(command[1:], ["tools/build_3_0.py", "--board", str(BOARD / "board.json"),
                                       "--product", "products/companion/product.json"])
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/build.py"), "--board", board.id,
             "--variant", "default", "--dry-run"],
            capture_output=True, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stderr)
        files = gen.render(ROOT, board.manifest_path, ROOT / "products/companion/product.json")
        self.assertIn(b"touch-full", files[gen.HEADER_NAME])
        self.assertIn(b"m5stack-esp32s3-cores3-lite", files[gen.CMAKE_NAME])
        code = files["xiaotai_board_gen.c"].decode()
        for token in ("xiaotai_display_ili9342c_create", ".backlight = xiaotai_board_hook_backlight,",
                      ".mirror_x = true,", ".mirror_y = true,", ".touch_address = 56,",
                      "xiaotai_audio_aw88298_create", ".mic_slot = 0,", ".reference_slot = 1,",
                      ".adc_addresses = {64},", ".amp_gain_db = 15,", ".mic_gain_db = 24,",
                      ".mclk_pin = 0,", ".din_pin = 14,", ".dout_pin = 13,", ".sccb = s_i2c,",
                      ".power = xiaotai_board_hook_camera_power,", ".rotation = 2,", ".xclk_pin = -1,"):
            self.assertIn(token, code)
        self.assertNotRegex(code, "button_gpio|es8311")

    def test_default_build_selects_supported_panel_and_rejects_removed_panel(self):
        base = [sys.executable, str(ROOT / "tools/build.py"),
                "--board", "m5stack-cores3-lite", "--dry-run"]
        default = subprocess.run(base, capture_output=True, encoding="utf-8")
        self.assertEqual(default.returncode, 0, default.stderr)
        self.assertIn("build_3_0.py", default.stdout)
        rejected = subprocess.run(base + ["--variant", "ili9342e"],
                                  capture_output=True, encoding="utf-8")
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("variant", rejected.stderr.lower())

    def test_shared_power_hooks_preserve_other_rails_and_rollback(self):
        self.check_power_hooks(False)

    def test_camera_power_preserves_audio_backlight_and_usb_direction(self):
        self.check_power_hooks(True)

    def check_power_hooks(self, camera_first):
        run_c(f"#define CAMERA_FIRST {int(camera_first)}\n" + r'''
#include <assert.h>
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/port/os.h"
xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *);
xiaotai_err_t xiaotai_board_hook_backlight(void *, bool);
xiaotai_err_t xiaotai_board_hook_camera_power(void *, bool);
struct xiaotai_i2c_bus { int unused; };
static struct xiaotai_i2c_bus bus;
static uint8_t regs[128][256];
static int held, fail_at, writes, initialized;
static bool fail_mutex, fail_cleanup;
xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *m) {
    assert(!initialized);
    if (fail_mutex) return XIAOTAI_ERR_NO_MEM;
    initialized=1; return XIAOTAI_OK;
}
void xiaotai_mutex_deinit(xiaotai_mutex_t *m) { assert(initialized && !held); initialized=0; }
bool xiaotai_mutex_lock(xiaotai_mutex_t *m, uint32_t ms) {
    assert(initialized && !held); held=1; return true;
}
void xiaotai_mutex_unlock(xiaotai_mutex_t *m) { assert(held); held=0; }
void xiaotai_delay_ms(uint32_t ms) {
    if (ms == 120) assert(regs[0x58][3] == 0x82);
    else assert(ms == 10 && (regs[0x58][3] == 0x80 || (held && regs[0x58][3] == 0x82)));
}
xiaotai_err_t xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *b,uint8_t addr,const uint8_t *p,size_t n) {
    assert(b==&bus && (addr==0x34 || addr==0x58) && n==2);
    if (++writes==fail_at) {
        /* A timed-out init write may already have reached the device. */
        if (!held) regs[addr][p[0]]=p[1];
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (fail_cleanup && writes==fail_at+1) return XIAOTAI_FAIL;
    regs[addr][p[0]]=p[1];
    return XIAOTAI_OK;
}
int main(void) {
    assert(xiaotai_board_hook_backlight(&bus,true)==XIAOTAI_ERR_INVALID_STATE);
    for (fail_at=18; fail_at>=1; --fail_at) {
        writes=0;
        assert(xiaotai_board_hook_init(&bus)==XIAOTAI_ERR_TIMEOUT);
        assert(regs[0x34][0x90]==0 && regs[0x58][3]==0);
        assert(writes==fail_at+(fail_at>=2)+(fail_at>=12));
        assert(!initialized && !held);
        assert(xiaotai_board_hook_backlight(&bus,true)==XIAOTAI_ERR_INVALID_STATE);
    }
    writes=0;
    fail_mutex=true;
    assert(xiaotai_board_hook_init(&bus)==XIAOTAI_ERR_NO_MEM);
    assert(!writes && !initialized);
    fail_mutex=false;
    fail_at=13;
    fail_cleanup=true;
    assert(xiaotai_board_hook_init(&bus)==XIAOTAI_ERR_TIMEOUT);
    assert(writes==15 && !initialized && regs[0x58][3]==0);
    fail_cleanup=false;
    fail_at=writes=0;
    assert(xiaotai_board_hook_init(&bus)==0);
    struct xiaotai_i2c_bus other;
    assert(xiaotai_board_hook_init(&bus)==0);
    assert(xiaotai_board_hook_init(&other)==XIAOTAI_ERR_INVALID_STATE);
    assert(initialized && writes==18);
    assert(regs[0x34][0x90]==0x2b && regs[0x58][3]==0x82 && regs[0x58][2]==5);
    if (CAMERA_FIRST) {
        assert(xiaotai_board_hook_camera_power(&bus,true)==0);
        assert(regs[0x34][0x90]==0x3f && regs[0x58][3]==0x83);
        assert(xiaotai_board_hook_backlight(&bus,true)==0 && regs[0x34][0x90]==0xbf);
        assert(xiaotai_board_hook_camera_power(&bus,false)==0 && regs[0x58][3]==0x82);
    }
    assert(xiaotai_board_hook_backlight(&bus,true)==0 && regs[0x34][0x90]==0xab);
    for (int step=1; step<=4; ++step) {
        fail_at=writes+step;
        assert(xiaotai_board_hook_camera_power(&bus,true)==XIAOTAI_ERR_TIMEOUT);
        assert(!held && regs[0x34][0x90]==0xab && regs[0x58][3]==0x82);
    }
    for (int i=0; i<100; ++i) {
        assert(xiaotai_board_hook_camera_power(&bus,true)==0);
        assert(regs[0x34][0x94]==28 && regs[0x34][0x90]==0xbf && regs[0x58][3]==0x83);
        assert(xiaotai_board_hook_backlight(&bus,false)==0 && regs[0x34][0x90]==0x3f);
        assert(xiaotai_board_hook_camera_power(&bus,false)==0);
        assert(regs[0x34][0x90]==0x2b && regs[0x58][3]==0x82);
        assert(xiaotai_board_hook_backlight(&bus,true)==0 && !held);
    }
}
''', [ROOT / "hal/drivers/include", ROOT / "port/include"], sources=[BOARD / "board_hooks.c"])

    def test_capture_normalizes_mic1_and_electrical_reference(self):
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include "board_audio_slots.h"
int main(void) {
    const int16_t wire[] = {100,200,-300,400, -10,-20,30,-40};
    int16_t out[] = {0,0,0,0,1234};
    cores3_audio_unpack(out, wire, 2);
    assert(out[0]==100 && out[1]==200 && out[2]==-10 && out[3]==-20);
    assert(out[4]==1234);
    cores3_audio_unpack(out, wire, 0);
    assert(out[0]==100);
}
''', [BOARD])

    def test_codec_initialization_uses_official_amplifier_gain_compensation(self):
        self.assertFalse((BOARD / "board_adapter.c").exists())
        audio = json.loads((BOARD / "board.json").read_text())["wiring"]["devices"]["audio"]
        self.assertEqual(audio["driver"], "aw88298")
        self.assertEqual(audio["amp_gain_db"], 15)
        self.assertEqual(audio["mic_gain_db"], 24)
        # Run the shared driver's actual gain, failure recovery and retry scenarios.
        base = ROOT / "hal/drivers"
        with tempfile.TemporaryDirectory() as tmp:
            binary = tmp + "/audio"
            subprocess.run(["cc", "-std=gnu11", "-Iinclude", "-I../adapters",
                            "-I../include", "-I../../port/include", "-I../../port/host/include",
                            "-I../assembly", "-pthread", "tests/audio_es8311_idf_test.c",
                            "../adapters/audio_es8311.c", "es8311/es8311.c", "es7210/es7210.c",
                            "es8389/es8389.c",
                            "-o", binary],
                           cwd=base, check=True)
            subprocess.run([binary], check=True)

    def test_panel_uses_supported_commands_without_selection_macro(self):
        run_c(r'''
#include <assert.h>
#include "ili9342c/init.h"
int main(void) {
    assert(ili9342c_init[0].cmd == 0xc8);
    assert(ili9342c_init[0].count == 3);
    const uint8_t *unlock = ili9342c_init[0].data;
    assert(unlock[0] == 0xff && unlock[1] == 0x93 && unlock[2] == 0x42);
    unsigned gamma=0;
    for(unsigned i=0; i<sizeof(ili9342c_init)/sizeof(ili9342c_init[0]); ++i)
        gamma += ili9342c_init[i].cmd == 0xe0;
    assert(gamma==1);
}
''', [ROOT / "hal/drivers"])

    def test_no_application_key_claims_the_audio_master_clock(self):
        board = json.loads((BOARD / "board.json").read_text())
        self.assertEqual(board["wiring"]["buses"]["i2s"]["mclk_pin"], 0)
        self.assertEqual(board["keys"], [])
        self.assertNotIn("button", board["wiring"]["devices"])

    def test_platform_profile_reports_selected_board(self):
        source = (ROOT / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c").read_text()
        model = "m5stack-esp32s3-cores3-lite"
        run_c(f'#define XIAOTAI_BOARD_MODEL {json.dumps(model)}\n' + r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stddef.h>
#define CONFIG_IDF_TARGET_ESP32P4 0
#define XIAOTAI_BOARD_CAMERA_CODEC "mjpeg"
#define XIAOTAI_FIRMWARE_FAMILY "xiaotai"
#define XIAOTAI_PROFILE_VERSION "1.0.1"
#define PLATFORM_SERVICE_DEVICE 1
#define ESP_OK 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define VOIP_PROFILE_RETRY_MS 1000
typedef int esp_err_t;
static bool s_voip_profile_inflight;
static uint16_t s_screen_width, s_screen_height;
static unsigned s_voip_profile_retry_at_ms;
static bool starter_media_camera_available(void){return true;}
static bool platform_client_ready(void){return true;}
static bool platform_client_mqtt_connected(void){return true;}
static unsigned now_ms(void){return 1;}
static void voip_profile_response(void){}
static int platform_client_request_timeout(int service,const char *url,
    const char *body,unsigned timeout,void (*callback)(void),void *context){
    assert(strstr(body,"\"board_model\":\"" XIAOTAI_BOARD_MODEL "\""));
    assert(strstr(body,"\"firmware_version\":\"1.0.1\""));
    assert(strstr(body,"\"up_video_mt\":[\"mjpeg\"]"));
    assert(!strstr(body,"\"no_video\""));
    return ESP_OK;
}
''' + runtime_config(source) + function(source, "request_device_profile") + r'''
int main(void) {
    request_device_profile();
    assert(s_voip_profile_inflight);
}
''')


if __name__ == "__main__":
    unittest.main()
