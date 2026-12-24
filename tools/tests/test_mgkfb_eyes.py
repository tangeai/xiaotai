"""Dual-eye rendering and board display ownership through production interfaces."""
import re
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from firmware.board_registry import load_boards,build_command
from test_s3_product_regressions import run_c,function
ROOT=Path(__file__).resolve().parents[2]

class DualEyes(unittest.TestCase):
    def test_native_source_selection_keeps_other_boards_isolated(self):
        # Both BK7258 boards migrated to the shared 3.0 project; legacy per-board
        # directories are retired and generated board tables stay isolated.
        import generate_3_0_config as gen
        for board_id in ('lckfb-bk7258', 'mgkfb-bk7258'):
            board = next(b for b in load_boards(ROOT) if b.id == board_id)
            self.assertEqual(board.data['schema_version'], 2)
            self.assertEqual(board.project_dir, 'firmware/beken/app')
            self.assertFalse((ROOT / f'firmware/beken/bk7258/{board_id}-xiaotai').exists())

        mgkfb_files = gen.render(
            ROOT,
            ROOT / 'boards/mgkfb/bk7258/board.json',
            ROOT / 'products/companion/product.json',
        )
        mgkfb_sdk = mgkfb_files['xiaotai_sdk_managed.h'].decode('ascii')
        mgkfb_gen = mgkfb_files['xiaotai_board_gen.c'].decode('ascii')
        self.assertIn('XIAOTAI_SDK_DISPLAY_LEFT_BUS 1', mgkfb_sdk)
        self.assertIn('XIAOTAI_SDK_DISPLAY_RIGHT_BUS 0', mgkfb_sdk)
        self.assertNotIn('XIAOTAI_SDK_DISPLAY_SPI_ID', mgkfb_sdk)
        self.assertNotIn('XIAOTAI_SDK_TOUCH_ADDRESS', mgkfb_sdk)
        self.assertNotIn('.touch =', mgkfb_gen)
        self.assertIn('.output = get_output,', mgkfb_gen)

    def test_tag_raster_is_bounded_distinct_and_has_no_mouth(self):
        source=(ROOT/'product/src/xiaotai_eyes.c').read_text()
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "xiaotai_eyes.h"
'''+source.replace('#include "xiaotai_eyes.h"','')+r'''
int main(void){
 uint16_t guarded[25602],left[25600],right[25600];
 guarded[0]=0x1234;guarded[25601]=0x5678;
 const char *tags[]={"neutral","happy","laughing","funny","sad","angry","crying","loving","embarrassed","surprised","shocked","thinking","winking","cool","relaxed","delicious","kissy","confident","sleepy","silly","confused"};
 uint32_t hashes[21];
 for(unsigned t=0;t<21;t++){
  xiaotai_eye_render(guarded+1,tags[t],false,1000);
  assert(guarded[0]==0x1234 && guarded[25601]==0x5678);
  unsigned count=0;uint32_t hash=2166136261u;
  for(unsigned i=0;i<25600;i++){count+=guarded[i+1]!=0;hash=(hash^guarded[i+1])*16777619u;}
  assert(count>50 && count<15000);hashes[t]=hash;
  for(unsigned y=144;y<160;y++)for(unsigned x=0;x<160;x++)assert(guarded[1+y*160+x]==0);
  for(unsigned j=0;j<t;j++) assert(hashes[j]!=hashes[t]);
 }
 xiaotai_eye_render(left,"winking",false,1000);
 xiaotai_eye_render(right,"winking",true,1000);assert(memcmp(left,right,sizeof left)!=0);
 xiaotai_eye_render(left,"unknown",false,1000);
 xiaotai_eye_render(right,"neutral",false,1000);assert(memcmp(left,right,sizeof left)==0);
 xiaotai_eye_render(left,"neutral",false,50);assert(memcmp(left,right,sizeof left)!=0);
}
''',include_dirs=[ROOT/'product/include'])

    def test_text_wraps_utf8_and_stays_inside_six_rows(self):
        source=(ROOT/'product/src/xiaotai_eye_text.c').read_text()
        run_c(r'''
