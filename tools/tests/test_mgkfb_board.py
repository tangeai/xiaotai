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
                '-o', str(tmp / 'check_amp'),
            ], check=True)
            subprocess.run([str(tmp / 'check_amp')], check=True)

    def test_status_and_incoming_call_use_board_indicator(self):
        source=(ROOT/'platforms/beken/src/xiaotai_headless_ui.c').read_text()
        # Compile the production presentation entry points, not a second state machine.
        names=['xiaotai_ui_init','xiaotai_ui_show_status',
               'xiaotai_ui_refresh_verification_countdown', 'xiaotai_ui_probe_lcd']
        funcs='\n'.join(function(source,name) for name in names)
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdatomic.h>
#define BK_LOGI(...) ((void)0)
static atomic_uint s_indicator;
static unsigned now;
static bool red,green;
static int xiaotai_board_indicator_init(void){return 0;}
static int xiaotai_board_indicator_set(bool r,bool g){red=r;green=g;return 0;}
static unsigned rtos_get_time(void){return now;}
''' + funcs + r'''
int main(void) {
 (void)s_indicator;
 assert(xiaotai_ui_init()==0 && xiaotai_ui_probe_lcd()==NULL);
 xiaotai_ui_show_status("READY");xiaotai_ui_refresh_verification_countdown();
 assert(green && !red);
 xiaotai_ui_show_status("VOIP CALL");now=250;xiaotai_ui_refresh_verification_countdown();
 assert(red && green);
 now=500;xiaotai_ui_refresh_verification_countdown();assert(!red && green);
 xiaotai_ui_show_status("ERROR");xiaotai_ui_refresh_verification_countdown();assert(red && !green);
}
''')

    def test_real_key_worker_delivers_each_volume_click_without_double_window(self):
        gesture=(ROOT/'product/interaction/src/xiaotai_key_gesture.c').read_text()
        worker=(ROOT/'platforms/beken/src/xiaotai_key_input.c').read_text()
        sources='\n'.join(re.sub(r'^#include.*$','',x,flags=re.M) for x in (gesture,worker))
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <setjmp.h>
#include <stddef.h>
#include "xiaotai_key_gesture.h"
#include "xiaotai_button.h"
#define BK_LOGD(...) ((void)0)
#define BK_LOGI(...) ((void)0)
#define BK_ERR_PARAM -1
#define BK_ERR_BUSY -2
#define BK_OK 0
typedef void *beken_thread_t;
typedef void *beken_thread_arg_t;
static uint32_t now;
static jmp_buf done;
static void (*task)(beken_thread_arg_t);
static unsigned up,down,primary_double,first_up;
static unsigned rtos_get_time(void){return now;}
static void rtos_delay_milliseconds(unsigned ms){now+=ms;if(now>=1400)longjmp(done,1);}
static int xiaotai_board_button_init(void){return 0;}
static bool xiaotai_board_key_released(unsigned i){
 bool press=(now>=100 && now<200)||(now>=280 && now<380);
 if(i==1)press=press||(now>=600 && now<700);
 if(i==2)press=press||(now>=1000 && now<1100);
 return !press;
}
static int rtos_create_thread(beken_thread_t *t,int priority,const char *name,
 void (*fn)(beken_thread_arg_t),unsigned stack,beken_thread_arg_t arg){
 (void)priority;(void)name;(void)stack;(void)arg;*t=(void *)1;task=fn;return 0;
}
'''+sources+r'''
static void got(xiaotai_button_event_t e,void *ctx){
 assert(ctx==(void *)42);
 if(e==XIAOTAI_BUTTON_VOLUME_UP){if(!up)first_up=now;up++;}
 if(e==XIAOTAI_BUTTON_VOLUME_DOWN)down++;
 if(e==XIAOTAI_BUTTON_DOUBLE)primary_double++;
}
int main(void){
 assert(xiaotai_button_start(got,(void *)42)==0);
 if(setjmp(done)==0)task(NULL);
 assert(up==3 && down==3 && primary_double==1);
 assert(first_up>=200 && first_up<=260);
}
''',include_dirs=[ROOT/'product/interaction/include',ROOT/'platforms/beken/runtime/include'])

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

    def test_reported_identity_and_capabilities_match_selected_board(self):
        source=(ROOT/'platforms/beken/runtime/src/xiaotai_platform_client.c').read_text()
        declaration = re.search(r'#ifndef XIAOTAI_H5_CAMERA_ROTATION.*?static const char s_device_profile\[\].*?;',
                                source, re.S).group(0)
        for board,disabled in [('mgkfb-bk7258',1)]:
            with self.subTest(board=board), tempfile.TemporaryDirectory() as tmp:
                tmp=Path(tmp)
                definitions = (f'#define XIAOTAI_BOARD_MODEL "{board}"\n'
                               '#define XIAOTAI_FIRMWARE_FAMILY "xiaotai"\n'
                               '#define XIAOTAI_FIRMWARE_VERSION "1.0.1"\n'
                               '#define XIAOTAI_BUILD_ID "112"\n'
                               '#define XIAOTAI_VOIP_CAMERA_ROTATION 90\n'
                               '#define XIAOTAI_VOIP_CONTAIN 1\n')
                ota_body = re.search(r'static const char body\[\] =.*?;',source[source.index("static void check_firmware_update"):],re.S).group(0)
                (tmp/'report.c').write_text('#include <stdio.h>\n' +
                    definitions + f'#define XIAOTAI_DISABLE_DEVICE_CALL {disabled}\n' +
                    '#define XIAOTAI_BUILD_VERSION "1.0.1+build.1"\n' + declaration + ota_body +
                    '\nint main(void){puts(s_device_profile);puts(body);}\n')
                subprocess.run(['cc',str(tmp/'report.c'),'-o',str(tmp/'report')],check=True)
                body, ota = map(json.loads, subprocess.check_output([str(tmp/'report')],text=True).splitlines())
                self.assertEqual(ota, {**body['hardware'], 'firmware_family':'xiaotai',
                                       'firmware_version':'1.0.1', 'build_number':112})
                self.assertEqual(body['hardware'], {'board_model':board, 'chip_model':'BK7258'})
                self.assertEqual(body['build_number'],112)
                self.assertEqual(body['firmware_version'],'1.0.1')
                self.assertEqual(body['firmware_family'], 'xiaotai')
                profiles = body['profiles']
                self.assertEqual(set(profiles), {'stream', 'call', 'voip'})
                self.assertTrue(all('no_video' not in scene for scene in profiles.values()))
                self.assertEqual(profiles['call'], {} if disabled else {
                    'up_audio_mt': ['alaw'], 'down_audio_mt': ['alaw'],
                    'audio_rate': 8000, 'audio_channels': 1,
                })
                stream = profiles['stream']
                self.assertEqual(stream['up_video_mt'], ['h264'])
                self.assertNotIn('down_video_mt', stream)
                self.assertNotIn('down_video_streamid', stream)
                voip = profiles['voip']
                self.assertEqual((voip.get('screen_width'), voip.get('screen_height')), (1, 1))
                self.assertEqual(voip['up_video_mt'], 'h264')
                self.assertEqual(voip.get('down_video_mt'), 'none')
                self.assertEqual((voip['audio_rate'], voip['up_audio_mt'], voip['down_audio_mt']),
                                 (8000, 'alaw', 'alaw'))
                self.assertAlmostEqual(voip.get('aspect_ratio', 0), 4 / 3)
                self.assertEqual(voip.get('object_fit'), 'contain')
                self.assertEqual(body['profiles']['stream']['camera_rotation'], 0)
                self.assertEqual(voip.get('camera_rotation'), 90)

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
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('firmware/beken/app', result.stdout)
        self.assertIn('boards/mgkfb/bk7258/board.json', result.stdout)

    def test_unsupported_public_requests_never_queue_work(self):
        source = (ROOT / 'platforms/beken/runtime/src/xiaotai_app.c').read_text()
        funcs = '\n'.join(function(source, name) for name in (
            'decimal_string', 'xiaotai_app_request_call',
            'xiaotai_app_request_room_join', 'xiaotai_app_request_room_leave',
            'xiaotai_app_request_room_talk', 'xiaotai_app_request_room_sync'))
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define XIAOTAI_DISABLE_DEVICE_CALL 1
#define XIAOTAI_DISABLE_GROUP_ROOM 1
#define BK_ERR_NOT_SUPPORT -8
#define BK_ERR_PARAM -2
enum {CONTROL_CONSOLE_CALL, CONTROL_CONSOLE_ROOM, CONSOLE_ROOM_JOIN,
 CONSOLE_ROOM_LEAVE, CONSOLE_ROOM_TALK_START, CONSOLE_ROOM_TALK_STOP,
 CONSOLE_ROOM_SYNC, XIAOTAI_CONTACT_VOIP, XIAOTAI_CONTACT_DEVICE};
static unsigned queued;
static int queue_console_event(int type,const char *text,uint32_t action,int value)
{(void)type;(void)text;(void)action;(void)value;queued++;return 0;}
''' + funcs + r'''
int main(void) {
 assert(xiaotai_app_request_call("device",false)==BK_ERR_NOT_SUPPORT);
 assert(xiaotai_app_request_room_join("012345",NULL)==BK_ERR_NOT_SUPPORT);
 assert(xiaotai_app_request_room_leave()==BK_ERR_NOT_SUPPORT);
 assert(xiaotai_app_request_room_talk(true)==BK_ERR_NOT_SUPPORT);
 assert(xiaotai_app_request_room_sync()==BK_ERR_NOT_SUPPORT);
 assert(queued==0);
 assert(xiaotai_app_request_call("wechat",true)==0 && queued==1);
 assert(decimal_string("012345",6));
}
''')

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


if __name__ == '__main__':
    unittest.main()
