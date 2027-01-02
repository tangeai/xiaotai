# SPDX-License-Identifier: MIT
"""Offline GNU ld fixtures, generated IDF linker rules and firmware CI."""
from fnmatch import fnmatchcase
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from textwrap import dedent
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0  # noqa: E402

CLI = ROOT / "tools/firmware/memory_budget_audit.py"
BASELINE = CLI.with_name("memory_budget_baseline.json")
S3 = "lckfb-szpi-esp32s3"
C3 = "xmini-c3-v3"
P4 = "waveshare-esp32p4-touch-lcd-43c-v10"
AI = "libxiaotai_desk.a(live_session_ai.c.obj)"
MAP = """Discarded input sections
 .bss.s_ai_turn 0x00000000 0x2000 libxiaotai_desk.a(live_session_ai.c.obj)
Linker script and memory map
.iram0.vectors 0x40370000 0x10
.iram0.text 0x40370010 0x70
.iram0.text_end 0x40370080 0x100
.dram0.dummy 0x3fc80000 0x180
.dram0.data 0x3fc80180 0x20
.noinit 0x3fc801a0 0x10
.rtc.text 0x50000000 0x8
.rtc_noinit 0x50000008 0x4
.ext_ram.dummy 0x3c000000 0x40000
.ext_ram.bss
                0x3c040000 0x100
 .bss.s_ai_turn
                0x3c040000 0x30 esp-idf/xiaotai_desk/libxiaotai_desk.a(live_session_ai.c.obj)
.dram0.bss 0x3fc801b0 0x40
 .bss.s_lock 0x3fc801b0 0x4 libxiaotai_desk.a(live_session_ai.c.obj)
.flash.text 0x42000000 0x200
 .text.foo 0x42000000 0x200 libmain.a(main.c.obj)
.flash.rodata 0x3c000020 0x100
.flash.appdesc 0x3c000000 0x20
.flash.tbss 0x3c000120 0x100
.flash.rodata_noload 0x3c000220 0x200
.debug_info 0x00000000 0x98765
"""