#include <assert.h>
#include "xiaotai_eye_text.h"
'''+source.replace('#include "xiaotai_eye_text.h"','')+r'''
static unsigned looked_up;
static const uint8_t *font(uint32_t cp){assert(cp==0x4e2d);looked_up++;return NULL;}
int main(void){
 uint16_t image[25602];image[0]=0x1234;image[25601]=0x5678;
 assert(xiaotai_eye_text_render(image+1,"192.168.4.1",NULL)==11);
 for(unsigned y=32;y<160;y++)for(unsigned x=0;x<160;x++)assert(image[1+y*160+x]==0);
 const char *longtext="中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中中";
 assert(xiaotai_eye_text_render(image+1,longtext,font)==48 && looked_up==48);
 assert(image[0]==0x1234 && image[25601]==0x5678);
 for(unsigned y=0;y<160;y++)for(unsigned x=0;x<160;x++)
  if(x<12 || x>=148 || y<16 || y>=132)assert(image[1+y*160+x]==0);
 assert(xiaotai_eye_text_render(image+1,"\xe4",NULL)==1); /* truncated UTF8 */
}
''',include_dirs=[ROOT/'product/include'])

    def test_dma_waits_for_both_panels_even_when_one_fails(self):
        import generate_3_0_config as gen
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            files = gen.render(
                ROOT,
                ROOT / 'boards/mgkfb/bk7258/board.json',
                ROOT / 'products/companion/product.json',
            )
            for name, content in files.items():
                (tmp / name).write_bytes(content)
            driver = tmp / 'check_dual_eye_dma.c'
            driver.write_text(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "beken_hooks.h"
extern const xiaotai_board_ops_t xiaotai_beken_sdk_ops;
struct xiaotai_gpio { uint32_t pin; bool open; };
struct xiaotai_stream { uint32_t ep; bool open; };
struct xiaotai_job { uint32_t ep; bool active; };
static struct xiaotai_gpio s_gpio[64];
static struct xiaotai_stream s_st[2];
static struct xiaotai_job s_job[2];
static unsigned s_inits, s_submits[2], s_waits[2];
static int s_fail_submit = -1, s_fail_wait = -1;
static xiaotai_err_t g_open(uint32_t pin, uint32_t dir, uint32_t init, uint32_t ms, xiaotai_gpio_t **out) {
    (void)dir; (void)init; (void)ms;
    s_gpio[pin] = (struct xiaotai_gpio){.pin = pin, .open = true};
    *out = &s_gpio[pin];
    return XIAOTAI_OK;
}
static xiaotai_err_t g_write(xiaotai_gpio_t *h, uint32_t lv, uint32_t ms) {
    (void)ms;
    assert(h && (h->pin != 52U || lv == 1U));
    return XIAOTAI_OK;
}
static xiaotai_err_t g_close(xiaotai_gpio_t *h) { if (h) h->open = false; return XIAOTAI_OK; }
static const xiaotai_gpio_ops_t s_gpio_ops = {.open = g_open, .write = g_write, .close = g_close};
static xiaotai_err_t d_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **o, uint32_t *a) {
    assert(c->endpoint < 2U);
    s_st[c->endpoint] = (struct xiaotai_stream){.ep = c->endpoint, .open = true};
    *a = 4U; *o = &s_st[c->endpoint]; return XIAOTAI_OK;
}
static xiaotai_err_t d_submit(xiaotai_stream_t *s, const uint8_t *in, const xiaotai_buffer_t *info,
                              const uint8_t *ref, uint8_t *out, uint32_t cap, xiaotai_job_t **job) {
    (void)in; (void)info; (void)ref; (void)out; (void)cap;
    s_submits[s->ep]++;
    if ((int)s->ep == s_fail_submit) return XIAOTAI_FAIL;
    s_job[s->ep] = (struct xiaotai_job){.ep = s->ep, .active = true};
    *job = &s_job[s->ep];
    return XIAOTAI_OK;
}
static xiaotai_err_t d_wait(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *res, uint32_t *prod) {
    (void)ms;
    assert(j && j->active);
    s_waits[j->ep]++;
    j->active = false;
    *prod = 0U;
    *res = ((int)j->ep == s_fail_wait) ? XIAOTAI_FAIL : XIAOTAI_OK;
    return XIAOTAI_OK;
}
static xiaotai_err_t d_close(xiaotai_stream_t *s, uint32_t ms) { (void)ms; s->open = false; return XIAOTAI_OK; }
static const xiaotai_stream_ops_t s_disp_ops = {.open = d_open, .submit = d_submit, .wait = d_wait, .close = d_close};
const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id) {
    static const xiaotai_chip_cap_t caps[] = {
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_GPIO, 1, 0, 0, 0, 0, sizeof(s_gpio_ops), &s_gpio_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DISPLAY, 1, 0, 0, XIAOTAI_DISPLAY_REGION, 0, sizeof(s_disp_ops), &s_disp_ops},
    };
    for (size_t i = 0; i < 2; ++i) if (caps[i].id == id) return &caps[i];
    return NULL;
}
xiaotai_err_t xiaotai_beken_dual_eye_panel_init(uint32_t lb, int lr, int ld, uint32_t rb, int rr, int rd) {
    assert(lb == 1U && lr == 45 && ld == 5 && rb == 0U && rr == 6 && rd == 7);
    s_inits++;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *s) { (void)s; return XIAOTAI_OK; }
void *xiaotai_mem_alloc(xiaotai_mem_kind_t k, size_t n) { (void)k; return malloc(n); }
void xiaotai_mem_free(void *p) { free(p); }
void xiaotai_delay_ms(uint32_t ms) { (void)ms; }
int64_t xiaotai_time_us(void) { return 0; }
int main(void) {
    const xiaotai_display_t *disp = xiaotai_beken_sdk_ops.display(xiaotai_beken_sdk_ops.ctx, 0U);
    assert(disp != NULL && disp->desc.width == 320U && disp->desc.height == 160U);
    uint16_t buf[120 * 4] = {0};
    const xiaotai_rect_t cross = {.x = 100U, .y = 10U, .width = 120U, .height = 4U};
    assert(disp->present(disp->self, &cross, buf) == XIAOTAI_ERR_INVALID_STATE);
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK && s_inits == 1U);
    assert(disp->present(disp->self, &cross, buf) == XIAOTAI_OK && s_waits[0] == 1U && s_waits[1] == 1U);
    s_fail_wait = 0;
    assert(disp->present(disp->self, &cross, buf) == XIAOTAI_FAIL && s_waits[0] == 2U && s_waits[1] == 2U);
    s_fail_wait = -1;
    s_fail_submit = 1;
    assert(disp->present(disp->self, &cross, buf) == XIAOTAI_FAIL && s_waits[0] == 3U && s_waits[1] == 2U);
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
                '-o', str(tmp / 'check_dual_eye_dma'),
            ], check=True)
            subprocess.run([str(tmp / 'check_dual_eye_dma')], check=True)

    def test_runtime_ai_tags_and_provisioning_reach_eye_presentation(self):
        source=(ROOT/'platforms/beken/src/xiaotai_headless_ui.c').read_text()
        network=(ROOT/'platforms/beken/runtime/src/xiaotai_network.c').read_text()
        setup_ip=re.search(r'^#define SETUP_IP "([^"]+)"',network,re.M).group(1)
        funcs='\n'.join(function(source,n) for n in ['xiaotai_ui_show_ai','xiaotai_ui_update_ai_mouth','xiaotai_ui_show_network_setup'])
        run_c('#define EXPECTED_SETUP_IP "'+setup_ip+'"\n'+r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define XIAOTAI_DUAL_EYES 1
#define BK_LOGI(...) ((void)0)
typedef int xiaotai_ai_ui_phase_t;
static atomic_uint s_indicator;
static char tag[32],left[192],right[192];static bool tagged;static int calls,phase_seen;
static void xiaotai_eyes_ui_tag(const char *t,bool explicit_tag,int phase){snprintf(tag,sizeof tag,"%s",t);tagged=explicit_tag;phase_seen=phase;calls++;}
static void xiaotai_eyes_ui_text(const char *l,const char *r){snprintf(left,sizeof left,"%s",l);snprintf(right,sizeof right,"%s",r);}
'''+funcs+r'''
int main(void){
 xiaotai_ui_show_ai(2,"neutral","caption",true,true);
 assert(tagged && strcmp(tag,"neutral")==0 && phase_seen==2);
 xiaotai_ui_update_ai_mouth(0x1234);assert(calls==1);
 xiaotai_ui_show_ai(1,"happy","caption",true,false);assert(!tagged && phase_seen==1);
 xiaotai_ui_show_network_setup("XiaoTai-1234");
 assert(strstr(left,"XiaoTai-1234") && strstr(right,EXPECTED_SETUP_IP));
}
''')

    def test_both_sdk_build_passes_preserve_selected_config(self):
        script=(ROOT/'platforms/beken/tools/build.sh').read_text().replace('\\\n',' ')
        commands=[line.strip() for line in script.splitlines() if line.strip().startswith('make -C')]
        self.assertEqual(len(commands),2)
        for config in ('config','panel.config','panel_release.config','release.config'):
            harness='make(){ printf "%s\\n" "$*"; }; project_dir=/tmp/board; sdk_dir=/tmp/sdk; build_version=1.0.1; config_args=(CONFIG_SUBTITUTE_FILE='+config+');\n'+'\n'.join(commands)
            result=subprocess.run(['bash','-c',harness],check=True,capture_output=True,text=True)
            calls=result.stdout.splitlines()
            self.assertEqual(len(calls),2)
            for call in calls:
                self.assertIn('CONFIG_SUBTITUTE_FILE='+config,call)
                self.assertNotIn('BK_CONFIG_FILE=',call)

    def test_sdk_configuration_selection_keeps_one_project_directory(self):
        script=(ROOT/'platforms/beken/tools/build.sh').read_text()
        selection=script[script.index('unset BK_CONFIG_FILE'):script.index('# Lock the prebuilt SDK')]
        for variant in ('', 'default', 'panel'):
            for profile in ('development', 'release'):
                with self.subTest(variant=variant, profile=profile), tempfile.TemporaryDirectory() as temp:
                    project=Path(temp)/'demo'
                    for core,soc in (('ap','bk7258_ap'),('cp','bk7258')):
                        directory=project/core/'config'/soc
                        directory.mkdir(parents=True)
                        for name in ('config','panel.config'):
                            (directory/name).write_text('CONFIG_LOG_LEVEL=4\n')
                    setup=f'''project_dir="{project}"
support_dir="{ROOT}/platforms/beken"
board_variant="{variant}"
build_profile="{profile}"
ap_config="$project_dir/ap/config/bk7258_ap/config"
cp_config="$project_dir/cp/config/bk7258/config"
ap_release_config="$project_dir/ap/config/bk7258_ap/release.config"
cp_release_config="$project_dir/cp/config/bk7258/release.config"
'''
                    result=subprocess.run(['bash','-eu','-c',setup+selection+
                        '\nprintf "%s\\n" "$artifact_project_name" "${config_args[@]}"'],
                        check=True,capture_output=True,text=True,
                        env={**os.environ,'BK_CONFIG_FILE':'stale','CONFIG_SUBTITUTE_FILE':'stale'})
                    config='panel.config' if variant=='panel' else 'config'
                    if profile=='release':config='panel_release.config' if variant=='panel' else 'release.config'
                    self.assertEqual(result.stdout.splitlines(),['demo','CONFIG_SUBTITUTE_FILE='+config])

    def test_board_has_one_build_with_displays_enabled(self):
        board=next(b for b in load_boards(ROOT) if b.id=='mgkfb-bk7258')
        self.assertEqual(len(board.data["variants"]), 1)
        self.assertEqual(board.default_variant(), "default")
        command,cwd=build_command(ROOT,board,board.default_variant())
        self.assertEqual(cwd, ROOT / 'firmware/beken/app')
        self.assertEqual(command[:2],['bash','tools/build.sh'])
        self.assertIn(str((ROOT/'boards/mgkfb/bk7258/board.json').resolve()), command)
        for obsolete in ('eyes','headless'):
            result=subprocess.run([sys.executable,str(ROOT/'tools/build.py'),
                '--board',board.id,'--variant',obsolete,'--dry-run'],capture_output=True,text=True)
            self.assertNotEqual(result.returncode,0)
        project=ROOT/'firmware/beken/app'
        sys.path.insert(0, str(project/'tools'))
        import render_kconfig
        with tempfile.TemporaryDirectory() as tmp:
            out_ap=Path(tmp)/'ap.config'
            out_cp=Path(tmp)/'cp.config'
            render_kconfig.render(
                ROOT/'boards/mgkfb/bk7258/board.json',
                project/'ap/config/bk7258_ap/config',
                project/'cp/config/bk7258/config',
                out_ap,
                out_cp,
            )
            ap_cfg=out_ap.read_text(encoding='utf-8')
            cp_cfg=out_cp.read_text(encoding='utf-8')
            self.assertIn('CONFIG_QSPI_LINE_MODE=1\n', ap_cfg)
            self.assertIn('CONFIG_QSPI_LINE_MODE=1\n', cp_cfg)
            for option in ('LCD_SPI','LCD_SPI_GC9D01','LCD_SPI_REFRESH_WITH_QSPI_MAPPING_MODE'):
                self.assertIn('CONFIG_'+option+'=y\n', ap_cfg)


if __name__=='__main__':unittest.main()
