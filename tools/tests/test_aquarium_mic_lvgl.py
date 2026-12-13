"""Replay aquarium taps with the CoreS3 project's pinned LVGL source."""
import hashlib
import os
import sys
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from test_s3_product_regressions import ROOT, function


class AquariumMicLvgl(unittest.TestCase):
    def test_touch_and_visit_lifecycle(self):
        self.run_replay()

    def test_checkpoint_channel_is_bounded_and_never_retries(self):
        runtime = ROOT / "platforms/esp-idf/components/starter_runtime/src"
        source = Path(__file__).with_name("test_aquarium_checkpoint_channel.c")
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "channel"
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11",
                            "-Wall", "-Wextra", "-Werror", "-I" + str(runtime),
                            source, "-o", binary], check=True)
            subprocess.run([binary], check=True)

    def test_lua_and_native_production_draw_capture(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory)
            self.run_replay(destination)
            images = [destination / name for name in ("native-home.ppm", "native-host.ppm",
                      "native-guest.ppm", "lua-home.ppm", "lua-host.ppm", "lua-guest.ppm",
                      "native-ai-caption.ppm", "lua-ai-caption.ppm", "lua-ai-scroll.ppm")]
            digests = set()
            for image in images:
                data = image.read_bytes()
                self.assertTrue(data.startswith(b"P6\n320 240\n255\n"))
                self.assertEqual(len(data), len(b"P6\n320 240\n255\n") + 320 * 240 * 3)
                digests.add(hashlib.sha256(data).digest())
            self.assertEqual(len(digests), len(images))

    def run_replay(self, capture=None):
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
                '#define LV_FONT_FMT_TXT_LARGE 1\n#define LV_USE_FONT_COMPRESSED 1\n#endif\n')
            helpers = ('set_bg', 'make_label', 'make_button', 'set_object_visible',
                       'make_header_back_button')
            (work / 'product_helpers.h').write_text(
                (ROOT / 'platforms/common/include/xiaotai_lv_widgets.h').read_text() +
                '#define XT_CLICK(obj,handler,data) lv_obj_add_event_cb(obj,handler,LV_EVENT_CLICKED,data)\n' +
                ''.join(function(product, name) for name in helpers))
            (work / 'esp_err.h').write_text('typedef int esp_err_t;\n')
            (work / 'runtime_helpers.h').write_text(
                function((runtime / 'src/starter_runtime.c').read_text(), 'queue_event') +
                ''.join(function(aquarium, name) for name in (
                    'aqua_mic', 'aqua_action', 'starter_runtime_aquarium_microphone')))
            extra = []
            args = []
            if capture is not None:
                sys.path.insert(0, str(ROOT / "tools"))
                from lua_app import pack
                source = ROOT / "product/lua_apps/aquarium.lua"
                package = work / "aquarium.luaapp"
                package.write_bytes(pack("aquarm", source.read_bytes(), rtc=True))
                adapter = (ui / "starter_script_app.c").read_text()
                (work / "production_script_draw.h").write_text(
                    function(adapter, "shape_area") + function(adapter, "same_shape") +
                    (ui / "starter_script_damage.inc").read_text() +
                    "\n#define CONFIG_STARTER_DUAL_SCRIPT_APP 1\n" +
                    function(adapter, "starter_script_draw") + "\n#undef CONFIG_STARTER_DUAL_SCRIPT_APP\n" +
                    function(adapter, "starter_script_consent"))
                vendor = ROOT / "product/third_party/lua"
                extra = ["-DXIAOTAI_LUA_VISUAL", "-DLUAI_MAXCCALLS=24", "-I" + str(vendor),
                         "-I" + str(components / "starter_product/include"),
                         str(ROOT / "product/src/xiaotai_lua_app.c"), str(ROOT / "product/src/xiaotai_script_host.c"),
                         *map(str, sorted(vendor.glob("*.c")))]
                args = [str(capture), str(package)]
            binary = work / 'replay'
            flags = ['-I' + str(path) for path in (work, ui, lvgl, ROOT / 'platforms/common/include', runtime / 'include', ROOT / 'product/include',
                     components / 'starter_media_common/include')]
            subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11',
                           '-O2', '-DLV_CONF_INCLUDE_SIMPLE', *flags, *extra, str(fixture),
                           str(ROOT / 'product/src/xiaotai_aquarium.c'),
                           str(ui / 'ui_font_cn_16.c'),
                           *map(str, sorted((lvgl / 'src').rglob('*.c'))),
                           '-lm', '-o', str(binary)], check=True)
            subprocess.run([str(binary), *args], check=True)


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == "--capture":
        sys.path.insert(0, str(ROOT / "tools"))
        destination = Path(sys.argv[2])
        destination.mkdir(parents=True, exist_ok=True)
        AquariumMicLvgl().run_replay(destination)
    else:
        sys.path.insert(0, str(ROOT / "tools"))
        unittest.main()