class MemoryAudit(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "xiaotai_app.map"
        self.plan = self.path.with_suffix(".json")
        self.path.write_text(MAP, encoding="utf-8")
        self.board = {
            "platform": "esp-idf",
            "quad_state": [AI + ":s_ai_turn"],
            "bytes": dict(dram_data=32, dram_bss=64, dram_other=16, iram=128, rtc=12,
                          spm=0, psram_bss=256, flash_text=512, flash_rodata=256,
                          flash_other=32, app_bin=1024),
            "limits": {"internal_ram": {"warn": 16, "fail": 32},
                       "flash": {"warn": 32, "fail": 64}},
        }
        self.config = {"version": 1, "boards": {S3: self.board}}

    def run_cli(self, code=0, board=S3, fmt="--json", config=None, relative=False):
        self.plan.write_text(json.dumps(self.config if config is None else config), encoding="utf-8")
        path = self.path.name if relative else self.path
        result = subprocess.run([sys.executable, "-B", CLI, "--board", board, "--map", path,
                                 "--baseline", self.plan, fmt], cwd=self.path.parent,
                                 capture_output=True, encoding="utf-8")
        self.assertNotIn("Traceback", result.stderr)
        self.assertEqual(result.returncode, code, result.stdout + result.stderr)
        if code == 2:
            self.assertIn("error:", result.stderr)
            return result.stderr
        return json.loads(result.stdout) if fmt == "--json" else result.stdout

    def test_sections_and_reports(self):
        report = self.run_cli()
        self.assertEqual(report, self.run_cli())
        self.assertEqual((report["status"], report["board"], report["platform"]), ("PASS", S3, "esp-idf"))
        metrics = report["metrics"]
        self.assertEqual(metrics["internal_ram"]["bytes"], 252)
        self.assertEqual(metrics["flash"]["bytes"], 800)
        self.assertEqual(metrics["psram_bss"]["bytes"], 256)
        self.assertEqual(report["limits"], self.board["limits"])
        self.assertNotIn("app_bin", metrics)
        self.assertTrue(all(row["delta"] == 0 for row in metrics.values()))
        self.assertEqual(report["quad_state"][0]["bytes"], 48)
        markdown = self.run_cli(fmt="--markdown")
        for token in (S3, "PASS", "internal_ram", "flash", "psram_bss", "s_ai_turn", ".ext_ram.bss", "16 / 32"):
            self.assertIn(token, markdown)

    def test_rtc_and_spm_exclude_non_payload_sections(self):
        self.path.write_text(MAP + """.rtc.dummy 0x50000000 0x80
.rtc_dummy 0x50000000 0x80
.rtc.data_noload 0x50000000 0x80
.spm.dummy 0x30100000 0x80
.spm.text_end 0x30100000 0x80
.spm.heap_start 0x30100000 0x80
.spm.tbss 0x30100000 0x80
""", encoding="utf-8")
        metrics = self.run_cli()["metrics"]
        self.assertEqual(metrics["rtc"]["bytes"], 12)
        self.assertEqual(metrics["spm"]["bytes"], 0)
        self.assertEqual(metrics["internal_ram"]["bytes"], 252)

    def test_empty_output_section_and_wrapped_header(self):
        for body in ("\n", " *(.eh_frame .eh_frame.*)\n"):
            with self.subTest(body=body):
                self.path.write_text(MAP + ".eh_frame\n" + body + ".flash.init_array\n"
                                     "                0x3c000120 0x8 load address 0x40000120\n", encoding="utf-8")
                self.assertEqual(self.run_cli()["metrics"]["flash"]["delta"], 8)

    def test_corrupt_output_section_is_not_empty(self):
        for tail in (" broken", " 0x3c000120 0x8 junk", "\n                0x3c000120 bad"):
            with self.subTest(tail=tail):
                self.path.write_text(MAP + ".eh_frame" + tail + "\n", encoding="utf-8")
                self.assertIn(".eh_frame", self.run_cli(2))

    def test_riscv_and_board_selection(self):
        for board in (C3, P4):
            with self.subTest(board=board):
                self.config["boards"][board] = self.board
                self.board["quad_state"] = []
                self.board["bytes"]["psram_bss"] = 0
                self.path.write_text(MAP[:MAP.index(".ext_ram")] + MAP[MAP.index(".dram0.bss"):],
                                     encoding="utf-8")
                report = self.run_cli(board=board)
                self.assertEqual(report["status"], "PASS")
                self.assertEqual(report["quad_state"], [])

    def test_riscv_spm_and_explicit_offload(self):
        self.config["boards"][P4] = self.board
        self.path.write_text(MAP + ".spm.text 0x30100000 0x8\n.spm.data 0x30100008 0x8\n"
                             ".dram1.bss 0x4ff20000 0x10\n.dram1.heap_start 0x4ff20010 0x8\n", encoding="utf-8")
        report = self.run_cli(board=P4)
        self.assertEqual(report["metrics"]["internal_ram"]["delta"], 32)
        self.assertEqual(report["metrics"]["dram_bss"]["bytes"], 80)
        self.assertEqual(report["quad_state"][0]["status"], "PASS")
        self.assertEqual(report["status"], "WARN")

    def test_inclusive_budgets(self):
        for delta, status in ((-4, "PASS"), (16, "PASS"), (17, "WARN"), (32, "WARN"), (33, "FAIL")):
            with self.subTest(delta=delta):
                self.path.write_text(MAP.replace("0x40\n", f"{64 + delta:#x}\n"), encoding="utf-8")
                report = self.run_cli(int(status == "FAIL"))
                self.assertEqual(report["status"], status)
                self.assertEqual(report["metrics"]["internal_ram"]["delta"], delta)
        self.path.write_text(MAP.replace(".dram0.data 0x3fc80180 0x20", ".data 0x3fc80180 0x100"), encoding="utf-8")
        self.assertEqual(self.run_cli(1)["metrics"]["internal_ram"]["status"], "FAIL")

    def test_flash_and_optional_binary_have_independent_limits(self):
        self.path.write_text(MAP.replace("0x42000000 0x200", "0x42000000 0x241"), encoding="utf-8")
        self.assertEqual(self.run_cli(1)["metrics"]["flash"]["status"], "FAIL")
        self.path.write_text(MAP, encoding="utf-8")
        self.path.with_suffix(".bin").write_bytes(bytes(1100))
        self.assertEqual(self.run_cli(1)["metrics"]["app_bin"]["delta"], 76)

    def test_fallback_reports_actual_owner_even_when_total_unchanged(self):
        for section in (".dram0.bss", ".dram1.bss", ".bss"):
            with self.subTest(section=section):
                data = MAP.replace(".dram0.bss 0x3fc801b0 0x40\n", "")
                data = data.replace(" .bss.s_ai_turn\n", f"{section} 0x3c040000 0x40\n .bss.s_ai_turn\n")
                self.path.write_text(data, encoding="utf-8")
                result = self.run_cli(1)
                self.assertEqual(result["status"], "FAIL")
                self.assertEqual(result["metrics"]["internal_ram"]["delta"], 0)
                entry = result["quad_state"][0]
                self.assertEqual((entry["section"], entry["bytes"]), (section, 48))
                summary = self.run_cli(1, fmt="--markdown")
                for token in (section, AI, "s_ai_turn", "48", "FAIL"):
                    self.assertIn(token, summary)

    def test_missing_or_wrong_object_and_double_placement(self):
        for data in (MAP.replace("s_ai_turn", "s_ai_turned"), MAP.replace(AI, "libother.a(other.c.obj)"),
                     MAP.replace(".bss.s_lock", ".bss.s_ai_turn")):
            with self.subTest(data=data):
                self.path.write_text(data, encoding="utf-8")
                self.assertEqual(self.run_cli(1)["status"], "FAIL")

    def test_moved_symbol_identifies_new_object_and_section(self):
        data = MAP.replace(".bss.s_ai_turn", ".bss.removed").replace(".bss.s_lock", ".sbss.s_ai_turn")
        self.path.write_text(data.replace(AI, "libother.a(moved.c.obj)"), encoding="utf-8")
        row = self.run_cli(1)["quad_state"][0]
        self.assertEqual(row["target"], AI + ":s_ai_turn")
        self.assertEqual(row["actual"], "libother.a(moved.c.obj):s_ai_turn")
        self.assertEqual((row["section"], row["bytes"]), (".dram0.bss", 4))

    def stage_changed_rules(self):
        build = self.path.parent / "build"
        build.mkdir()
        self.path = self.path.rename(build / self.path.name)
        fragment = build.parent / "project/main/quad_state.lf"
        fragment.parent.mkdir(parents=True)
        fragment.write_text("[scheme:quad_state]\nentries:\n    bss -> extern_ram\n"
                            "[mapping:quad_desk_state]\narchive: libxiaotai_desk.a\n"
                            "entries:\n    live_session_ai:s_ai_scratch (quad_state)\n", encoding="utf-8")

    def test_staged_rule_drift(self):
        self.stage_changed_rules()
        report = self.run_cli(1)
        self.assertEqual(report["status"], "FAIL")
        self.assertEqual(report["quad_state"][0]["mapping"], "not staged")
        self.assertEqual(report["quad_state"][1]["mapping"], "not baselined")
        self.assertIn("not staged", self.run_cli(1, fmt="--markdown"))

    def test_relative_map_detects_both_directions_of_rule_drift(self):
        self.stage_changed_rules()
        report = self.run_cli(1, relative=True)
        self.assertEqual([row["mapping"] for row in report["quad_state"]], ["not staged", "not baselined"])

    def test_bad_thresholds_and_corrupt_optional_section(self):
        self.board["limits"]["flash_text"] = "invalid"
        self.run_cli(2)
        del self.board["limits"]["flash_text"]
        self.path.write_text(MAP.replace(".rtc.text 0x50000000 0x8", ".rtc.text 0x50000000 bad"), encoding="utf-8")
        self.run_cli(2)

    def test_invalid_inputs(self):
        self.run_cli(2, board="unknown")
        for bad in (None, True, -1, "100"):
            self.board["bytes"]["dram_data"] = bad
            self.run_cli(2)
        self.board["bytes"]["dram_data"] = 32
        for bad in ({}, [], {"version": 1, "boards": {S3: {}}}):
            self.run_cli(2, config=bad)
        self.board["limits"]["flash"]["warn"] = 100
        self.run_cli(2)
        self.board["limits"]["flash"]["warn"] = 32
        for text in ("", "invalid", MAP.split(".flash.rodata")[0], MAP.replace("0x40\n", "oops\n")):
            self.path.write_text(text, encoding="utf-8")
            self.run_cli(2)
        self.path.unlink()
        self.run_cli(2)

    def test_repository_baselines_match_staged_linker_rules(self):
        from firmware import memory_budget_audit as audit
        baseline = json.loads(BASELINE.read_text(encoding="utf-8"))
        self.assertEqual(baseline["source"]["profile"], "development")
        self.assertEqual(baseline["source"]["product"], "companion")
        self.assertIs(baseline["source"]["tirtc"], False)
        boards = baseline["boards"]
        for board, directory in ((S3, "lckfb/szpi-esp32s3"), (C3, "xmini/c3-v3"),
                                 (P4, "waveshare/esp32p4-touch-lcd-43c")):
            with self.subTest(board=board), tempfile.TemporaryDirectory() as out:
                plan = audit.load_board(BASELINE, board)
                self.assertEqual(plan, boards[board])
                self.assertGreater(plan["bytes"]["app_bin"], 0)
                _, project = build_3_0.stage(ROOT / "boards" / directory / "board.json",
                                             ROOT / "products/companion/product.json", Path(out), None)
                fragment = project / "main/quad_state.lf"
                self.assertEqual(fragment.is_file(), board == S3)
                rules = audit.quad_rules(fragment) if fragment.is_file() else []
                self.assertCountEqual(plan["quad_state"], rules)
                if board == S3:
                    self.assertEqual(len(rules), 11)
                    template = ROOT / "firmware/esp-idf/app/main/quad_state.lf"
                    self.assertTrue(set(audit.quad_rules(template)) <= set(rules))
                    self.assertIn(AI + ":s_ai_turn", rules)
                    self.assertIn("libxiaotai_desk.a(live_business.c.obj):s_live", rules)


class FirmwareWorkflow(unittest.TestCase):
    workflow = ".github/workflows/firmware-build-3.0.yml"
    source = (ROOT / workflow).read_text(encoding="utf-8")

    def test_pr_paths(self):
        trigger = self.source.split("  pull_request:", 1)[1].split("  schedule:", 1)[0]
        self.assertIn("'3.0'", trigger.split("paths:", 1)[0])
        patterns = re.findall(r"^      - '([^']+)'$", trigger, re.M)
        for path in (self.workflow, CLI.relative_to(ROOT).as_posix(), BASELINE.relative_to(ROOT).as_posix(),
                     "firmware/esp-idf/app/main/quad_state.lf"):
            matches = [p for p in patterns if fnmatchcase(path, p.lstrip("!"))]
            self.assertTrue(matches and not matches[-1].startswith("!"), path)

    def test_matrix_matches_baselines(self):
        baseline = json.loads(BASELINE.read_text(encoding="utf-8"))
        matrix = self.source.split("      matrix:", 1)[1].split("    env:", 1)[0]
        self.assertIn("        include:\n", matrix)
        self.assertCountEqual(re.findall(r"^          - board: (\S+)$", matrix, re.M),
                              [S3, C3, P4, "m5stack-cores3-lite", "waveshare-esp32-c6-touch-amoled-1-8-v2"])
        boards = re.findall(r"^          - board: (\S+)\n            memory_audit: true$", matrix, re.M)
        self.assertCountEqual(boards, [S3, C3, P4])
        self.assertCountEqual(boards, baseline["boards"])
        self.assertIn("container: espressif/idf:" + baseline["source"]["sdk"].split()[-1], self.source)
        self.assertIn("BOARD: ${{ matrix.board }}", self.source)
        self.assertIn("fail-fast: false", self.source)

    def test_audit_step_reports_and_blocks(self):
        build = """python3 tools/build.py --board "$BOARD" --tirtc-dir '' --out /tmp/firmware"""
        steps = self.source.split(build, 1)[1].split("\n      - ")
        audit = [step for step in steps if "tools/firmware/memory_budget_audit.py" in step]
        self.assertEqual(len(audit), 1)
        self.assertIn("if: matrix.memory_audit\n", audit[0])
        self.assertIn("shell: bash", audit[0])
        self.assertNotIn("continue-on-error", self.source)
        upload = self.source.split("uses: actions/upload-artifact@", 1)[1]
        self.assertIn("!cancelled() && steps.build.outcome == 'success'", upload)
        self.assertIn("path: report/", upload)
        script = dedent(audit[0].split("run: |\n", 1)[1])
        # Keep every other S3 target in external RAM when moving s_ai_turn.
        targets = json.loads(BASELINE.read_text(encoding="utf-8"))["boards"][S3]["quad_state"]
        rows = "".join(f" .bss.{symbol} 0x3c040080 0x4 {owner}\n"
                       for owner, symbol in (t.split(":") for t in targets) if symbol != "s_ai_turn")
        s3 = MAP.replace(" .bss.s_ai_turn\n", rows + " .bss.s_ai_turn\n")
        fallback = s3.replace(" .bss.s_ai_turn\n", ".dram1.bss 0x3c040000 0x30\n .bss.s_ai_turn\n")
        # Execute the workflow shell against the real CLI with only the build root relocated.
        cases = [(C3, MAP, 0), (P4, MAP, 0), (S3, s3, 0), (S3, fallback, 1),
                 (C3, MAP + ".bss 0x0 0x30000\n", 1), (P4, MAP + ".flash.text 0x0 0x700000\n", 1),
                 (C3, "bad", 2)]
        for board, data, code in cases:
            with self.subTest(board=board, code=code), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "tools").symlink_to(ROOT / "tools", target_is_directory=True)
                (root / "report").mkdir()
                (root / "build").mkdir()
                (root / "build/xiaotai_app.map").write_text(data, encoding="utf-8")
                (root / "build/xiaotai_app.bin").write_bytes(b"app")
                summary = root / "step summary"
                result = subprocess.run(["bash", "-eo", "pipefail", "-c", script.replace("/tmp/firmware", ".")],
                                        cwd=root, capture_output=True, encoding="utf-8",
                                        env=dict(os.environ, BOARD=board, GITHUB_STEP_SUMMARY=str(summary)))
                self.assertEqual(result.returncode, code, result.stderr)
                if code == 2:
                    self.assertIn("invalid audit input", result.stderr)
                    continue
                report = json.loads((root / "report/memory-budget.json").read_text(encoding="utf-8"))
                self.assertEqual(report, json.loads(result.stdout))
                self.assertEqual(report["board"], board)
                self.assertEqual(report["metrics"]["app_bin"]["bytes"], 3)
                markdown = summary.read_text(encoding="utf-8")
                self.assertEqual(markdown, (root / "report/memory-budget.md").read_text(encoding="utf-8"))
                self.assertIn(f"### {board} (esp-idf) — {'FAIL' if code else 'PASS'}", markdown)
                if board == S3 and code:
                    failures = [row["target"] for row in report["quad_state"] if row["status"] == "FAIL"]
                    self.assertEqual(failures, [AI + ":s_ai_turn"])
                    self.assertIn(f"`{AI}:s_ai_turn` | baseline | `.dram1.bss` | 48 | FAIL", markdown)


if __name__ == "__main__":
    unittest.main()
