"""Replay aquarium taps with the CoreS3 project's pinned LVGL source."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from test_s3_product_regressions import ROOT, function


class AquariumMicLvgl(unittest.TestCase):
    def test_touch_and_visit_lifecycle(self):
        components = ROOT / 'platforms/esp-idf/components'
        ui = components / 'starter_product/src'
        configured_lvgl = os.environ.get('XIAOTAI_TEST_LVGL') or os.environ.get('XIAOTAI_HOST_LVGL')
        lvgl = Path(configured_lvgl) if configured_lvgl else ROOT / (
            'firmware/esp-idf/esp32s3/m5stack-cores3-lite/managed_components/lvgl__lvgl')
        if not configured_lvgl and not (lvgl / 'lvgl.h').is_file():
            self.skipTest('CoreS3 managed LVGL missing; set XIAOTAI_TEST_LVGL to LVGL 8.3.11')
        product = (ui / 'starter_product.c').read_text()
        runtime = components / 'starter_runtime'
        aquarium = (runtime / 'src/starter_aquarium.inc').read_text()
        fixture = Path(__file__).with_suffix('.c')
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / 'lv_conf.h').write_text(
                '#ifndef LV_CONF_H\n#define LV_CONF_H\n'
                '#define LV_COLOR_DEPTH 16\n#define LV_COLOR_16_SWAP 1\n'
                '#define LV_FONT_FMT_TXT_LARGE 1\n#endif\n')
            helpers = ('set_bg', 'make_label', 'make_button', 'set_object_visible',
                       'make_header_back_button')
            (work / 'product_helpers.h').write_text(''.join(function(product, name) for name in helpers))
            (work / 'esp_err.h').write_text('typedef int esp_err_t;\n')
            (work / 'runtime_helpers.h').write_text(
                function((runtime / 'src/starter_runtime.c').read_text(), 'queue_event') +
                ''.join(function(aquarium, name) for name in (
                    'aqua_mic', 'aqua_action', 'starter_runtime_aquarium_microphone')))
            binary = work / 'replay'
            flags = ['-I' + str(path) for path in (work, ui, lvgl, runtime / 'include', ROOT / 'product/include',
                     components / 'starter_media_common/include')]
            subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11',
                           '-DLV_CONF_INCLUDE_SIMPLE', *flags, str(fixture),
                           str(ROOT / 'product/src/xiaotai_aquarium.c'),
                           *map(str, sorted((lvgl / 'src').rglob('*.c'))),
                           '-lm', '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
