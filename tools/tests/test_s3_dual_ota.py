# SPDX-License-Identifier: MIT
"""ESP32-S3 板表用 wiring.s3.partition_layout 声明 2.x 的双槽分区。

样板是合成的 S3 接线，不代表任何实板，也不登记新板。
"""
import copy
from importlib.util import find_spec
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import build_3_0 as build  # noqa: E402
import generate_3_0_config as gen  # noqa: E402
from firmware import app_only_flash as af  # noqa: E402
from firmware import board_smoke, board_wiring, external_project  # noqa: E402

PRODUCT = ROOT / gen.COMPANION
LCKFB = ROOT / "boards/lckfb/szpi-esp32s3/board.json"
LAYOUT = "legacy-dual-ota"
MIB = 1 << 20
# 2.0.0 起的 2.x 写到板上的分区表：名字、类型、子类型、位置、大小。
TABLE_2X = [
    ("nvs", 1, 0x02, 0x9000, 0x6000),
    ("phy_init", 1, 0x01, 0xF000, 0x1000),
    ("otadata", 1, 0x00, 0x10000, 0x2000),
    ("ota_0", 0, 0x10, 0x20000, 0x700000),
    ("ota_1", 0, 0x11, 0x720000, 0x700000),
]


def sample(layout=LAYOUT):
    board = external_project.scaffold("lcd")
    board["wiring"]["s3"] = {"partition_layout": layout}
    return board


