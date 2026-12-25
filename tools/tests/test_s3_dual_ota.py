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

import build as dispatcher  # noqa: E402
import build_3_0 as build  # noqa: E402
import generate_3_0_config as gen  # noqa: E402
from firmware import board_smoke, board_wiring, external_project  # noqa: E402

PRODUCT = ROOT / gen.COMPANION
LAYOUT = "legacy-dual-ota"
MIB = 1 << 20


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

    def test_generation_refuses_instead_of_falling_back_to_one_app(self):
        """装配还没有：每个生成入口都要拒绝，不能写出单应用分区，也不留下输出目录。"""
        path = self.manifest(sample())
        out = self.work / "out"
        for name, entry in (("validate", lambda: gen.validate(ROOT, path, PRODUCT)),
                            ("render", lambda: gen.render(ROOT, path, PRODUCT)),
                            ("stage", lambda: build.stage(path, PRODUCT, out, None))):
            with self.subTest(name), self.assertRaisesRegex(gen.ConfigError, "S3 partition assembly not implemented"):
                entry()
        self.assertFalse(out.exists())
        if find_spec("jsonschema"):
            self.assertEqual([(e["code"], e["path"]) for e in dispatcher.contract_errors(ROOT, path)],
                             [("HARDWARE", "/wiring/s3/partition_layout")])

    def test_registered_companion_board_is_refused_too(self):
        """登记板配 companion 走 stage() 的另一支：不经 product_build.configure，分区表直接取芯片配置。"""
        path = ROOT / "boards/example/s3-dual-ota/board.json"  # 只在内存里，不落盘、不登记。
        self.assertFalse(path.exists())
        read = gen.read_json

        def stage(board, out):
            fake = lambda p: copy.deepcopy(board) if p == path else read(p)  # noqa: E731
            with mock.patch.object(gen, "read_json", side_effect=fake), \
                    mock.patch.object(build.product_build, "configure", side_effect=AssertionError("走错了分支")):
                return build.stage(path, PRODUCT, out, None)[1]

        plain = sample()
        del plain["wiring"]["s3"]
        project = stage(plain, self.work / "plain")
        self.assertIn("xiaotai_esp_app_start(", (project / "main/main.c").read_text(encoding="utf-8"))
        with self.assertRaisesRegex(gen.ConfigError, "S3 partition assembly not implemented"):
            stage(sample(), self.work / "refused")
        self.assertFalse((self.work / "refused").exists())

    def test_board_without_the_section_still_builds(self):
        board = sample()
        del board["wiring"]["s3"]
        _, project = build.stage(self.manifest(board), PRODUCT, self.work / "out", None)
        self.assertIn("factory, app, factory, 0x10000", (project / "partitions.csv").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
