"""3.0 分层边界检查（PRD v2.1 七层与模块依赖矩阵）：当前仓库原例全绿，逐条越界反例必须被拦下并报出层与规则。"""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_3_0_boundaries as boundaries  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
OFFICIAL_TIRTC_RELEASE = json.loads((REPO / "net/rtc/sources.json").read_text(encoding="utf-8"))["release"]

SKILL_TEXT = """---
name: layer-l2-core
description: ② 业务检查。
---

# ② 业务检查

> **推荐指南**：不按本指南的 PR 打回。

## 输出

## ② 业务检查结论：通过 / 打回 / 待验证
"""

OVERVIEW_TEXT = """# Skill 清单

| Skill | 负责层级 | 触发时机 | 输入 | 输出 | 产出物 | 拦截规则 |
|---|---|---|---|---|---|---|
| [layer-l2-core](../../skills/layer-l2-core/SKILL.md) | ② 业务 | 改 core/ | 改动 | C1～C12 结论 | 结论表 | 出现 C++ |
"""

BOARD = {
    "schema_version": 2,
    "id": "demo-board",
    "platform": "esp-idf",
    "target": "esp32s3",
    "tier": "T2",
    "capabilities": ["audio", "display", "touch"],
    "variants": [{"name": "default", "default": True}],
}

PRODUCT = {
    "schema_version": 2,
    "id": "doorbell",
    "applications": ["doorbell"],
    "home": "doorbell",
    "required_features": ["call"], "optional_features": [],
    "interaction": {"profile": "touch-full", "layout": "compact"},
}

PROFILES = {
    "schema_version": 1,
    "profiles": {"touch-full": {"required_capabilities": ["display", "touch"]},
                 "headless-key": {"required_capabilities": []}},
    "layouts": {"none": {"required_capabilities": []},
                "compact": {"required_capabilities": ["display"]}},
}


HEADER_TABLE = {
    "xiaotai/ui.h": "app",
    "xiaotai/framework.h": "common",
    "xiaotai/port/os.h": "port_public",
    "xiaotai/port/http.h": "port_public",
}


def write(root: Path, name: str, text: str = "") -> Path:
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return path


def register(root, **entries):
    table = json.loads((root / boundaries.HEADER_TABLE).read_text())
    table["headers"].update({"xiaotai/" + key + ".h": value for key, value in entries.items()})
    write(root, boundaries.HEADER_TABLE, json.dumps(table))


def add_legacy_policy(root, directory):
    policy = json.loads((root / boundaries.POLICY_FILE).read_text())
    policy.append(dict(id="fixture-legacy", category="legacy_dir", scope=dict(path=directory),
                       issue=1165, reason="模拟旧板", remove_when="板级适配迁出"))
    write(root, boundaries.POLICY_FILE, json.dumps(policy))
    subprocess.run(["git", "add", boundaries.POLICY_FILE], cwd=root, check=True)


def policy_fixture(root):
    write(root, "tools/3_0_policy.json", (REPO / "tools/3_0_policy.json").read_text())
    for args in (("init", "-q", "-b", "candidate"), ("add", "tools/3_0_policy.json"),
                 ("commit", "-qm", "trusted policy"), ("update-ref", "refs/remotes/origin/3.1", "HEAD")):
        subprocess.run(["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                        "-c", "commit.gpgSign=false", "-c", "core.hooksPath=/dev/null", *args],
                       cwd=root, check=True)


def make_tree(root: Path) -> None:
    policy_fixture(root)
    for header, owner in HEADER_TABLE.items():
        write(root, f"{owner.removesuffix('_public')}/include/{header}")
    for layer in ("app", "core", "net", "hal", "port", "common", "products"):
        write(root, f"{layer}/README.md", f"# {layer}\n")
    (root / "firmware").mkdir()
    (root / "assembly").mkdir()
    write(root, "skills/layer-l2-core/SKILL.md", SKILL_TEXT)
    write(root, boundaries.SKILL_OVERVIEW, OVERVIEW_TEXT)
    write(root, "boards/demo/board/board.json", json.dumps(BOARD))
    write(root, "product/interaction/profiles.json", json.dumps(PROFILES))
    write(root, boundaries.HEADER_TABLE, json.dumps({"headers": HEADER_TABLE}))
    register(root, ui_contract="contract", cloud_service="net_api")
    write(root, "products/doorbell/product.json", json.dumps(PRODUCT))
    write(root, "app/contract/include/xiaotai/ui_contract.h", "#pragma once\n")
    write(root, "net/api/include/xiaotai/cloud_service.h", "#pragma once\n")
    write(root, "core/call.c", '#include "xiaotai/cloud_service.h"\n#include "core/media/include/xt_media.h"\n#include <string.h>\n')
    write(root, "core/media/pipe.c", '#include "hal/include/xt_audio.h"\n')
    write(root, "app/view.c", '#include "app/contract/include/xiaotai/ui_contract.h"\n#include "lvgl.h"\n')
    write(root, "port/esp-idf/task.c", '#include "freertos/FreeRTOS.h"\n')


def run(root: Path, *extra: str, env=None):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), patch.dict(os.environ):
        if root != REPO:
            for key in ("GITHUB_REF", "GITHUB_BASE_REF", "GITHUB_HEAD_REF", "GITHUB_EVENT_NAME"):
                os.environ.pop(key, None)
        if env:
            os.environ.update(env)
        code = boundaries.main(["--root", str(root), *extra])
    return code, out.getvalue()


class RepositoryTest(unittest.TestCase):
    def test_smoke_missing_sdk_warning_is_scoped(self):
        execute = subprocess.run
        generation = []

        def without_sdk(cmd, **kwargs):
            if "--generate-only" in cmd:
                cmd = [*cmd, "--tirtc-dir", ""]
                generation.append(execute(cmd, stderr=subprocess.PIPE, **kwargs))
                return generation[-1]
            return execute(cmd, **kwargs)

        with patch.dict(os.environ):
            os.environ.pop("_XIAOTAI_TIRTC_WARNED", None)
            os.environ.pop("XIAOTAI_BUILD_PROFILE", None)
            with patch.object(subprocess, "run", side_effect=without_sdk):
                boundaries.board_smoke.smoke(REPO)
            self.assertNotIn("_XIAOTAI_TIRTC_WARNED", os.environ)
        self.assertNotIn(b"esp32c3-idf6.1", generation[0].stderr)

    def test_git_utf8_baseline(self):
        with patch.object(subprocess, "run", wraps=subprocess.run) as run:
            _, _, error = boundaries._load_trusted_baseline(REPO, b"", "HEAD")
        self.assertIsNone(error)
        run.assert_called()
        for call in run.call_args_list:
            self.assertEqual(call.kwargs.get("encoding"), "utf-8")

    def test_current_repository_passes(self):
        code, out = run(REPO)
        self.assertEqual(code, 0, out)
        self.assertIn("3.0 边界检查通过", out)

    def test_legacy_audit_reports_without_failing(self):
        code, out = run(REPO, "--audit-legacy")
        self.assertEqual(code, 0, out)
        self.assertIn("2.x 存量迁移待办", out)
        self.assertIn("board.json 里待迁到 product.json", out)

    def test_exception_ledger_is_protected_and_registered(self):
        import github_guardrails as gates

        self.assertTrue(gates.is_protected_path(boundaries.EXCEPTION_LEDGER))
        owners = (REPO / ".github" / "CODEOWNERS").read_text(encoding="utf-8")
        self.assertRegex(owners, r"(?m)^/tools/3_0_boundary_exceptions\.json\s+@tangeai-60\s*$")
        check_sh = (REPO / "tools" / "check.sh").read_text(encoding="utf-8")
        self.assertIn("tools/check_3_0_boundaries.py", check_sh)
        self.assertIn("tools/tests/test_p0_boundary_matrix.py", check_sh)


