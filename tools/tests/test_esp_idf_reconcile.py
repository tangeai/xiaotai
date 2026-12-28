# SPDX-License-Identifier: MIT
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import generate_3_0_config as gen

CHECK = ROOT / "tools/firmware/platforms/esp_idf_reconcile.py"
PLAN = {"total": dict(flash_bytes=1000, iram_bytes=100, dram_bytes=200, psram_bytes=400)}
MAP = """Linker script and memory map
.flash.text     0x42000000  0x320
 .flash.text    0x42000000  0x320 libmain.a(main.c.obj)
.flash.rodata   0x3c000000  0x50
.iram0.text     0x40370000  0x64
.dram0.data     0x3fc88000  0x14
.dram0.bss      0x3fc88014  0xb4
.ext_ram.dummy  0x3c000000  0x4000
.ext_ram.bss
                0x3c004000  0x190
.debug_info     0x00000000  0x14ce
"""


def region(**sections):
    return {"size": sum(sections.values()), "size_diff": 0,
            "sections": {name: {"size": size, "size_diff": 0} for name, size in sections.items()}}


def archive(flash=800):
    return {"abbrev_name": "libmain.a", "size": flash + 700, "size_diff": 0, "memory_types": {
        "Flash Code": region(**{".flash.text": flash}),
        "DIRAM": region(**{".iram0.text": 100, ".dram0.bss": 200}),
        "External RAM": region(**{".ext_ram.bss": 400})}}


