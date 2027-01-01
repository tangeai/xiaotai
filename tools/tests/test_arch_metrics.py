# SPDX-License-Identifier: MIT
"""Exercise arch_metrics through the CLI against a disposable Git worktree."""
import json
import os
from unittest.mock import patch
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

TOOL = Path(__file__).resolve().parents[1] / "arch_metrics.py"
TABLE = "tools/3_0_header_layers.json"
HOT = "core/desk/src/hot.c"
STATE = "core/desk/src/live_state.h"
HEADER = "hal/include/xiaotai/demo.h"
# Synthetic consumers exercise M10 even after the old hub is removed.
M10_HUB = "live_assembly"


class MetricsRepo(unittest.TestCase):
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
                 "-c", "commit.gpgsign=false", "commit", "-qm", message)

    def write_include(self, path, stem):
        """Generate a source-only fixture. No header is opened or copied from the checkout."""
        self.write(path, f'#include "{stem}.h"\n')

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def cli(self, *args, expected=0, subdir="."):
        result = subprocess.run([sys.executable, str(TOOL), *args], cwd=self.root / subdir,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, expected, result.stderr + result.stdout)
        return result.stdout

    def track(self, issue):
        symbol = f"legacy_{issue}"
        path = f"core/old{issue}.c"
        self.write(path, f"void {symbol}(void) {{}}")
        return dict(id=f"old-{issue}", name="Old API", layer="core", owner_issue=issue,
                    status="active", introduced_for="migration", remove_when="last caller migrates",
                    markers={path: symbol})

    def ledger(self, *entries):
        self.write("tools/3_0_dual_track_ledger.json", json.dumps(list(entries)))


