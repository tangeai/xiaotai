"""Build selection and public admission contracts for the MGKFB SMP board."""
import os
import json
import re
import tempfile
from pathlib import Path
import subprocess
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from firmware.board_registry import load_boards, build_command
from firmware.firmware_version import read_board_version
from test_s3_product_regressions import function, run_c

ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT / 'firmware/beken/app'
BOARD_MANIFEST = ROOT / 'boards/mgkfb/bk7258/board.json'


class MgkfbBoard(unittest.TestCase):
    def test_sdk_default_init_routes_camera_clock_sync_and_data(self):
        fixture=(ROOT/'tools/tests/fixtures/bk7258_gpio_default_init.c').read_text()
        names=['MCLK','PCLK','HSYNC','VSYNC']+[f'PXDATA{i}' for i in range(8)]
        devices=[f'GPIO_DEV_JPEG_{n}' for n in names]
        for core,soc in (('ap','bk7258_ap'),('cp','bk7258')):
            with self.subTest(core=core):
                header=(PROJECT/f'{core}/config/{soc}/usr_gpio_cfg.h').read_text().replace('#pragma once','')
                tokens=set(re.findall(r'\bGPIO_[A-Z0-9_]+\b',header+fixture))|set(devices)
                tokens-={'GPIO_DEFAULT_DEV_CONFIG','GPIO_DEFAULT_SET_SUPPORT'}
                fixed={'GPIO_INIT_DISABLE':0,'GPIO_INIT_ENABLE':1,
                       'GPIO_SECOND_FUNC_DISABLE':0,'GPIO_SECOND_FUNC_ENABLE':1,
                       'GPIO_DEV_INVALID':0}
                macros='\n'.join(f'#define {t} '+str(fixed.get(t,
                         int(t[5:]) if t[5:].isdigit() else 100+i))
                         for i,t in enumerate(sorted(tokens)))
                expected=','.join(devices)
                run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#define CONFIG_LCD_SPI_GC9D01 1
#define CONFIG_QSPI_LINE_MODE 1
#define BK_OK 0
#define HAL_LOGV(...) ((void)0)
#define gpio_hal_output_enable(...) ((void)0)
#define gpio_hal_input_enable(...) ((void)0)
#define gpio_hal_pull_enable(...) ((void)0)
#define gpio_hal_pull_up_enable(...) ((void)0)
#define gpio_hal_disable_interrupt(...) ((void)0)
#define gpio_hal_enable_interrupt(...) ((void)0)
#define gpio_hal_set_int_type(...) ((void)0)
#define gpio_hal_set_output_value(...) ((void)0)
#define gpio_hal_set_capacity(...) ((void)0)
#define gpio_hal_func_unmap(h,p) (mapped[p]=0)
#define gpio_hal_func_map(h,p,d) (mapped[p]=(d))
typedef int bk_err_t;
typedef int gpio_hal_t;
typedef struct {unsigned gpio_id,second_func_en,second_func_dev,io_mode,pull_mode,
 int_en,int_type,low_power_io_ctrl,driver_capacity,gpio_init,gpio_time_sharing_multiplex;} gpio_default_map_t;
