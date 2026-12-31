# SPDX-License-Identifier: MIT
"""S31 stages a complete shared application for the registered board only."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0 as build  # noqa: E402
from firmware import board_smoke  # noqa: E402

BOARD = ROOT / "boards/espressif/esp-mosaico-v3/board.json"
PRODUCT = ROOT / "products/companion/product.json"
PROFILE = build.IDF / "common/chips/esp32s31"


class S31ProfileTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def generate(self, manifest, name):
        out = self.work / name
        subprocess.run([sys.executable, str(ROOT / "tools/build_3_0.py"), "--generate-only",
                        "--board", str(manifest), "--product", str(PRODUCT), "--out", str(out),
                        "--tirtc-dir", ""], cwd=ROOT, capture_output=True, check=True)
        return out / "project"

    def test_registered_native_project_preserves_boot_and_layout(self):
        data = build.gen.read_json(BOARD)
        self.assertEqual(data["project_dir"], "firmware/esp-idf/app")
        project = self.generate(BOARD, "registered")
        for name in ("main.c", "CMakeLists.txt"):
            self.assertEqual((project / "main" / name).read_bytes(), (build.IDF / "app/main" / name).read_bytes())
        self.assertEqual((project / "main/board_hooks.c").read_bytes(), BOARD.with_name("board_hooks.c").read_bytes())
        self.assertFalse((project / "main/boot_contract.c").exists())
        for name in ("dependencies.lock", "partitions.csv", "sdkconfig.defaults", "sdkconfig.tirtc",
                     "main/idf_component.yml", "main/Kconfig.projbuild"):
            self.assertEqual((project / name).read_bytes(), (PROFILE / name).read_bytes(), name)
        defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
        self.assertIn("CONFIG_MBEDTLS_HARDWARE_GCM=n", defaults)
        self.assertIn("CONFIG_TINYUSB_CDC_ENABLED=y", defaults)
        with (project / "partitions.csv").open(encoding="utf-8") as stream:
            rows = [row[:5] for row in csv.reader(stream, skipinitialspace=True)
                    if row and not row[0].startswith("#")]
        self.assertEqual(rows, [
            ["otadata", "data", "ota", "0x9000", "0x2000"],
            ["phy_init", "data", "phy", "0xb000", "0x1000"],
            ["sysmeta", "data", "nvs", "0xc000", "0x14000"],
            ["vibe_mode", "app", "test", "0x20000", "0x1c0000"],
            ["coredump", "data", "coredump", "0x1e0000", "0x20000"],
            ["nvs", "data", "nvs", "0x200000", "0x10000"],
            ["main_app", "app", "ota_0", "0x210000", "0xdf0000"],
        ])
        code = (project / "generated/xiaotai_board_gen.c").read_text(encoding="ascii")
        for fact in ('.profile_model = "ESP-MOSAICO"', ".bclk_pin = 37", ".init_count = 12",
                     ".touch_address = 90", "xiaotai_board_hook_init(s_i2c)", '.store = "sysmeta"',
                     '.space = "shared"', '.ssid_key = "wifi_ssid"', '.password_key = "wifi_password"',
                     "addresses[] = {105, 85}", ".sclk_pin = s_i2c == s_probe_bus ? 44 : 42",
                     ".reset_pin = s_i2c == s_probe_bus ? 42 : 44"):
            self.assertIn(fact, code)

    def test_s31_psram_dma_split_and_size_defaults(self):
        project = self.generate(BOARD, "dma-split")
        lines = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
        values = dict(line.split("=", 1) for line in lines if line.startswith("CONFIG_") and "=" in line)
        expected = {
            "CONFIG_COMPILER_OPTIMIZATION_SIZE": "y",
            "CONFIG_SPIRAM": "y",
            "CONFIG_SPIRAM_MODE_OCT": "y",
            "CONFIG_SPIRAM_SPEED_200M": "y",
            "CONFIG_SPIRAM_XIP_FROM_PSRAM": "y",
            "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL": "64",
            "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL": "131072",
            "CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY": "y",
            "CONFIG_NVS_ALLOCATE_CACHE_IN_SPIRAM": "y",
            "CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC": "y",
            "CONFIG_MBEDTLS_DYNAMIC_BUFFER": "y",
            "CONFIG_MBEDTLS_HARDWARE_GCM": "n",
            "CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP": "y",
            "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM": "6",
            "CONFIG_ESP_WIFI_RX_BA_WIN": "6",
            "CONFIG_ESP_WIFI_STATIC_TX_BUFFER": "y",
            "CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM": "6",
        }
        for key, want in expected.items():
            self.assertEqual(values.get(key), want, key)
        self.assertNotIn("CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC", values)
        for option in ("ESP_WIFI_IRAM_OPT", "ESP_WIFI_RX_IRAM_OPT",
                       "ESP_WIFI_EXTRA_IRAM_OPT", "ESP_WIFI_SLP_IRAM_OPT"):
            self.assertIn(f"# CONFIG_{option} is not set", lines)

    def test_s31_independent_polling_touch(self):
        # Exercise a supported display separately from its onboard touch controller.
        board = build.gen.read_json(BOARD)
        board.update(id="fixture-s31-touch", vendor="Fixture", model="Independent touch")
        board.pop("profile_model")
        wiring = board["wiring"]
        for field in ("hooks", "launcher_wifi"):
            del wiring[field]
        del wiring["buses"]["i2c_probe"]
        wiring["buses"]["i2c"].update(port=0, sda_pin=2, scl_pin=3)
        for field in ("touch_address", "touch_hz"):
            del wiring["devices"]["display"][field]
        wiring["devices"]["touch"] = {"driver": "gt911", "address": 0x5D, "polling": True}
        board["peripherals"]["touch"]["part"] = "GT911"
        manifest = self.work / "board.json"
        manifest.write_text(json.dumps(board), encoding="ascii")
        project = self.generate(manifest, "touch")
        code = (project / "generated/xiaotai_board_gen.c").read_text(encoding="ascii")
        self.assertIn("xiaotai_touch_gt911_create(&touch, &s_touch)", code)
        self.assertNotIn(".touch_address =", code)
        self.assertNotIn(".alternate_address =", code)
        catalog = build.gen.read_json(ROOT / "hal/drivers/gt911/devices.json")
        self.assertIn(board["target"], catalog["devices"]["gt911"]["targets"])

    def test_external_copy_does_not_inherit_native_boot(self):
        manifest = self.work / "board.json"
        data = build.gen.read_json(BOARD)
        del data["wiring"]
        data["project_dir"] = "tools/firmware/project"
        manifest.write_text(json.dumps(data), encoding="ascii")
        manifest.with_name("README.md").write_bytes(BOARD.with_name("README.md").read_bytes())
        out = self.work / "copy"
        with self.assertRaisesRegex(build.gen.ConfigError, "new boards require wiring"):
            build.stage(manifest, PRODUCT, out, None)
        self.assertFalse(out.exists())

    def test_external_wiring_consumes_shared_defaults_not_native_boot(self):
        board = board_smoke.new_board(ROOT)
        board.update(target="esp32s31", tier="T2")
        board["resources"].update(psram_bytes=16777216, ram_bytes=524288)
        manifest = self.work / "board.json"
        manifest.write_text(json.dumps(board), encoding="ascii")
        project = self.generate(manifest, "external")
        self.assertIn("CONFIG_MBEDTLS_HARDWARE_GCM=n",
                      (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines())
        self.assertTrue((project / "generated/xiaotai_board_gen.c").is_file())
        self.assertFalse((project / "main/boot_contract.c").exists())
        self.assertIn("xiaotai_home_start(", (project / "main/main.c").read_text(encoding="utf-8"))
        self.assertNotIn("main_app", (project / "partitions.csv").read_text(encoding="utf-8"))
        self.assertIn("CONFIG_FREERTOS_HZ=1000", (project / "sdkconfig.tirtc").read_text(encoding="utf-8"))
        self.assertIn("CONFIG_LIBC_PICOLIBC=y", (project / "sdkconfig.tirtc").read_text(encoding="utf-8"))
        self.assertEqual((project / "sdkconfig.tirtc").read_bytes(), (PROFILE / "sdkconfig.tirtc").read_bytes())
        self.assertFalse((project / "dependencies.lock").exists())


if __name__ == "__main__":
    unittest.main()