class Reconcile(unittest.TestCase):
    def check(self, actual, code=0, budget=PLAN, *args):
        with tempfile.TemporaryDirectory() as directory:
            plan = Path(directory) / "budget.json"
            plan.write_text(json.dumps(budget))
            is_map = isinstance(actual, str)
            size = Path(directory) / ("app.map" if is_map else "size.json")
            size.write_text(actual if is_map else json.dumps(actual))
            result = subprocess.run([sys.executable, CHECK, plan, size, *args], capture_output=True, text=True)
            self.assertEqual(result.returncode, code, result.stdout + result.stderr)
            self.assertNotIn("Traceback", result.stderr)
            return result.stdout if code != 2 else result.stderr

    def test_archive_totals_inclusive_threshold(self):
        for amount in (750, 1050):
            with self.subTest(amount=amount):
                report = self.check({"libmain.a": archive(amount)})
                self.assertIn("15.00%", report)
        for amount in (749, 1051):
            report = self.check({"libmain.a": archive(amount)}, 1)
            self.assertRegex(report, rf"Flash\s+1000\s+{amount + 100}\s+[+-]151\s+[+-]15.10%\s+FAIL")

    def test_map_output_sections_only_and_multiple_failures(self):
        self.check(MAP)
        report = self.check(MAP.replace("0x64", "0x50").replace("0xb4", "0xdc").replace("0x190", "0x120"), 1)
        self.assertRegex(report, r"IRAM\s+100\s+80\s+-20\s+-20.00%\s+FAIL")
        self.assertRegex(report, r"DRAM\s+200\s+240\s+\+40\s+\+20.00%\s+FAIL")
        self.assertRegex(report, r"PSRAM\s+400\s+288\s+-112\s+-28.00%\s+FAIL")

    def test_tls_bss_is_noload_but_initialized_data_counts(self):
        linked = MAP + ".flash.tbss 0x3c000050 0x100\n.flash.tdata 0x3c000150 0x10\n"
        self.assertRegex(self.check(linked), r"Flash\s+1000\s+1016")

    def test_idf_json_archive_section_keys_and_totals_are_not_double_counted(self):
        size = {"libmain.a": {".flash.text": 800, ".iram0.text": 100, ".dram0.bss": 200,
                              ".ext_ram.bss": 400, "ram_st_total": 700, "flash_total": 900},
                "libnet.a": {".flash.rodata": 100, "flash_total": 100, "ram_st_total": 0}}
        self.assertRegex(self.check(size), r"Flash\s+1000\s+1000")

    def test_idf_layout_and_zero_baseline(self):
        # CI size.json reports flash capacity separately from the linked binary.
        size = {"version": "1.2", "total_size": 990, "bin_bytes": 1000, "flash_bytes": 16777216,
                "layout": [{"name": "Flash Code", "used": 890},
                           {"name": "DIRAM", "used": 300,
                            "parts": {".text": {"size": 100}, ".bss": {"size": 200}}}]}
        plan = {"total": dict(PLAN["total"], psram_bytes=0)}
        self.assertRegex(self.check(size, budget=plan), r"Flash\s+1000\s+1000")
        size["layout"].append({"name": "External RAM", "used": 1})
        self.assertRegex(self.check(size, 1, plan), r"PSRAM\s+0\s+1\s+\+1\s+n/a\s+FAIL")

    def test_existing_generated_report_combines_internal_ram(self):
        with tempfile.TemporaryDirectory() as directory:
            board = Path(directory) / "board.json"
            manifest = gen.read_json(ROOT / "boards/xmini/c3-v3/board.json")
            manifest["resources"]["reserved_bytes"] = {"flash_bytes": 1048576}
            board.write_text(json.dumps(manifest))
            files = gen.render(ROOT, board, ROOT / "products/companion/product.json")
        plan = json.loads(files["budget.json"])
        total = plan["total"]
        linked = total["flash_bytes"] - sum(plan["components"][k]["flash_bytes"] for k in ("reserved", "partitions"))
        size = {"total_size": linked, "layout": [{"name": "Flash Code", "used": linked - 100},
                {"name": "DRAM", "used": total["ram_bytes"] - 100}, {"name": "IRAM", "used": 100}]}
        report = self.check(size, budget=plan)
        self.assertIn("IRAM+DRAM", report)
        self.assertRegex(report, rf"Flash\s+{linked}\s+{linked}")
        size["layout"][1]["used"] *= 2
        self.assertRegex(self.check(size, 1, plan), r"IRAM\+DRAM.*FAIL")

    def test_reject_bad_inputs(self):
        for data in ({}, [], {"lib.a": {}}, {"layout": [], "total_size": 5},
                     "unrecognized", ".flash.text 0x42000000 0x100", {"lib.a": archive(-1)}):
            with self.subTest(data=data):
                self.assertTrue(self.check(data, 2))
        for value in (None, -1, 1.2, True, "1024"):
            self.assertIn("iram_bytes", self.check(MAP, 2, {"total": dict(PLAN["total"], iram_bytes=value)}))
        self.assertIn("dram_bytes", self.check(MAP, 2, {"total": {"flash_bytes": 1, "iram_bytes": 1, "psram_bytes": 0}}))

    def test_explicit_split_detects_offsetting_drift(self):
        plan = {"total": dict(flash_bytes=1000, ram_bytes=300, psram_bytes=400)}
        self.check(MAP, budget=plan)
        report = self.check(MAP, 1, plan, "--iram-bytes", "140")
        self.assertRegex(report, r"IRAM\s+140\s+100\s+-40.*FAIL")
        self.assertRegex(report, r"DRAM\s+160\s+200\s+\+40.*FAIL")
        self.check(MAP, 2, plan, "--iram-bytes", "301")
        self.check(MAP, 2, PLAN, "--iram-bytes", "140")

    def test_c3_shared_region_named_dram(self):
        # Xmini C3, CI artifact 18034869054. IDF places .text in the DRAM region.
        report = {"total_size": 1673458, "bin_bytes": 1673824, "layout": [
            {"name": "Flash Code", "used": 1263314}, {"name": "Flash Data", "used": 335740},
            {"name": "DRAM", "used": 140776, "parts": {
                ".bss": {"size": 66144}, ".text": {"size": 60440}, ".data": {"size": 14192}}},
            {"name": "RTC SLOW", "used": 60}]}
        plan = {"total": dict(flash_bytes=1673824, iram_bytes=60440, dram_bytes=80336, psram_bytes=0)}
        self.check(report, budget=plan)
        report["layout"][2]["parts"].pop(".text")
        self.check(report, 2, plan)


if __name__ == "__main__":
    unittest.main()