class FixedViolationAndCleanupTest(unittest.TestCase):
    """固定违规夹具按（规则、源文件、行号）精确匹配，并验证清除后通过，不绑定实仓存量。"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        make_tree(self.root)
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        register(self.root, api="net_api", cloud="core")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", "#pragma once\n")

    def tearDown(self):
        self.tmp.cleanup()

    def test_exact_rule_file_line_and_cleanup_passes(self):
        cloud_h = write(self.root, "core/cloud/include/xiaotai/cloud.h", '#pragma once\n#include "xiaotai/api.h"\n')
        desk_c = write(self.root, "app/desk_console/src/desk_console.c", '#include "xiaotai/cloud.h"\n')
        live_c = write(
            self.root,
            "firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c",
            'const char *u = "/v1/call/request";\nvoid f(void) { xiaotai_api_session(0); }\n',
        )
        screen_c = write(
            self.root,
            "firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c",
            "void r(void) { xiaotai_hal_display(0); }\n",
        )
        drv_c = write(self.root, "hal/drivers/esp-idf/audio_es8311.c", '#include "esp_codec_dev.h"\n')
        board_c = write(self.root, "boards/demo/board/board.c", "void board_init(void) {}\n")

        raw = boundaries.run_checks(self.root, use_exceptions=False)
        triples = {(f.rule, f.path, f.line) for f in raw}
        expected = {
            ("CR-01", "core/cloud/include/xiaotai/cloud.h", 2),
            ("CR-01", "app/desk_console/src/desk_console.c", 1),
            ("CR-03", "firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c", 1),
            ("CR-03", "firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c", 2),
            ("CR-06", "firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c", 1),
            ("CR-05", "hal/drivers/esp-idf/audio_es8311.c", 1),
            ("CR-05", "boards/demo/board/board.c", 0),
        }
        self.assertTrue(expected <= triples, triples)

        # 只清除 cloud.h:2 后，cloud.h 不再报出，即使 desk_console.c 诊断说明里仍含 cloud.h 字样
        cloud_h.write_text("#pragma once\n", encoding="utf-8")
        after_cloud = {(f.rule, f.path, f.line) for f in boundaries.run_checks(self.root, use_exceptions=False)}
        self.assertNotIn(("CR-01", "core/cloud/include/xiaotai/cloud.h", 2), after_cloud)
        self.assertIn(("CR-01", "app/desk_console/src/desk_console.c", 1), after_cloud)

        # 全部清除后，检查器返回 0
        for fpath in (desk_c, live_c, screen_c, drv_c, board_c):
            fpath.unlink()
        code, out = run(self.root)
        self.assertEqual(code, 0, out)


class ViolationTest(unittest.TestCase):
    def test_product_neutrality(self):
        for path, code in (("core/a.c", 'const char *url = "https://xiaotai.chat/";'),
                           ("tools/firmware/policy.py", 'prefix = "XiaoTai-"'),
                           ("tools/firmware/product_policy.py", 'display_name = "小钛"'),
                           ("common/storage/a.c", 'const char *url = "https://xiaotai.chat";'),
                           ("hal/adapter.c", 'const char *prefix = "XiaoTai-";'),
                           ("port/platform/a.c", 'const char *host = "ep-open.tangeopen.com";'),
                           ("assembly/a.c", 'if (strcmp(p->product_id, "doorbell")) {}'),
                           ("net/new.c", 'if (strcmp(\n    home, "companion")) {}'),
                           ("firmware/app.cmake", 'if("${XIAOTAI_PRODUCT_ID}" STREQUAL "companion")'),
                           ("tools/generate_3_0_config.py", 'if product.get("home") == "companion": pass'),
                           ("tools/generate_3_0_config.py", 'if home != "companion": pass'),
                           ("tools/generate_3_0_config.py", 'if p["id"] == "companion": pass')):
            with self.subTest(path=path):
                file = write(self.root, path, code)
                self.assertIn("[M-PROD-1]", run(self.root)[1])
                file.unlink()
        write(self.root, "core/a.c", 'if (home != product_id) {}')
        write(self.root, "tools/firmware/policy.py", 'prefix = branding.get("ap_ssid_prefix")')
        for directory in ("common/storage", "hal", "port/platform"):
            write(self.root, directory + "/sample.c", "const char *prefix = 0;")
        self.assertEqual(run(self.root)[0], 0)

    def test_cmake_hash_inside_quoted_string(self):
        write(self.root, "tools/generate_3_0_config.py", 'values = (("PRODUCT_UNUSED", "1"),)')
        for code, consumed in (
            ('message("# literal")\nmessage("XIAOTAI_PRODUCT_UNUSED")', False),
            ('message("# literal")\nif(XIAOTAI_PRODUCT_UNUSED)\n  message("active")\nendif()', True),
            ('message("# value = ${XIAOTAI_PRODUCT_UNUSED}")', True),
            ('message("title # 1") # ${XIAOTAI_PRODUCT_UNUSED}', False),
            (r'message("# escaped \${XIAOTAI_PRODUCT_UNUSED}")', False),
            ('#[=[\nif(XIAOTAI_PRODUCT_UNUSED)\n]=]', False),
            ('message([=[# ${XIAOTAI_PRODUCT_UNUSED}]=])', False),
            ('message("escaped \\"#\\" literal")\nset(XIAOTAI_PRODUCT_UNUSED 1)', False),
        ):
            with self.subTest(code=code):
                write(self.root, "core/demo.cmake", code)
                status, output = run(self.root)
                self.assertEqual(status, 0 if consumed else 1, output)
                self.assertEqual("[M-PROD-2]" in output, not consumed)

    def test_dead_product_macro_needs_production_consumer(self):
        write(self.root, "tools/generate_3_0_config.py", 'values = (("PRODUCT_UNUSED", "1"),)')
        write(self.root, "core/tests/probe.c", "int value = XIAOTAI_PRODUCT_UNUSED;")
        write(self.root, "firmware/demo/tests/probe.c", "int value = XIAOTAI_PRODUCT_UNUSED;")
        write(self.root, "assembly/tests/probe.cmake", "if(XIAOTAI_PRODUCT_UNUSED)\nendif()")
        write(self.root, "core/demo.cmake", 'message("XIAOTAI_PRODUCT_UNUSED")')
        write(self.root, "core/a.c", '/* XIAOTAI_PRODUCT_UNUSED */\n#define XIAOTAI_PRODUCT_UNUSED 1\n'
              'const char *name = "XIAOTAI_PRODUCT_UNUSED";')
        self.assertIn("[M-PROD-2]", run(self.root)[1])
        write(self.root, "core/a.c", "#if XIAOTAI_PRODUCT_UNUSED\n#endif")
        self.assertEqual(run(self.root)[0], 0)
        write(self.root, "core/a.c", "")
        write(self.root, "core/demo.cmake", 'if(XIAOTAI_PRODUCT_UNUSED)\nendif()')
        self.assertEqual(run(self.root)[0], 0)

    def test_product_ledger_only_shrinks(self):
        path = "tools/3_0_product_policy.json"
        row = {"rule": "M-PROD-1", "path": "core/a.c", "match": 'char *url = "xiaotai.chat";', "issue": 977}
        write(self.root, path, json.dumps([row]))
        write(self.root, "core/a.c", row["match"])
        self.assertIn("[M-PROD-1]", run(self.root)[1])
        for args in (("add", path), ("commit", "-qm", "trusted"), ("update-ref", "refs/remotes/origin/3.1", "HEAD")):
            subprocess.run(["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                            "-c", "commit.gpgSign=false", *args], cwd=self.root, check=True)
        self.assertEqual(run(self.root)[0], 0)
        moved = dict(row, issue=1028)
        for invalid in ([row, moved], [row, dict(row, path="core/b.c")],
                        [dict(row, rule="M-PROD-2")], [dict(row, path="core/b.c")],
                        [dict(row, match="changed")], [dict(row, extra=True)],
                        [{k: v for k, v in row.items() if k != "issue"}],
                        *([dict(row, issue=value)] for value in (True, 0, -1, 1.5, "1028"))):
            with self.subTest(invalid=invalid):
                write(self.root, path, json.dumps(invalid))
                code, output = run(self.root)
                self.assertEqual(code, 1, output)
                self.assertIn("[POLICY]", output)
        write(self.root, path, json.dumps([moved]))
        code, output = run(self.root)
        self.assertEqual(code, 0, output)
        write(self.root, "core/a.c", (row["match"] + "\n") * 2)
        self.assertIn("[M-PROD-1]", run(self.root)[1])
        write(self.root, path, json.dumps([row, row]))
        self.assertIn("[POLICY]", run(self.root)[1])
        write(self.root, path, json.dumps([row]))
        write(self.root, "core/a.c", "")
        self.assertIn("[M-PROD-1]", run(self.root)[1])
        write(self.root, path, "[]")
        self.assertEqual(run(self.root)[0], 0)

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        make_tree(self.root)

    def tearDown(self):
        self.tmp.cleanup()

    def assertRejected(self, rule: str, layer: str, path: str):
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        expected = f"[{rule}] {layer} {path}"
        self.assertIn(expected, out)
        return out

    def test_br28_atomic(self):
        write(self.root, "port/byle/tests/a.c", "__sync_synchronize();")
        write(self.root, "port/byle/ok.c", '/* __atomic_load_n */ "__sync_lock_test_and_set"')
        path = "port/byle/pcm.c"
        line = "#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_SEQ_CST)\n"
        write(self.root, path, line)
        for args in (("add", path), ("commit", "-qm", "baseline"), ("update-ref", "refs/remotes/origin/3.1", "HEAD")):
            subprocess.run(["git", "-c", "user.name=Fixture", "-c", "user.email=test@example.org",
                            "-c", "commit.gpgSign=false", *args], cwd=self.root, check=True)
        write(self.root, path, line * 2)
        write(self.root, "port/byle/b.h", "#define CAS __sync_bool_compare_and_swap\n")
        self.assertEqual(sorted((f.path, f.line) for f in boundaries.check_sources(self.root)
                                if f.rule == "BR28-ATOMIC"), [("port/byle/b.h", 1), (path, 2)])

    def test_vendor_transitive(self):
        write(self.root, "core/tests/test.c", "bk_wifi_init();")
        write(self.root, "hal/src/ok.c", '/* esp_lcd_init(); */ "i2s_new_channel()"')
        write(self.root, "port/esp-idf/a.c", "esp_codec_dev_open();")
        write(self.root, "hal/adapters/a.c", "i2s_channel_enable\n(dev);")
        write(self.root, "hal/drivers/b.h", "#define LCD esp_lcd_panel_draw_bitmap")
        write(self.root, "hal/include/api.h", "esp_lcd_panel_reset(dev);")
        write(self.root, "hal/tests/mock.c", "esp_lcd_panel_reset(dev);")
        write(self.root, "common/c.c", "bk_aud_init();")
        write(self.root, "app/a.c", '#include "driver/i2s_std.h"')
        self.assertEqual({f.path for f in boundaries.check_sources(self.root) if f.rule == "SDK-API"},
                         {"hal/adapters/a.c", "hal/drivers/b.h", "hal/include/api.h", "common/c.c", "app/a.c"})

    def test_sdk_retirement(self):
        path = "hal/src/legacy.c"
        write(self.root, path, "esp_wifi_start();\n")
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps([{"path": path, "rule": "CR-05"}]))
        self.assertFalse(any(f.rule == "SDK-API" for f in boundaries.check_sources(self.root)))
        write(self.root, boundaries.EXCEPTION_LEDGER, "[]")
        self.assertEqual([f.path for f in boundaries.check_sources(self.root) if f.rule == "SDK-API"], [path])

    def test_live_blocking(self):
        write(self.root, "core/live/src/ok.c", '/* recv() */ "send()"; ops->connect(); async_send();')
        write(self.root, "net/src/b.c", "send();")
        write(self.root, "core/live/src/b.h", "lwip_recv\n(fd);\nxiaotai_http_get(url);\nconnect(fd);")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root)
                          if f.rule == "LIVE-BLOCKING"], [1, 3, 4])

    def test_layer_extern(self):
        write(self.root, "core/src/a.c", "int xiaotai_session_count = 0;\n")
        write(self.root, "common/include/xiaotai/info.h", "int xiaotai_info(void);")
        write(self.root, "core/src/ok.c", "extern int xiaotai_info(void);")
        write(self.root, "app/src/a.c", "int paint_count = 0;")
        write(self.root, "app/src/state.c", "struct state { int x; };\nstruct state xiaotai_ui_state;")
        write(self.root, "app/src/ok.c", "extern struct state xiaotai_ui_state;")
        write(self.root, "app/src/bad.c", "extern int xiaotai_session_count;")
        write(self.root, "app/include/view.h", "extern int xiaotai_session_count;")
        for tag in ("struct", "union", "enum"):
            write(self.root, f"port/byle/{tag}.c",
                  f"{tag} xiaotai_session_count;\nextern int xiaotai_session_count;")
        write(self.root, "hal/drivers/b.c", "extern const int\n (* const xiaotai_ui_draw)(int);")
        write(self.root, "port/byle/c.c", "extern volatile int xiaotai_session_count;")
        write(self.root, "firmware/d.c", "extern int paint_count;")
        write(self.root, "net/src/e.c", "extern int xiaotai_core_owner;")
        write(self.root, "net/tests/a.c", "extern int xiaotai_ui_draw;")
        self.assertEqual({f.path for f in boundaries.check_sources(self.root)
                          if f.rule in ("UI-EXTERN", "LAYER-EXTERN")},
                         {"hal/drivers/b.c", "port/byle/c.c", "firmware/d.c", "net/src/e.c",
                          "app/src/bad.c", "app/include/view.h", "port/byle/struct.c",
                          "port/byle/union.c", "port/byle/enum.c"})

    def test_retirement_headers(self):
        write(self.root, "tools/3_0_dual_track_ledger.json", json.dumps([
            {"markers": {"core/src/local.h": "old", "hal/include/xiaotai/a.h": "old"}},
            {"file": "core/demo/include/xiaotai/b.h"}, {"file": r"\hal\include\driver.h"}]))
        self.assertEqual(len([f for f in boundaries.run_checks(self.root)
                              if f.rule == "RETIREMENT-HEADER"]), 3)

    def test_provision_claims(self):
        write(self.root, "firmware/esp-idf/common/chips/esp32s3/sdkconfig.defaults",
              "CONFIG_XIAOTAI_NET_PROVISION_PORTAL=y\n# CONFIG_XIAOTAI_NET_PROVISION_SERIAL is not set\n")
        write(self.root, "boards/demo/board/board.json", json.dumps(dict(BOARD, project_dir="firmware/esp-idf/app")))
        write(self.root, "docs/boards/demo-board/README.md", "默认启用网页配网。\n默认启用串口配网。\n")
        self.assertEqual([f.line for f in boundaries.run_checks(self.root) if f.rule == "BOARD-DOC"], [2])

    def test_board_doc_claims(self):
        (self.root / "boards/demo/board/README.old.md").mkdir()
        write(self.root, "docs/boards/demo-board/notes.md").write_bytes(b"\xff\nChip: ESP32-P4\n")
        write(self.root, "boards/demo/board/sdkconfig.defaults", "CONFIG_BT_ENABLED=y\n# CONFIG_ESP_DEMO is not set")
        write(self.root, "boards/demo/board/README.md", "芯片：ESP32-S3\nCONFIG_BT_ENABLED=y\nCONFIG_ESP_DEMO=y")
        write(self.root, "docs/boards/demo-board/README.en.md", "| Chip | ESP32-P4 |\nCONFIG_BT_ENABLED=n")
        self.assertEqual(sorted(f.line for f in boundaries.run_checks(self.root)
                                if f.rule == "BOARD-DOC"), [1, 2, 2, 3])

    def test_fixture_passes(self):
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_missing_layer_directory(self):
        (self.root / "hal" / "README.md").unlink()
        (self.root / "hal").rmdir()
        self.assertRejected("LAYOUT", "⑤ 外设抽象", "hal")

    def test_missing_layer_readme(self):
        (self.root / "port" / "README.md").unlink()
        self.assertRejected("LAYOUT", "⑦ 芯片接口", "port/README.md")

    def test_image_plugin_uses_public_analysis_surface_only(self):
        path = "core/media_plugins/demo/analyze.c"
        write(self.root, "core/media/include/xiaotai/media_analysis.h")
        write(self.root, "port/include/xiaotai/port/mem.h")
        write(self.root, path, '#include "xiaotai/media_analysis.h"\n#include "xiaotai/port/mem.h"\n')
        self.assertEqual(boundaries.classify_repo_path(path), "media_plugin")
        self.assertEqual(boundaries.check_sources(self.root), [])
        for header in ("../../media/vision/private.h", "hal/include/xt_audio.h",
                       "core/desk/business.h", "../other/local.h", "net/api/include/xiaotai/cloud_service.h"):
            with self.subTest(header=header):
                write(self.root, path, f'#include "{header}"\n')
                self.assertRejected("CR-01", "④b 图像分析插件", path + ":1")

    def test_image_analysis_does_not_leak_into_business(self):
        write(self.root, "core/media/include/xiaotai/media_analysis.h")
        write(self.root, "core/desk/user.c", '#include "xiaotai/media_analysis.h"\n')
        self.assertRejected("CR-01", "② 业务", "core/desk/user.c:1")
        write(self.root, "core/media/reverse.c", '#include "../media_plugins/demo/model.h"\n')
        self.assertRejected("CR-01", "④b 独立媒体管线", "core/media/reverse.c:1")

    def test_image_plugin_header_search(self):
        path = "core/media_plugins/demo/analyze.c"
        base = "core/media_plugins/demo/"
        write(self.root, base + "sub/local.h")
        write(self.root, base + "include/xiaotai/helper.h")
        write(self.root, base + "sub/deeper/a.c", '#include "../local.h"\n')
        write(self.root, "core/media_plugins/other/local.h")
        write(self.root, "core/media/src/private.h")
        write(self.root, "core/media/include/xiaotai/media_control.h")
        write(self.root, "core/media/include/xiaotai/media_analysis.h")
        write(self.root, path, '#include "xiaotai/helper.h"\n#include <stdint.h>\n#include "sub/local.h"\n')
        self.assertEqual(boundaries.check_sources(self.root), [])
        for header in ("sub/../../other/local.h", "sub/../../../media/src/private.h",
                       "sub/../../../media/include/xiaotai/media_control.h",
                       "../../../products/doorbell/feature.h", "private.h", "other/local.h",
                       "unknown.h", "xiaotai/media_control.h"):
            with self.subTest(header=header):
                write(self.root, path, f'#include "{header}"\n')
                self.assertRejected("CR-01", "④b 图像分析插件", path + ":1")
        write(self.root, path, '#include PRIVATE_PATH\n')
        self.assertRejected("CR-01", "④b 图像分析插件", path + ":1")
        write(self.root, path, '#include "xiaotai/media_analysis.h"\nvoid f(void) { xiaotai_media_stop(1, 0); }\n')
        self.assertRejected("CR-01", "④b 图像分析插件", path + ":2")

    def test_image_plugin_is_not_a_search_root(self):
        write(self.root, "core/media/include/xiaotai/media_analysis.h")
        write(self.root, "core/media_plugins/other/local.h")
        write(self.root, "core/media/src/empty.h")
        for src, layer, header in (
            ("core/media/a.c", "④b 独立媒体管线", "src/../../media_plugins/other/local.h"),
            ("core/media/a.c", "④b 独立媒体管线", "media_plugins/other/local.h"),
            ("core/desk/a.c", "② 业务", "media_analysis.h"),
            ("core/desk/a.c", "② 业务", "../media/include/xiaotai/media_analysis.h"),
        ):
            with self.subTest(header=header):
                file = write(self.root, src, f'#include "{header}"\n')
                self.assertRejected("CR-01", layer, src + ":1")
                file.unlink()
        write(self.root, "core/media/src/local.h")
        write(self.root, "core/media/a.c", '#include "src/local.h"\n')
        self.assertEqual(boundaries.check_sources(self.root), [])

    def test_analysis_search_paths_from_subdirectories(self):
        write(self.root, "core/media_plugins/other/local.h")
        write(self.root, "core/media/include/xiaotai/media_analysis.h")
        for directory in ("core/media/src", "core/desk/sub", "core/desk/include"):
            (self.root / directory).mkdir(parents=True, exist_ok=True)
        for src, layer, target in (
            ("core/media/a.c", "④b 独立媒体管线", '<src/../../media_plugins/other/local.h>'),
            ("core/media/src/a.c", "④b 独立媒体管线", '"src/../../media_plugins/other/local.h"'),
            ("core/desk/a.c", "② 业务", '<sub/../../media/include/xiaotai/media_analysis.h>'),
            ("core/desk/src/a.c", "② 业务", '"../media/include/xiaotai/media_analysis.h"'),
            ("core/desk/src/a.c", "② 业务", '"include/../../media/include/xiaotai/media_analysis.h"'),
        ):
            with self.subTest(source=src, target=target):
                path = write(self.root, src, f'#include {target}\n')
                self.assertRejected("CR-01", layer, src + ":1")
                path.unlink()

    def test_plugin_extern_and_io(self):
        plugin = "core/media_plugins/demo/infer.c"
        for symbol in ("xiaotai_hal_tensor_open", "xiaotai_hal_camera_open", "xiaotai_net_send",
                       "xiaotai_task_create", "xiaotai_kv_set", "xiaotai_framework_publish",
                       "pthread_create", "thrd_create"):
            with self.subTest(symbol=symbol):
                write(self.root, plugin, f"extern int {symbol}(void);\n")
                self.assertRejected("CR-01", "④b 图像分析插件", plugin + ":1")
        for symbol in ("fopen", "freopen", "socket"):
            with self.subTest(symbol=symbol):
                write(self.root, plugin, f'#include <stdio.h>\nvoid f(void) {{ {symbol}(0,0,0); }}\n')
                self.assertRejected("CR-06", "④b 图像分析插件", plugin + ":2")
        write(self.root, plugin, "#include <threads.h>\n")
        self.assertRejected("CR-01", "④b 图像分析插件", plugin + ":1")
        write(self.root, plugin, 'const char *s = "fopen( xiaotai_hal_camera_open";\n'
                                  'void f(void *p) { xiaotai_mem_free(p); }\n')
        self.assertEqual(boundaries.check_sources(self.root), [])

    def test_plugin_headers_are_scoped_to_their_own_component(self):
        public = "core/media/include/xiaotai/media_control.h"
        write(self.root, public)
        for name in ("demo", "other"):
            base = f"core/media_plugins/{name}/"
            write(self.root, base + "include/xiaotai/helper.h")
            write(self.root, base + "internal/details.h")
            write(self.root, base + "src/a.c", '#include "xiaotai/helper.h"\n#include "details.h"\n')
        write(self.root, "core/media_plugins/other/include/xiaotai/media_control.h")
        write(self.root, "core/desk/a.c", '#include "xiaotai/media_control.h"\n')
        index = boundaries.header_index(self.root)
        self.assertEqual(index["xiaotai/media_control.h"].where, public)
        self.assertNotIn("xiaotai/helper.h", index)
        self.assertNotIn("details.h", index)
        hits = boundaries.check_sources(self.root)
        self.assertEqual([(h.rule, h.path) for h in hits], [
            ("CR-01", "core/media_plugins/other/include/xiaotai/media_control.h")])

    def test_plugin_symlink_must_resolve_to_an_allowed_header(self):
        base = "core/media_plugins/demo/"
        path = write(self.root, base + "a.c")
        private = write(self.root, "core/media/src/private.h")
        for name in ("local.h", "include/xiaotai/alias.h"):
            symlink = self.root / base / name
            symlink.parent.mkdir(parents=True, exist_ok=True)
            try:
                symlink.symlink_to(private)
            except (NotImplementedError, OSError) as exc:
                self.skipTest(f"host does not permit symlinks: {exc}")
        for header in ('"core/media_plugins/demo/local.h"', '"local.h"', '<xiaotai/alias.h>'):
            with self.subTest(header=header):
                path.write_text(f'#include {header}\n', encoding="utf-8")
                self.assertRejected("CR-01", "④b 图像分析插件", base + "a.c:1")

    def test_plugin_does_not_claim_existing_headers_or_sources(self):
        for name in ("string.h", "encoder.h", "esp_log.h", "pthread.h", "worker.c"):
            write(self.root, "core/media_plugins/demo/" + name)
        write(self.root, "core/media/src/encoder.h")
        write(self.root, "core/media/src/sub/codec.c", '#include "encoder.h"\n')
        write(self.root, "core/call.c", "#include <string.h>\n#include <pthread.h>\n")
        write(self.root, "port/esp-idf/src/log.c", "#include <esp_log.h>\n")
        hits = boundaries.check_sources(self.root)
        self.assertEqual(sorted(h.path for h in hits), [
            "core/media_plugins/demo/esp_log.h", "core/media_plugins/demo/pthread.h",
            "core/media_plugins/demo/string.h"])
        write(self.root, "core/media/from.c", '#include "media_plugins/demo/encoder.h"\n')
        self.assertRejected("CR-01", "④b 独立媒体管线", "core/media/from.c:1")

    def test_include_after_spliced_literal_and_angle_path(self):
        write(self.root, "hal/include/xiaotai/hal.h")
        path = "core/desk/a.c"
        write(self.root, path, 'const char *s = "hello \\\n/* not a comment";\n'
              '#include "xiaotai/hal.h"\n#include "esp_heap_caps.h"\n'
              '#include <hal/include//xiaotai/hal.h>\n#include <xiaotai//hal.h>\n'
              '#include /* real comment */ <xiaotai//hal.h>\n'
              '// hide the next physical line \\\n#include "esp_heap_caps.h"\n'
              '#inc\\\nlude <xiaotai/hal.h>\n')
        self.assertEqual([(f.rule, f.line) for f in boundaries.check_sources(self.root)
                          if f.path == path], [
            ("CR-01", 3), ("CR-02", 4), ("CR-01", 5), ("CR-01", 6), ("CR-01", 7), ("CR-01", 10)])

    def test_plugin_does_not_export_implicit_include_roots(self):
        base = "core/media_plugins/demo/"
        names = ("sys/stat.h", "arpa/inet.h", "freertos/FreeRTOS.h", "linux/input.h",
                 "lvgl.h", "sub/helper.h", "foreign.h", "local.h", "demo/encoder.h")
        for name in names:
            write(self.root, base + name)
        write(self.root, "net/linux/probe.c", "#include <sys/stat.h>\n#include <arpa/inet.h>\n"
              "#include <linux/input.h>\n#include <foreign.h>\n")
        write(self.root, "app/view.c", '#include "lvgl.h"\n')
        write(self.root, "port/esp-idf/src/board.c", '#include "freertos/FreeRTOS.h"\n')
        write(self.root, "core/media/src/sub/helper.h")
        write(self.root, "core/media/src/demo/encoder.h")
        write(self.root, "core/media/src/worker/main.c", '#include "sub/helper.h"\n'
              '#include "local.h"\n#include "demo/encoder.h"\n')
        hits = boundaries.check_sources(self.root)
        self.assertEqual(sorted((h.path, h.rule) for h in hits),
                         sorted((base + n, "CR-01") for n in names[:5]))

    def test_plugin_must_not_shadow_shared_or_standard_headers(self):
        base = "core/media_plugins/demo/"
        write(self.root, "core/media/include/xiaotai/media_control.h")
        write(self.root, "hal/include/xiaotai/hal.h")
        for name in ("xiaotai/media_control.h", "xiaotai/hal.h", "threads.h", "stdint.h"):
            shadow = write(self.root, base + "include/" + name)
            for token in (f"<{name}>", f'"{name}"'):
                with self.subTest(token=token):
                    write(self.root, base + "worker.c", f"#include {token}\n")
                    hits = boundaries.check_sources(self.root)
                    self.assertTrue(any(h.rule == "CR-01" and h.path == base + "include/" + name
                                        for h in hits), hits)
                    self.assertTrue(any(h.rule == "CR-01" and h.path == base + "worker.c"
                                        for h in hits), hits)
            shadow.unlink()
        write(self.root, base + "worker.c", '#include "stdint.h"\n#include <stddef.h>\n')
        self.assertEqual(boundaries.check_sources(self.root), [])

    def test_plugin_contract_symbols_are_exact(self):
        path = "core/media_plugins/demo/feature.c"
        write(self.root, path, 'struct xiaotai_media_image_model *m;\n'
              'xiaotai_err_t dump(xiaotai_port_write_fn_t f, void *p) {\n'
              '    return xiaotai_mem_trace_dump(f, p);\n}\n')
        self.assertEqual(boundaries.check_sources(self.root), [])
        for name in ("xiaotai_mem_host_fail_nth", "xiaotai_mem_host_outstanding", "xiaotai_mem_private"):
            with self.subTest(symbol=name):
                write(self.root, path, f"void f(void) {{ {name}(); }}\n")
                self.assertRejected("CR-01", "④b 图像分析插件", path + ":1")

    def test_plugin_bare_extern_and_indirect_io(self):
        path = "core/media_plugins/demo/feature.c"
        for name in ("open", "connect", "dlopen", "other_analyzer", "esp_restart"):
            with self.subTest(symbol=name):
                write(self.root, path, f"extern int {name}(void);\n")
                self.assertRejected("CR-01", "④b 图像分析插件", path + ":1")
        for code in ("FILE *(*fn)(const char *, const char *) = fopen;", "fopen\n(path, mode);",
                     "remove(x);", "rename(a,b);", "tmpfile();", "tmpnam(p);", "system(s);",
                     "dlopen(p,0);", "connect(s,a,n);", "sock = socket;"):
            with self.subTest(code=code):
                write(self.root, path, code + "\n")
                self.assertRejected("CR-06", "④b 图像分析插件", path + ":1")
        write(self.root, path, 'const char *x = "extern fopen system"; /* connect */\n'
              'const struct ops op = { .close = dispose };\n')
        write(self.root, "core/media_plugins/demo/local.h", '#ifdef __cplusplus\nextern "C" {\n#endif\n')
        self.assertEqual(boundaries.check_sources(self.root), [])

    def test_plugin_and_analysis_cannot_be_reexported_by_symlinks(self):
        plugin = write(self.root, "core/media_plugins/demo/secret.h")
        shared = write(self.root, "core/media/include/xiaotai/media_analysis.h")
        for path, target, include in (("core/media/alias.h", plugin, "alias.h"),
                                      ("core/media/link", plugin.parent, "link/secret.h"),
                                      ("core/desk/obs.h", shared, "obs.h")):
            alias = self.root / path
            alias.parent.mkdir(parents=True, exist_ok=True)
            try:
                alias.symlink_to(target, target_is_directory=target.is_dir())
            except (NotImplementedError, OSError) as exc:
                self.skipTest(f"host does not permit symlinks: {exc}")
            src = str(Path(path).parent.as_posix()) + "/worker.c"
            write(self.root, src, f'#include "{include}"\n')
            self.assertTrue(any(h.path == src and h.rule == "CR-01" and h.line == 1
                                for h in boundaries.check_sources(self.root)))

    def test_plugin_local_names_are_not_system_functions(self):
        src = "core/media_plugins/demo/worker.c"
        write(self.root, src, """
            struct ops {
                bool open;
                int (*close)(void **);
                float signal;
                size_t read, write;
            };
            static int close(void **slot) { return *slot != 0; }
            const struct ops callbacks = { .close = close };
            xiaotai_err_t dump(xiaotai_port_write_fn_t write, void *ctx) {
                int open = 0, poll = 1;
                float signal = open + poll;
                if (signal) goto exit;
                return xiaotai_mem_trace_dump(write, ctx);
            exit:
                return 0;
            }
        """)
        self.assertEqual(boundaries.check_sources(self.root), [])
        write(self.root, src, 'void f(void) { int exit = 0; (void)exit; }\n'
              'void g(void) { exit(1); }\n')
        hits = boundaries.check_sources(self.root)
        self.assertEqual([(x.rule, x.line) for x in hits], [("CR-06", 2)])

    def test_plugin_private_linkage_does_not_escape_its_plugin(self):
        root = "core/media_plugins/demo/"
        header = root + "include/private.h"
        write(self.root, header, """
            #ifdef __cplusplus
            extern "C"
            {
            #endif
            extern const uint8_t demo_lut[256];
            extern const xiaotai_media_analyzer_t xiaotai_media_image_analyzer;
            extern int demo_lookup(int);
            extern unsigned demo_samples;
            void demo_reset(void);
            typedef int (*demo_fn)(int);
            #ifdef __cplusplus
            }
            #endif
        """)
        write(self.root, root + "src/data.c", """
            const uint8_t demo_lut[256] = {1, 2};
            int demo_lookup(int n) { return demo_lut[n]; }
            unsigned demo_samples = 42;
            void
            demo_reset(void)
            {
            }
        """)
        self.assertEqual(boundaries.check_sources(self.root), [])
        write(self.root, "core/media_plugins/other/data.c", "int foreign(void) { return 1; }\n")
        write(self.root, root + "static.c", "static const int local_lut[] = {2};\n")
        for decl in ("int foreign(void);", "extern const int local_lut[];",
                     "extern const uint8_t demo_lut[], other_lut[];",
                     "extern int (*foreign_cb)(int);", "void demo_reset(void), unknown(void);"):
            with self.subTest(decl=decl):
                write(self.root, header, decl + "\n")
                self.assertTrue(any(f.rule == "CR-01" and f.path == header
                                    for f in boundaries.check_sources(self.root)))

    def test_plugin_implicit_external_prototypes(self):
        src = "core/media_plugins/demo/impl.c"
        for decl in ("int esp_restart(void);", "void other_plugin_fn(void);", "long syscall(long, ...);",
                     "unsigned unknown(void);", "int has_bound(int buf[static 4]);",
                     "int (external_fn)(void);", "void *load(\nconst char *name);",
                     'extern "C" int other_fn(void);', "void f(void) { extern int bad; }",
                     "void f(void) { int not_local(int); }"):
            with self.subTest(decl=decl):
                write(self.root, src, decl + "\n")
                self.assertTrue(any(f.rule == "CR-01" and f.path == src
                                    for f in boundaries.check_sources(self.root)))

    def test_plugin_angles_only_accept_explicit_public_headers(self):
        root = "core/media_plugins/demo/"
        write(self.root, "core/media/include/xiaotai/media_analysis.h")
        write(self.root, "port/include/xiaotai/port/mem.h")
        worker = root + "worker.c"
        write(self.root, worker, '#include <stdint.h>\n#include <xiaotai/port/mem.h>\n'
              '#include <xiaotai/media_analysis.h>\n#include "details.h"\n')
        write(self.root, root + "internal/details.h")
        self.assertEqual(boundaries.check_sources(self.root), [])
        for header in ("spawn.h", "execinfo.h", "mach/mach.h", "winsock2.h",
                       "cJSON.h", "unknown.h", "details.h", "signal.h"):
            with self.subTest(header=header):
                write(self.root, root + "include/" + header)
                write(self.root, worker, f'#include <{header}>\n')
                self.assertTrue(any(f.rule == "CR-01" and f.path == worker
                                    for f in boundaries.check_sources(self.root)))

    def test_plugin_links_inside_include_and_internal_search_roots(self):
        secret = write(self.root, "core/media_plugins/demo/secret.h")
        shared = write(self.root, "core/media/include/xiaotai/media_analysis.h")
        for module, target in (("media", secret), ("desk", shared)):
            for search in ("include", "internal"):
                alias = self.root / "core" / module / search / "lnk"
                alias.parent.mkdir(parents=True, exist_ok=True)
                try:
                    alias.symlink_to(target.parent, target_is_directory=True)
                except (NotImplementedError, OSError) as exc:
                    self.skipTest(f"host does not permit symlinks: {exc}")
                src = f"core/{module}/src/worker.c"
                for token in (f'<lnk/{target.name}>', f'"lnk/{target.name}"'):
                    with self.subTest(module=module, search=search, token=token):
                        write(self.root, src, f"#include {token}\n")
                        self.assertTrue(any(f.rule == "CR-01" and f.path == src
                                            for f in boundaries.check_sources(self.root)))
                alias.unlink()

    def test_ui_extern_physical_line_after_splice(self):
        path = "core/desk/user.c"
        write(self.root, path, 'const char *s = "hello \\\nworld";\nextern int companion_ui_state;\n')
        self.assertEqual([f.line for f in boundaries.check_sources(self.root)
                          if f.rule == "UI-EXTERN" and f.path == path], [3])

    def test_plugin_loop_names_have_block_or_statement_scope(self):
        src = "core/media_plugins/demo/loop.c"
        for body in ("{ int write = read; (void)write; }", "(void)read;",
                     "for (int write = read; write; --write) (void)read;",
                     "if (read) (void)read; else (void)read;"):
            with self.subTest(body=body):
                write(self.root, src, 'void f(void) {\nfor (int read = 0; read < 8; read++) ' + body
                      + '\n(void)read; (void)write;\n}\n')
                self.assertEqual([(x.rule, x.line, x.target) for x in boundaries.check_sources(self.root)],
                                 [("CR-06", 3, "read"), ("CR-06", 3, "write")])

    def test_plugin_callback_parameters_macros_and_tags(self):
        src = "core/media_plugins/demo/ops.c"
        for decl in ("typedef int (*my_writer_t)(const char *buf, size_t write);",
                     "typedef int emit_t(int read);",
                     "struct ops { int (*copy)(const void *read, void *write, size_t len); };",
                     "int (*writer)(int write);", "struct stat { int count; }; struct stat result;",
                     "union close { int count; }; enum open { OK };",
                     "#define CALL_CLOSE(obj, st) ((obj)->close(st))",
                     "#define DUMP_IT(write, ctx) ((void)(write), (void)(ctx))",
                     "#define GET_WRITE(obj) ((obj).write)"):
            with self.subTest(decl=decl):
                write(self.root, src, decl + "\n")
                self.assertEqual(boundaries.check_sources(self.root), [])
        for line in ("#define CALL(obj) ((obj)->close(), close(1))",
                     "#define LOG(write) ((write), fopen)", "#define NAME (write)",
                     "struct stat { int count; }; void f(void) { (void)stat; }",
                     "typedef int (*writer_t)(int write); void f(void) { (void)write; }"):
            with self.subTest(line=line):
                write(self.root, src, line + "\n")
                self.assertTrue(any(x.rule == "CR-06" for x in boundaries.check_sources(self.root)))

    def test_plugin_aligned_shared_tables_and_callback_objects(self):
        root = "core/media_plugins/demo/"
        write(self.root, root + "data.h", """
            extern const uint8_t aligned_lut[16];
            extern const uint8_t (other_lut)[8];
            extern _Atomic(int) count;
            extern int (*callback)(int write);
            extern int (*factory(void))(int);
        """)
        write(self.root, root + "data.c", """
            alignas(16) const uint8_t aligned_lut[16] = {1, 2};
            _Alignas(8) const uint8_t (other_lut)[8] = {1};
            _Atomic(int) count;
            int (*callback)(int write);
            int (*factory(void))(int) { return callback; }
        """)
        self.assertEqual(boundaries.check_sources(self.root), [])

    def test_plugin_expressions_never_declare_external_names(self):
        src = "core/media_plugins/demo/statements.c"
        for expr in ("consume(fopen);", "x, fopen;", "x++, fopen;", "x = 0, fopen;", "x + 1, fopen;",
                     "for (; x < 1; x++, fopen) {}", "x--, fopen;", "x ? x : 0, fopen;"):
            with self.subTest(expr=expr):
                write(self.root, src, 'void f(void) { int x = 0;\n' + expr + '\n(void)fopen;\n}\n')
                hits = boundaries.check_sources(self.root)
                self.assertEqual([(h.rule, h.line) for h in hits], [("CR-06", 2), ("CR-06", 3)])

    def test_plugin_parenthesized_external_symbols(self):
        src = "core/media_plugins/demo/api.h"
        for decl in ("extern int (service);", "extern int (tables)[4];",
                     "int ((foreign_reset))(void);", "void (*foreign_reset(void));",
                     "int (*get_other(void))(int);", "extern _Atomic(int) other_counter;",
                     "__attribute__((unused)) int other_fn(void);", "extern UNKNOWN_DECL(other);",
                     "extern int (* const (foreign_table)[2])(int);"):
            with self.subTest(decl=decl):
                write(self.root, src, decl + "\n")
                self.assertTrue(any(h.rule == "CR-01" for h in boundaries.check_sources(self.root)))

    def test_plugins_require_names_and_manifests_cannot_host_code(self):
        for path in ("top.c", "tests/real/a.c", "include/xt.h", "src/worker.c"):
            src = "core/media_plugins/" + path
            file = write(self.root, src)
            self.assertRejected("CR-01", "④b 图像分析插件", src)
            file.unlink()
        src = "core/media_plugins/acme/nested/tests/deeper.c"
        write(self.root, src, '#include "hal/include/device.h"\n')
        self.assertRejected("CR-01", "④b 图像分析插件", src + ":1")
        write(self.root, src, 'int esp32s3;\n')
        self.assertRejected("CR-02", "④b 图像分析插件", src + ":1")
        for name in ("plugin.c", "feature.h"):
            src = "products/doorbell/" + name
            write(self.root, src, '#include "../../core/media_plugins/other/local.h"\n')
            self.assertRejected("UNASSIGNED", "未归层", src)

    def test_lower_layer_includes_upper_layer(self):
        write(self.root, "net/http.c", '#include "core/include/xt_core.h"\n')
        out = self.assertRejected("CR-01", "④a 云服务与传输", "net/http.c:1")
        self.assertIn("模块依赖矩阵", out)

    def test_app_skips_contract_and_calls_network(self):
        write(self.root, "app/page.c", '#include <stdio.h>\n#include "net/include/xt_http.h"\n')
        self.assertRejected("CR-01", "① 界面与交互", "app/page.c:2")

    def test_new_layer_includes_legacy_directory(self):
        write(self.root, "core/room.c", '#include "../product/include/xiaotai_room.h"\n')
        self.assertRejected("CR-01", "② 业务", "core/room.c:1")

    def test_core_rejects_cpp_file(self):
        write(self.root, "core/session.cpp", "int x;\n")
        self.assertRejected("CORE-C", "② 业务", "core/session.cpp")

    def test_core_rejects_cpp_standard_header(self):
        write(self.root, "core/session.h", "#include <vector>\n")
        self.assertRejected("CORE-C", "② 业务", "core/session.h:1")

    def test_core_rejects_vendor_header(self):
        write(self.root, "core/heap.c", '#include "esp_heap_caps.h"\n')
        self.assertRejected("CR-02", "② 业务", "core/heap.c:1")

    def test_hal_interface_rejects_vendor_header(self):
        write(self.root, "hal/include/xt_audio.h", '#include "driver/i2s_std.h"\n')
        self.assertRejected("CR-05", "⑤ 外设抽象", "hal/include/xt_audio.h:1")

    def test_hal_driver_rejects_vendor_and_hal_headers(self):
        write(self.root, "hal/drivers/es8311/es8311.c", '#include "driver/i2c_master.h"\n#include "hal/include/xt_audio.h"\n')
        out = self.assertRejected("CR-05", "⑥ 跨芯片外设驱动", "hal/drivers/es8311/es8311.c:1")
        self.assertIn("[CR-01] ⑥ 跨芯片外设驱动 hal/drivers/es8311/es8311.c:2", out)

    def test_tirtc_header_outside_rtc(self):
        write(self.root, "net/esp-idf/client.c", '#include "tirtc/tirtc.h"\n')
        self.assertRejected("CR-04", "④a 云服务与传输", "net/esp-idf/client.c:1")

    def test_tirtc_header_only_in_the_tirtc_backend(self):
        write(self.root, "net/rtc/src/session.c", '#include "tirtc/tiRTC.h"\n')
        self.assertRejected("CR-04", "④a 音视频传输", "net/rtc/src/session.c:1")
        write(self.root, "net/rtc/src/session.c", '#include "basedef.h"\n#include "tgtrp.h"\n')
        self.assertRejected("CR-04", "④a 音视频传输", "net/rtc/src/session.c:2")
        write(self.root, "net/rtc/src/session.c", '#include "freertos/FreeRTOS.h"\n')
        self.assertRejected("CR-05", "④a 音视频传输", "net/rtc/src/session.c:1")

    def test_tirtc_backend_may_use_tirtc_and_rtos_headers(self):
        register(self.root, rtc_tirtc="tirtc")
        write(self.root, "net/rtc/tirtc/src/rtc_tirtc.c", '#include "tirtc/tiRTC.h"\n')
        write(self.root, "net/rtc/tirtc/esp/tirtc_abi.c", '#include "freertos/FreeRTOS.h"\n')
        write(self.root, "net/rtc/src/session.c", '#include "xiaotai/rtc_tirtc.h"\n')
        write(self.root, "net/rtc/tirtc/include/xiaotai/rtc_tirtc.h", "#pragma once\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_core_rejects_lvgl(self):
        write(self.root, "core/view_model.c", '#include "lvgl.h"\n')
        self.assertRejected("CR-01", "② 业务", "core/view_model.c:1")

    def test_rtc_binary_without_manifest(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        out = self.assertRejected("RTC", "④a 云服务与传输", "net/rtc/esp32s3/lib/libTiRTC.a")
        self.assertIn("官网来源说明", out)
        self.assertIn("SHA256SUMS", out)

    def test_rtc_binary_hash_mismatch(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        write(self.root, "net/rtc/esp32s3/SOURCE.md", f"下载地址：{OFFICIAL_TIRTC_RELEASE}/tirtc.zip\n")
        write(self.root, "net/rtc/esp32s3/SHA256SUMS.txt", "0" * 64 + "  lib/libTiRTC.a\n")
        out = self.assertRejected("RTC", "④a 云服务与传输", "net/rtc/esp32s3/lib/libTiRTC.a")
        self.assertIn("不一致", out)

    def test_rtc_binary_with_matching_manifest_passes(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        write(self.root, "net/rtc/esp32s3/SOURCE.md", f"下载地址：{OFFICIAL_TIRTC_RELEASE}/tirtc.zip\n")
        digest = hashlib.sha256(b"binary").hexdigest()
        write(self.root, "net/rtc/esp32s3/SHA256SUMS.txt", f"{digest}  lib/libTiRTC.a\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def write_board(self, **changes):
        data = dict(BOARD, **changes)
        write(self.root, "boards/demo/board/board.json", json.dumps(data))

    def write_product(self, **changes):
        data = dict(PRODUCT, **changes)
        write(self.root, "products/doorbell/product.json", json.dumps(data))

    def test_board_rejects_incomplete_declarative_board(self):
        self.write_board(wiring={"devices": {}, "buses": {}})
        self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")

    def test_board_rejects_product_field(self):
        for field in ("applications", "required_features", "optional_features"):
            with self.subTest(field=field):
                self.write_board(**{field: ["doorbell"]})
                self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")

    def test_board_accepts_amp_enable_wiring(self):
        amp = {"kind": "enable_gpio", "enable_pin": 12, "enable_active_low": True, "shared_power_pin": -1}
        self.write_board(sdk_managed={"audio": {"amp": amp}})
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_board_rejects_toggles_inside_amp(self):
        for field in ("enable_ai_talk", "enable_wechat", "disable_cloud", "feature_enabled", "enable_pin_feature"):
            with self.subTest(field=field):
                self.write_board(sdk_managed={"audio": {"amp": {field: True}}})
                out = self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")
                self.assertIn(f"sdk_managed.audio.amp.{field}", out)

    def test_board_rejects_feature_toggle(self):
        self.write_board(enable_wechat=True)
        self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")

    def test_schema2_board_rejects_variant_interaction(self):
        self.write_board(variants=[{"name": "default", "default": True, "interaction_profile": "touch-full"}])
        out = self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")
        self.assertIn("interaction_profile", out)

    def test_product_rejects_pin(self):
        self.write_product(speaker={"pa_pin": 46})
        out = self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")
        self.assertIn("speaker.pa_pin", out)

    def test_product_rejects_chip_name(self):
        self.write_product(optional_features=["call", "esp32s3-camera"])
        self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")

    def test_product_rejects_board(self):
        self.write_product(board="no-such-board")
        out = self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")
        self.assertIn("P2 board", out)

    def test_product_rejects_registered_board_in_values(self):
        self.write_product(applications=["doorbell", "demo-board"])
        self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")

    def test_product_rejects_hardware_in_matching_id_and_directory(self):
        for name in ("doorbell-esp32s3", "demo-board", "waveshare-bell"):
            path = f"products/{name}/product.json"
            write(self.root, path, json.dumps(dict(PRODUCT, id=name)))
            self.assertRejected("PRODUCT", "① 产品清单", path)

    def test_product_rejects_tier(self):
        self.write_product(tier="T3")
        out = self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")
        self.assertIn("P2 tier", out)

    def test_skill_without_output_section(self):
        write(self.root, "skills/layer-l2-core/SKILL.md", SKILL_TEXT.replace("## 输出\n", ""))
        self.assertRejected("SKILL", "规则", "skills/layer-l2-core/SKILL.md")

    def test_skill_name_mismatch(self):
        write(self.root, "skills/layer-l2-core/SKILL.md", SKILL_TEXT.replace("name: layer-l2-core", "name: other"))
        self.assertRejected("SKILL", "规则", "skills/layer-l2-core/SKILL.md:1")

    def test_skill_not_registered(self):
        write(self.root, "skills/layer-l3-net/SKILL.md", SKILL_TEXT.replace("layer-l2-core", "layer-l3-net"))
        out = self.assertRejected("SKILL", "规则", "skills/layer-l3-net/SKILL.md")
        self.assertIn("没有登记", out)

    def test_skill_registered_without_input(self):
        write(self.root, boundaries.SKILL_OVERVIEW, OVERVIEW_TEXT.replace("| 改动 |", "|  |"))
        self.assertRejected("SKILL", "规则", boundaries.SKILL_OVERVIEW)

    def test_docs_reject_internal_wording(self):
        write(self.root, "docs/ROADMAP.draft.md", "| 3.0 | [待填写] |\n")
        self.assertRejected("DOCS", "规则", "docs/ROADMAP.draft.md:1")

    def test_docs_reject_forbidden_content_in_public_entries_and_nested_framework(self):
        for path in (
            "README.md", "README.en.md", "ARCHITECTURE.md", "ARCHITECTURE.en.md",
            "CONTRIBUTING.md", "CONTRIBUTING.en.md", "AGENTS.md",
            "docs/README.md", "docs/README.en.md", "docs/collaboration.md",
            "docs/licensing.md", "docs/licensing.en.md",
            ".github/release_notes_template.md",
            "docs/framework/architecture/README.md",
            "docs/framework/architecture/reviews/archive/report.md",
        ):
            with self.subTest(path=path):
                doc = write(self.root, path, "# Guide\n[待填写]\n")
                try:
                    self.assertRejected("DOCS", "规则", f"{path}:2")
                finally:
                    doc.unlink()

    def test_docs_reject_local_path_and_internal_link(self):
        write(self.root, "core/README.md", "# core\n见 C:\\Users\\dev\\core\n见 https://example.feishu.cn/docx/abc\n")
        out = self.assertRejected("DOCS", "规则", "core/README.md:2")
        self.assertIn("core/README.md:3", out)

    # 头文件归层索引：xiaotai/... 写法按登记表与实际位置判层。
    def test_core_rejects_registered_ui_header(self):
        write(self.root, "core/session.c", '#include "xiaotai/ui.h"\n')
        out = self.assertRejected("CR-01", "② 业务", "core/session.c:1")
        self.assertIn("① 界面与交互", out)

    def test_common_rejects_core_header_found_by_location(self):
        write(self.root, "core/include/xiaotai/call.h", "#pragma once\n")
        write(self.root, "common/src/log.c", '#include "xiaotai/call.h"\n')
        out = self.assertRejected("CR-01", "公共基础", "common/src/log.c:1")
        self.assertIn("core/include/xiaotai/call.h", out)

    def test_port_rejects_common_header(self):
        write(self.root, "port/host/os.c", '#include "xiaotai/framework.h"\n')
        self.assertRejected("CR-01", "⑦ 芯片移植实现", "port/host/os.c:1")

    def test_relative_include_stays_in_own_layer(self):
        write(self.root, "port/common/rules.h", "#pragma once\n")
        write(self.root, "port/host/http.c", '#include "../common/rules.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_relative_include_into_other_layer_is_checked(self):
        write(self.root, "common/framework/src/view.h", "#pragma once\n")
        write(self.root, "port/host/os.c", '#include "../../common/framework/src/view.h"\n')
        self.assertRejected("CR-01", "⑦ 芯片移植实现", "port/host/os.c:1")

    def test_unregistered_xiaotai_header(self):
        write(self.root, "core/room.c", '#include "xiaotai/mystery.h"\n')
        out = self.assertRejected("CR-01", "② 业务", "core/room.c:1")
        self.assertIn("没有登记", out)

    def test_port_internal_header_is_private(self):
        write(self.root, "port/host/include/xiaotai/os_host.h", "#pragma once\n")
        write(self.root, "core/timer.c", '#include "xiaotai/os_host.h"\n')
        out = self.assertRejected("CR-01", "② 业务", "core/timer.c:1")
        self.assertIn("内部实现", out)

    def test_network_port_headers_only_for_net(self):
        write(self.root, "app/weather.c", '#include "xiaotai/port/http.h"\n')
        self.assertRejected("CR-03", "① 界面与交互", "app/weather.c:1")

    def test_layers_may_use_port_public_headers_and_common(self):
        register(self.root, json="common")
        write(self.root, "core/task.c", '#include "xiaotai/port/os.h"\n#include "xiaotai/framework.h"\n')
        write(self.root, "app/page2.c", '#include "xiaotai/port/os.h"\n#include "xiaotai/framework.h"\n')
        write(self.root, "net/fetch.c", '#include "xiaotai/port/http.h"\n')
        write(self.root, "common/include/xiaotai/json.h", "#pragma once\n")
        write(self.root, "common/src/framework.c", '#include "xiaotai/port/os.h"\n#include "xiaotai/json.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_neutral_placeholders_are_allowed(self):
        write(self.root, "docs/ROADMAP.draft.md", "| 3.0 | [待排期] |\n| 虚拟板 | [待维护方确认是否纳入及版本] |\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_core_allows_net_api_cloud_service_but_rejects_api_h_and_low_level_net(self):
        register(self.root, api="net_api", net="net", presence="net", discovery="net")
        write(self.root, "net/api/include/xiaotai/cloud_service.h", "#pragma once\n")
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "net/include/xiaotai/net.h", "#pragma once\n")
        write(self.root, "net/signaling/include/xiaotai/presence.h", "#pragma once\n")
        write(self.root, "net/discovery/include/xiaotai/discovery.h", "#pragma once\n")

        write(self.root, "core/cloud/src/ok.c", '#include "xiaotai/cloud_service.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        for bad in ("xiaotai/api.h", "xiaotai/net.h", "xiaotai/presence.h", "xiaotai/discovery.h"):
            with self.subTest(header=bad):
                p = write(self.root, "core/cloud/src/bad.c", f'#include "{bad}"\n')
                try:
                    self.assertRejected("CR-01", "② 业务", "core/cloud/src/bad.c:1")
                finally:
                    p.unlink()

    def test_tests_skip_scope_only_matches_module_level_tests(self):
        register(self.root, hal="hal", call="core")
        write(self.root, "hal/include/xiaotai/hal.h", "#pragma once\n")
        write(self.root, "core/call/include/xiaotai/call.h", "#pragma once\n")

        # 模块级 tests/ 目录暂跳过（待裁定）
        write(self.root, "core/call/tests/fake.c", '#include "xiaotai/hal.h"\n')
        write(self.root, "net/tests/fake.c", '#include "xiaotai/call.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        # src/tests/、firmware/**/tests/、boards/**/tests/ 绝不跳过
        for bad_path, inc, layer in (
            ("core/call/src/tests/evil.c", "xiaotai/hal.h", "② 业务"),
            ("firmware/demo/tests/evil.c", "xiaotai/call.h", "⑦ 启动装配"),
            ("boards/demo/tests/evil.c", "xiaotai/call.h", "⑤ 板级"),
        ):
            with self.subTest(path=bad_path):
                p = write(self.root, bad_path, f'#include "{inc}"\n')
                try:
                    self.assertRejected("CR-01", layer, f"{bad_path}:1")
                finally:
                    p.unlink()


class LedgerBootstrapGuardTest(unittest.TestCase):
    """首次引入台账的防漏洞护栏：未匹配受保护指纹不得私建台账，退役删除后不得重引入。"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        make_tree(self.root)
        register(self.root, api="net_api", cloud="core")
        write(self.root, "core/cloud/include/xiaotai/cloud.h")
        write(self.root, "net/api/include/xiaotai/api.h")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "base")
        self.git("update-ref", "refs/remotes/origin/3.1", self.git("rev-parse", "HEAD"))

    def tearDown(self):
        self.tmp.cleanup()

    def git(self, *args: str) -> str:
        env = {
            "PATH": os.environ["PATH"],
            "HOME": str(self.root),
            "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_CONFIG_GLOBAL": os.devnull,
            "GIT_CEILING_DIRECTORIES": str(self.root.parent),
        }
        return subprocess.check_output(
            [
                "git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgSign=false", *args,
            ],
            cwd=self.root,
            env=env,
            text=True,
        ).strip()

    def test_header_registry_is_exact(self):
        table = json.loads((self.root / boundaries.HEADER_TABLE).read_text())
        for key, value in (("xiaotai/gone.h", "core"), ("xiaotai/ui.h", "core"), ("xiaotai/ui.h", None)):
            altered = dict(table["headers"])
            if value:
                altered[key] = value
            else:
                del altered[key]
            write(self.root, boundaries.HEADER_TABLE, json.dumps({"headers": altered}))
            code, out = run(self.root)
            self.assertEqual(code, 1, out)
            self.assertIn("[HEADER]", out)
            self.assertIn(key, out)

    def test_policy_monotonic(self):
        path = "tools/3_0_policy.json"
        original = (self.root / path).read_text()
        for mutate in (lambda rows: rows.append(rows[0]),
                       lambda rows: rows[1]["scope"]["prefixes"].append("net/other/"),
                       lambda rows: rows[2]["scope"]["exclude_headers"].pop(),
                       lambda rows: rows[0]["scope"].pop("exclude_regex"),
                       lambda rows: rows[3].update(issue=True),
                       lambda rows: rows[3].update(issue=0),
                       lambda rows: rows[3].update(issue=1, reason="改理由"),
                       lambda rows: rows[3].update(issue=1, remove_when="改条件"),
                       lambda rows: rows[3].update(issue=1, count=2)):
            rows = json.loads(original)
            mutate(rows)
            write(self.root, path, json.dumps(rows))
            code, out = run(self.root)
            self.assertEqual(code, 1, out)
            self.assertIn("[POLICY]", out)
        write(self.root, "hal/include/xiaotai/hal.h")
        write(self.root, "port/include/xiaotai/port/log.h")
        write(self.root, "net/esp-idf/test.c", '#include "freertos/FreeRTOS.h"\n#include "xiaotai/hal.h"')
        write(self.root, "hal/drivers/test.c", '#include "xiaotai/port/log.h"')
        rows = json.loads(original)
        rows[3]["issue"] = 1
        write(self.root, path, json.dumps(rows))
        self.assertFalse(boundaries.check_sources(self.root))
        write(self.root, path, "[]")
        self.assertEqual(sorted(f.rule for f in boundaries.check_sources(self.root)), ["CR-01", "CR-01", "CR-05"])
        (self.root / path).unlink()
        self.assertIn("[POLICY]", run(self.root)[1])

    def test_private_edges_and_weak_are_counted_by_owner_and_target(self):
        fixtures = {
            "core/a/CMakeLists.txt": "target_include_directories(a PRIVATE ../b/src)\n",
            "core/a/src/a.c": '#include "../../b/src/b.h"\n',
            "core/b/src/b.h": "extern int old(void) __attribute__((weak));\n",
            "core/identity/src/identity_internal.h": '#include "xiaotai/port/kv.h"\n',
            "core/identity/include/xiaotai/preferences.h": '#include "xiaotai/port/kv.h"\n',
            "hal/src/live_display.c": '#include "ppa_internal.h"\n',
        }
        write(self.root, "port/include/xiaotai/port/kv.h")
        write(self.root, "port/esp-idf/ppa_internal.h")
        write(self.root, "hal/CMakeLists.txt", """if(ESP_PLATFORM)
idf_component_register(SRCS src/live_display.c PRIV_REQUIRES ${hal_priv_requires})
endif()
add_library(xiaotai_hal STATIC src/live_display.c)
""")
        for name, content in fixtures.items():
            write(self.root, name, content)
        self.git("add", ".")
        self.git("commit", "-qm", "existing private edges")
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        display = "hal/src/live_display.c"
        self.assertEqual([(f.rule, f.path) for f in boundaries.check_sources(self.root)], [("PRIVATE", display)])
        write(self.root, display, '#include "../../port/esp-idf/ppa_internal.h"\n')
        self.assertFalse(boundaries.check_sources(self.root))
        for name, content in fixtures.items():
            if name != display:
                write(self.root, name, 2 * content)
        write(self.root, "core/b/src/b.h", fixtures["core/b/src/b.h"].replace("old", "new"))
        findings = boundaries.check_sources(self.root)
        self.assertCountEqual([f.path for f in findings], set(fixtures) - {display})
        self.assertCountEqual([f.rule for f in findings], ["WEAK", "PRIVATE", "PRIVATE", "CR-01", "CR-01"])

    def test_hal_platform_include_budget(self):
        path = "hal/CMakeLists.txt"
        entry = 'target_include_directories(${COMPONENT_LIB} PRIVATE "${aec_dir}")\n'
        base = 'set(aec_dir "${CMAKE_CURRENT_LIST_DIR}/../port/esp-idf")\n' + entry * 4
        write(self.root, path, base)
        self.git("add", ".")
        self.git("commit", "-qm", "legacy HAL search roots")
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        self.assertFalse(boundaries.check_sources(self.root))
        write(self.root, path, base + entry + entry.replace("${aec_dir}", "../port/beken"))
        self.assertCountEqual([f.message.split()[-1] for f in boundaries.check_sources(self.root)],
                              ["port/esp-idf", "port/beken"])

    def test_legacy_camera_header_cannot_spread(self):
        path = "boards/example/legacy/board_adapter.c"
        code = '#include "starter_media_camera_policy.h"\n'
        write(self.root, "firmware/demo/include/starter_media_camera_policy.h")
        write(self.root, path, code)
        self.git("add", ".")
        self.git("commit", "-qm", "legacy camera contract")
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        self.assertEqual([(f.path, f.line) for f in boundaries.check_sources(self.root)], [(path, 1)])
        write(self.root, "boards/demo/board/other.c", code)
        self.assertCountEqual([(f.path, f.line) for f in boundaries.check_sources(self.root)],
                              [(path, 1), ("boards/demo/board/other.c", 1)])

    def test_policy_applies_to_generated_and_platform_paths(self):
        for name in ("net/esp-idf/a.c", "net/beken/b.c", "net/unknown/x.c",
                     "net/rtc/tirtc/esp/abi.c", "firmware/demo/main/main.c",
                     "firmware/demo/generated/xiaotai_board_gen.c"):
            write(self.root, name, '#include "freertos/FreeRTOS.h"\n')
        self.assertEqual({f.path for f in boundaries.check_sources(self.root) if f.rule == "CR-05"},
                         {"net/unknown/x.c", "firmware/demo/generated/xiaotai_board_gen.c"})
        self.git("update-ref", "-d", "refs/remotes/origin/3.1")
        self.assertIn("[POLICY]", run(self.root, "--no-exceptions")[1])

    def test_missing_trusted_remotes_rejects_even_push_head_and_local_alias(self):
        write(self.root, boundaries.EXCEPTION_LEDGER, "[]")
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-qm", "candidate ledger")
        self.git("update-ref", "-d", "refs/remotes/origin/3.1")
        self.git("branch", "origin/3.1")
        self.git("update-ref", "refs/remotes/origin/evil-branch", "HEAD")
        for env in ({"GITHUB_BASE_REF": "evil-branch"},
                    {"GITHUB_REF": "refs/heads/3.0", "GITHUB_EVENT_NAME": "push"}):
            with self.subTest(env=env):
                code, out = run(self.root, env=env)
                self.assertEqual(code, 1, out)
                self.assertIn("拒绝信任工作区台账", out)
                self.assertIn("[POLICY]", out)

    def test_trusted_remote_precedence_and_worktree_tampering(self):
        path = boundaries.EXCEPTION_LEDGER
        write(self.root, path, "[]")
        self.git("add", path)
        self.git("commit", "-qm", "trusted empty ledger")
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        entry = dict(rule="CR-01", path="core/cloud/include/xiaotai/cloud.h",
                     target="xiaotai/api.h", count=1, issue=170, reason="legacy", remove_when="migration")
        write(self.root, entry["path"], '#include "xiaotai/api.h"\n')
        write(self.root, path, json.dumps([entry]))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("禁止新增、替换或重新引入", out)

        self.git("add", path)
        self.git("commit", "-qm", "other branch permits this exception")
        for branch in ("main", "evil-branch"):
            self.git("update-ref", "refs/remotes/origin/" + branch, "HEAD")
        for target, expected in (("main", 0), ("3.1", 1), ("evil-branch", 1), ("", 1)):
            with self.subTest(target=target):
                code, out = run(self.root, env={"GITHUB_BASE_REF": target})
                self.assertEqual(code, expected, out)
                if expected:
                    self.assertIn("禁止新增、替换或重新引入", out)

        code, out = run(self.root, "--baseline-ref", "origin/main", env={"GITHUB_BASE_REF": "3.1"})
        self.assertEqual(code, 0, out)
        self.git("update-ref", "-d", "refs/remotes/origin/3.1")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)
        code, out = run(self.root, "--baseline-ref", "origin/3.1")
        self.assertEqual(code, 1, out)
        self.assertIn("拒绝信任工作区台账", out)

    def test_push_to_3_1_uses_remote_policy(self):
        env = {"GITHUB_REF": "refs/heads/3.1", "GITHUB_EVENT_NAME": "push"}
        code, out = run(self.root, "--no-exceptions", env=env)
        self.assertEqual(code, 0, out)

        policy = json.loads((self.root / boundaries.POLICY_FILE).read_text())
        policy[0]["id"] = "untrusted-grant"
        write(self.root, boundaries.POLICY_FILE, json.dumps(policy))
        code, out = run(self.root, "--no-exceptions", env=env)
        self.assertNotEqual(code, 0, out)
        self.assertIn("[POLICY]", out)
        self.assertIn("untrusted-grant", out)

    def test_exact_ratcheted_declarations(self):
        name = "common/framework/include/xiaotai/legacy.h"
        old = "void xiaotai_hal_old(void);\n"
        write(self.root, name, old)
        self.git("add", name)
        self.git("commit", "-qm", "legacy declaration")
        self.git("update-ref", "refs/remotes/origin/3.1", "HEAD")
        write(self.root, name, old + old + "void xiaotai_hal_new(void);")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root) if f.rule == "PREFIX"], [2, 3])

    def test_arbitrary_ledger_rejected_when_origin_has_none(self):
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", '#include "xiaotai/api.h"\n')
        fake_entry = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": 170,
            "reason": "企图私自新建台账",
            "remove_when": "无",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(fake_entry))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("[LEDGER]", out)
        self.assertIn("不允许私自新增例外台账", out)

    def test_retired_deleted_ledger_cannot_reintroduce_entries(self):
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", '#include "xiaotai/api.h"\n')
        entry = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": 170,
            "reason": "历史存量",
            "remove_when": "迁出后删除",
        }]
        # 模拟历史上曾有台账，后因清零在 origin/3.1 上被删除
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(entry))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "add ledger")
        (self.root / boundaries.EXCEPTION_LEDGER).unlink()
        self.git("rm", "-q", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "retire ledger")
        self.git("update-ref", "refs/remotes/origin/3.1", self.git("rev-parse", "HEAD"))

        # 候选分支试图重新引入该条目：必须拒绝
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(entry))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("[LEDGER]", out)
        self.assertIn("禁止新增、替换或重新引入", out)

    def test_directory_entry_matches_only_own_rule_and_rejects_dormant(self):
        d = "boards/example/legacy/"
        add_legacy_policy(self.root, d)
        write(self.root, "core/call/include/xiaotai/call.h", "#pragma once\n")
        write(self.root, d + "main/a.c", '#include "xiaotai/call.h"\nvoid f(void) { TiRtcUninit(); }\n')
        cr01_only = [{
            "rule": "CR-01",
            "path": d,
            "issue": 1165,
            "reason": "旧工程 CR-01",
            "remove_when": "迁入共享工程",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(cr01_only))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "baseline dir cr01")
        self.git("update-ref", "refs/remotes/origin/3.1", self.git("rev-parse", "HEAD"))

        # CR-01 目录条目不得跨规则屏蔽 CR-04
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("[CR-04]", out)
        self.assertNotIn("[CR-01]", out)

        # 零发现的休眠目录条目必须判过期
        (self.root / d / "main/a.c").unlink()
        dormant_dir = d
        write(self.root, dormant_dir + "main/main.c", '#include "sdkconfig.h"\n')
        dormant = [{
            "rule": "CR-01",
            "path": dormant_dir,
            "issue": 1165,
            "reason": "休眠条目",
            "remove_when": "删除",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(dormant))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "baseline dormant")
        self.git("update-ref", "refs/remotes/origin/3.1", self.git("rev-parse", "HEAD"))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("未匹配到任何同规则存量越界，视为过期", out)

    def test_non_bootstrap_rejects_pending_issue_and_metadata_mutation(self):
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", '#include "xiaotai/api.h"\n')
        # 非引导台账出现“待建”必须判失败
        pending = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": "待建",
            "reason": "旧引用",
            "remove_when": "迁出",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(pending))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "pending baseline")
        self.git("update-ref", "refs/remotes/origin/3.1", self.git("rev-parse", "HEAD"))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("非引导台账禁止使用“待建”", out)

        # 转挂不能同时改动许可范围或退役条件
        base_entry = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": 170,
            "reason": "原理由",
            "remove_when": "原删除条件",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(base_entry))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "valid baseline")
        self.git("update-ref", "refs/remotes/origin/3.1", self.git("rev-parse", "HEAD"))
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        base_entry[0]["issue"] = 171
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(base_entry))
        code, out = run(self.root)
        self.assertEqual(code, 0, out)
        for field, value in (("id", "new"), ("reason", "改理由"), ("remove_when", "改条件"),
                             ("count", 2), ("issue", True), ("issue", 0)):
            with self.subTest(mutated=field):
                mutated = [dict(base_entry[0], **{field: value})]
                write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(mutated))
                code, out = run(self.root)
                self.assertEqual(code, 1, out)
                self.assertIn("[LEDGER]", out)
                self.assertIn("[CR-01]", out)
                if field in ("reason", "remove_when", "id"):
                    self.assertIn(f"禁止修改基线台账条目的 {field}", out)


class FastGateTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def write(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def findings(self, rule):
        return {f.path for f in boundaries.check_sources(self.root) if f.rule == rule}

    def test_nested_module_tests_keep_production_boundaries(self):
        self.write("port/host/include/bus_host.h", "")
        for path in ("hal/drivers/button/tests/bus.c", "app/ui_themes/lcd/tests/view.c",
                     "net/rtc/backend/tests/probe.c", "hal/drivers/camera/jpeg/tests/mock.c"):
            self.write(path, '#include "bus_host.h"\n#pragma weak mock')
            self.assertTrue(boundaries.is_module_test_file(path))
        for path in ("hal/drivers/button/src/tests/bus.c", "core/a/include/tests/x.h",
                     "app/ui_themes/internal/tests/x.c", "firmware/a/tests/t.c",
                     "boards/a/b/tests/t.c", "core/media_plugins/demo/tests/x.c"):
            self.assertFalse(boundaries.is_module_test_file(path))
        self.assertFalse(self.findings("PRIVATE") | self.findings("WEAK"))

    def test_relative_platform_include_roots(self):
        self.write("hal/CMakeLists.txt", """
target_include_directories(device PRIVATE ../port/beken ../port/esp-idf ../port/include)
idf_component_register(PRIV_INCLUDE_DIRS ../port/host/include ./src)
""")
        self.write("core/a/CMakeLists.txt", "include_directories(../../hal/drivers/esp-idf)")
        self.assertCountEqual([f.message.split()[-1] for f in boundaries.check_sources(self.root)
                               if f.rule == "PRIVATE"],
                              ["port/beken", "port/esp-idf", "port/host/include", "hal/drivers/esp-idf"])

    def test_deep_weak_attributes(self):
        self.write("core/new.c", """__attribute__((aligned(sizeof(int)), weak)) int x;
int y __attribute__((aligned((4)), __weak__));
__attribute__((aligned(sizeof(int)))) int weak;
""")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root) if f.rule == "WEAK"], [1, 2])

    def test_weak_pragma_operator_and_directive_boundary(self):
        self.write("core/new.c", r'''_Pragma (" weak alias = f")
const char *s = "_Pragma(\"weak ignored\")";
#pragma weak before
#ifdef FEATURE
int f(void) __attribute__((weak));
#endif''')
        hits = [f for f in boundaries.check_sources(self.root) if f.rule == "WEAK"]
        self.assertEqual([f.line for f in hits], [1, 3, 5])
        self.assertTrue(hits[-1].message.endswith("int f(void) __attribute__((weak))"))

    def test_weak_nested_attributes_and_pragma(self):
        self.write("core/new.c", """__attribute__((aligned(4), weak)) int x;
int f(void) __attribute__((weak, aligned(8)));
# pragma weak alias = f
__attribute__((aligned(8))) int ordinary;
const char *s = "#pragma weak ignored";""")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root) if f.rule == "WEAK"], [1, 2, 3])

    def test_private_platform_search_and_windows_paths(self):
        self.write("port/esp-idf/ppa_internal.h", "")
        self.write("hal/CMakeLists.txt", "target_include_directories(device PRIVATE ../port ../port/include)")
        self.write("hal/x.c", '#include "esp-idf/ppa_internal.h"')
        self.write("core/a/src/x.c", r'#include "..\..\b\src\b.h"')
        self.write("core/b/src/b.h", "")
        hits = [f.path for f in boundaries.check_sources(self.root) if f.rule == "PRIVATE"]
        self.assertCountEqual(hits, ["hal/CMakeLists.txt", "hal/x.c", "core/a/src/x.c"])

    def test_ui_contract_exempts_only_ui(self):
        name = "common/framework/include/xiaotai/ui_contract.h"
        self.write(name, """void xiaotai_ui_allowed(void);
static inline int xiaotai_hal_bad(void) { return 1; }
void xiaotai_media_bad(void);
void xiaotai_net_bad(void);""")
        self.write("common/json/include/x.h", "static inline void xiaotai_ui_bad(void) {}")
        self.assertCountEqual([f.line for f in boundaries.check_sources(self.root) if f.rule == "PREFIX"],
                              [1, 2, 3, 4])

    def test_public_names_and_port_scope(self):
        self.write("net/host/include/xiaotai_net_host.h", "")
        self.write("firmware/demo/include/starter_media_camera_policy.h", "")
        self.write("app/a.c", '#include "xiaotai_net_host.h"\n#include "starter_media_camera_policy.h"')
        self.write("net/host/n.c", '#include "xiaotai_net_host.h"')
        for key in ("gpio", "console", "kv", "sleep", "mem"):
            self.write(f"port/include/xiaotai/port/{key}.h", "")
        for path in ("common/json/src/a.c", "common/at/src/b.c", "core/media/src/x.c"):
            self.write(path, "".join(f'#include "xiaotai/port/{key}.h"\n'
                                     for key in ("gpio", "console", "kv", "sleep", "mem")))
        hits = [(f.path, f.line) for f in boundaries.check_sources(self.root) if f.rule == "CR-01"]
        self.assertCountEqual(hits, [("app/a.c", 1), ("app/a.c", 2), ("common/json/src/a.c", 1),
                                     ("common/at/src/b.c", 1)] + [("core/media/src/x.c", i) for i in range(1, 5)])

    def test_host_api_outside_host_port(self):
        for name in ("core/a.c", "net/tests/task.c", "common/os.c"):
            self.write(name, "sigtimedwait();\n#ifdef __linux__\npthread_condattr_setclock();\n#endif")
        self.assertCountEqual([(f.path, f.line) for f in boundaries.check_sources(self.root) if f.rule == "POSIX"],
                              [("core/a.c", 1), ("net/tests/task.c", 1), ("common/os.c", 1)])

    def test_hidden_dependencies(self):
        self.write("port/esp-idf/ppa_internal.h", "")
        self.write("hal/src/x.c", '#include "ppa_internal.h"')
        self.write("hal/src/ok.c", '#include "local.h"')
        self.write("hal/src/local.h", "")
        self.write("core/a/src/a.c", '#include "../../b/src/b.h"')
        self.write("core/a/src/local.c", '#include "../src/local.h"')
        self.write("core/a/CMakeLists.txt", 'target_include_directories(a PRIVATE src "${CMAKE_CURRENT_LIST_DIR}/../b/src")')
        self.write("core/b/CMakeLists.txt", 'target_include_directories(b PRIVATE src ../a/include)')
        self.write("core/b/src/b.h", "")
        self.assertEqual(self.findings("PRIVATE"), {"hal/src/x.c", "core/a/src/a.c", "core/a/CMakeLists.txt"})

    def test_foreign_declarations_and_weak(self):
        self.write("common/framework/include/xiaotai/ui_contract.h", "void xiaotai_ui_render(void);")
        self.write("common/include/xiaotai/a.h", "/* void xiaotai_ui_fake(); */\nvoid local(void);")
        for prefix in ("hal", "net", "media", "ui"):
            self.write("common/include/xiaotai/b.h", f"extern int\nxiaotai_{prefix}_new\n(void);")
            self.assertEqual(self.findings("PREFIX"), {"common/include/xiaotai/b.h"})
        self.write("core/new.c", "__attribute__ ((weak))\nvoid new_fn(void) {}")
        self.write("core/tests/mock.c", "__attribute__((weak)) int mock(void);")
        self.assertEqual(self.findings("WEAK"), {"core/new.c"})

    def test_port_base_and_hardware(self):
        for key in ("port/mem", "port/os", "port/err", "port/log", "port/atomic", "port/clock",
                    "port/sys", "config", "needs", "codec", "port/kv", "port/gpio"):
            self.write(f"port/include/xiaotai/{key}.h", "")
        for name in ("app/view.c", "core/call/task.c", "common/framework/src/framework.c",
                     "common/framework/include/xiaotai/resource_lease.h"):
            self.write(name, "".join(f'#include "xiaotai/{key}.h"\n' for key in (
                "port/mem", "port/os", "port/err", "port/log", "port/atomic", "port/clock",
                "port/sys", "config", "needs", "codec", "port/kv", "port/gpio")))
            self.assertEqual([f.line for f in boundaries.check_sources(self.root) if f.path == name], [11, 12])
        self.write("core/new.c", '#include "../port/include/xiaotai/port/kv.h"')
        self.assertIn("core/new.c", self.findings("CR-01"))
        self.write("core/tests/mock.c", '#include "xiaotai/port/kv.h"')
        self.assertNotIn("core/tests/mock.c", self.findings("CR-01"))

    def test_linux_guard(self):
        self.write("port/host/test.c", """#ifdef __linux__
#ifdef FEATURE
epoll_wait();
#endif
#else
sigtimedwait();
#endif
#if defined(__linux__)
pthread_condattr_setclock();
#endif
#ifdef __APPLE__
#else
sigtimedwait();
#endif
pthread_condattr_setclock();
#if defined(__linux__) || OTHER
eventfd();
#endif""")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root) if f.rule == "POSIX"], [6, 15, 17])

    def test_unassigned_sources(self):
        bad = {"products/demo/a.c", "unassigned/file.cpp", "new/include/x.h", "loose.c"}
        for name in bad | {"product/src/a.c", "tests/host/a.h", "core/src/a.c", "output/generated.c"}:
            self.write(name, "")
        self.assertEqual(self.findings("UNASSIGNED"), bad)

    def test_reverse_extern(self):
        self.write("app/src/display.c", "void paint_view(void) {}")
        self.write("core/src/a.c", "extern void\npaint_view(void);")
        self.write("common/framework/src/b.c", "extern int companion_ui_state;")
        self.write("net/api/src/c.c", "extern void xiaotai_ui_core_draw(void);")
        self.write("core/media/d.c", "extern void app_draw(void);")
        self.write("core/src/ok.c", 'extern int other(void); /* extern int app_fake; */')
        self.assertEqual(self.findings("UI-EXTERN"), {
            "core/src/a.c", "common/framework/src/b.c", "net/api/src/c.c", "core/media/d.c"})

    def test_extern_declarators_and_non_ui_names(self):
        self.write("app/src/view.c", "typedef void (*callback)(int);\nint paint(void) { return 0; }")
        self.write("app/ui_themes/demo/tests/helper.c", "void helper(void) {}")
        self.write("core/a.c", "extern int (paint)(void);")
        self.write("net/b.c", "extern int ok(void), paint(void);")
        self.write("core/c.c", "extern void (*companion_ui_draw)(int);")
        self.write("core/ok.c", """extern void (*callback)(int);
extern void helper(void);
extern int xiaotai_app_switch(void);
extern bool xiaotai_app_foreground(void);
extern int allowed(int paint, void (*app_notify)(int));""")
        self.assertEqual(self.findings("UI-EXTERN"), {"core/a.c", "net/b.c", "core/c.c"})

    def test_unassigned_git_ignore(self):
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        self.write(".gitignore", "/tirtc-sdk/\nbuild-*/\nvenv/\nnode_modules/\n")
        for top in ("tirtc-sdk", "build-dev", "venv", "node_modules", "unknown"):
            self.write(top + "/demo.c", "")
        subprocess.run(["git", "add", "-f", "venv/demo.c"], cwd=self.root, check=True)
        self.assertEqual(self.findings("UNASSIGNED"), {"unknown/demo.c", "venv/demo.c"})

    def test_l1_hardware_tokens(self):
        self.write("app/a.c", "int use_ppa_blit;")
        self.write("app/b.h", "int DMA2D;")
        self.write("app/c.c", "int kappa; // dma2d")
        self.write("core/a.c", "int ppa_config;")
        self.write("common/framework/b.h", "int use_dma2d;")
        self.assertEqual(self.findings("CR-02"), {"app/a.c", "app/b.h", "core/a.c", "common/framework/b.h"})

    def test_portable_sources_and_tests(self):
        bad = {"tests/host/a.c": "pthread_barrier_t b;", "core/tests/b.c": "epoll_wait();",
               "net/c.c": "eventfd(0,0);", "hal/d.h": "timerfd_create();",
               "port/tests/e.cpp": "pthread_barrier_init();", "tools/tests/host.c": "eventfd(0,0);"}
        for name, text in bad.items():
            self.write(name, text)
        for name in ("port/linux/a.c", "net/linux/b.c"):
            self.write(name, "eventfd(0,0);")
        self.write("app/a.c", 'puts("epoll_wait"); /* eventfd */ int my_eventfd;')
        self.assertEqual(self.findings("POSIX"), set(bad))

    def test_existing_barrier_cannot_grow(self):
        name = "port/tests/mqtt_lifecycle_test.c"
        self.write(name, "pthread_barrier_wait(&gate);\n")
        for args in (["init", "-q"], ["add", "."], ["-c", "user.name=test", "-c",
                     "user.email=test@example.org", "commit", "-qm", "base"]):
            subprocess.run(["git", *args], cwd=self.root, check=True)
        self.assertFalse(boundaries.check_sources(self.root, baseline_ref="HEAD"))
        self.write(name, "pthread_barrier_wait(&gate);\npthread_barrier_wait(&gate);")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root, baseline_ref="HEAD")], [2])

    def test_managed_hal_target(self):
        self.write("hal/src/scaler.c", "")
        self.write("hal/CMakeLists.txt", "")
        self.assertTrue(self.findings("HAL-CMAKE"))
        self.write("hal/tests/CMakeLists.txt", "xiaotai_host_test(hal_managed_cover SOURCES ../src/scaler.c)")
        self.assertFalse(self.findings("HAL-CMAKE"))

    def test_hal_registration_and_guards(self):
        self.write("hal/src/base.c", "")
        valid = """if(ESP_PLATFORM)
set(hal_priv_requires framework)
if(IDF_TARGET STREQUAL "esp32p4" OR IDF_TARGET STREQUAL "esp32s31")
  list(APPEND hal_priv_requires esp_driver_ppa)
endif()
idf_component_register(SRCS src/base.c PRIV_REQUIRES ${hal_priv_requires})
if(CONFIG_SOC_PPA_SUPPORTED)
  target_sources(${COMPONENT_LIB} PRIVATE ${aec_dir}/video_ppa.c)
endif()
return()
endif()
add_library(xiaotai_hal STATIC src/base.c)
"""
        targets = 'IDF_TARGET STREQUAL "esp32p4" OR IDF_TARGET STREQUAL "esp32s31"'
        reverse = " OR ".join(reversed(targets.split(" OR ")))
        nested = valid.replace("CONFIG_SOC_PPA_SUPPORTED", "(CONFIG_SOC_PPA_SUPPORTED)")
        for good in (valid, nested.replace(targets, reverse),
                     valid.replace("PPA", "JPEG_CODEC").replace("driver_ppa", "driver_jpeg")):
            with self.subTest(cmake=good):
                self.write("hal/CMakeLists.txt", good)
                self.assertFalse(self.findings("HAL-CMAKE"))
        for bad in (valid, nested):
            for guard in ('IDF_TARGET STREQUAL "esp32p4"', "CONFIG_SOC_PPA_SUPPORTED"):
                with self.subTest(cmake=bad, guard=guard):
                    self.write("hal/CMakeLists.txt", bad.replace(targets, guard))
                    self.assertTrue(self.findings("HAL-CMAKE"))
        registration = next(line for line in valid.splitlines() if line.startswith("idf_component_register"))
        late = valid.replace(registration, "").replace("if(IDF_TARGET", registration + "\nif(IDF_TARGET", 1)
        for broken in (late, valid.replace("src/base.c", "", 1), valid.replace("STATIC src/base.c", "STATIC"),
                       valid.replace("PPA_SUPPORTED", "OTHER_SUPPORTED", 1),
                       valid.replace("if(CONFIG_SOC_PPA_SUPPORTED)\n  target", "if(ESP_PLATFORM)\n  target"),
                       valid.replace("esp_driver_ppa", "other"), valid.replace("PRIV_REQUIRES", "REQUIRES")):
            with self.subTest(cmake=broken):
                self.write("hal/CMakeLists.txt", broken + "# src/base.c esp_driver_ppa")
                self.assertTrue(self.findings("HAL-CMAKE"))


if __name__ == "__main__":
    unittest.main()
