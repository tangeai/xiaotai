"""CoreS3-Lite build selection and actual board-boundary regressions."""
import json
import subprocess
import sys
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
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        files = gen.render(ROOT, board.manifest_path, ROOT / "products/companion/product.json")
        self.assertIn(b"touch-full", files[gen.HEADER_NAME])
        self.assertIn(b"m5stack-esp32s3-cores3-lite", files[gen.CMAKE_NAME])
        code = files["xiaotai_board_gen.c"].decode()
        for token in ("xiaotai_display_ili9342c_create", ".backlight = xiaotai_board_hook_backlight,",
                      ".mirror_x = true,", ".mirror_y = true,", ".touch_address = 56,",
                      "xiaotai_audio_aw88298_create", ".mic_slot = 0,", ".reference_slot = 1,",
                      ".adc_addresses = {64},", ".amp_gain_db = 15,", ".mic_gain_db = 30,",
                      ".mclk_pin = 0,", ".din_pin = 14,", ".dout_pin = 13,", ".sccb = s_i2c,",
                      ".power = xiaotai_board_hook_camera_power,", ".rotation = 2,", ".xclk_pin = -1,"):
            self.assertIn(token, code)
        self.assertNotRegex(code, "button_gpio|es8311")

    def test_default_build_selects_supported_panel_and_rejects_removed_panel(self):
        base = [sys.executable, str(ROOT / "tools/build.py"),
                "--board", "m5stack-cores3-lite", "--dry-run"]
        default = subprocess.run(base, capture_output=True, text=True)
        self.assertEqual(default.returncode, 0, default.stderr)
        self.assertIn("build_3_0.py", default.stdout)
        rejected = subprocess.run(base + ["--variant", "ili9342e"],
                                  capture_output=True, text=True)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("variant", rejected.stderr.lower())

    def test_shared_power_hooks_preserve_other_rails_and_rollback(self):
        run_c(r'''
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
xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *m) {
    assert(!initialized); initialized=1; return XIAOTAI_OK;
}
void xiaotai_mutex_deinit(xiaotai_mutex_t *m) { assert(!held); initialized=0; }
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
    if (++writes==fail_at) return XIAOTAI_ERR_TIMEOUT;
    regs[addr][p[0]]=p[1];
    return XIAOTAI_OK;
}
int main(void) {
    assert(xiaotai_board_hook_backlight(&bus,true)==XIAOTAI_ERR_INVALID_STATE);
    fail_at=2;
    assert(xiaotai_board_hook_init(&bus)==XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_board_hook_init(&bus)==0);
    assert(regs[0x34][0x90]==0x2b && regs[0x58][3]==0x82 && regs[0x58][2]==5);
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
        source = (BOARD / "board_adapter.c").read_text()
        # Execute the production initialization at the codec creation boundary.
        # The 15 dB contract comes from the pinned Espressif CoreS3 BSP, not
        # from this project's initializer; a zero-filled hw_gain is the defect.
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM -2
#define ESP_CODEC_DEV_OK 0
#define I2S_AUDIO_PORT 0
#define BOARD_I2C_PORT 0
#define BOARD_I2C_HZ 400000
#define ESP_LOGE(...) ((void)0)
#define AW88298_CODEC_DEFAULT_ADDR 0x6c
#define ES7210_CODEC_DEFAULT_ADDR 0x80
#define ESP_CODEC_DEV_TYPE_OUT 1
#define ESP_CODEC_DEV_TYPE_IN 2
#define AUDIO_HW_SAMPLE_RATE_HZ 16000
#define AUDIO_TDM_SLOTS 4
#define AUDIO_MCLK_MULTIPLE 256
#define ES7210_SEL_MIC1 1
#define ES7210_SEL_MIC2 2
#define ES7210_SEL_MIC3 4
#define ESP_CODEC_DEV_MAKE_CHANNEL_MASK(c) (1U << (c))
typedef struct {int port; void *rx_handle,*tx_handle;} audio_codec_i2s_cfg_t;
typedef struct {int port,addr,clock_speed_hz;void *bus_handle;} audio_codec_i2c_cfg_t;
typedef struct {float pa_gain,pa_voltage,codec_dac_voltage;} hw_gain_t;
typedef struct {void *ctrl_if;int reset_pin;hw_gain_t hw_gain;} aw88298_codec_cfg_t;
typedef struct {int dev_type;void *codec_if,*data_if;} esp_codec_dev_cfg_t;
typedef struct {int sample_rate,bits_per_sample,channel,channel_mask;} esp_codec_dev_sample_info_t;
typedef struct {void *ctrl_if;bool master_mode;int mic_selected,mclk_div;} es7210_codec_cfg_t;
static void *s_i2s_rx,*s_i2s_tx,*s_i2c_bus,*s_i2s_data_if,*s_amp_ctrl_if;
static void *s_amp_codec_if,*s_speaker_dev,*s_es7210_ctrl_if,*s_es7210_codec_if,*s_microphone_dev;
static int amp_created,clock_checked,mic_gain,reference_gain;
static void *audio_codec_new_i2s_data(const audio_codec_i2s_cfg_t *c){return (void *)1;}
static void *audio_codec_new_i2c_ctrl(const audio_codec_i2c_cfg_t *c){return (void *)1;}
static void *aw88298_codec_new(const aw88298_codec_cfg_t *c){
    assert(c->reset_pin == -1);
    assert(c->hw_gain.pa_gain == 15.0f);
    assert(c->hw_gain.pa_voltage == 0 && c->hw_gain.codec_dac_voltage == 0);
    amp_created++;
    return (void *)1;
}
static void *esp_codec_dev_new(const esp_codec_dev_cfg_t *c){return (void *)(intptr_t)c->dev_type;}
static int esp_codec_dev_open(void *d,const esp_codec_dev_sample_info_t *c){return 0;}
static int esp_codec_dev_set_out_vol(void *d,int vol){assert(vol==70);return 0;}
static int esp_codec_dev_set_out_mute(void *d,bool mute){assert(mute);return 0;}
static void *es7210_codec_new(const es7210_codec_cfg_t *c){assert(c->mic_selected==7);return (void *)1;}
static int esp_codec_dev_set_in_channel_gain(void *d,unsigned mask,float gain){
    if(mask==1)mic_gain=(int)gain;
    if(mask==4)reference_gain=(int)gain;
    return 0;
}
static int audio_amplifier_clock_init(void){clock_checked++;return 0;}
''' + function(source, "audio_codecs_init") + r'''
int main(void){
    reference_gain=-1;
    assert(audio_codecs_init()==0);
    assert(amp_created==1 && clock_checked==1);
    assert(mic_gain==30 && reference_gain==0);
}
''')

    def test_camera_power_preserves_audio_backlight_and_usb_direction(self):
        source = (BOARD / "board_power.c").read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef int esp_err_t;