class MetricsTest(MetricsRepo):
    def test_board_friction_and_reports(self):
        for name in ("board.json", "README.md", "board_hooks.c", "sdkconfig.defaults"):
            self.write("boards/demo/panel/" + name, name)
        self.commit("add panel")
        self.git("mv", "boards/demo/panel", "boards/demo/renamed")
        self.commit("rename panel")
        self.write("boards/demo/renamed/board.json", "edit")
        self.write("boards/demo/nested/other/board.json", "{}")
        self.commit("edit existing board")
        self.write("boards/demo/large/board.json", "{}")
        for i in range(4):
            self.write(f"boards/demo/large/file {i}", "x")
        self.commit("five files")
        self.write("boards/demo/shared/board.json", "{}")
        self.write("tools/shared.py", "pass")
        self.commit("outside board directory")

        raw, md = self.cli("--format", "json,md").split("\n\n| 指标")
        audit = json.loads(raw)["onboarding_friction"]
        self.assertEqual(audit["window_days"], 30)
        self.assertEqual(audit["budgets"], {"same_chip_boards": 4, "new_chips": 8})
        group = audit["same_chip_boards"]
        self.assertEqual((group["count"], group["over_budget"]), (3, 2))
        self.assertEqual({e["path"]: (e["files"], e["outside_board"], e["over_budget"])
                          for e in group["entries"]}, {
            "boards/demo/panel": (4, 0, False),
            "boards/demo/large": (5, 0, True),
            "boards/demo/shared": (2, 1, True),
        })
        self.assertIn("同芯片新板 | 4 | 3 | 2", md)
        self.assertIn("boards/demo/large", md)
        self.assertIn("超预算", md)
        self.assertEqual(self.cli("--diff", "HEAD~1"), "0 regression(s)\n")

    def test_chip_friction_counts_existing_files_once(self):
        for i in range(9):
            self.write(f"shared/{i}", "base")
        self.write("firmware/alpha/app/main.c", "old")
        self.write("port/existing/old.c", "old")
        self.commit("seed an existing port")
        for folder in ("common", "include", "tests", "existing", "alpha"):
            self.write(f"port/{folder}/new.c", "new")
        self.write("port/alpha/nested/second.c", "second")
        self.write("firmware/alpha/app/main.c", "updated")
        self.write("boards/demo/first/board.json", '{"platform":"alpha"}')
        for i in range(8):
            self.write(f"shared/{i}", "updated")
        self.commit("introduce alpha with first board")
        self.write("port/beta/new.c", "new")
        self.git("mv", "shared/8", "shared/renamed")
        (self.root / "shared/7").unlink()
        for i in range(7):
            self.write(f"shared/{i}", "changed again")
        self.commit("introduce beta")

        audit = json.loads(self.cli())["onboarding_friction"]
        self.assertEqual(audit["same_chip_boards"]["count"], 0)
        group = audit["new_chips"]
        self.assertEqual((group["count"], group["over_budget"]), (3, 1))
        self.assertEqual({e["path"]: (e["files"], e["over_budget"]) for e in group["entries"]},
                         {"port/existing": (0, False), "port/alpha": (8, False), "port/beta": (9, True)})
        self.assertIn("新芯片 | 8 | 3 | 1", self.cli("--format", "md"))

    def test_friction_window_and_parent_outside_window(self):
        with patch.dict(os.environ, GIT_COMMITTER_DATE=f"{int(time.time()) - 10 * 86400} +0000"):
            self.write("port/early/first.c", "old")
            self.commit("older port")
        self.write("port/early/second.c", "recent")
        self.commit("extend an older port")
        self.assertEqual(json.loads(self.cli())["onboarding_friction"]["new_chips"]["count"], 1)
        report = json.loads(self.cli("--friction-days", "7"))
        self.assertEqual(report["onboarding_friction"]["window_days"], 7)
        self.assertEqual(report["onboarding_friction"]["new_chips"]["count"], 0)
        self.assertIn("30d", report["history"])
        self.cli("--friction-days", "0", expected=2)

    def test_friction_mixed_platforms_and_shallow_history(self):
        self.write("port/old/platform.c", "old")
        self.commit("existing platform")
        self.write("port/new/platform.c", "new")
        self.write("boards/demo/first/board.json", '{"platform":"new"}')
        self.write("boards/demo/second/board.json", '{"platform":"old"}')
        self.commit("two boards on different platforms")
        self.git("clone", "-q", "--depth=2", self.root.as_uri(), "shallow")
        audit = json.loads(self.cli(subdir="shallow"))["onboarding_friction"]
        self.assertEqual([e["path"] for e in audit["new_chips"]["entries"]], ["port/new"])
        self.assertEqual([e["path"] for e in audit["same_chip_boards"]["entries"]], ["boards/demo/second"])

    def test_friction_shallow_boundary_and_empty_history(self):
        self.write("port/old/old.c", "old")
        self.write("boards/demo/old/board.json", "{}")
        self.commit("snapshot")
        self.git("clone", "-q", "--depth=1", self.root.as_uri(), "shallow")
        self.git("init", "-q", "empty")
        for subdir in ("shallow", "empty"):
            with self.subTest(subdir=subdir):
                report = json.loads(self.cli(subdir=subdir))
                self.assertEqual(report["history"]["shallow"], subdir == "shallow")
                for group in ("same_chip_boards", "new_chips"):
                    self.assertEqual(report["onboarding_friction"][group]["entries"], [])
                self.assertIn("接入摩擦", self.cli("--format", "md", subdir=subdir))

    def test_assembly_metrics(self):
        path = "assembly/root.c"
        self.write(path, "int a;\n" * 1502)
        self.ledger(self.track(729))
        self.commit("refactor: stage assembly")
        self.write_include("assembly/private.h", f"xiaotai/{M10_HUB}")
        report = json.loads(self.cli())
        self.assertEqual(report["M3"]["largest"], path)
        self.assertEqual(report["M10"], {"layers": 1, "names": ["assembly"], "files": 1})
        self.write(path, "int a;\n" * 1533 + "esp_restart();\nwhile (busy) xiaotai_delay_ms(1);\nlegacy_729();")
        self.write("assembly/CMakeLists.txt", "include_directories(../core/live/src)")
        self.write_include("assembly/helper.h", "../net/src/private")
        output = self.cli("--diff", "HEAD", expected=1)
        for rule in (1, 3, 4, 7, 8):
            self.assertIn(f"ERROR R{rule} ", output)
        for name in ("assembly/CMakeLists.txt", "assembly/helper.h", "unregistered marker assembly/root.c"):
            self.assertIn(name, output)

    def test_invalid_thresholds_block_clean_diff(self):
        script = self.root / TOOL.name
        script.write_bytes(TOOL.read_bytes())
        config = TOOL.with_name("arch_metrics_thresholds.json")
        path = self.root / config.name
        valid = config.read_text(encoding="utf-8")
        cases = [None, "{", "null", "[]", '{"red": {}, "yellow": {}}']
        for group, rule, key in (("red", "R8", "max_growth"), ("yellow", "size", "new_file_lines"),
                                 ("yellow", "contracts", "header_growth"),
                                 ("yellow", "contracts", "monthly_growth_percent")):
            data = json.loads(valid)
            del data[group][rule][key]
            cases.append(json.dumps(data))
        for value in (True, -1, None, 1.5, "1", [], {}):
            data = json.loads(valid)
            data["red"]["R8"]["max_growth"] = value
            cases.append(json.dumps(data))
        for keys in ((), ("red",), ("yellow", "contracts")):
            data = json.loads(valid)
            section = data
            for key in keys:
                section = section[key]
            section["unexpected"] = 0
            cases.append(json.dumps(data))
        for content in cases:
            with self.subTest(content=content):
                if content is not None:
                    path.write_text(content, encoding="utf-8")
                result = subprocess.run([sys.executable, str(script), "--diff", "HEAD"], cwd=self.root,
                                        env=dict(os.environ, PYTHONPATH=str(TOOL.parent)),
                                        capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("arch_metrics_thresholds.json", result.stderr)
                self.assertNotIn("Traceback", result.stderr)

    def test_pr_ready_uses_target_script(self):
        self.write("tools/arch_metrics.py", 'print("target metrics")\nraise SystemExit(1)')
        result = subprocess.run([sys.executable, str(TOOL.with_name("check_pr_ready.py")),
                                 "--root", str(self.root), "--base", "HEAD", "--json"],
                                text=True, capture_output=True)
        check = next(c for c in json.loads(result.stdout)["checks"] if c["id"] == "arch_metrics")
        self.assertEqual(result.returncode, 1)
        self.assertIn("target metrics", check["details"])
        self.assertIn("--diff HEAD", check["fix"])

    def test_duplicate_and_uppercase_headers(self):
        self.write("net/host/include/host.HPP", "int demo(void);")
        self.write(TABLE, '{"headers":{"xiaotai/demo.h":"hal","host.HPP":"net"}}')
        self.cli("--diff", "HEAD")
        self.write("net/other/include/host.HPP", "int demo(void);")
        self.assertIn("R2 duplicate", self.cli("--diff", "HEAD", expected=1))

    def test_repository_ledgers(self):
        for name in ("3_0_policy", "3_0_boundary_exceptions"):
            self.write(f"tools/{name}.json", TOOL.with_name(name + ".json").read_text())
        policy = json.loads(TOOL.with_name("3_0_policy.json").read_text())
        exceptions = json.loads(TOOL.with_name("3_0_boundary_exceptions.json").read_text())
        report = json.loads(self.cli())
        self.assertGreater(len(policy), 0)
        self.assertEqual(report["M1"]["policy"], len(policy))
        self.assertEqual(report["M1"]["exception_rows"], len(exceptions))
        self.assertEqual(report["M1"]["exceptions"], sum(r.get("count", 1) for r in exceptions))
        self.commit("fix: real policy")
        self.write("tools/3_0_policy.json", json.dumps(policy + [dict(policy[0], id="new")]))
        self.assertIn("ERROR R1 tools/3_0_policy.json", self.cli("--diff", "HEAD", expected=1))

    def test_pr_ready_status(self):
        for content, status, code in [("int x;", "PASS", 0), ("int x;\n" * 850, "WARN", 0),
                                      ("int wx_user;", "FAIL", 1)]:
            self.write("core/new.c", content)
            result = subprocess.run([sys.executable, str(TOOL.with_name("check_pr_ready.py")),
                                     "--root", str(self.root), "--base", "HEAD", "--json"],
                                    text=True, capture_output=True)
            checks = {c["id"]: c for c in json.loads(result.stdout)["checks"]}
            self.assertEqual(checks["arch_metrics"]["status"], status)
            self.assertEqual(result.returncode, code, result.stdout)

    def test_unchanged_hub_and_policy_change(self):
        self.write_include("app/a.c", M10_HUB)
        self.write_include("app/b.c", M10_HUB)
        self.write("hal/src/a.c", "__attribute__((weak)) void f(void) {}")
        self.write("tools/3_0_policy.json", '{"weak_allowlist":["hal/src/a.c"]}')
        self.commit("fix: consumers")
        (self.root / "app/b.c").unlink()
        self.write_include("app/c.c", M10_HUB)
        self.assertNotIn("WARNING", self.cli("--diff", "HEAD"))
        self.write("tools/3_0_policy.json", "[]")
        self.assertIn("ERROR R3 hal/src/a.c weak", self.cli("--diff", "HEAD", expected=1))

    def test_layout_owner_issues(self):
        path = "tools/firmware_layout_allowlist.txt"
        self.write("gh", '#!/bin/sh\ncase "$2" in */42) echo open ;; *) echo closed ;; esac\n')
        (self.root / "gh").chmod(0o755)
        with patch.dict(os.environ, PATH=str(self.root) + os.pathsep + os.environ["PATH"]):
            for content, count in (("", 0), ("  #99\n\n", 0), ("  #99\nfirmware/demo\t#42  \n", 1)):
                self.write(path, content)
                with self.subTest(content=content):
                    self.assertIn(f"Verified {count} open issues", self.cli("--check-orphan-issues"))
            self.write(path, "# ignored\nfirmware/demo  #99\n")
            out = self.cli("--check-orphan-issues", expected=1)
            self.assertIn(path, out)
            self.assertIn("#99 closed", out)
            for ref in ("", "#0", "#42bad"):
                self.write(path, f"firmware/demo  {ref}")
                self.cli("--check-orphan-issues", expected=1)

    def test_pr_friction_summary(self):
        self.write("boards/demo/panel/board.json", "{}")
        self.commit("add panel")
        self.write("port/demo/new.c", "new")
        self.commit("add port")
        md = self.cli("--format", "md")
        for row in ("同芯片新板 | 4 | 1 | 0", "新芯片 | 8 | 1 | 0",
                    "boards/demo/panel", "port/demo", "预算内"):
            self.assertIn(row, md)
        workflow = TOOL.parents[1] / ".github/workflows/gates-3.0.yml"
        lines = [line.strip() for line in workflow.read_text(encoding="utf-8").splitlines()]
        self.assertIn('python3 tools/arch_metrics.py --format md >> "$GITHUB_STEP_SUMMARY"', lines)

    def test_orphan_gate(self):
        self.write("tools/3_0_product_policy.json", '[{"path":"core/b.c","issue":977}]')
        self.write("tools/3_0_policy.json", '[{"id":"grant","issue":1}]')
        self.write("tools/3_0_boundary_exceptions.json", '[{"path":"core/a.c","issue":2}]')
        self.ledger(self.track(3))
        self.commit("fix: establish baseline for combined checks")
        with patch.dict(os.environ, PATH=str(self.root) + os.pathsep + os.environ["PATH"]):
            for response, status in (("echo open", 0), ("echo closed", 1), ("exit 1", 2),
                                     ("echo pull_request", 1)):
                self.write("gh", f"#!/bin/sh\n{response}\n")
                (self.root / "gh").chmod(0o755)
                out = self.cli("--check-orphan-issues", expected=status)
                if status == 0:
                    combined = self.cli("--diff", "HEAD", "--check-orphan-issues")
                    self.assertIn("Verified 4 open issues", combined)
                    self.assertIn("0 regression(s)", combined)
                if status == 1:
                    for label in ("#1", "grant", "#2", "core/a.c", "#3", "old-3", "#977", "core/b.c"):
                        self.assertIn(label, out)
                if status == 2:
                    self.assertIn("unknown", out)
                    self.assertNotIn("closed", out)

    def test_weekly_issues(self):
        self.write("tools/3_0_policy.json", '[{"issue":1},{"issue":2}]')
        self.write("tools/3_0_boundary_exceptions.json", '[{"issue":1}]')
        self.ledger(self.track(3))
        self.write("gh", "#!/bin/sh\ncase $2 in */1) echo closed;; */2) echo open;; *) exit 1;; esac\n")
        (self.root / "gh").chmod(0o755)
        with patch.dict(os.environ, PATH=str(self.root) + os.pathsep + os.environ["PATH"]):
            self.cli("--weekly-dir", "reports")
        report = json.loads((self.root / "reports/metrics.json").read_text())
        self.assertEqual(report["onboarding_friction"]["window_days"], 30)
        self.assertEqual(report["issues"], {"1": "closed", "2": "open", "3": "unknown"})
        md = (self.root / "reports/metrics.md").read_text()
        self.assertIn("接入摩擦", md)
        self.assertEqual(md.count("🔴 #1"), 1)
        self.assertNotIn("🔴 #2", md)
        self.assertIn("🟡 #3", md)

    def test_red_rules(self):
        for rule, path, content in [
            (1, "tools/3_0_boundary_exceptions.json", '[{"issue":1}]'),
            (1, "tools/3_0_policy.json", '{"allow":[{"path":"core/a"}]}'),
            (1, "tools/3_0_dual_track_ledger.json", '{"entries":[{"issue":1}]}'),
            (2, TABLE, '{"headers":{"xiaotai/demo.h":"core"}}'),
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

    def test_contract_and_extern(self):
        base = "common/framework/include/xiaotai/"
        for name in ("ui_contract.h", "desk_ui_contract.h"):
            self.write(base + name, "xiaotai_err_t xiaotai_ui_ringing_call(uint64_t revision,\n int *out);")
        self.write("hal/src/local.c", "extern void xiaotai_hal_local(void);")
        self.cli("--diff", "HEAD")
        self.write(base + "ui_contract.h", "void xiaotai_hal_secret(void);")
        self.write("app/src/a.c", "extern void xiaotai_hal_hidden(void);")
        self.write("core/src/b.c", "void f(void) { extern int xiaotai_net_hidden(void); }")
        out = self.cli("--diff", "HEAD", expected=1)
        for symbol in ("hal_secret", "hal_hidden", "net_hidden"):
            self.assertIn(symbol, out)

    def test_wire_semantics(self):
        self.write("core/a.c", "#define MASK_16BIT 0xFFFFU\n#define CRC16_POLY 0x1021U\n"
                   "int wx_count, same_wx_live; ++wx_count;")
        self.cli("--diff", "HEAD")
        for sample in ('#include "cJSON.h"', 'enum { WIRE_CMD = 0x2100 };',
                       '#define CMD ((uint16_t)0x2200U)', 'int wx_id;', 'read("wx_token");'):
            with self.subTest(sample=sample):
                self.write("core/a.c", sample)
                self.assertIn("ERROR R6", self.cli("--diff", "HEAD", expected=1))

    def test_loop_bodies(self):
        path = "net/a.c"
        self.write(path, "while (busy) xiaotai_delay_ms(1);")
        self.commit("fix: baseline loop")
        self.write(path, "while (busy && n++ < 10) xiaotai_delay_ms(1);")
        self.cli("--diff", "HEAD")
        self.write(path, "while (busy) { step(); } xiaotai_delay_ms(2);")
        self.assertEqual(json.loads(self.cli("--format", "json"))["M12"], 0)
        self.write(path, "while (busy) { step(); xiaotai_delay_ms(5); }\n"
                   "for (;;) { if (ok()) { break; } xiaotai_delay_ms(5); }\n"
                   "do { xiaotai_delay_ms(5); } while (busy);")
        self.assertEqual(json.loads(self.cli("--format", "json"))["M12"], 3)
        self.assertIn("ERROR R7", self.cli("--diff", "HEAD", expected=1))

    def test_single_pass_and_loop_boundaries(self):
        for sample in (
            "#define LOG_ERR(x) do { log_err(x); } while (0)\n"
            "void f(void) {} void g(void) { xiaotai_delay_ms(5); }",
            "do { xiaotai_delay_ms(5); } while (0);",
            "do { xiaotai_delay_ms(5); } while (false);",
            "while (busy) if (cond) { step(); } xiaotai_delay_ms(5);",
            "for (;;) if (cond) { step(); } else { break; } xiaotai_delay_ms(5);",
        ):
            with self.subTest(sample=sample):
                self.write("app/a.c", sample)
                self.cli("--diff", "HEAD")
        self.write("app/a.c", "while (busy) if (cond) { step(); } else { xiaotai_delay_ms(1); }")
        self.assertIn("ERROR R7", self.cli("--diff", "HEAD", expected=1))

    def test_public_header_without_namespace(self):
        path = "net/host/include/demo_host.h"
        self.write(path, "int demo(void);")
        self.write(TABLE, '{"headers":{"xiaotai/demo.h":"hal","demo_host.h":"net"}}')
        self.commit("fix: public host header")
        self.assertEqual(json.loads(self.cli())["M2"]["stale"], 0)
        (self.root / path).unlink()
        self.assertIn("R2 stale", self.cli("--diff", "HEAD", expected=1))

    def test_header_sets(self):
        self.write(TABLE, '{"headers":{"xiaotai/demo.h":"hal","xiaotai/old.h":"net"}}')
        self.commit("fix: stale")
        self.write(TABLE, '{"headers":{"xiaotai/demo.h":"hal","xiaotai/new.h":"net"}}')
        self.assertIn("R2 stale", self.cli("--diff", "HEAD", expected=1))
        self.write("hal/drivers/a/include/xiaotai/d.h", "int d(void);")
        self.write(TABLE, '{"headers":{"xiaotai/d.h":"drivers"}}')
        self.assertIn("WARNING missing", self.cli("--diff", "HEAD"))

    def test_subdirectory_and_divergent_base(self):
        self.write("core/a.c", "int wx_user;")
        self.commit("fix: old debt")
        self.git("branch", "topic")
        self.write("core/a.c", "")
        self.commit("fix: upstream cleanup")
        self.git("branch", "upstream")
        self.git("checkout", "topic")
        self.cli("--diff", "upstream", subdir="tools")
        self.write("app/new.c", "esp_restart();")
        self.assertIn("ERROR R4", self.cli("--diff", "upstream", subdir="tools", expected=1))

    def test_scope(self):
        for folder in ("platforms", "product", "tools"):
            self.write(folder + "/old.c", "\n" * 2000)
        self.commit("fix: old sources")
        self.write("product/old.c", "\n" * 2100)
        self.write("core/media/a.c", "\n" * 100)
        self.write("core/media_plugins/a.c", "\n" * 100)
        self.cli("--diff", "HEAD")
        report = json.loads(self.cli("--format", "json,md").split("\n\n| 指标")[0])
        self.assertEqual(report["M3"]["max_lines"], 1501)
        self.assertEqual(report["M11"]["ratio"], 1)

    def test_flag_declarators(self):
        self.write(STATE, "typedef struct { _Bool a; bool (*callback)(int); } live_state_t;")
        self.cli("--diff", "HEAD")
        self.write(STATE, "typedef struct { _Bool a; _Atomic(bool) b; bool c[MAX(1,2)], d; } live_state_t;")
        self.assertIn("R5 live_state_t bool 1 -> 4", self.cli("--diff", "HEAD", expected=1))

    def test_callback_parameters_are_not_fields(self):
        for callback in ("void (*cb)(bool ok, int err);", "void (*cb)(bool ok, int err, int n);",
                         "bool (*cb)(int x, int y, int z);"):
            with self.subTest(callback=callback):
                self.write(STATE, "typedef struct { bool a; " + callback + " } live_state_t;")
                self.cli("--diff", "HEAD")

    def test_live_migration(self):
        path = "core/live/src/live_state.h"
        (self.root / STATE).unlink()
        self.write(path, "typedef struct {\n#if FEATURE(x)\n const _Atomic(_Bool) a;\n#endif\n} live_state_t;")
        self.cli("--diff", "HEAD")
        self.write(path, "typedef struct {\n#if FEATURE(x)\n volatile _Atomic_bool a;\n#endif\n"
                   "bool b[MAX(1,2)];\n} live_state_t;")
        self.assertIn("R5 live_state_t bool 1 -> 2", self.cli("--diff", "HEAD", expected=1))
        metric = json.loads(self.cli("--format", "json"))["M11"]
        self.assertEqual((metric["live"], metric["desk"], metric["core"]), (6, 1501, 1507))
        self.assertEqual(metric["live_ratio"], round(6 / 1507, 4))

    def test_quota_and_invalid_allowlist(self):
        ledger = "tools/3_0_boundary_exceptions.json"
        self.write(ledger, '[{"count":1}]')
        self.commit("fix: quota")
        self.write(ledger, '[{"count":2}]')
        self.assertIn("ERROR R1", self.cli("--diff", "HEAD", expected=1))
        self.commit("fix: weighted entry")
        self.write(ledger, '[{"count":1},{"count":1}]')
        self.assertIn("ERROR R1", self.cli("--diff", "HEAD", expected=1))
        self.write("tools/3_0_policy.json", '{"weak_allowlist":[{"issue":1}]}')
        result = subprocess.run([sys.executable, str(TOOL)], cwd=self.root, text=True, capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("weak_allowlist", result.stderr)
        self.assertNotIn("Traceback", result.stderr)

    def test_reductions_are_quiet(self):
        self.write_include("app/a.c", f"xiaotai/{M10_HUB}")
        self.write("app/b.c", "void f(void) {\n" + "x++;\n" * 160 + "}\n")
        self.commit("fix: large function")
        self.write("app/a.c", "")
        self.write("app/b.c", "void f(void) {\n" + "x++;\n" * 155 + "}\n")
        self.assertNotIn("WARNING", self.cli("--diff", "HEAD"))

    def test_yellow_only(self):
        self.write("core/new.c", "int x;\n" * 850)
        self.write("net/src/a.c", "void f(void) {\n" + "x++;\n" * 150 + "}\n")
        self.write(HEADER, "typedef struct {\n void (*f)(void);\n} demo_ops_t;\n")
        self.write_include("app/a.c", f"xiaotai/{M10_HUB}")
        output = self.cli("--diff", "HEAD")
        for warning in ("new-file", "function", "protected", "ops", "fan-in"):
            self.assertIn("WARNING " + warning, output)

    def test_no_false_positives(self):
        self.write(HOT, "int a;\n" * 1531)
        self.write("app/a/src/new.c", '#include "../src/local.h"\n// ESP32\n'
                   '/* while (1) xiaotai_delay_ms(1); */\n')
        self.write("core/a.c", '/* wx_user */\nchar *p = "while(x) xiaotai_delay_ms(";\n')
        self.write_include("core/media/m.c", "json")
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
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        self.assertEqual(self.cli("--diff", "origin/3.1"), "0 regression(s)\n")
        self.write("core/b.c", "int a;\n" * 1531)
        self.write("core/a.c", "/* existing */ int wx_user;\n")
        self.write(STATE, "typedef struct { bool renamed; } live_state_t;")
        self.assertEqual(self.cli("--diff", "origin/3.1"), "0 regression(s)\n")
        self.write("app/f.c", "void f(void) {\n" + "x++;\n" * 149 + "}\n")
        self.assertIn("WARNING function", self.cli("--diff", "origin/3.1"))

    def test_metrics_counts(self):
        self.write("net/a.c", "#ifdef ESP_PLATFORM\n#endif\n")
        self.write_include("core/desk/src/a.c", f"xiaotai/{M10_HUB}")
        self.write_include("core/media/src/b.c", f"xiaotai/{M10_HUB}")
        self.ledger(self.track(7), self.track(8))
        self.write("tools/3_0_boundary_exceptions.json", '[{"count":4}]')
        self.write("app/a.c", "while (busy()) xiaotai_delay_ms(10);")
        report = json.loads(self.cli("--format", "json"))
        self.assertEqual(report["M1"]["exceptions"], 4)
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

    def test_ops_version_prefix_and_guarded_tail(self):
        self.write(HEADER, """
typedef struct { uint16_t major; uint16_t minor; uint32_t size; } leading_ops_t;
typedef struct { xiaotai_ops_version_t version; int x; } canonical_ops_t;
typedef struct { int x; xiaotai_ops_version_t ops_version; } xiaotai_demo_ops_t;
typedef struct { int x; size_t struct_size; } xiaotai_surface_ops_t;
typedef struct { int x; xiaotai_ops_version_t ops_version; } xiaotai_unguarded_ops_t;
typedef struct { int x; xiaotai_ops_version_t ops_version; int y; } xiaotai_middle_ops_t;
typedef struct { int x; size_t struct_size; } xiaotai_other_ops_t;
""")
        abi = "tests/host/format_ops_contract.c"
        self.write(abi, """
TAIL(demo_ops, 4, 4);
FIELD(surface_ops, struct_size, 4, 8);
// TAIL(unguarded_ops, 4, 4);
TAIL(middle_ops, 4, 4);
TAIL(other_ops, 4, 4);
""")
        self.assertEqual(json.loads(self.cli())["M8"]["unversioned_ops"], 3)
        self.commit("ABI guards")
        self.write(abi, 'const char *s = "TAIL(demo_ops, 4, 4);";\n')
        out = self.cli("--diff", "HEAD")
        self.assertIn(f"WARNING ops {HEADER} xiaotai_demo_ops_t", out)
        self.assertIn(f"WARNING ops {HEADER} xiaotai_surface_ops_t", out)
        self.assertIn("0 regression(s)", out)

    def test_ops_chip_discovery_version_and_snapshot_required(self):
        port = "port/include/xiaotai/port/"
        cap = """#define XIAOTAI_CHIP_GPIO 18U
typedef struct {
    uint32_t struct_size;
    uint32_t id;
    uint32_t major, minor, patch;
    uint32_t features;
    uint32_t limit;
    uint32_t ops_size;
    const void *ops;
} xiaotai_chip_cap_t;
"""
        gpio = """#define XIAOTAI_GPIO_API_VERSION_MAJOR 1U
#define XIAOTAI_GPIO_API_VERSION_MINOR 0U
#define XIAOTAI_GPIO_API_VERSION_PATCH 0U
typedef struct { void (*open)(void); } xiaotai_gpio_ops_t;
typedef struct { void (*open)(void); } xiaotai_gpio_new_ops_t;
typedef struct { void (*open)(void); } xiaotai_bad_ops_t;
"""
        self.write(port + "chip.h", cap)
        self.write(port + "gpio.h", gpio)
        self.write("tests/host/format_ops_contract.c", """
CHIP_OPS(gpio, open, open, 1);
CHIP_OPS(bad, open, open, 1);
/* CHIP_OPS(gpio_new, open, open, 1); */
""")
        self.assertEqual(json.loads(self.cli())["M8"]["unversioned_ops"], 2)
        self.commit("discovery")
        for marker in ("struct_size", "ops_size", "patch", "XIAOTAI_CHIP_GPIO"):
            with self.subTest(marker=marker):
                self.write(port + "chip.h", cap.replace(marker, "removed"))
                self.assertIn("WARNING ops " + port + "gpio.h xiaotai_gpio_ops_t", self.cli("--diff", "HEAD"))
        self.write(port + "chip.h", cap)
        for change in ("// #define XIAOTAI_GPIO", "#define XIAOTAI_OTHER"):
            self.write(port + "gpio.h", gpio.replace("#define XIAOTAI_GPIO_API_VERSION_PATCH",
                                                    change + "_API_VERSION_PATCH"))
            self.assertEqual(json.loads(self.cli())["M8"]["unversioned_ops"], 3)

    def test_stream_contract_requires_a_registered_channel(self):
        port = "port/include/xiaotai/port/"
        self.write(port + "chip.h", """#define XIAOTAI_CHIP_PCM 32U
typedef struct {
    uint32_t struct_size; uint32_t id; uint32_t major, minor, patch;
    uint32_t ops_size; const void *ops;
} xiaotai_chip_cap_t;
""")

        def versions(name):
            return "".join(f"#define XIAOTAI_{name}_API_VERSION_{part} 1U\n"
                           for part in ("MAJOR", "MINOR", "PATCH"))

        self.write(port + "stream.h", versions("STREAM") +
                   "typedef struct { int (*open)(void); } xiaotai_stream_ops_t;")
        self.write("tests/host/format_ops_contract.c", "CHIP_OPS(stream, open, open, 1);")
        self.write(port + "pcm.h", versions("PCM") +
                   "typedef xiaotai_stream_ops_t xiaotai_pcm_ops_t;")
        self.assertEqual(json.loads(self.cli())["M8"]["unversioned_ops"], 0)
        self.commit("registered channel")
        self.write(port + "pcm.h", versions("PCM"))
        self.assertIn("WARNING ops " + port + "stream.h xiaotai_stream_ops_t", self.cli("--diff", "HEAD"))

    def test_monthly_protected_growth(self):
        self.write(HEADER, "int x;\n" * 100)
        self.write("hal/include/xiaotai/generated.h", "// generated by demo\n" * 50)
        with patch.dict(os.environ, GIT_COMMITTER_DATE=f"{int(time.time()) - 31 * 86400} +0000"):
            self.commit("monthly baseline")
        self.git("mv", HEADER, "hal/include/xiaotai/other.h")
        self.commit("rename")
        for delta in (-5, 10, 11):
            with self.subTest(delta=delta):
                self.write("hal/include/xiaotai/other.h", "int x;\n" * (100 + delta))
                raw, md = self.cli("--format", "json,md").split("\n\n| 指标")
                growth = json.loads(raw)["M8"]["monthly_growth"]
                self.assertEqual(growth["baseline_lines"], 100)
                self.assertEqual(growth["delta_lines"], delta)
                self.assertEqual(growth["growth_percent"], delta)
                self.assertEqual(growth["threshold_percent"], 10)
                self.assertEqual(growth["warning"], delta > 10)
                self.assertIn("近 30 天受保护头", md)
                self.assertEqual("WARNING M8" in md, delta > 10)

    def test_monthly_protected_growth_missing_and_zero_baselines(self):
        growth = json.loads(self.cli())["M8"]["monthly_growth"]
        self.assertIsNone(growth["baseline_lines"])
        self.assertIsNone(growth["warning"])
        self.assertIn("缺少 30 天前的基线", self.cli("--format", "md"))
        self.git("rm", HEADER)
        with patch.dict(os.environ, GIT_COMMITTER_DATE=f"{int(time.time()) - 31 * 86400} +0000"):
            self.commit("no protected headers")
        self.write(HEADER, "int x;\n")
        growth = json.loads(self.cli())["M8"]["monthly_growth"]
        self.assertEqual(growth["baseline_lines"], 0)
        self.assertIsNone(growth["growth_percent"])
        self.assertTrue(growth["warning"])
        self.assertIn("WARNING M8", self.cli("--format", "md"))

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