static unsigned mapped[64];
'''+macros+'\n'+header+'\n'+fixture+r'''
int main(void) {
 assert(gpio_hal_default_map_init(NULL)==BK_OK);
 unsigned pins[]={27,29,30,31,32,33,34,35,36,37,38,39};
 unsigned expected[]={'''+expected+r'''};
 for(unsigned i=0;i<12;i++) assert(mapped[pins[i]]==expected[i]);
 /* Reset, buttons, LEDs, power and serial are not driven by the camera table. */
 unsigned untouched[]={0,1,8,10,11,12,13,28,40,41,49,50,52};
 for(unsigned i=0;i<13;i++) assert(mapped[untouched[i]]==0);
}
''')

    def test_sdk_gpio_admission_allows_board_startup(self):
        fixture=(ROOT/'tools/tests/fixtures/bk7258_gpio_admission.c').read_text()
        manifest=json.loads(BOARD_MANIFEST.read_text(encoding='utf-8'))
        btn_pins=[b['pin'] for b in manifest['sdk_managed']['buttons']]
        self.assertEqual(btn_pins, [12, 13, 8])
        for core, soc in (('ap','bk7258_ap'),('cp','bk7258')):
            with self.subTest(core=core):
                header=(PROJECT/f'{core}/config/{soc}/usr_gpio_cfg.h').read_text()
                tokens=set(re.findall(r'\bGPIO_[A-Z0-9_]+\b', header))
                tokens.discard('GPIO_DEFAULT_DEV_CONFIG')
                macros='\n'.join(f'#define {t} '+(t[5:] if t[5:].isdigit() else '0')
                                 for t in sorted(tokens))
                run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define CONFIG_LCD_SPI_GC9D01 1
#define CONFIG_QSPI_LINE_MODE 1
#define BK_OK 0
#define BK_ERR_GPIO_INVALID_OPERATE -9
#define CONFIG_GPIO_DEFAULT_SET_SUPPORT 1
#define GPIO_LOGW(...) ((void)0)
#define gpio_hal_output_enable(...) ((void)0)
#define gpio_hal_input_enable(...) ((void)0)
#define gpio_hal_pull_enable(...) ((void)0)
#define gpio_hal_disable_interrupt(...) ((void)0)
#define gpio_hal_func_unmap(...) ((void)0)
typedef int gpio_id_t;
typedef int bk_err_t;
typedef struct {int gpio_id,a,b,c,d,e,f,g,h,i,j;} gpio_default_map_t;
''' + macros+'\n'+header.replace('#pragma once','')+'\n'+fixture+r'''
int main(void) {
 int pins[]={8,12,13,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,49,50,52};
 for(unsigned i=0;i<sizeof(pins)/sizeof(pins[0]);i++) assert(gpio_dev_unmap(pins[i])==BK_OK);
 assert(gpio_dev_unmap(63)==BK_ERR_GPIO_INVALID_OPERATE);
}
''')

    def test_native_packaged_image_keeps_selected_board_identity(self):
        tool = ROOT / 'platforms/beken/tools/build_identity.py'
        for board in ('mgkfb-bk7258', 'lckfb-bk7258'):
            with self.subTest(board=board), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                counter = root / 'BUILD_NUMBER'
                counter.write_text('0\n')
                subprocess.run([sys.executable, str(tool), 'prepare', str(root),
                                '1.0.1', 'abcdef', str(counter), 'development',
                                'Board identity regression', board], check=True)
                elf = root / 'app.elf'
                elf.write_bytes(b'1.0.1+build.1')
                elf.with_suffix('.bin').write_bytes(b'firmware')
                (root / 'partitions').mkdir()
                (root / 'partitions/bk_package.json').write_text(json.dumps({
                    'crc_enable': False, 'section': [
                        {'firmware': 'app1.bin', 'start_addr': '0x0'}]}))
                image = root / 'all-app.bin'
                image.write_bytes(b'firmware')
                subprocess.run([sys.executable, str(tool), 'finalize', str(root),
                                str(image), str(elf)], check=True, capture_output=True)
                identity = json.loads((root / 'build_identity.json').read_text())
                self.assertEqual(identity['board_id'], board)
                self.assertEqual(identity['flash_file'], f'{board}-1.0.1+build.1-all-app.bin')
                self.assertEqual((root / identity['flash_file']).read_bytes(), image.read_bytes())
                self.assertEqual(len(list(root.glob('*-all-app.bin'))), 1)

    def test_amplifier_controls_only_its_mute_and_shared_rail(self):
        import generate_3_0_config as gen
        manifest = json.loads(BOARD_MANIFEST.read_text(encoding='utf-8'))
        amp = manifest['sdk_managed']['audio']['amp']
        self.assertEqual(amp, {
            'kind': 'enable_gpio',
            'enable_pin': 50,
            'enable_active_low': False,
            'shared_power_pin': 52,
        })
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            files = gen.render(ROOT, BOARD_MANIFEST, ROOT / 'products/companion/product.json')
            for name, content in files.items():
                (tmp / name).write_bytes(content)
            managed = (tmp / 'xiaotai_sdk_managed.h').read_text(encoding='utf-8')
            self.assertIn('#define XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN 50', managed)
            self.assertIn('#define XIAOTAI_SDK_AUDIO_AMP_ENABLE_ACTIVE_LOW 0', managed)
            self.assertIn('#define XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN 52', managed)
            driver = tmp / 'check_amp.c'
            driver.write_text(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pcm.h"
#include "beken_hooks.h"
extern const xiaotai_board_ops_t xiaotai_beken_sdk_ops;
struct xiaotai_gpio { uint32_t pin; bool open; };
struct xiaotai_stream { bool open; };
static struct xiaotai_gpio s_gpio[64];
static uint32_t s_level[64];
static struct xiaotai_stream s_pcm;
static xiaotai_err_t g_open(uint32_t pin, uint32_t dir, uint32_t init, uint32_t ms, xiaotai_gpio_t **out) {
    (void)dir; (void)ms;
    assert(pin == 50U || pin == 52U);
    assert(pin != 52U || init == 1U);
    s_gpio[pin] = (struct xiaotai_gpio){.pin = pin, .open = true};
    s_level[pin] = init ? 1U : 0U;
    *out = &s_gpio[pin];
    return XIAOTAI_OK;
}
static xiaotai_err_t g_write(xiaotai_gpio_t *h, uint32_t lv, uint32_t ms) {
    (void)ms;
    assert(h && (h->pin == 50U || (h->pin == 52U && lv == 1U)));
    s_level[h->pin] = lv ? 1U : 0U;
    return XIAOTAI_OK;
}
static xiaotai_err_t g_close(xiaotai_gpio_t *h) {
    assert(h && h->pin == 50U);
    h->open = false;
    return XIAOTAI_OK;
}
static const xiaotai_gpio_ops_t s_gpio_ops = {.open = g_open, .write = g_write, .close = g_close};
static xiaotai_err_t p_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **o, uint32_t *a) {
    (void)c; *a = 4U; s_pcm.open = true; *o = &s_pcm; return XIAOTAI_OK;
}
static xiaotai_err_t p_submit(xiaotai_stream_t *s, const uint8_t *in, const xiaotai_buffer_t *info,
                              const uint8_t *ref, uint8_t *out, uint32_t cap, xiaotai_job_t **job) {
    (void)s; (void)in; (void)info; (void)ref; (void)out; (void)cap; (void)job; return XIAOTAI_OK;
}
static xiaotai_err_t p_wait(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *res, uint32_t *prod) {
    (void)j; (void)ms; if (res) *res = XIAOTAI_OK; if (prod) *prod = 0U; return XIAOTAI_OK;
}
static xiaotai_err_t p_close(xiaotai_stream_t *s, uint32_t ms) { (void)ms; s->open = false; return XIAOTAI_OK; }
static const xiaotai_stream_ops_t s_pcm_ops = {.open = p_open, .submit = p_submit, .wait = p_wait, .close = p_close};
const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id) {
    static const xiaotai_chip_cap_t caps[] = {
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_GPIO, 1, 0, 0, 0, 0, sizeof(s_gpio_ops), &s_gpio_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_PCM, 1, 0, 0, XIAOTAI_PCM_PLAYBACK, 0, sizeof(s_pcm_ops), &s_pcm_ops},
    };
    for (size_t i = 0; i < 2; ++i) if (caps[i].id == id) return &caps[i];
    return NULL;
}
xiaotai_err_t xiaotai_beken_dual_eye_panel_init(uint32_t a, int b, int c, uint32_t d, int e, int f) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *s) { (void)s; return XIAOTAI_OK; }
void *xiaotai_mem_alloc(xiaotai_mem_kind_t k, size_t n) { (void)k; return malloc(n); }
void xiaotai_mem_free(void *p) { free(p); }
void xiaotai_delay_ms(uint32_t ms) { (void)ms; }
int64_t xiaotai_time_us(void) { return 0; }
bool xiaotai_log_enabled(uint8_t level, const char *tag) { (void)level; (void)tag; return false; }
xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *m) { (void)m; return XIAOTAI_OK; }
bool xiaotai_mutex_lock(xiaotai_mutex_t *m, uint32_t ms) { (void)m; (void)ms; return true; }
void xiaotai_mutex_unlock(xiaotai_mutex_t *m) { (void)m; }
int main(void) {
    const xiaotai_audio_output_t *aout = xiaotai_beken_sdk_ops.audio_output(xiaotai_beken_sdk_ops.ctx, 0U);
    assert(aout != NULL);
    assert(aout->open(aout->self) == XIAOTAI_OK);
    assert(s_level[52] == 1U && s_level[50] == 0U);
    assert(aout->set_enabled(aout->self, true) == XIAOTAI_OK && s_level[50] == 1U && s_level[52] == 1U);
    assert(aout->set_enabled(aout->self, false) == XIAOTAI_OK && s_level[50] == 0U && s_level[52] == 1U);
    assert(aout->close(aout->self) == XIAOTAI_OK && s_level[50] == 0U && s_level[52] == 1U);
    return 0;
}
''', encoding='utf-8')
            subprocess.run([
                'cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                str(driver),
                str(ROOT / 'hal/beken/beken_sdk_ops.c'),
                str(ROOT / 'hal/beken/dual_eye_split.c'),
                '-I', str(tmp),
                '-I', str(ROOT / 'hal/beken'),
                '-I', str(ROOT / 'hal/include'),
                '-I', str(ROOT / 'port/include'),
                '-I', str(ROOT / 'port/host/include'),
                '-o', str(tmp / 'check_amp'),
            ], check=True)
            subprocess.run([str(tmp / 'check_amp')], check=True)

    def test_key_debounce_double_long_boot_hold_and_clock_wrap(self):
        header = (ROOT/'product/interaction/include/xiaotai_key_gesture.h').read_text()
        source = (ROOT/'product/interaction/src/xiaotai_key_gesture.c').read_text()
        run_c('#include <assert.h>\n' + header.replace('#pragma once', '') +
              source.replace('#include "xiaotai_key_gesture.h"', '') + r'''