typedef int i2c_master_dev_handle_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 1
#define pdMS_TO_TICKS(x) (x)
#define portMAX_DELAY 1000
static bool s_power_ready;
static int s_control=1, s_axp=1, s_aw=2, held, fail, writes;
static uint8_t regs[3][256];
static void xSemaphoreTake(int lock,int timeout){assert(!held);held=1;}
static void xSemaphoreGive(int lock){assert(held);held=0;}
static void vTaskDelay(unsigned ms){assert(held);}
static int write_reg(int dev,uint8_t reg,uint8_t value){
    assert(held); if(fail)return 9; regs[dev][reg]=value;writes++;return 0;
}
static int update_reg(int dev,uint8_t reg,uint8_t mask,uint8_t value){
    return write_reg(dev,reg,(regs[dev][reg]&~mask)|(value&mask));
}
''' + function(source, "cores3_board_camera_power") +
              function(source, "cores3_board_backlight") + r'''
int main(void) {
    assert(cores3_board_camera_power(true)==ESP_ERR_INVALID_STATE);
    s_power_ready=true; regs[1][0x90]=0xab; regs[2][3]=0x82;
    assert(cores3_board_camera_power(true)==0);
    assert(regs[1][0x90]==0xbf && regs[2][3]==0x83);
    assert(regs[1][0x94]==28);
    assert(cores3_board_camera_power(false)==0);
    assert(regs[1][0x90]==0xab && regs[2][3]==0x82);
    assert(cores3_board_backlight(false)==0 && regs[1][0x90]==0x2b);
    assert(cores3_board_backlight(true)==0 && regs[1][0x90]==0xab);
    fail=1; int before=writes;
    assert(cores3_board_camera_power(true)==9 && writes==before && !held);
}
''')

    def test_panel_uses_supported_commands_without_selection_macro(self):
        source = (BOARD / "board_display.c").read_text()
        legacy_guard = "#if defined(XIAOTAI_PANEL_ILI9342C)"
        start = source.index(legacy_guard if legacy_guard in source else
                             "static const ili9341_lcd_init_cmd_t s_panel_init")
        tables = source[start:source.index("static esp_err_t display_start", start)]
        run_c(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {int cmd; const void *data; size_t data_bytes; unsigned delay_ms;}
    ili9341_lcd_init_cmd_t;
''' + tables + r'''
int main(void) {
    assert(s_panel_init[0].cmd == 0xc8);
    assert(s_panel_init[0].data_bytes == 3);
    const uint8_t *unlock = s_panel_init[0].data;
    assert(unlock[0] == 0xff && unlock[1] == 0x93 && unlock[2] == 0x42);
    unsigned gamma=0;
    for(unsigned i=0; i<sizeof(s_panel_init)/sizeof(s_panel_init[0]); ++i)
        gamma += s_panel_init[i].cmd == 0xe0;
    assert(gamma==1);
}
''')

    def test_no_application_key_claims_the_audio_master_clock(self):
        source = (BOARD / "board_button.c").read_text()
        run_c(r'''
#include <assert.h>
#include "xiaotai_board_button.h"
''' + function(source, "xiaotai_board_button_adapter") + r'''
int main(void) {
    assert(xiaotai_board_button_adapter()==NULL);
}
''', [ROOT / "platforms/common/include"])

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
