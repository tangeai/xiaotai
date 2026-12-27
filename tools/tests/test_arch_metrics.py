# SPDX-License-Identifier: MIT
"""Exercise arch_metrics through the CLI against a disposable Git worktree."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[1] / "arch_metrics.py"
TABLE = "tools/3_0_header_layers.json"
HOT = "core/desk/src/hot.c"
STATE = "core/desk/src/live_state.h"
HEADER = "hal/include/xiaotai/demo.h"


class MetricsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.git("init", "-q")
        self.write(TABLE, '{"headers":{"xiaotai/demo.h":"hal"}}')
        self.write(HEADER, "typedef struct { int x; } demo_t;\n")
        self.write(HOT, "int a;\n" * 1501)
        self.write(STATE, "typedef struct { bool a; struct { int x; } b; } live_state_t;")
        self.commit("fix: initial")

    def git(self, *args):
        subprocess.run(["git", *args], cwd=self.root, check=True, capture_output=True)

    def commit(self, message):
        self.git("add", ".")
        self.git("-c", "user.name=Test", "-c", "user.email=test@example.org",
                 "commit", "-qm", message)

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def cli(self, *args, expected=0):
        result = subprocess.run([sys.executable, str(TOOL), *args], cwd=self.root,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, expected, result.stderr + result.stdout)
        return result.stdout

    def test_red_rules(self):
        for rule, path, content in [
            (1, "tools/3_0_boundary_exceptions.json", '[{"issue":1}]'),
            (1, "tools/3_0_policy.json", '{"allow":[{"path":"core/a"}]}'),
            (1, "tools/3_0_dual_track_ledger.json", '{"entries":[{"issue":1}]}'),
            (2, TABLE, '{"headers":{"xiaotai/demo.h":"core"}}'),
            (2, TABLE, '{"headers":{}}'),
            (2, TABLE, '{"headers":{"xiaotai/demo.h":"hal","xiaotai/gone.h":"net"}}'),
            (3, "common/a/include/xiaotai/demo2.h", "extern int xiaotai_hal_get(void);"),
            (3, "core/a/src/a.c", '#include "../../b/src/b.h"'),
            (3, "core/a/CMakeLists.txt", 'target_include_directories(a PRIVATE "../b/src")'),
            (3, "hal/src/a.c", "void __attribute__((weak)) f(void) {}"),
            (3, "net/src/a_test.c", ""),
            (4, "app/src/a.c", "#ifdef CONFIG_IDF_TARGET_ESP32S3\n#endif"),
            (4, "common/framework/src/a.c", '#include "freertos/task.h"'),
            (4, "core/a.c", "esp_restart();"),
            (5, STATE, "typedef struct { bool a, b; } live_state_t;"),
            (6, "core/src/a.c", '#include "xiaotai/json_reader.h"'),
            (6, "core/src/a.c", "#define CALL_COMMAND 0x2000U"),
            (6, "core/src/a.c", "foo(\"openid\");"),
            (6, "core/src/a.c", "int wx_user;"),
            (7, "core/media/src/a.c", "while (!ready(x)) {\n xiaotai_delay_ms(5U);\n}"),
            (7, "net/src/a.c", "while (busy) xiaotai_delay_ms(1);"),
            (8, HOT, "int a;\n" * 1532),
        ]:
            with self.subTest(rule=rule, path=path, content=content[:40]):
                self.write(path, content)
                output = self.cli("--diff", "HEAD", expected=1)
                self.assertIn(f"ERROR R{rule} ", output)
                (self.root / path).unlink()
                self.git("restore", ".")

    def test_yellow_only(self):
        self.write("core/new.c", "int x;\n" * 850)
        self.write("net/src/a.c", "void f(void) {\n" + "x++;\n" * 150 + "}\n")
        self.write(HEADER, "typedef struct {\n void (*f)(void);\n} demo_ops_t;\n")
        self.write("app/a.c", '#include "xiaotai/live_assembly.h"')
        output = self.cli("--diff", "HEAD")
        for warning in ("new-file", "function", "protected", "ops", "fan-in"):
            self.assertIn("WARNING " + warning, output)

    def test_no_false_positives(self):
        self.write(HOT, "int a;\n" * 1531)
        self.write("app/a/src/new.c", '#include "../src/local.h"\n// ESP32\n'
                   '/* while (1) xiaotai_delay_ms(1); */\n')
        self.write("core/a.c", '/* wx_user */\nchar *p = "while(x) xiaotai_delay_ms(";\n')
        self.write("core/media/m.c", '#include "json.h"')
        self.write("app/tests/test.c", "esp_restart();")
        self.write("common/a/src/a.c", "void f(void) { xiaotai_hal_get(); }")
        self.write("core/a/CMakeLists.txt", "# ../b/src\nset(SOURCES ../b/src/file.c)\n")
        self.write("net/new.c", "\n" * 800)
        self.assertNotIn("WARNING", self.cli("--diff", "HEAD"))

    def test_origin_self_check_and_thresholds(self):
        self.write("core/a.c", "int wx_user;\n")
        self.write("core/b.c", "int a;\n" * 1500)
        self.write("app/f.c", "void f(void) {\n" + "x++;\n" * 148 + "}\n")
        self.commit("fix: baseline")
        self.git("update-ref", "refs/remotes/origin/3.0", "HEAD")
        self.assertEqual(self.cli("--diff", "origin/3.0"), "0 regression(s)\n")
        self.write("core/b.c", "int a;\n" * 1531)
        self.write("core/a.c", "/* existing */ int wx_user;\n")
        self.write(STATE, "typedef struct { bool renamed; } live_state_t;")
        self.assertEqual(self.cli("--diff", "origin/3.0"), "0 regression(s)\n")
        self.write("app/f.c", "void f(void) {\n" + "x++;\n" * 149 + "}\n")
        self.assertIn("WARNING function", self.cli("--diff", "origin/3.0"))

    def test_metrics_counts(self):
        self.write("net/a.c", "#ifdef ESP_PLATFORM\n#endif\n")
        self.write("core/desk/src/a.c", '#include "xiaotai/live_assembly.h"\n')
        self.write("core/media/src/b.c", '#include "xiaotai/live_assembly.h"\n')
        self.write("tools/3_0_dual_track_ledger.json", '[{"issue":7},{"issue":8}]')
        self.write("tools/3_0_boundary_exceptions.json", '[{"count":4}]')
        self.write("app/a.c", "while (busy()) xiaotai_delay_ms(10);")
        report = json.loads(self.cli("--format", "json"))
        self.assertEqual(report["M1"]["exceptions"], 1)
        self.assertEqual(report["M5"], 1)
        self.assertEqual(report["M9"], 2)
        self.assertEqual(report["M10"]["layers"], 2)
        self.assertEqual(report["M11"]["desk"], 1503)
        self.assertEqual(report["M12"], 1)
        self.assertEqual(report["history"]["30d"]["rewrite"][HOT], 1)

    def test_committed_diff_and_reports(self):
        self.write("core/a.c", "int wx_user;")
        self.commit("refactor(core): change")
        self.assertIn("ERROR R6 ", self.cli("--diff", "HEAD~1", expected=1))
        self.cli("--diff", "HEAD")
        report = json.loads(self.cli("--format", "json"))
        for i in range(1, 13):
            self.assertIn(f"M{i}", report)
        self.assertEqual(report["M4"], 1)
        self.assertEqual(report["M3"]["max_lines"], 1501)
        self.assertEqual(report["history"]["7d"]["fix_refactor"], 1)
        self.assertIn("M12", self.cli("--format", "md"))

    def test_real_header_layout_and_exclusions(self):
        self.write(HEADER, '#ifdef __cplusplus\nextern "C" {\n#endif\n'
                   'typedef struct { void (*f)(void); } old_ops_t;\n'
                   'typedef struct { uint16_t major, minor; uint32_t size; } good_ops_t;\n'
                   '#ifdef __cplusplus\n}\n#endif\n')
        self.write("app/fonts/shards/ui_font_cn_01.inc", "0,\n" * 5000)
        self.write("core/generated/a.c", "int wx_user;\n" * 5000)
        self.write("core/a.c", "// Generated by codegen\n" + "int wx_user;\n" * 5000)
        self.write("tools/3_0_policy.json", '{"weak_allowlist":["hal/src/a.c"]}')
        self.write("hal/src/a.c", "__attribute__((weak)) void f(void) {}")
        report = json.loads(self.cli("--format", "json"))
        self.assertEqual(report["M3"]["max_lines"], 1501)
        self.assertEqual(report["M8"]["unversioned_ops"], 1)
        self.assertFalse(report["M6"])
        self.assertNotIn("weak", report["M7"])


if __name__ == "__main__":
    unittest.main()