def rejected():
    """(说明, 板表, 应报的位置)：每一条都要被生成入口的校验和 Schema 同时拒绝。"""
    def spoiled(change):
        board = sample()
        change(board)
        return board

    for value in ("factory-dual-ota", "single-app", "", None, True, [LAYOUT]):
        yield f"layout {value!r}", sample(value), "/wiring/s3/partition_layout"
    yield "empty section", spoiled(lambda b: b["wiring"].update(s3={})), "/wiring/s3"
    yield "section is not an object", spoiled(lambda b: b["wiring"].update(s3=LAYOUT)), "/wiring/s3"
    yield "unknown field", spoiled(lambda b: b["wiring"]["s3"].update(cpu_mhz=240)), "/wiring/s3"
    for flash in (8 * MIB, 32 * MIB, None):
        yield (f"flash {flash}", spoiled(lambda b, f=flash: b["resources"].update(flash_bytes=f)),
               "/resources/flash_bytes")
    # 其他芯片即使也是 16 MiB，也不能借用 S3 的表。
    other = board_smoke.new_board(ROOT)
    other["wiring"]["s3"] = {"partition_layout": LAYOUT}
    yield "esp32c3 board", other, "/wiring/s3"
    p4 = gen.read_json(ROOT / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json")
    p4["wiring"]["s3"] = {"partition_layout": LAYOUT}
    yield "esp32p4 board", p4, "/wiring/s3"


class S3PartitionContract(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def manifest(self, board):
        path = self.work / "board.json"
        path.write_text(json.dumps(board), encoding="utf-8")
        return path

    def test_declaration_is_accepted(self):
        board_wiring.validate_contract(sample())

    def test_flash_size_must_be_an_integer(self):
        """16777216.0 和整数相等，只比数值拦不住。"""
        for section, target, flash in (("s3", "esp32s3", 16 * MIB), ("p4", "esp32p4", 32 * MIB)):
            board = sample()
            if section == "p4":
                board = gen.read_json(ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json")
            self.assertEqual((board["target"], board["resources"]["flash_bytes"]), (target, flash))
            board_wiring.validate_contract(board)
            board["resources"]["flash_bytes"] = float(flash)
            with self.subTest(section), self.assertRaises(board_wiring.WiringError) as caught:
                board_wiring.validate_contract(board)
            self.assertEqual(caught.exception.path, "/resources/flash_bytes")

    def test_missing_resources_is_reported_not_a_crash(self):
        c6 = gen.read_json(ROOT / "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json")
        for board, path in ((sample(), "/resources/flash_bytes"), (c6, "/resources")):
            board["resources"] = None
            with self.subTest(board["target"]), self.assertRaises(board_wiring.WiringError) as caught:
                board_wiring.validate_contract(board)
            self.assertEqual(caught.exception.path, path)

    def test_bad_declarations_are_rejected_in_place(self):
        for name, board, path in rejected():
            with self.subTest(name), self.assertRaises(board_wiring.WiringError) as caught:
                board_wiring.validate_contract(board)
            self.assertEqual(caught.exception.path, path, name)

    @unittest.skipUnless(find_spec("jsonschema"), "strict contract tests require jsonschema >= 4.10")
    def test_schema_agrees_with_the_wiring_check(self):
        from jsonschema import Draft202012Validator

        schema = gen.read_json(ROOT / "boards/schema/board.schema.json")
        Draft202012Validator.check_schema(schema)
        validator = Draft202012Validator(schema)
        self.assertEqual([e.message for e in validator.iter_errors(sample())], [])
        for name, board, path in rejected():
            with self.subTest(name):
                clean = copy.deepcopy(board)
                del clean["wiring"]["s3"]
                clean["resources"]["flash_bytes"] = 16 * MIB
                self.assertTrue(validator.is_valid(clean), "样板去掉 s3 段后应当合格，否则拒绝的原因不是这一段")
                self.assertFalse(validator.is_valid(board))

    def staged(self, board, out):
        _, project = build.stage(self.manifest(board), PRODUCT, self.work / out, None)
        return project

    def assert_dual_slot_project(self, project):
        self.assertEqual(af.read_csv(project / "partitions.csv"), TABLE_2X)
        self.assertEqual((project / "generated/xiaotai_s3.defaults").read_text(encoding="ascii"),
                         "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\n")
        self.assertIn('set(XIAOTAI_S3_PARTITION_LAYOUT "legacy-dual-ota")',
                      (project / "generated" / gen.CMAKE_NAME).read_text(encoding="utf-8"))

    def test_declared_table_is_the_one_2x_installed(self):
        """只换应用的升级沿用板上那张表，所以生成的表和 2.x 工程的必须逐行相同。"""
        legacy = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/partitions.csv"
        self.assertEqual(af.read_csv(legacy), TABLE_2X)
        self.assert_dual_slot_project(self.staged(sample(), "out"))

    def test_lckfb_board_declares_it_and_takes_the_shared_app(self):
        """登记板配 companion 不经 product_build.configure，是 stage() 的另一支。"""
        with mock.patch.object(build.product_build, "configure", side_effect=AssertionError("走错了分支")):
            _, project = build.stage(LCKFB, PRODUCT, self.work / "lckfb", None)
        self.assert_dual_slot_project(project)
        # 新镜像首次开机后由共享应用确认，否则回滚打开后每次重启都会退回旧槽。
        self.assertIn("esp_ota_mark_app_valid_cancel_rollback", (project / "main/main.c").read_text(encoding="utf-8"))

    def test_project_uses_the_defaults_and_refuses_to_build_without_rollback(self):
        cmake = (ROOT / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        before, after = cmake.split("project(xiaotai_app)")
        self.assertRegex(before, r"if\(XIAOTAI_GENERATED_BOARD AND XIAOTAI_S3_PARTITION_LAYOUT\)\s+"
                                 r'list\(APPEND SDKCONFIG_DEFAULTS "generated/xiaotai_s3\.defaults"\)')
        self.assertRegex(after, r'XIAOTAI_S3_PARTITION_LAYOUT STREQUAL "legacy-dual-ota"\)\s+'
                                r"if\(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE\)\s+message\(FATAL_ERROR")

    def test_board_without_the_section_keeps_one_app(self):
        board = sample()
        del board["wiring"]["s3"]
        project = self.staged(board, "out")
        self.assertIn("factory, app, factory, 0x10000", (project / "partitions.csv").read_text(encoding="utf-8"))
        self.assertFalse((project / "generated/xiaotai_s3.defaults").exists())
        self.assertNotIn("S3_PARTITION_LAYOUT",
                         (project / "generated" / gen.CMAKE_NAME).read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