static unsigned counts[4];
static uint32_t now;
static xiaotai_key_gesture_t key;
static void sample(bool released, unsigned n) {
 for(unsigned i=0;i<n;i++) { now+=20; counts[xiaotai_key_sample(&key,released,now)]++; }
}
static void reset(uint32_t t) { key=(xiaotai_key_gesture_t){0}; now=t;
 for(unsigned i=0;i<4;i++) counts[i]=0; }
int main(void) {
 reset(0); sample(false,60); sample(true,30);
 assert(counts[1]+counts[2]+counts[3]==0); /* boot-held release is not a click */
 sample(false,1);sample(true,1);sample(false,1);sample(true,25);
 assert(counts[1]+counts[2]+counts[3]==0); /* bounce */
 sample(false,5); sample(true,25); assert(counts[XIAOTAI_KEY_SHORT]==1);
 reset(0);sample(true,4);sample(false,5);sample(true,5);sample(false,5);sample(true,25);
 assert(counts[XIAOTAI_KEY_DOUBLE]==1 && counts[XIAOTAI_KEY_SHORT]==0);
 reset(0);sample(true,4);sample(false,70);sample(true,25);
 assert(counts[XIAOTAI_KEY_LONG]==1 && counts[XIAOTAI_KEY_SHORT]==0);
 reset(UINT32_MAX-100);sample(true,4);sample(false,5);sample(true,25);
 assert(counts[XIAOTAI_KEY_SHORT]==1);
}
''')

    def test_selected_cmake_sources_are_platform_and_mgkfb_only(self):
        import generate_3_0_config as gen
        self.assertFalse((ROOT / 'firmware/beken/bk7258/mgkfb-bk7258-xiaotai').exists())
        self.assertFalse((ROOT / 'boards/mgkfb/bk7258/board_camera.c').exists())
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            files = gen.render(ROOT, BOARD_MANIFEST, ROOT / 'products/companion/product.json')
            code = files['xiaotai_board_gen.c'].decode('ascii')
            sdk = files['xiaotai_sdk_managed.h'].decode('ascii')
            cmake = files['xiaotai_3_0.cmake'].decode('utf-8')
            self.assertIn('.model = "mgkfb-bk7258"', code)
            self.assertIn('.output = get_output,', code)
            self.assertNotIn('.touch =', code)
            self.assertIn('XIAOTAI_SDK_DISPLAY_LEFT_BUS 1', sdk)
            self.assertIn('XIAOTAI_SDK_DISPLAY_RIGHT_BUS 0', sdk)
            self.assertNotIn('XIAOTAI_SDK_DISPLAY_SPI_ID', sdk)
            self.assertNotIn('XIAOTAI_SDK_TOUCH_ADDRESS', sdk)
            self.assertIn('set(XIAOTAI_GENERATED_BOARD ON)', cmake)
            self.assertIn('set(XIAOTAI_SDK_MANAGED ON)', cmake)

    def test_lckfb_v2_camera_rotation_reaches_hal_descriptor_end_to_end(self):
        import generate_3_0_config as gen
        video_src = (ROOT / 'core/media/src/video.c').read_text(encoding='utf-8')
        self.assertIn('camera->desc.rotation < 4 ? camera->desc.rotation * 90 : 0', video_src)
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            files = gen.render(
                ROOT,
                ROOT / 'boards/lckfb/bk7258/board.json',
                ROOT / 'products/companion/product.json',
            )
            for name, content in files.items():
                (tmp / name).write_bytes(content)
            managed = (tmp / 'xiaotai_sdk_managed.h').read_text(encoding='utf-8')
            product_cfg = (tmp / 'xiaotai_product_config.h').read_text(encoding='utf-8')
            self.assertIn('#define XIAOTAI_SDK_CAMERA_ROTATION 1', managed)
            self.assertIn('#define XIAOTAI_BOARD_ID               "lckfb-bk7258"', product_cfg)
            driver = tmp / 'check_rotation.c'
            driver.write_text(r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "beken_hooks.h"
extern const xiaotai_board_ops_t xiaotai_beken_sdk_ops;
const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id) { (void)id; return NULL; }
xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *s) { (void)s; return XIAOTAI_OK; }
void *xiaotai_mem_alloc(xiaotai_mem_kind_t k, size_t n) { (void)k; return malloc(n); }
void xiaotai_mem_free(void *p) { free(p); }
void xiaotai_delay_ms(uint32_t ms) { (void)ms; }
int64_t xiaotai_time_us(void) { return 0; }
bool xiaotai_log_enabled(uint8_t level, const char *tag) { (void)level; (void)tag; return false; }
xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *m) { (void)m; return XIAOTAI_OK; }
bool xiaotai_mutex_lock(xiaotai_mutex_t *m, uint32_t ms) { (void)m; (void)ms; return true; }
void xiaotai_mutex_unlock(xiaotai_mutex_t *m) { (void)m; }
int main(void) {
    const xiaotai_camera_t *cam = xiaotai_beken_sdk_ops.camera(xiaotai_beken_sdk_ops.ctx, 0U);
    assert(cam != NULL);
    unsigned deg = cam->desc.rotation < 4U ? cam->desc.rotation * 90U : 0U;
    printf("%u %u\n", (unsigned)cam->desc.rotation, deg);
    return 0;
}
''', encoding='utf-8')
            subprocess.run([
                'cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                str(driver),
                str(ROOT / 'hal/beken/beken_sdk_ops.c'),
                str(ROOT / 'hal/drivers/st7789/st7789.c'),
                str(ROOT / 'hal/drivers/ft6336/ft6336.c'),
                '-I', str(tmp),
                '-I', str(ROOT / 'hal/beken'),
                '-I', str(ROOT / 'hal/include'),
                '-I', str(ROOT / 'port/include'),
                '-I', str(ROOT / 'port/host/include'),
                '-I', str(ROOT / 'hal/drivers/include'),
                '-I', str(ROOT / 'hal/drivers/st7789'),
                '-I', str(ROOT / 'hal/drivers/ft6336'),
                '-o', str(tmp / 'check_rotation'),
            ], check=True)
            out = subprocess.check_output([str(tmp / 'check_rotation')], text=True).strip()
            self.assertEqual(out, '1 90')

    def test_board_selects_shared_v2_smp_project(self):
        boards = load_boards(ROOT)
        board = next(b for b in boards if b.id == 'mgkfb-bk7258')
        self.assertEqual(board.data['platform'], 'beken')
        self.assertEqual(board.data['schema_version'], 2)
        self.assertEqual(board.project_dir, 'firmware/beken/app')
        data = json.loads(BOARD_MANIFEST.read_text(encoding='utf-8'))
        self.assertEqual(data['sdk'], {'name': 'bk_avdk_smp', 'version': 'release/v3.1.1.10'})
        variant, = data["variants"]
        self.assertEqual(variant["name"], "default")
        self.assertTrue(variant["default"])
        self.assertEqual(data["peripherals"]["display"]["count"], 2)
        self.assertEqual((data["peripherals"]["display"]["width"], data["peripherals"]["display"]["height"]), (320, 160))
        self.assertEqual(data["peripherals"]["touch"], {"presence": "absent"})
        self.assertEqual([k["name"] for k in data["keys"]], ["main", "vol_up", "vol_down", "reset"])
        self.assertNotIn('touch', data['capabilities'])
        self.assertIn('buttons', data['capabilities'])
        self.assertIn('camera-h264', data['capabilities'])
        self.assertEqual(str(read_board_version(ROOT, board.id)),
                         (ROOT / 'VERSION').read_text(encoding='utf-8').strip())
        result = subprocess.run([sys.executable, str(ROOT/'tools/build.py'),
            '--board', board.id, '--product', 'products/companion/product.json', '--dry-run'],
            capture_output=True, encoding='utf-8')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(str(Path('firmware/beken/app')), result.stdout)
        self.assertIn(str(BOARD_MANIFEST.resolve()), result.stdout)

    def test_native_configuration_does_not_claim_lckfb_pins_or_screen(self):
        sys.path.insert(0, str(PROJECT / 'tools'))
        import render_kconfig
        with tempfile.TemporaryDirectory() as tmp:
            out_ap = Path(tmp) / 'ap.config'
            out_cp = Path(tmp) / 'cp.config'
            render_kconfig.render(
                BOARD_MANIFEST,
                PROJECT / 'ap/config/bk7258_ap/config',
                PROJECT / 'cp/config/bk7258/config',
                out_ap,
                out_cp,
            )
            ap_config = out_ap.read_text(encoding='utf-8')
            cp_config = out_cp.read_text(encoding='utf-8')
            self.assertIn('CONFIG_SOC_SMP=y', ap_config)
            self.assertIn('# CONFIG_SOC_SMP is not set', cp_config)
            for cfg in (ap_config, cp_config):
                self.assertNotIn('\nCONFIG_TP=y', cfg)
                self.assertNotIn('\nCONFIG_LDO3V3_CTRL_GPIO=13\n', cfg)
                self.assertIn('CONFIG_LDO3V3_CTRL_GPIO=52', cfg)
                self.assertIn('CONFIG_BSSID_CONNECT=y', cfg)
            self.assertIn('\nCONFIG_LCD_SPI=y', ap_config)
            self.assertNotIn('\nCONFIG_LCD_SPI=y', cp_config)
            self.assertIn('CONFIG_LCD_SPI_GC9D01=y', ap_config)
            self.assertIn('# CONFIG_LCD_SPI_ST7789V2 is not set', ap_config)
            self.assertIn('CONFIG_DVP_CTRL_POWER_GPIO_ID=49', ap_config)
            self.assertIn('CONFIG_DVP_GC2145=y', ap_config)
            self.assertIn('# CONFIG_DVP_GC0308 is not set', ap_config)

    def test_dvp_reset_and_dma_guard_patch_sequence_and_safety(self):
        patches_dir = ROOT / 'platforms/beken/tools/patches'
        patch_path = patches_dir / 'bk-avdk-dvp-reset-and-dma-guard.patch'
        self.assertTrue(patch_path.is_file(), f'missing patch {patch_path}')
        build_sh = (ROOT / 'platforms/beken/tools/build.sh').read_text(encoding='utf-8')
        self.assertIn('tools/patches/bk-avdk-dvp-reset-and-dma-guard.patch', build_sh)
        patch_text = patch_path.read_text(encoding='utf-8')
        self.assertIn('+        rtos_delay_milliseconds(10);', patch_text)
        self.assertIn('     dvp_camera_mclk_enable(config->clk_source);', patch_text)
        self.assertIn('+    dvp_sensor_reset(config->pwdn_pin, config->reset_pin);', patch_text)
        self.assertLess(
            patch_text.index('     dvp_camera_mclk_enable(config->clk_source);'),
            patch_text.index('+    dvp_sensor_reset(config->pwdn_pin, config->reset_pin);'),
        )
        self.assertIn('+    dvp_handle->dma_channel = DMA_ID_MAX;', patch_text)
        self.assertIn('+    dvp_handle->yuv_config.dma_collect_yuv = DMA_ID_MAX;', patch_text)
        self.assertIn('+        if (handle->dma_channel < DMA_ID_MAX)', patch_text)
        self.assertIn('+            if (handle->yuv_config.dma_collect_yuv < DMA_ID_MAX)', patch_text)

        # Verify 2-round stacked git apply + --reverse --check idempotency on a minimal
        # BK-AVDK 398cab28 bk_dvp.c fixture across all 3 DVP patches in build.sh order,
        # and compile-run the actual patched C functions extracted from the patched fixture.
        bk_dvp_base = (
            "static bk_err_t dvp_camera_deinit(dvp_driver_handle_t *handle)\n"
            "{\n"
            "    uint16_t format = handle->config->img_format;\n"
            "\n"
            "    if (format != IMAGE_YUV)\n"
            "    {\n"
            "        bk_dma_stop(handle->dma_channel);\n"
            "        bk_dma_deinit(handle->dma_channel);\n"
            "\n"
            "        if (format & IMAGE_H264)\n"
            "        {\n"
            "            bk_dma_free(DMA_DEV_H264, handle->dma_channel);\n"
            "            if (handle->encode_frame)\n"
            "            {\n"
            "                handle->callback->complete(IMAGE_H264, handle->encode_frame, DVP_FRAME_ERR);\n"
            "                handle->encode_frame = NULL;\n"
            "            }\n"
            "        }\n"
            "\n"
            "        if (format & IMAGE_MJPEG)\n"
            "        {\n"
            "            bk_dma_free(DMA_DEV_JPEG, handle->dma_channel);\n"
            "            if (handle->encode_frame)\n"
            "            {\n"
            "                handle->callback->complete(IMAGE_MJPEG, handle->encode_frame, DVP_FRAME_ERR);\n"
            "                handle->encode_frame = NULL;\n"
            "            }\n"
            "        }\n"
            "\n"
            "        if ((format & IMAGE_YUV) && format != IMAGE_YUV)\n"
            "        {\n"
            "            bk_dma_stop(handle->yuv_config.dma_collect_yuv);\n"
            "            bk_dma_deinit(handle->yuv_config.dma_collect_yuv);\n"
            "            bk_dma_free(DMA_DEV_DTCM, handle->yuv_config.dma_collect_yuv);\n"
            "            os_memset(&handle->yuv_config, 0, sizeof(encode_yuv_config_t));\n"
            "        }\n"
            "    }\n"
            "\n"
            "    return BK_OK;\n"
            "}\n"
            "\n"
            "static void dvp_sensor_reset(uint8_t pwdn_pin, uint8_t reset_pin)\n"
            "{\n"
            "    if (reset_pin != 0xFF)\n"
            "    {\n"
            "        gpio_dev_unmap(reset_pin);\n"
            "        bk_gpio_enable_output(reset_pin);\n"
            "        bk_gpio_set_output_low(reset_pin);\n"
            "        bk_gpio_set_output_high(reset_pin);\n"
            "        rtos_delay_milliseconds(10);\n"
            "    }\n"
            "}\n"
            "\n"
            "const dvp_sensor_config_t *bk_dvp_detect(bk_dvp_config_t *config)\n"
            "{\n"
            "    i2c_config_t i2c_config = {0};\n"
            "    const dvp_sensor_config_t *sensor = NULL;\n"
            "\n"
            "    // step 1: power on sensor\n"
            "    dvp_sensor_reset(config->pwdn_pin, config->reset_pin);\n"
            "\n"
            "    // step 2: map dvp io by config\n"
            "#ifndef CONFIG_GPIO_DEFAULT_SET_SUPPORT\n"
            "    dvp_camera_io_init(&config->io_config);\n"
            "#endif\n"
            "\n"
            "    // step 3: enable dvp input xclk\n"
            "    dvp_camera_mclk_enable(config->clk_source);\n"
            "\n"
            "    // step 4: init i2c\n"
            "    i2c_config.baud_rate = config->i2c_config.baud_rate;\n"
            "    i2c_config.addr_mode = I2C_ADDR_MODE_7BIT;\n"
            "    bk_i2c_init(config->i2c_config.id, &i2c_config);\n"
            "\n"
            "    // step 5: detect sensor\n"
            "    sensor = bk_dvp_get_sensor_auto_detect();\n"
            "    return sensor;\n"
            "}\n"
            "\n"
            "bk_err_t bk_dvp_open(camera_handle_t *handle, bk_dvp_config_t *cfg, const bk_dvp_callback_t *cb, uint8_t *encode_buffer)\n"
            "{\n"
            "    dvp_driver_handle_t *dvp_handle = (dvp_driver_handle_t *)os_malloc(sizeof(dvp_driver_handle_t));\n"
            "    if (dvp_handle == NULL)\n"
            "    {\n"
            "        return BK_FAIL;\n"
            "    }\n"
            "\n"
            "    os_memset(dvp_handle, 0, sizeof(dvp_driver_handle_t));\n"
            "\n"
            "    dvp_handle->config = cfg;\n"
            "    dvp_handle->callback = cb;\n"
            "    dvp_handle->encode_buffer = encode_buffer;\n"
            "\n"
            "    // step 6: init dvp camera sensor register\n"
            "    dvp_handle->sensor->init();\n"
            "    dvp_handle->sensor->set_ppi((dvp_handle->config->width << 16) | dvp_handle->config->height);\n"
            "    dvp_handle->sensor->set_fps(dvp_handle->config->fps);\n"
            "\n"
            "    LOGD(\"dvp open success %d X %d, %d, %X\\n\", dvp_handle->config->width, dvp_handle->config->height,\n"
            "        dvp_handle->config->fps, dvp_handle->config->img_format);\n"
            "    *handle = dvp_handle;\n"
            "    return BK_OK;\n"
            "error:\n"
            "    dvp_camera_deinit(dvp_handle);\n"
            "    return BK_FAIL;\n"
            "}\n"
        )
        rel = 'ap/components/bk_dvp/src/bk_dvp.c'
        dvp_patches = [
            patches_dir / 'bk-avdk-dvp-sccb-diagnostics.patch',
            patches_dir / 'bk-avdk-dvp-voip-qvga.patch',
            patch_path,
        ]
        with tempfile.TemporaryDirectory() as td:
            td = Path(td)
            dst = td / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(bk_dvp_base, encoding='utf-8')
            for _ in range(2):
                for p in dvp_patches:
                    probe = subprocess.run(
                        ['git', 'apply', '--check', '--ignore-whitespace', '--include', rel, str(p)],
                        cwd=td, capture_output=True, text=True,
                    )
                    if probe.returncode == 0:
                        subprocess.run(
                            ['git', 'apply', '--ignore-whitespace', '--include', rel, str(p)],
                            cwd=td, check=True, capture_output=True, text=True,
                        )
                    else:
                        rev = subprocess.run(
                            ['git', 'apply', '--reverse', '--check', '--ignore-whitespace', '--include', rel, str(p)],
                            cwd=td, capture_output=True, text=True,
                        )
                        self.assertEqual(rev.returncode, 0, f'patch {p.name} not idempotent: {probe.stderr} / {rev.stderr}')
            patched_src = dst.read_text(encoding='utf-8')

        # Replay the actual patched dvp_camera_deinit / dvp_sensor_reset / bk_dvp_detect
        # from the patched fixture with BK7258 SDK DMA_ID_MAX == 16.
        deinit_fn = function(patched_src, 'dvp_camera_deinit')
        reset_fn = function(patched_src, 'dvp_sensor_reset')
        detect_fn = function(patched_src, 'bk_dvp_detect')
        self.assertIn('dvp_handle->dma_channel = DMA_ID_MAX;', patched_src)
        self.assertIn('dvp_handle->yuv_config.dma_collect_yuv = DMA_ID_MAX;', patched_src)
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define BK_OK 0
#define BK_FAIL -1
#define DMA_ID_MAX 16U
#define DMA_ID_8 8U
#define IMAGE_YUV 1U
#define IMAGE_MJPEG 2U
#define IMAGE_H264 4U
#define DMA_DEV_H264 1U
#define DMA_DEV_JPEG 2U
#define DMA_DEV_DTCM 3U
#define DVP_FRAME_ERR -1
#define I2C_ADDR_MODE_7BIT 0
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#define os_memset memset
typedef int bk_err_t;
typedef uint8_t gpio_id_t;
typedef struct { uint32_t baud_rate; int addr_mode; } i2c_config_t;
typedef struct { uint8_t id; uint32_t baud_rate; uint8_t scl_pin; uint8_t sda_pin; } dvp_i2c_cfg_t;
typedef struct { int dummy; } bk_dvp_io_config_t;
typedef struct {
    uint16_t img_format;
    uint8_t pwdn_pin;
    uint8_t reset_pin;
    unsigned clk_source;
    bk_dvp_io_config_t io_config;
    dvp_i2c_cfg_t i2c_config;
} bk_dvp_config_t;
typedef struct { uint8_t dma_collect_yuv; } encode_yuv_config_t;
typedef struct { void (*complete)(uint16_t fmt, void *frame, int status); } bk_dvp_callback_t;
typedef struct {
    bk_dvp_config_t *config;
    const bk_dvp_callback_t *callback;
    uint8_t dma_channel;
    void *encode_frame;
    encode_yuv_config_t yuv_config;
} dvp_driver_handle_t;
typedef struct { const char *name; } dvp_sensor_config_t;
static unsigned seq, io_seq, mclk_seq, reset_low_seq, reset_high_seq, delay_after_low_ms;
static bool reset_is_low;
static unsigned dma_stop_calls[DMA_ID_MAX], dma_deinit_calls[DMA_ID_MAX], dma_free_calls[DMA_ID_MAX];
static void gpio_dev_unmap(uint8_t p) { (void)p; }
static void bk_gpio_enable_output(uint8_t p) { (void)p; }
static void bk_gpio_set_output_low(uint8_t p) { (void)p; reset_is_low = true; reset_low_seq = ++seq; }
static void bk_gpio_set_output_high(uint8_t p) { (void)p; reset_is_low = false; reset_high_seq = ++seq; }
static int bk_gpio_get_input(gpio_id_t p) { (void)p; return 1; }
static void rtos_delay_milliseconds(unsigned ms) { if (reset_is_low) delay_after_low_ms += ms; }
static void dvp_camera_io_init(bk_dvp_io_config_t *io) { (void)io; io_seq = ++seq; }
static void dvp_camera_mclk_enable(unsigned clk) { (void)clk; mclk_seq = ++seq; }
static bk_err_t bk_i2c_init(uint8_t id, const i2c_config_t *c) { (void)id; (void)c; return BK_OK; }
static const dvp_sensor_config_t *bk_dvp_get_sensor_auto_detect(void) { return NULL; }
static void bk_dma_stop(unsigned ch) { assert(ch < DMA_ID_MAX); ++dma_stop_calls[ch]; }
static void bk_dma_deinit(unsigned ch) { assert(ch < DMA_ID_MAX); ++dma_deinit_calls[ch]; }
static void bk_dma_free(unsigned dev, unsigned ch) { (void)dev; assert(ch < DMA_ID_MAX); ++dma_free_calls[ch]; }
''' + deinit_fn + '\n' + reset_fn + '\n' + detect_fn + r'''
int main(void) {
    bk_dvp_config_t cfg = {
        .img_format = IMAGE_H264, .pwdn_pin = 0xFF, .reset_pin = 28, .clk_source = 24,
        .i2c_config = {.id = 2, .baud_rate = 100000, .scl_pin = 42, .sda_pin = 43},
    };
    /* 1. Patched bk_dvp_detect(): io_init -> MCLK enabled -> reset LOW >= 10ms -> reset HIGH. */
    assert(bk_dvp_detect(&cfg) == NULL);
    assert(io_seq > 0 && io_seq < mclk_seq && mclk_seq < reset_high_seq);
    assert(reset_low_seq < reset_high_seq && delay_after_low_ms >= 10);
    /* 2. Probe failure before DMA allocation (dma_channel == DMA_ID_MAX == 16) must NEVER touch DMA0. */
    dvp_driver_handle_t h;
    memset(&h, 0, sizeof(h));
    h.config = &cfg;
    h.dma_channel = DMA_ID_MAX;
    h.yuv_config.dma_collect_yuv = DMA_ID_MAX;
    assert(dvp_camera_deinit(&h) == BK_OK);
    assert(dma_stop_calls[0] == 0 && dma_deinit_calls[0] == 0 && dma_free_calls[0] == 0);
    /* 3. Allocated DMA_ID_8 IS stopped/deinited/freed exactly once, and idempotent on retry. */
    h.dma_channel = DMA_ID_8;
    assert(dvp_camera_deinit(&h) == BK_OK);
    assert(dma_stop_calls[DMA_ID_8] == 1 && dma_deinit_calls[DMA_ID_8] == 1 && dma_free_calls[DMA_ID_8] == 1);
    assert(h.dma_channel == DMA_ID_MAX);
    assert(dvp_camera_deinit(&h) == BK_OK);
    assert(dma_stop_calls[DMA_ID_8] == 1 && dma_stop_calls[0] == 0);
    return 0;
}
''')


if __name__ == '__main__':
    unittest.main()
